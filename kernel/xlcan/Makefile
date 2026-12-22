# xlcan - out-of-tree Kernelmodul (Standard-Kbuild)
obj-m := xlcan.o

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

# --- Secure-Boot-Signierung (Ubuntu mit Secure Boot: unsigned Module
# werden mit "Key was rejected by service" abgewiesen) ----------------
# Liegen MOK.priv/MOK.der im Paketverzeichnis (siehe sign-module.sh),
# wird xlcan.ko nach dem Build automatisch signiert.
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
