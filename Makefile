# Every program at once: make, make test, make preview, make install [PREFIX=... DESTDIR=...], make clean.
# make config copies niri/config.kdl into the niri config dir (LINK=1: links it).
PROGRAMS := bar launcher keys notify wallpaper lock idle clipboard screenshot power settings fps copy
# ndepth (wallpaper "subject first" reveal) only when ONNX Runtime is installed; without it that transition is a fade
PROGRAMS += $(if $(shell pkg-config --exists libonnxruntime && echo y),depth)
# nidle has no self-test
TESTED   := common $(filter-out idle,$(PROGRAMS))
NIRI_DIR ?= $(or $(XDG_CONFIG_HOME),$(HOME)/.config)/niri
PREFIX   ?= $(HOME)/.local
DBUS_DIR ?= $(or $(XDG_DATA_HOME),$(HOME)/.local/share)/dbus-1/services
# everything `make install` puts in $(PREFIX)/bin (the programs' Makefiles install them)
BINS     := nbar nlaunch nkeys nnotify nwall nlive nlock nidle nclip nshot npower nsettings nfps ncopy ndepth

all:
	for d in $(PROGRAMS); do $(MAKE) -C $$d || exit 1; done

test:
	for d in $(TESTED); do $(MAKE) -C $$d test || exit 1; done

# every screen as PNGs at several font sizes, offscreen ($$XDG_RUNTIME_DIR/niri-dots-preview); see preview.sh
preview: all
	./preview.sh

install:
	for d in $(PROGRAMS); do $(MAKE) -C $$d install || exit 1; done

# what is missing here to build and run, with what each is for
check:
	./check-deps.sh

# Takes back what `make install` put in place. Your settings, history and caches in the XDG dirs stay, and so does
# niri's config. Installed with sudo, so removed with sudo: sudo make -C sddm uninstall, sudo make -C system uninstall
uninstall:
	rm -f $(addprefix $(DESTDIR)$(PREFIX)/bin/,$(BINS))
	rm -rf $(DESTDIR)$(PREFIX)/lib/niri-dots
	rm -f $(DESTDIR)$(DBUS_DIR)/org.freedesktop.Notifications.service
	@echo "Removed. Log out to stop the running ones. A niri config.kdl from 'make config' is still in $(NIRI_DIR)."

clean:
	for d in common $(PROGRAMS); do $(MAKE) -C $$d clean || exit 1; done

# docs/niri-dots-guide.pdf, read from the sources (needs graphviz and chromium)
docs:
	$(MAKE) -C settings
	python3 docs/make_pdf.py

# Copies niri/config.kdl into the niri config dir; LINK=1 links it instead (edits in the clone apply at once).
# A real config.kdl already there (and different) is kept as config.kdl.<date>; an old symlink is replaced.
config:
	mkdir -p "$(NIRI_DIR)"
	if [ -e "$(NIRI_DIR)/config.kdl" ] && [ ! -L "$(NIRI_DIR)/config.kdl" ] && ! cmp -s "$(NIRI_DIR)/config.kdl" niri/config.kdl; then \
		b="$(NIRI_DIR)/config.kdl.$$(date +%Y%m%d-%H%M%S)"; while [ -e "$$b" ]; do b="$$b.1"; done; \
		mv "$(NIRI_DIR)/config.kdl" "$$b"; fi
	rm -f "$(NIRI_DIR)/config.kdl"  # a link: copying onto it would write into the clone
	if [ -n "$(LINK)" ]; then ln -s "$(CURDIR)/niri/config.kdl" "$(NIRI_DIR)/config.kdl"; \
	else cp niri/config.kdl "$(NIRI_DIR)/config.kdl"; fi

.PHONY: preview all test install uninstall clean config docs check
