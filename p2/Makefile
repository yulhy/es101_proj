CC = gcc
obj-m := pcbuf.o
KDIR := /lib/modules/$(shell uname -r)/build
PWD := $(shell pwd)

default:
	$(MAKE) -C $(KDIR) M=$(PWD) modules
	$(CC) -o pcbuf_mon pcbuf_mon.c

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
	rm -f pcbuf_mon