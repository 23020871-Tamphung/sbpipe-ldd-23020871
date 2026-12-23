obj-m := sbpipe.o
KDIR ?= $(HOME)/linux-5.15.163
PWD := $(CURDIR)

.PHONY: all clean
all:
	$(MAKE) -C "$(KDIR)" M="$(PWD)" modules CC=gcc-15 HOSTCC=gcc-15

clean:
	$(MAKE) -C "$(KDIR)" M="$(PWD)" clean
