/* ELT3297: sbpipe tests - one test case per run: ./sbtest T01 */
#include "common.h"
#include <signal.h>
#include <poll.h>

static int cap;				/* ring size of the loaded module */
static int failed;			/* set by check(), read by main() */
char *bad_ptr = (char *)1;		/* an address no process owns */

static void check(int ok, const char *what)
{
	if (!ok) {
		printf("    sai: %s\n", what);
		failed = 1;
	}
}

/* A read() or write() that may sleep: run it in its own thread */
struct call {
	pthread_t th;
	int	fd;
	int	wr;			/* 0 = read(), 1 = write() */
	char	*buf;
	size_t	len;
	ssize_t	ret;			/* what the call returned */
	int	err;			/* errno after it         */
	volatile int done;		/* 1 once it came back    */
};

static void *call_thread(void *arg)
{
	struct call *c = arg;

	if (c->wr)
		c->ret = write(c->fd, c->buf, c->len);
	else
		c->ret = read(c->fd, c->buf, c->len);
	c->err = errno;
	c->done = 1;
	return NULL;
}

static void start_call(struct call *c, int fd, int wr, char *buf, size_t len)
{
	memset(c, 0, sizeof(*c));
	c->fd = fd;
	c->wr = wr;
	c->buf = buf;
	c->len = len;
	pthread_create(&c->th, NULL, call_thread, c);
}

static int wait_done(struct call *c, int ms)	/* 1: it came back in time */
{
	int i;

	for (i = 0; i < ms / 10; i++) {
		if (c->done)
			return 1;
		usleep(10000);
	}
	return c->done;
}

static void pattern(char *p, int n, int seed)
{
	int i;

	for (i = 0; i < n; i++)
		p[i] = 'A' + (i + seed) % 26;
}

static int read_all(int fd, char *buf, int max)	/* fd is O_NONBLOCK */
{
	int got = 0, r;

	while (got < max && (r = read(fd, buf + got, max - got)) > 0)
		got += r;
	return got;
}

/* T01: read() with data - oldest bytes first, then gone */
static void t01(void)
{
	char buf[16];
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);

	check(write(w, "abcdef", 6) == 6, "write 6 bytes");
	check(read(r, buf, 4) == 4 && !memcmp(buf, "abcd", 4), "first read must be abcd");
	check(read(r, buf, 10) == 2 && !memcmp(buf, "ef", 2), "second read must be ef (2 bytes)");
	check(read(r, buf, 10) == -1 && errno == EAGAIN, "ring must be empty now");
	close(r);
	close(w);
}

/* T02: read() on an empty ring with a writer open - sleeps until data */
static void t02(void)
{
	char buf[16];
	struct call c;
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY);

	start_call(&c, r, 0, buf, sizeof(buf));
	check(!wait_done(&c, 1000), "read must sleep while there is no data");
	check(write(w, "x", 1) == 1, "the writer is not blocked by the sleeping reader");
	check(wait_done(&c, 2000), "read must wake up after the write");
	check(c.ret == 1 && buf[0] == 'x', "read must give the 1 byte 'x'");
	close(r);
	close(w);
}

/* T03: read() on an empty ring with no writer - 0 (EOF) */
static void t03(void)
{
	char buf[16];
	struct call c;
	int r = open_dev(DEV0, O_RDONLY);
	int w;

	start_call(&c, r, 0, buf, sizeof(buf));		/* a: no writer at all */
	check(wait_done(&c, 1000) && c.ret == 0, "no writer: read must give 0 at once");

	w = open_dev(DEV0, O_WRONLY);			/* b: the last writer leaves */
	start_call(&c, r, 0, buf, sizeof(buf));
	check(!wait_done(&c, 1000), "read must sleep while a writer is open");
	close(w);
	check(wait_done(&c, 2000) && c.ret == 0, "after close(writer) read must give 0");
	close(r);
}

