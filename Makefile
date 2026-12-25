KVER ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KVER)/build

NAME    := hid-xeneon-edge
VERSION := $(shell sed -n 's/^PACKAGE_VERSION="\(.*\)"/\1/p' dkms.conf)
SRC     := /usr/src/$(NAME)-$(VERSION)
RULES   := /etc/udev/rules.d/60-corsair-xeneon.rules

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean

# Builds the module now and again after every kernel update.
install:
	install -d $(SRC)
	install -m 644 hid-xeneon-edge.c Kbuild Makefile dkms.conf $(SRC)
	dkms install --force $(NAME)/$(VERSION) -k $(KVER)
	install -D -m 644 udev/60-corsair-xeneon.rules $(RULES)
	udevadm control --reload
	modprobe $(NAME)

uninstall:
	-modprobe -r $(NAME)
	-dkms remove $(NAME)/$(VERSION) --all
	rm -rf $(SRC) $(RULES)
	udevadm control --reload

.PHONY: all clean install uninstall
