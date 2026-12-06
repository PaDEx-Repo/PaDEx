# SPDX-License-Identifier: GPL-2.0

TARGET ?= jm
PADEX_ROOT ?= $(abspath $(CURDIR)/../..)

ifeq ($(TARGET),csf)
  KDIR ?= $(PADEX_ROOT)/build/optee/linux-csf
else
  KDIR ?= $(PADEX_ROOT)/build/optee/linux
endif

ARCH ?= arm64
CROSS_COMPILE ?= $(PADEX_ROOT)/build/optee/toolchains/aarch64/bin/aarch64-none-linux-gnu-

obj-m := mmio_tracer.o

CFLAGS_mmio_tracer.o := -I$(src)

all:
	$(MAKE) -C $(KDIR) M=$(shell pwd) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) KBUILD_MODPOST_WARN=1 modules

clean:
	$(MAKE) -C $(KDIR) M=$(shell pwd) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean

.PHONY: all clean
