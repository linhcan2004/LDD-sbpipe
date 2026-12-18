/* ELT3297: sbpipe tests - what sbtest.c and stress.c share */
#ifndef SB_COMMON_H
#define SB_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>

#define DEV0	"/dev/sbpipe0"
#define DEV1	"/dev/sbpipe1"
#define CAPFILE	"/sys/module/sbpipe/parameters/capacity"

static int open_dev(const char *path, int flags)
{
	int fd = open(path, flags);

	if (fd < 0) {
		printf("    cannot open %s: %s\n", path, strerror(errno));
		exit(2);		/* nothing else can run */
	}
	return fd;
}

static int read_capacity(void)		/* the module parameter, from sysfs */
{
	FILE *f = fopen(CAPFILE, "r");
	int cap = 0;

	if (!f || fscanf(f, "%d", &cap) != 1) {
		printf("    cannot read %s: is sbpipe loaded?\n", CAPFILE);
		exit(2);
	}
	fclose(f);
	return cap;
}

static void drain(const char *path)	/* empty the ring before a test */
{
	char buf[256];
	int fd = open_dev(path, O_RDONLY | O_NONBLOCK);

	while (read(fd, buf, sizeof(buf)) > 0)
		;
	close(fd);
}

#endif
