# ramdisk 块设备驱动 Makefile
# 用法： make       （编译 ramdisk.ko）
#        make clean
#
# KDIR 指向编译过的内核源码树（要和板子内核 3.0.8-FriendlyARM 一致）

KDIR ?= /home/lab/kbuild/linux-3.0.8
ARCH ?= arm
CROSS_COMPILE ?= arm-linux-

obj-m := ramdisk.o

all:
	$(MAKE) -C $(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) M=$(PWD) clean
