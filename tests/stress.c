/* ELT3297: sbpipe tests - many writers and readers at once
 *   ./stress rec 60     T15: 4 writers, 4 readers, 48-byte records that check themselves
 *   ./stress stream 20  T16: 1 writer, 1 reader, random sizes, one byte stream */
#include "common.h"
#include <time.h>

#define REC		48		/* one record = one write(): <= 64, never split */
#define NW		4		/* writers */
#define NR		4		/* readers */
#define STALL_SECS	10		/* no byte moved this long: a hang */
#define END_SECS	30		/* readers must see EOF this soon after the writers stop */

struct rec {
	int	w;			/* which writer        */
	int	seq;			/* 0, 1, 2 ...         */
	unsigned char pay[REC - 8];	/* depends on w and seq */
};

struct wstat {				/* what one writer sent */
	int	fd, id, err;
	long long n, sum;		/* records, sum of their seq */
};

struct rstat {				/* what one reader got */
	int	fd, err;
	long long n[NW], sum[NW];	/* per writer */
	long long bad, order, shortrd;
	volatile long long moved;	/* bytes read so far */
	volatile int done;		/* 1 after EOF */
};

static int secs = 60, cap;
static time_t stop_at;			/* writers stop here */
static struct wstat ws[NW];
static struct rstat rs[NR];

static void make_rec(struct rec *r, int w, int seq)
{
	int i;

	r->w = w;
	r->seq = seq;
	for (i = 0; i < REC - 8; i++)
		r->pay[i] = w * 7 + seq + i;
}

static int rec_ok(struct rec *r)	/* any mixed-in byte shows here */
{
	struct rec good;

	if (r->w < 0 || r->w >= NW)
		return 0;
	make_rec(&good, r->w, r->seq);
	return !memcmp(r, &good, REC);
}

static void *writer(void *arg)
{
	struct wstat *s = arg;
	struct rec r;
	int seq = 0;
	ssize_t ret;

	while (time(NULL) < stop_at) {
		make_rec(&r, s->id, seq);
		ret = write(s->fd, &r, REC);
		if (ret != REC) {		/* short = split record, -1 = error */
			printf("    writer %d: write tra ve %zd\n", s->id, ret);
			s->err = 1;
			break;
		}
		s->n++;
		s->sum += seq;
		seq++;
	}
	close(s->fd);				/* the last close lets readers see EOF */
	return NULL;
}

static void *reader(void *arg)
{
	struct rstat *s = arg;
	long long last[NW];
	struct rec r;
	ssize_t ret;
	int i;

	for (i = 0; i < NW; i++)
		last[i] = -1;
	for (;;) {
		ret = read(s->fd, &r, REC);
		if (ret == 0)
			break;			/* EOF: every writer closed */
		if (ret < 0) {
			printf("    reader: read tra ve -1 (errno %d)\n", errno);
			s->err = 1;
			break;
		}
		s->moved += ret;
		if (ret != REC) {		/* writes are 48 each: so are reads */
			s->shortrd++;
			continue;
		}
		if (!rec_ok(&r)) {
			s->bad++;		/* mixed or garbage bytes */
			continue;
		}
		if (r.seq <= last[r.w])
			s->order++;		/* first in, first out: seq only grows */
		last[r.w] = r.seq;
		s->n[r.w]++;
		s->sum[r.w] += r.seq;
	}
	close(s->fd);
	s->done = 1;
	return NULL;
}

/* Wait for nr readers; -1 on a stall or no EOF */
static int watch(int nr)
{
	long long cur, last = 0;
	time_t t_move = time(NULL), t_print = time(NULL);
	int i, finished;

	for (;;) {
		sleep(1);
		cur = 0;
		finished = 0;
		for (i = 0; i < nr; i++) {
			cur += rs[i].moved;
			finished += rs[i].done;
		}
		if (finished == nr)
			return 0;
		if (cur != last) {
			last = cur;
			t_move = time(NULL);
		}
		if (time(NULL) - t_print >= 10) {
			printf("    da doc %lld byte\n", cur);
			t_print = time(NULL);
		}
		if (time(NULL) - t_move > STALL_SECS) {
			printf("    treo: %d s khong doc duoc byte nao\n", STALL_SECS);
			return -1;
		}
		if (time(NULL) > stop_at + END_SECS) {
			printf("    treo: writer dung %d s roi ma reader chua thay EOF\n", END_SECS);
			return -1;
		}
	}
}

