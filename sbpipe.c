/* ELT3297: sbpipe - a pipe-like character device, grown from simplebuf
 * Ring buffer, mutex, wait queues, O_NONBLOCK and poll() */
#include <linux/init.h>
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/minmax.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/poll.h>

#define NDEVS		2
#define ATOMIC_MAX	64		/* a write this small is never split */
#define CAP_MAX		65536		/* the largest capacity we accept */

static int trace;
module_param(trace, int, 0444);
MODULE_PARM_DESC(trace, "log each callback: 0 = off, 1 = on");

static int capacity = 4096;
module_param(capacity, int, 0444);
MODULE_PARM_DESC(capacity, "ring size of each device in bytes: 64 .. 65536");

struct sbpipe_dev {
	char	data[CAP_MAX];		/* the ring: first capacity bytes  */
	size_t	head;			/* oldest byte: 0 .. capacity-1    */
	size_t	count;			/* bytes waiting: 0 .. capacity    */
	int	writers;		/* files open with FMODE_WRITE     */
	struct mutex lock;		/* guards head, count, writers     */
	wait_queue_head_t rq;		/* readers sleep here: no data     */
	wait_queue_head_t wq;		/* writers sleep here: no space    */
	struct cdev cdev;		/* its entry in the char-device map */
};

static struct sbpipe_dev devs[NDEVS];	/* one per device: state is not shared */
static dev_t base_dev;			/* our first number: the kernel picks it */
static struct class *sb_class;		/* /sys/class/sbpipe */

static dev_t sb_devt(int i)		/* the number of device i */
{
	return MKDEV(MAJOR(base_dev), MINOR(base_dev) + i);
}

static int sbpipe_open(struct inode *inode, struct file *file)
{
	struct sbpipe_dev *dev =		/* 1 find */
		container_of(inode->i_cdev, struct sbpipe_dev, cdev);

	file->private_data = dev;		/* 2 park */
	if (file->f_mode & FMODE_WRITE) {	/* 3 count writers: EOF needs it */
		mutex_lock(&dev->lock);
		dev->writers++;
		mutex_unlock(&dev->lock);
	}
	if (trace)
		pr_info("sbpipe: open, minor %u (dev %td)\n",
			iminor(inode), dev - devs);
	return stream_open(inode, file);	/* 4 no position: lseek gives ESPIPE */
}

static int sbpipe_release(struct inode *inode, struct file *file)
{
	struct sbpipe_dev *dev = file->private_data;

	if (file->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		dev->writers--;
		mutex_unlock(&dev->lock);
		wake_up_interruptible(&dev->rq);	/* last writer gone: readers see EOF */
	}
	if (trace)
		pr_info("sbpipe: release, dev %td\n", dev - devs);
	return 0;
}

static ssize_t sbpipe_read(struct file *file, char __user *buf,
			   size_t count, loff_t *ppos)
{
	struct sbpipe_dev *dev = file->private_data;
	size_t n, first;

	if (count == 0)
		return 0;
	if (mutex_lock_interruptible(&dev->lock))
		return -ERESTARTSYS;
	while (dev->count == 0) {			/* 1 wait for data */
		if (dev->writers == 0) {
			mutex_unlock(&dev->lock);
			return 0;			/* empty, no writer: EOF */
		}
		mutex_unlock(&dev->lock);		/* never sleep holding it */
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		if (wait_event_interruptible(dev->rq,
				dev->count > 0 || dev->writers == 0))
			return -ERESTARTSYS;		/* a signal woke us */
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;
	}						/* checked again under the lock */

	n = min_t(size_t, count, dev->count);		/* 2 clamp  */
	first = min_t(size_t, n, capacity - dev->head);	/*   up to the end of the ring */
	if (copy_to_user(buf, dev->data + dev->head, first) ||		/* 3 copy */
	    copy_to_user(buf + first, dev->data, n - first)) {
		mutex_unlock(&dev->lock);
		return -EFAULT;				/* nothing taken */
	}
	dev->head = (dev->head + n) % capacity;		/* 4 commit */
	dev->count -= n;
	mutex_unlock(&dev->lock);

	wake_up_interruptible(&dev->wq);		/* 5 space for writers */
	if (trace)
		pr_info("sbpipe: read %zu bytes from dev %td\n", n, dev - devs);
	return n;
}

static ssize_t sbpipe_write(struct file *file, const char __user *buf,
			    size_t count, loff_t *ppos)
{
	struct sbpipe_dev *dev = file->private_data;
	size_t need, n, tail, first;

	if (count == 0)
		return 0;
	need = count <= ATOMIC_MAX ? count : 1;		/* small: all or nothing */
	if (mutex_lock_interruptible(&dev->lock))
		return -ERESTARTSYS;
	while (dev->count + need > capacity) {		/* 1 wait for space */
		mutex_unlock(&dev->lock);		/* never sleep holding it */
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		if (wait_event_interruptible(dev->wq,
				dev->count + need <= capacity))
			return -ERESTARTSYS;		/* a signal woke us */
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;
	}						/* checked again under the lock */

	n = min_t(size_t, count, capacity - dev->count);	/* 2 clamp */
	tail = (dev->head + dev->count) % capacity;		/*   first free slot */
	first = min_t(size_t, n, capacity - tail);
	if (copy_from_user(dev->data + tail, buf, first) ||	/* 3 copy */
	    copy_from_user(dev->data, buf + first, n - first)) {
		mutex_unlock(&dev->lock);
		return -EFAULT;				/* count unchanged: nothing stored */
	}
	dev->count += n;				/* 4 commit */
	mutex_unlock(&dev->lock);

	wake_up_interruptible(&dev->rq);		/* 5 data for readers */
	if (trace)
		pr_info("sbpipe: write %zu bytes to dev %td\n", n, dev - devs);
	return n;
}

static __poll_t sbpipe_poll(struct file *file, poll_table *wait)
{
	struct sbpipe_dev *dev = file->private_data;
	__poll_t mask = 0;

	poll_wait(file, &dev->rq, wait);		/* 1 wake me on either queue */
	poll_wait(file, &dev->wq, wait);

	mutex_lock(&dev->lock);				/* 2 look at the state */
	if (dev->count > 0)
		mask |= EPOLLIN | EPOLLRDNORM;		/* something to read */
	if (dev->count < capacity)
		mask |= EPOLLOUT | EPOLLWRNORM;		/* room to write     */
	mutex_unlock(&dev->lock);
	return mask;
}

/* One table of code for every device: code is shared, state is not.
 * No .llseek: stream_open() already makes lseek() fail with ESPIPE */
static const struct file_operations sbpipe_fops = {
	.owner		= THIS_MODULE,	/* pin the module while a file is open */
	.open		= sbpipe_open,
	.release	= sbpipe_release,
	.read		= sbpipe_read,
	.write		= sbpipe_write,
	.poll		= sbpipe_poll,
};

static int __init sbpipe_init(void)
{
	struct device *d;
	int ret, i;			/* i signed: the ladder counts down past 0 */

	pr_info("sbpipe: init started\n");
	if (trace != 0 && trace != 1) {
		pr_err("sbpipe: trace must be 0 or 1, got %d\n", trace);
		return -EINVAL;		/* exit() will not be called */
	}
	if (capacity < ATOMIC_MAX || capacity > CAP_MAX) {
		pr_err("sbpipe: capacity must be %d .. %d, got %d\n",
		       ATOMIC_MAX, CAP_MAX, capacity);
		return -EINVAL;
	}
	ret = alloc_chrdev_region(&base_dev, 0, NDEVS, "sbpipe");
	if (ret)
		return ret;		/* first resource: nothing to undo */

	sb_class = class_create("sbpipe");
	if (IS_ERR(sb_class)) {
		ret = PTR_ERR(sb_class);
		goto err_unregister;
	}

	for (i = 0; i < NDEVS; i++) {
		/* lock and queues BEFORE cdev_add(): open() may come at once */
		mutex_init(&devs[i].lock);
		init_waitqueue_head(&devs[i].rq);
		init_waitqueue_head(&devs[i].wq);

		cdev_init(&devs[i].cdev, &sbpipe_fops);
		devs[i].cdev.owner = THIS_MODULE;	/* after cdev_init(): it zeroes the cdev */
		ret = cdev_add(&devs[i].cdev, sb_devt(i), 1);	/* live from here on */
		if (ret)
			goto err_devices;

		/* announce AFTER cdev_add(): the node can be opened at once */
		d = device_create(sb_class, NULL, sb_devt(i), NULL, "sbpipe%d", i);
		if (IS_ERR(d)) {
			ret = PTR_ERR(d);
			goto err_cdev;
		}
	}

	pr_info("sbpipe: loaded, %d devices at %u:%u, capacity %d (trace=%d)\n",
		NDEVS, MAJOR(base_dev), MINOR(base_dev), capacity, trace);
	return 0;

err_cdev:
	cdev_del(&devs[i].cdev);	/* device i's own half */
err_devices:
	while (--i >= 0) {		/* devices i-1 .. 0, newest first */
		device_destroy(sb_class, sb_devt(i));
		cdev_del(&devs[i].cdev);
	}
	class_destroy(sb_class);
err_unregister:
	unregister_chrdev_region(base_dev, NDEVS);
	return ret;
}

static void __exit sbpipe_exit(void)
{
	int i = NDEVS;

	while (--i >= 0) {		/* the same ladder, every device built */
		device_destroy(sb_class, sb_devt(i));	/* the node goes */
		cdev_del(&devs[i].cdev);		/* no new opens */
	}
	class_destroy(sb_class);
	unregister_chrdev_region(base_dev, NDEVS);	/* same first, same count */
	pr_info("sbpipe: unloaded\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("sbpipe: pipe-like character device (LDD final project)");
