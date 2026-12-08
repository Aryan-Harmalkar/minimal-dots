# sudo make install: udev rules for niri-dots features that write to sysfs (the side panel's camera switch).
RULES_DIR ?= /etc/udev/rules.d

install:
	install -Dm644 90-niri-dots-camera.rules $(DESTDIR)$(RULES_DIR)/90-niri-dots-camera.rules
	udevadm control --reload
	udevadm trigger --subsystem-match=usb --attr-match=bInterfaceClass=0e --action=add

uninstall:
	rm -f $(DESTDIR)$(RULES_DIR)/90-niri-dots-camera.rules
	udevadm control --reload

.PHONY: install uninstall
