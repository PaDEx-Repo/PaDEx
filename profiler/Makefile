# SPDX-License-Identifier: GPL-2.0

TARGET ?= jm

PADEX_ROOT ?= $(abspath $(CURDIR)/..)
ARCH ?= arm64
CROSS_COMPILE ?= $(PADEX_ROOT)/build/optee/toolchains/aarch64/bin/aarch64-none-linux-gnu-

KDIR_JM  ?= $(PADEX_ROOT)/build/optee/linux
KDIR_CSF ?= $(PADEX_ROOT)/build/optee/linux-csf

ifeq ($(TARGET),csf)
  KDIR ?= $(KDIR_CSF)
else
  KDIR ?= $(KDIR_JM)
endif

.PHONY: all kmod workloads test clean

all: kmod

kmod:
	$(MAKE) -C kmod KDIR=$(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) TARGET=$(TARGET)

workloads:
	./scripts/fetch_gpu_apps.sh

test:
	python3 tests/test_parse.py

clean:
	$(MAKE) -C kmod KDIR=$(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean
