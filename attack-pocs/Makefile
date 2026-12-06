
KMOD_DIR := kmod-poc
USER_DIR := user-poc

.NOTPARALLEL:

.PHONY: all baseline compare \
	kmod kmod-baseline kmod-compare \
	user user-kprobe clean help

all: kmod user user-kprobe

baseline: kmod-baseline

compare: kmod-compare

kmod: kmod-baseline kmod-compare

kmod-baseline:
	$(MAKE) -C $(KMOD_DIR) TARGET=baseline all

kmod-compare:
	$(MAKE) -C $(KMOD_DIR) TARGET=compare all

user:
	$(MAKE) -C $(USER_DIR) all

user-kprobe:
	$(MAKE) -C $(USER_DIR) kprobe

clean:
	$(MAKE) -C $(KMOD_DIR) TARGET=baseline clean
	$(MAKE) -C $(KMOD_DIR) TARGET=compare clean
	$(MAKE) -C $(USER_DIR) clean
	$(MAKE) -C $(USER_DIR) kprobe-clean

help:
	@echo "Targets:"
	@echo "  all            build all baseline/compare kmods, user-poc, and kprobe modules"
	@echo "  baseline       build baseline MMIO PoC module"
	@echo "  compare        build comparison MMIO PoC module"
	@echo "  kmod           build both MMIO PoC modules (including modes 1 and 24)"
	@echo "  kmod-baseline  build mali_mmio_poc_baseline.ko"
	@echo "  kmod-compare   build mali_mmio_poc_compare.ko"
	@echo "  user           build user-poc"
	@echo "  user-kprobe    build mali_softstop_kprobe baseline and compare modules"
	@echo "  clean          clean all generated outputs"