/* T04: write() with free space - stores as much as fits, returns it */
static void t04(void)
{
	char *a = malloc(cap), *b = malloc(100), *got = malloc(cap);
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);

	pattern(a, cap, 0);
	pattern(b, 100, 7);
	check(write(w, a, cap - 10) == cap - 10, "write cap-10 bytes into an empty ring");
	check(write(w, b, 100) == 10, "write 100 into 10 free must give 10");
	check(read_all(r, got, cap) == cap, "ring must hold exactly cap bytes");
	check(!memcmp(got, a, cap - 10) && !memcmp(got + cap - 10, b, 10),
	      "content must be a[0..cap-10) then b[0..10)");
	close(r);
	close(w);
	free(a);
	free(b);
	free(got);
}

/* T05: write() on a full ring - sleeps until a reader makes room */
static void t05(void)
{
	char *a = malloc(cap), buf[16], q = 'q';
	struct call c;
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);

	pattern(a, cap, 0);
	check(write(w, a, cap) == cap, "fill the ring");
	start_call(&c, w, 1, &q, 1);
	check(!wait_done(&c, 1000), "write must sleep on a full ring");
	check(read(r, buf, 1) == 1, "the reader is not blocked by the sleeping writer");
	check(wait_done(&c, 2000) && c.ret == 1, "write must wake up and store its byte");
	close(r);
	close(w);
	free(a);
}

/* T06: write() of <= 64 bytes - all in one piece or not at all */
static void t06(void)
{
	char *a = malloc(cap), b[64], *got = malloc(cap), buf[16];
	struct call c;
	int w = open_dev(DEV0, O_WRONLY);
	int wn = open_dev(DEV0, O_WRONLY | O_NONBLOCK);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);

	pattern(a, cap, 0);
	memset(b, '#', sizeof(b));
	check(write(w, a, cap - 30) == cap - 30, "leave 30 bytes free");
	check(write(wn, b, 40) == -1 && errno == EAGAIN, "40 into 30 free: EAGAIN, not 30");

	start_call(&c, w, 1, b, 40);			/* blocking: must wait for 40 */
	check(!wait_done(&c, 1000), "write 40 must wait with 30 free");
	check(read(r, buf, 5) == 5, "free 35");
	check(!wait_done(&c, 500), "write 40 must still wait with 35 free");
	check(read(r, buf, 5) == 5, "free 40");
	check(wait_done(&c, 2000) && c.ret == 40, "write 40 must finish whole");
	check(read_all(r, got, cap) == cap, "ring must be full");
	check(!memcmp(got, a + 10, cap - 40) && !memcmp(got + cap - 40, b, 40),
	      "the 40 bytes must sit together at the end");
	close(r);
	close(wn);
	close(w);
	free(a);
	free(got);
}

/* T07: O_NONBLOCK - every call that would sleep gives EAGAIN */
static void t07(void)
{
	char *a = malloc(cap), buf[16];
	int w = open_dev(DEV0, O_WRONLY);
	int wn = open_dev(DEV0, O_WRONLY | O_NONBLOCK);
	int rn = open_dev(DEV0, O_RDONLY | O_NONBLOCK);

	check(read(rn, buf, sizeof(buf)) == -1 && errno == EAGAIN,
	      "read on empty (writer open): EAGAIN");
	pattern(a, cap, 0);
	check(write(w, a, cap) == cap, "fill the ring");
	check(write(wn, "x", 1) == -1 && errno == EAGAIN, "write 1 on full: EAGAIN");
	check(write(wn, a, 100) == -1 && errno == EAGAIN, "write 100 on full: EAGAIN");
	close(rn);
	close(wn);
	close(w);
	free(a);
}

static void on_sig(int sig)
{
	(void)sig;			/* only to interrupt the sleeping call */
}

