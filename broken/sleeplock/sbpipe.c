/* ELT3297: sbpipe - a pipe-like character device, grown from simplebuf
 * BROKEN on purpose: write() sleeps holding the mutex */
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
#define ATOMIC_MAX	64
#define CAP_MAX		65536

static int trace;
module_param(trace, int, 0444);
MODULE_PARM_DESC(trace, "log each callback: 0 = off, 1 = on");

static int capacity = 4096;
module_param(capacity, int, 0444);
MODULE_PARM_DESC(capacity, "ring size of each device in bytes: 64 .. 65536");

struct sbpipe_dev {
	char	data[CAP_MAX];
	size_t	head;
	size_t	count;
	int	writers;
	struct mutex lock;
	wait_queue_head_t rq;
	wait_queue_head_t wq;
	struct cdev cdev;
};

static struct sbpipe_dev devs[NDEVS];
static dev_t base_dev;
static struct class *sb_class;

static dev_t sb_devt(int i)
{
	return MKDEV(MAJOR(base_dev), MINOR(base_dev) + i);
}

static int sbpipe_open(struct inode *inode, struct file *file)
{
	struct sbpipe_dev *dev =
		container_of(inode->i_cdev, struct sbpipe_dev, cdev);

	file->private_data = dev;
	if (file->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		dev->writers++;
		mutex_unlock(&dev->lock);
	}
	if (trace)
		pr_info("sbpipe: open, minor %u (dev %td)\n",
			iminor(inode), dev - devs);
	return stream_open(inode, file);
}

static int sbpipe_release(struct inode *inode, struct file *file)
{
	struct sbpipe_dev *dev = file->private_data;

	if (file->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		dev->writers--;
		mutex_unlock(&dev->lock);
		wake_up_interruptible(&dev->rq);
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
	while (dev->count == 0) {
		if (dev->writers == 0) {
			mutex_unlock(&dev->lock);
			return 0;
		}
		mutex_unlock(&dev->lock);
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		if (wait_event_interruptible(dev->rq,
				dev->count > 0 || dev->writers == 0))
			return -ERESTARTSYS;
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;
	}

	n = min_t(size_t, count, dev->count);
	first = min_t(size_t, n, capacity - dev->head);
	if (copy_to_user(buf, dev->data + dev->head, first) ||
	    copy_to_user(buf + first, dev->data, n - first)) {
		mutex_unlock(&dev->lock);
		return -EFAULT;
	}
	dev->head = (dev->head + n) % capacity;
	dev->count -= n;
	mutex_unlock(&dev->lock);

	wake_up_interruptible(&dev->wq);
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
	need = count <= ATOMIC_MAX ? count : 1;
	if (mutex_lock_interruptible(&dev->lock))
		return -ERESTARTSYS;
	while (dev->count + need > capacity) {
		if (file->f_flags & O_NONBLOCK) {
			mutex_unlock(&dev->lock);
			return -EAGAIN;
		}
		/* BUG: sleeps holding the lock a reader needs to make room */
		if (wait_event_interruptible(dev->wq,
				dev->count + need <= capacity)) {
			mutex_unlock(&dev->lock);
			return -ERESTARTSYS;
		}
	}

	n = min_t(size_t, count, capacity - dev->count);
	tail = (dev->head + dev->count) % capacity;
	first = min_t(size_t, n, capacity - tail);
	if (copy_from_user(dev->data + tail, buf, first) ||
	    copy_from_user(dev->data, buf + first, n - first)) {
		mutex_unlock(&dev->lock);
		return -EFAULT;
	}
	dev->count += n;
	mutex_unlock(&dev->lock);

	wake_up_interruptible(&dev->rq);
	if (trace)
		pr_info("sbpipe: write %zu bytes to dev %td\n", n, dev - devs);
	return n;
}

static __poll_t sbpipe_poll(struct file *file, poll_table *wait)
{
	struct sbpipe_dev *dev = file->private_data;
	__poll_t mask = 0;

	poll_wait(file, &dev->rq, wait);
	poll_wait(file, &dev->wq, wait);

	mutex_lock(&dev->lock);
	if (dev->count > 0)
		mask |= EPOLLIN | EPOLLRDNORM;
	if (dev->count < capacity)
		mask |= EPOLLOUT | EPOLLWRNORM;
	mutex_unlock(&dev->lock);
	return mask;
}

/* One table of code for every device: code is shared, state is not */
static const struct file_operations sbpipe_fops = {
	.owner		= THIS_MODULE,
	.open		= sbpipe_open,
	.release	= sbpipe_release,
	.read		= sbpipe_read,
	.write		= sbpipe_write,
	.poll		= sbpipe_poll,
};

static int __init sbpipe_init(void)
{
	struct device *d;
	int ret, i;

	pr_info("sbpipe: init started\n");
	if (trace != 0 && trace != 1) {
		pr_err("sbpipe: trace must be 0 or 1, got %d\n", trace);
		return -EINVAL;
	}
	if (capacity < ATOMIC_MAX || capacity > CAP_MAX) {
		pr_err("sbpipe: capacity must be %d .. %d, got %d\n",
		       ATOMIC_MAX, CAP_MAX, capacity);
		return -EINVAL;
	}
	ret = alloc_chrdev_region(&base_dev, 0, NDEVS, "sbpipe");
	if (ret)
		return ret;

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
		devs[i].cdev.owner = THIS_MODULE;
		ret = cdev_add(&devs[i].cdev, sb_devt(i), 1);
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
	cdev_del(&devs[i].cdev);
err_devices:
	while (--i >= 0) {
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

	while (--i >= 0) {
		device_destroy(sb_class, sb_devt(i));
		cdev_del(&devs[i].cdev);
	}
	class_destroy(sb_class);
	unregister_chrdev_region(base_dev, NDEVS);
	pr_info("sbpipe: unloaded\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("sbpipe: pipe-like character device (LDD final project)");