static int run_rec(void)
{
	pthread_t th[NW + NR];
	long long n, sum, total = 0, bad = 0, order = 0, shortrd = 0;
	int i, j, err = 0;

	printf("    %d writer, %d reader, %d s, moi ban ghi %d byte\n", NW, NR, secs, REC);
	for (i = 0; i < NW; i++) {		/* every writer open BEFORE any read */
		ws[i].id = i;
		ws[i].fd = open_dev(DEV0, O_WRONLY);
	}
	for (i = 0; i < NR; i++)
		rs[i].fd = open_dev(DEV0, O_RDONLY);
	stop_at = time(NULL) + secs;
	for (i = 0; i < NR; i++)
		pthread_create(&th[NW + i], NULL, reader, &rs[i]);
	for (i = 0; i < NW; i++)
		pthread_create(&th[i], NULL, writer, &ws[i]);

	if (watch(NR))
		err = 1;			/* exit() later kills the stuck threads */
	else
		for (i = 0; i < NW + NR; i++)
			pthread_join(th[i], NULL);

	for (i = 0; i < NW; i++) {
		n = sum = 0;
		for (j = 0; j < NR; j++) {
			n += rs[j].n[i];
			sum += rs[j].sum[i];
		}
		printf("    writer %d: gui %lld, nhan %lld\n", i, ws[i].n, n);
		if (n != ws[i].n || sum != ws[i].sum)
			err = 1;		/* lost or read twice */
		total += ws[i].n;
		err |= ws[i].err;
	}
	for (j = 0; j < NR; j++) {
		bad += rs[j].bad;
		order += rs[j].order;
		shortrd += rs[j].shortrd;
		err |= rs[j].err;
	}
	printf("    tong %lld ban ghi, hong %lld, sai thu tu %lld, doc thieu %lld\n",
	       total, bad, order, shortrd);
	return err || bad || order || shortrd;
}

/* T16: one byte stream, sizes 1 .. capacity: partial writes and wrap-around happen */
static long long st_sent, st_got;
static int st_err;

static unsigned char byte_at(long long k)
{
	return k % 251;			/* 251 is prime: never lines up with the ring */
}

static void *st_writer(void *arg)
{
	int fd = *(int *)arg;
	unsigned int seed = 1;
	unsigned char *buf = malloc(cap);
	int len, i;
	ssize_t ret;

	while (time(NULL) < stop_at) {
		len = 1 + rand_r(&seed) % cap;
		for (i = 0; i < len; i++)
			buf[i] = byte_at(st_sent + i);
		ret = write(fd, buf, len);
		if (ret <= 0) {
			st_err = 1;
			break;
		}
		st_sent += ret;			/* cut short? the rest goes next time */
	}
	close(fd);
	free(buf);
	return NULL;
}

static void *st_reader(void *arg)
{
	int fd = *(int *)arg;
	unsigned int seed = 2;
	unsigned char *buf = malloc(cap);
	ssize_t ret, i;

	for (;;) {
		ret = read(fd, buf, 1 + rand_r(&seed) % cap);
		if (ret <= 0) {
			if (ret < 0)
				st_err = 1;
			break;
		}
		for (i = 0; i < ret; i++)
			if (buf[i] != byte_at(st_got + i))
				st_err = 2;	/* wrong byte: lost, doubled or out of order */
		st_got += ret;
		rs[0].moved += ret;
	}
	close(fd);
	free(buf);
	rs[0].done = 1;
	return NULL;
}

static int run_stream(void)
{
	pthread_t tw, tr;
	int wfd, rfd;

	printf("    1 writer, 1 reader, %d s, kich thuoc 1..%d\n", secs, cap);
	wfd = open_dev(DEV0, O_WRONLY);
	rfd = open_dev(DEV0, O_RDONLY);
	stop_at = time(NULL) + secs;
	pthread_create(&tr, NULL, st_reader, &rfd);
	pthread_create(&tw, NULL, st_writer, &wfd);
	if (watch(1) == 0) {
		pthread_join(tw, NULL);
		pthread_join(tr, NULL);
	} else {
		st_err = 3;
	}
	printf("    gui %lld byte, nhan %lld byte, loi %d\n", st_sent, st_got, st_err);
	return st_err || st_sent != st_got;
}

int main(int argc, char **argv)
{
	int ret;

	if (argc != 3) {
		printf("usage: %s rec|stream secs\n", argv[0]);
		return 2;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	secs = atoi(argv[2]);
	cap = read_capacity();
	drain(DEV0);
	if (!strcmp(argv[1], "rec")) {
		printf("T15 stress %dW/%dR: moi byte doc dung mot lan, khong tron\n", NW, NR);
		ret = run_rec();
		printf("T15 %s\n", ret ? "FAIL" : "PASS");
	} else {
		printf("T16 1W/1R kich thuoc ngau nhien: dong byte dung thu tu\n");
		ret = run_stream();
		printf("T16 %s\n", ret ? "FAIL" : "PASS");
	}
	return ret;
}
