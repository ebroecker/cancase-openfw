# cancase-openfw target build (Vector CANcase XL, AT91R40008/ARM7TDMI).
#
#   make        -> build/firmware.elf + build/firmware.bin (NOR image @0x15000)
#   make test   -> host unit tests (host gcc, no hardware needed)
#   make flash  -> TODO: hook up fwloader once the upload script lands here
#
# Toolchain: sudo apt install gcc-arm-none-eabi
# (PlatformIO stays for the native test env only; there is no PIO platform
#  for the AT91X40 family, so the target build is plain make.)

CROSS   ?= arm-none-eabi-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size

BUILD   := build
LDSCRIPT := linker/nor_flash.ld

CFLAGS  := -mcpu=arm7tdmi -marm -mno-thumb-interwork \
           -ffreestanding -fomit-frame-pointer \
           -ffunction-sections -fdata-sections \
           -Wall -Wextra \
           -DTARGET_CANCASE_XL \
           -DSJA_CLK_HZ=8000000UL \
           -Iinclude
CFLAGS  += $(CFLAGS_EXTRA)
LDFLAGS := -nostdlib -nostartfiles -T $(LDSCRIPT) \
           -Wl,--gc-sections -Wl,-Map,$(BUILD)/firmware.map

SRCS := src/startup.S src/board_hal.c src/candriver_core.c src/candriver_tx.c src/candriver_status.c src/led.c src/usb_transport.c \
        src/main.c src/op_dispatch.c src/diag_legacy.c

# Link the cyclic TX selftest only when the release flag is absent.
# With CANCASE_NO_SELFTEST, the release SRCS and link order stay unchanged.
ifeq ($(findstring -DCANCASE_NO_SELFTEST,$(CFLAGS_EXTRA)),)
SRCS += src/selftest.c
endif

# G0' EP0 live probe (see doc/ or G0P_ANLEITUNG.md):
# "make EP0_PROBE=1" includes src/ep0_probe.c and defines
# -DCANCASE_EP0_PROBE (op 0x53 + event-word sampling in op_dispatch.c).
# Without EP0_PROBE=1, the build remains bit-identical
# (hash gate 2c337962...): no new files, no new flags.
ifeq ($(EP0_PROBE),1)
SRCS += src/ep0_probe.c
CFLAGS += -DCANCASE_EP0_PROBE
endif

OBJS := $(patsubst src/%,$(BUILD)/%,$(SRCS:.c=.o))
OBJS := $(OBJS:.S=.o)
-include $(OBJS:.o=.d)

.PHONY: all test flash clean

all: $(BUILD)/firmware.bin
	$(SIZE) $(BUILD)/firmware.elf

$(BUILD)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/%.o: src/%.S
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/firmware.elf: $(OBJS) $(LDSCRIPT)
	$(CC) $(CFLAGS) $(LDFLAGS) $(OBJS) -o $@

$(BUILD)/firmware.bin: $(BUILD)/firmware.elf
	$(OBJCOPY) -O binary $< $@

# host unit tests: candriver (also via pio native) + binary protocol
# (two separate binaries because each test file carries its own main)
test:
	@mkdir -p $(BUILD)
	gcc -std=c11 -Wall -Wextra -Iinclude -Isrc -DHOST_TESTS \
	    src/candriver_core.c src/candriver_tx.c src/candriver_status.c src/led.c test/hal_stubs.c test/test_candriver.c \
	    -o $(BUILD)/test_candriver
	$(BUILD)/test_candriver
	gcc -std=c11 -Wall -Wextra -Iinclude -Isrc -Itest -DHOST_TESTS \
	    src/candriver_core.c src/candriver_tx.c src/candriver_status.c src/led.c src/usb_transport.c src/op_dispatch.c \
    src/diag_legacy.c test/hal_stubs.c test/usb_transport_host.c \
	    test/test_binary_protocol.c \
	    -o $(BUILD)/test_binary_protocol
	$(BUILD)/test_binary_protocol
	gcc -std=c11 -Wall -Wextra -Iinclude -Isrc -Itest -DHOST_TESTS \
	    src/usb_transport.c test/usb_transport_host.c \
	    test/test_usb_transport.c \
	    -o $(BUILD)/test_usb_transport
	$(BUILD)/test_usb_transport

# fwloader bridge: RAM-only download via boot code, nothing writes flash.
# Path override: make flash FWLOADER=~/devel/cancase/fwloader.py
FWLOADER ?= fwloader.py
flash: $(BUILD)/firmware.bin
	sudo python3 $(FWLOADER) --bootload $(BUILD)/firmware.bin

clean:
	rm -rf $(BUILD)

# G0' probe build in ONE step: clean forces recompilation of ALL
# objects with the define (stale-object trap: op_dispatch.o from a
# default build does not contain op 0x53; --gc-sections then removes the
# entire probe). noselftest = proven E2E variant (hash gate baseline).
.PHONY: probe-build
probe-build:
	$(MAKE) clean
	$(MAKE) EP0_PROBE=1 CFLAGS_EXTRA=-DCANCASE_NO_SELFTEST
