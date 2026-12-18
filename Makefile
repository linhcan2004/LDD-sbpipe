ifneq ($(KERNELRELEASE),)
obj-m := sbpipe.o
else

KDIR ?= /lib/modules/7.0.0-44-generic/build
PWD  := $(shell pwd)

all: module tests broken

module:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

# test programs: static, so they run in the VM whatever its libc
tests:
	gcc -O2 -Wall -static -pthread -o tests/sbtest tests/sbtest.c
	gcc -O2 -Wall -static -pthread -o tests/stress tests/stress.c

# drivers broken on purpose, to show the tests catch real bugs
broken:
	$(MAKE) -C $(KDIR) M=$(PWD)/broken/nolock modules
	$(MAKE) -C $(KDIR) M=$(PWD)/broken/sleeplock modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
	$(MAKE) -C $(KDIR) M=$(PWD)/broken/nolock clean
	$(MAKE) -C $(KDIR) M=$(PWD)/broken/sleeplock clean
	rm -f tests/sbtest tests/stress

send:
	ssh -p 2222 student@localhost mkdir -p sbpipe/tests sbpipe/broken/nolock sbpipe/broken/sleeplock
	scp -P 2222 sbpipe.ko run_tests.sh student@localhost:~/sbpipe/
	scp -P 2222 tests/sbtest tests/stress student@localhost:~/sbpipe/tests/
	scp -P 2222 broken/nolock/sbpipe.ko student@localhost:~/sbpipe/broken/nolock/
	scp -P 2222 broken/sleeplock/sbpipe.ko student@localhost:~/sbpipe/broken/sleeplock/

.PHONY: all module tests broken clean send

endif
