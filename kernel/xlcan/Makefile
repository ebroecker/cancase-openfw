# xlcan - out-of-tree kernel module (standard Kbuild)
obj-m := xlcan.o

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

# --- Secure Boot signing (Ubuntu with Secure Boot: unsigned modules
# are rejected with "Key was rejected by service") ----------------
# If MOK.priv/MOK.der are present in the package directory (see sign-module.sh),
# xlcan.ko is automatically signed after the build.
SIGN_TOOL  ?= $(KDIR)/scripts/sign-file
SIGN_HASH  ?= sha256
SIGN_KEY   ?= $(PWD)/MOK.priv
SIGN_CERT  ?= $(PWD)/MOK.der

all: modules

modules:
	$(MAKE) -C $(KDIR) M=$(PWD) modules
	@if [ -f "$(SIGN_KEY)" ] && [ -f "$(SIGN_CERT)" ]; then \
		echo "SIGN  xlcan.ko (Secure Boot, $(SIGN_HASH))"; \
		"$(SIGN_TOOL)" $(SIGN_HASH) "$(SIGN_KEY)" "$(SIGN_CERT)" $(PWD)/xlcan.ko; \
	fi

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

.PHONY: all modules clean