/* T08: a signal while asleep - -ERESTARTSYS, seen by the program as EINTR */
static void t08(void)
{
	char *a = malloc(cap), *got = malloc(cap), buf[16], z = 'z';
	struct sigaction sa;
	struct call c;
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY);
	int rn = open_dev(DEV0, O_RDONLY | O_NONBLOCK);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sig;			/* no SA_RESTART: the call ends */
	sigaction(SIGUSR1, &sa, NULL);

	start_call(&c, r, 0, buf, sizeof(buf));
	check(!wait_done(&c, 1000), "read must sleep");
	pthread_kill(c.th, SIGUSR1);
	check(wait_done(&c, 2000) && c.ret == -1 && c.err == EINTR, "read: -1 EINTR");

	pattern(a, cap, 0);
	check(write(w, a, cap) == cap, "fill the ring");
	start_call(&c, w, 1, &z, 1);
	check(!wait_done(&c, 1000), "write must sleep");
	pthread_kill(c.th, SIGUSR1);
	check(wait_done(&c, 2000) && c.ret == -1 && c.err == EINTR, "write: -1 EINTR");
	check(read_all(rn, got, cap) == cap && !memcmp(got, a, cap),
	      "ring must be unchanged after the signal");
	close(rn);
	close(r);
	close(w);
	free(a);
	free(got);
}

/* T09: bad user pointer - EFAULT and the ring stays as it was */
static void t09(void)
{
	char buf[128];
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);

	check(write(w, "hello", 5) == 5, "write hello");
	check(read(r, bad_ptr, 5) == -1 && errno == EFAULT, "read into a bad pointer: EFAULT");
	check(read(r, buf, sizeof(buf)) == 5 && !memcmp(buf, "hello", 5),
	      "hello must still be there after the failed read");
	check(write(w, bad_ptr, 5) == -1 && errno == EFAULT, "write from a bad pointer: EFAULT");
	check(write(w, bad_ptr, 100) == -1 && errno == EFAULT, "write 100 from a bad pointer: EFAULT");
	check(read(r, buf, sizeof(buf)) == -1 && errno == EAGAIN,
	      "nothing may be stored by the failed writes");
	close(r);
	close(w);
}

static void *late_write(void *arg)		/* 0.5 s later: put one byte in */
{
	int fd = *(int *)arg;

	usleep(500000);
	check(write(fd, "p", 1) == 1, "late write");
	return NULL;
}

static void *late_read(void *arg)		/* 0.5 s later: take one byte out */
{
	int fd = *(int *)arg;
	char ch;

	usleep(500000);
	check(read(fd, &ch, 1) == 1, "late read");
	return NULL;
}

/* T10: poll() - readable when data, writable when space */
static void t10(void)
{
	char *a = malloc(cap), *got = malloc(cap);
	struct pollfd pf;
	pthread_t th;
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);

	pf.fd = r;
	pf.events = POLLIN | POLLOUT;
	poll(&pf, 1, 0);
	check(!(pf.revents & POLLIN) && (pf.revents & POLLOUT), "empty: POLLOUT only");
	check(write(w, "0123456789", 10) == 10, "write 10");
	poll(&pf, 1, 0);
	check((pf.revents & POLLIN) && (pf.revents & POLLOUT), "10 bytes: POLLIN and POLLOUT");
	pattern(a, cap, 0);
	check(write(w, a, cap - 10) == cap - 10, "fill the rest");
	poll(&pf, 1, 0);
	check((pf.revents & POLLIN) && !(pf.revents & POLLOUT), "full: POLLIN only");

	pf.fd = w;					/* full: sleep in poll() until room */
	pf.events = POLLOUT;
	pthread_create(&th, NULL, late_read, &r);
	check(poll(&pf, 1, 3000) == 1 && (pf.revents & POLLOUT),
	      "poll(POLLOUT) must wake when a reader takes a byte");
	pthread_join(th, NULL);

	read_all(r, got, cap);				/* empty: sleep until data */
	pf.fd = r;
	pf.events = POLLIN;
	pthread_create(&th, NULL, late_write, &w);
	check(poll(&pf, 1, 3000) == 1 && (pf.revents & POLLIN),
	      "poll(POLLIN) must wake when a writer adds a byte");
	pthread_join(th, NULL);
	close(r);
	close(w);
	free(a);
	free(got);
}

