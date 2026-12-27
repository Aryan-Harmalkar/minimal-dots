# sudo make install: udev rules for niri-dots features that write to sysfs (the side panel's camera switch).
RULES_DIR ?= /etc/udev/rules.d
POLKIT_DIR ?= /etc/polkit-1/rules.d

install:
	install -Dm644 90-niri-dots-camera.rules $(DESTDIR)$(RULES_DIR)/90-niri-dots-camera.rules
	udevadm control --reload
	udevadm trigger --subsystem-match=usb --attr-match=bInterfaceClass=0e --action=add

uninstall:
	rm -f $(DESTDIR)$(RULES_DIR)/90-niri-dots-camera.rules
	udevadm control --reload

# Optional kernel USB security gate (needs usbguard installed: sudo pacman -S usbguard).
install-usbguard:
	install -Dm644 70-niri-dots-usbguard.rules $(DESTDIR)$(POLKIT_DIR)/70-niri-dots-usbguard.rules
	chmod 755 usbguard-setup.sh
	./usbguard-setup.sh

uninstall-usbguard:
	-systemctl disable --now usbguard-dbus.service usbguard.service 2>/dev/null
	rm -f $(DESTDIR)$(POLKIT_DIR)/70-niri-dots-usbguard.rules

.PHONY: install uninstall install-usbguard uninstall-usbguard
