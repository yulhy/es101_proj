CC = gcc
obj-m := doorlock.o
KDIR := /lib/modules/$(shell uname -r)/build
PWD := $(shell pwd)

default:
	$(MAKE) -C $(KDIR) M=$(PWD) modules
	$(CC) -o doorlock_ctl doorlock_ctl.c

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
	rm -f doorlock_ctl