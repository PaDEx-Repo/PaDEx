# SPDX-License-Identifier: GPL-2.0

TARGET ?= baseline

PADEX_ROOT ?= $(abspath $(CURDIR)/../../..)
KDIR_BASELINE ?= $(PADEX_ROOT)/build/optee/linux
KDIR_COMPARE  ?= $(PADEX_ROOT)/build/optee/linux

ARCH ?= arm64
CROSS_COMPILE ?= $(PADEX_ROOT)/build/optee/toolchains/aarch64/bin/aarch64-none-linux-gnu-

ifeq ($(TARGET),compare)
  KDIR ?= $(KDIR_COMPARE)
  MODULE_NAME := mali_softstop_kprobe_compare
else ifeq ($(TARGET),baseline)
  KDIR ?= $(KDIR_BASELINE)
  MODULE_NAME := mali_softstop_kprobe_baseline
else
  $(error TARGET must be baseline or compare)
endif

obj-m := $(MODULE_NAME).o
$(MODULE_NAME)-y := mali_softstop_kprobe.o

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) KBUILD_MODPOST_WARN=1 modules

baseline:
	$(MAKE) TARGET=baseline all

compare:
	$(MAKE) TARGET=compare all

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean

.PHONY: all baseline compare clean