/* T12: a stream - lseek(), pread(), pwrite() give ESPIPE */
static void t12(void)
{
	char ch;
	int fd = open_dev(DEV0, O_RDWR | O_NONBLOCK);

	check(lseek(fd, 0, SEEK_SET) == -1 && errno == ESPIPE, "lseek SEEK_SET: ESPIPE");
	check(lseek(fd, 0, SEEK_END) == -1 && errno == ESPIPE, "lseek SEEK_END: ESPIPE");
	check(pread(fd, &ch, 1, 0) == -1 && errno == ESPIPE, "pread: ESPIPE");
	check(pwrite(fd, "x", 1, 0) == -1 && errno == ESPIPE, "pwrite: ESPIPE");
	close(fd);
}

/* T13: two devices - own ring, own state */
static void t13(void)
{
	char *a = malloc(cap), buf[16];
	int w0 = open_dev(DEV0, O_WRONLY);
	int w1 = open_dev(DEV1, O_WRONLY | O_NONBLOCK);
	int r0 = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	int r1 = open_dev(DEV1, O_RDONLY | O_NONBLOCK);

	check(write(w0, "zero", 4) == 4, "write zero to sbpipe0");
	check(read(r1, buf, sizeof(buf)) == -1 && errno == EAGAIN, "sbpipe1 must stay empty");
	pattern(a, cap, 0);
	check(write(w0, a, cap - 4) == cap - 4, "fill sbpipe0");
	check(write(w1, "one", 3) == 3, "sbpipe1 takes data while sbpipe0 is full");
	check(read(r1, buf, sizeof(buf)) == 3 && !memcmp(buf, "one", 3), "sbpipe1 gives one");
	check(read(r0, buf, 4) == 4 && !memcmp(buf, "zero", 4), "sbpipe0 gives zero");
	close(r1);
	close(r0);
	close(w1);
	close(w0);
	free(a);
}

static const struct test {
	const char *id;
	const char *what;
	void (*fn)(void);
} tests[] = {
	{ "T01", "read() co du lieu: byte cu nhat truoc, doc xong thi xoa", t01 },
	{ "T02", "read() buffer rong, con writer: ngu den khi co du lieu", t02 },
	{ "T03", "read() buffer rong, khong con writer: tra ve 0 (EOF)", t03 },
	{ "T04", "write() con cho: luu nhieu nhat co the, tra ve so byte", t04 },
	{ "T05", "write() buffer day: ngu den khi reader giai phong cho", t05 },
	{ "T06", "write() <= 64 byte: luu tron mot lan, khong bi tach", t06 },
	{ "T07", "O_NONBLOCK: le ra phai ngu thi tra ve EAGAIN", t07 },
	{ "T08", "tin hieu khi dang ngu: -ERESTARTSYS (EINTR)", t08 },
	{ "T09", "con tro user sai: EFAULT, buffer khong doi", t09 },
	{ "T10", "poll(): doc duoc khi co du lieu, ghi duoc khi con cho", t10 },
	{ "T12", "stream: lseek/pread/pwrite tra ve ESPIPE", t12 },
	{ "T13", "hai thiet bi khong dung chung trang thai", t13 },
};

int main(int argc, char **argv)
{
	int i, n = sizeof(tests) / sizeof(tests[0]);

	if (argc != 2) {
		printf("usage: %s T01\n", argv[0]);
		return 2;
	}
	setvbuf(stdout, NULL, _IONBF, 0);	/* every line reaches the log at once */
	cap = read_capacity();
	for (i = 0; i < n; i++) {
		if (strcmp(argv[1], tests[i].id))
			continue;
		printf("%s %s\n", tests[i].id, tests[i].what);
		drain(DEV0);
		drain(DEV1);
		tests[i].fn();
		printf("%s %s\n", tests[i].id, failed ? "FAIL" : "PASS");
		return failed;
	}
	printf("no test %s\n", argv[1]);
	return 2;
}
