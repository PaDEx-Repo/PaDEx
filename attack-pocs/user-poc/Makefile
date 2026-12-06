PADEX_ROOT ?= $(abspath $(CURDIR)/../..)

OPENCL_ROOT ?= $(PADEX_ROOT)/env
OPENCL_INC ?= $(OPENCL_ROOT)/OpenCL-Headers
OPENCL_LIB ?= $(OPENCL_ROOT)/OpenCL-Library/linux
OPENCL_SO := $(OPENCL_LIB)/libOpenCL.so

TOOLCHAIN_ROOT ?= $(PADEX_ROOT)/build/optee/toolchains/aarch64/bin
CROSS_COMPILE ?= $(TOOLCHAIN_ROOT)/aarch64-none-linux-gnu-
CC := $(CROSS_COMPILE)gcc

BUILD_DIR ?= build
TARGET ?= mali_user_poc
KPROBE_DIR ?= kprobe-kmod

CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -std=gnu11 -D_FILE_OFFSET_BITS=64
CFLAGS += -DMALI_USE_CSF=0
CFLAGS += -I$(OPENCL_INC)
LDFLAGS += -L$(OPENCL_LIB) -Wl,-rpath,$(OPENCL_LIB) -Wl,-rpath-link,$(OPENCL_LIB)
LDLIBS += -l:libOpenCL.so

SRCS := mali_user_poc.c
OBJS := $(addprefix $(BUILD_DIR)/,$(SRCS:.c=.o))
DEPS := $(OBJS:.o=.d)

.PHONY: all check-opencl kprobe kprobe-baseline kprobe-compare kprobe-clean clean

all: check-opencl $(BUILD_DIR)/$(TARGET)

$(BUILD_DIR):
	mkdir -p $@

check-opencl:
	@test -x "$(CC)" || \
		(echo "Missing aarch64 compiler: $(CC)" >&2; exit 1)
	@test -f "$(OPENCL_INC)/CL/cl.h" || \
		(echo "Missing OpenCL header: $(OPENCL_INC)/CL/cl.h" >&2; exit 1)
	@test -f "$(OPENCL_SO)" || \
		(echo "Missing OpenCL library: $(OPENCL_SO)" >&2; exit 1)

$(BUILD_DIR)/%.o: %.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) $(LDFLAGS) $(LDLIBS) -o $@

kprobe: kprobe-baseline kprobe-compare

kprobe-baseline:
	$(MAKE) -C $(KPROBE_DIR) TARGET=baseline all

kprobe-compare:
	$(MAKE) -C $(KPROBE_DIR) TARGET=compare all

kprobe-clean:
	$(MAKE) -C $(KPROBE_DIR) TARGET=baseline clean
	$(MAKE) -C $(KPROBE_DIR) TARGET=compare clean

clean:
	rm -rf build mali_user_poc

-include $(DEPS)
