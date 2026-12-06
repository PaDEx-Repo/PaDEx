
SHELL := /bin/bash
PADEX_ROOT := $(CURDIR)

.PHONY: all help bootstrap build flash profiler pocs check clean

all: help

help:
	@echo "PaDEx artifact targets:"
	@echo "  bootstrap   fetch OP-TEE 3.21.0 + Mali r48p0 and apply PaDEx patches"
	@echo "  build       build OP-TEE/TF-A/Linux images"
	@echo "  profiler    build profiler/kmod/mmio_tracer.ko (JM by default)"
	@echo "  pocs        build attack-pocs kernel modules and user PoC"
	@echo "  flash       flash the generated images to a HiKey960"
	@echo "  check       run shell/Python/host-test checks"
	@echo "  clean       remove local build outputs (not the fetched sources)"
	@echo ""
	@echo "Run ./build/bootstrap.sh --help for bootstrap options."

bootstrap:
	./build/bootstrap.sh

build:
	./build/build-system.sh

flash:
	./build/flash.sh

profiler:
	./build/build-profiler.sh

pocs:
	./build/build-attack-pocs.sh

check:
	./build/check.sh

clean:
	rm -rf profiler/workloads/bin profiler/workloads/data profiler/workloads/build
	rm -f profiler/kmod/*.ko profiler/kmod/*.o profiler/kmod/.*.cmd
	rm -rf attack-pocs/test_results attack-pocs/user-poc/build
	rm -f attack-pocs/kmod-poc/*.ko attack-pocs/kmod-poc/*.o attack-pocs/kmod-poc/.*.cmd
	rm -f attack-pocs/user-poc/kprobe-kmod/*.ko attack-pocs/user-poc/kprobe-kmod/*.o attack-pocs/user-poc/kprobe-kmod/.*.cmd
	find . -name __pycache__ -type d -prune -exec rm -rf {} +
