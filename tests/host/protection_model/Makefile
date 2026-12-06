
CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -DPADEX_HOST_TEST

PADEX_ROOT ?= $(abspath $(CURDIR)/../../..)
TF_A ?= $(PADEX_ROOT)/build/optee/trusted-firmware-a
TARGET := padex_protection_test

.PHONY: all test check-tfa clean

all: $(TARGET)

check-tfa:
	@test -f "$(TF_A)/bl31/padex_protection.c" || \
		(echo "Missing $(TF_A)/bl31/padex_protection.c" >&2; \
		 echo "Run ./build/bootstrap.sh or set TF_A=/path/to/trusted-firmware-a" >&2; \
		 exit 1)

$(TARGET): padex_protection_test.c check-tfa
	$(CC) $(CFLAGS) -I$(TF_A)/include -o $@ \
		padex_protection_test.c $(TF_A)/bl31/padex_protection.c

test: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET)
