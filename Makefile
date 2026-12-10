# Every program at once: make, make test, make preview, make install [PREFIX=... DESTDIR=...], make clean.
# make config links niri/config.kdl into the niri config dir.
PROGRAMS := bar launcher keys notify wallpaper lock idle clipboard screenshot power settings fps copy
# ndepth (wallpaper "subject first" reveal) only when ONNX Runtime is installed; without it that transition is a fade
PROGRAMS += $(if $(shell pkg-config --exists libonnxruntime && echo y),depth)
# nidle has no self-test
TESTED   := common $(filter-out idle,$(PROGRAMS))
NIRI_DIR ?= $(or $(XDG_CONFIG_HOME),$(HOME)/.config)/niri

all:
	for d in $(PROGRAMS); do $(MAKE) -C $$d || exit 1; done

test:
	for d in $(TESTED); do $(MAKE) -C $$d test || exit 1; done

# every screen as PNGs at several font sizes, offscreen ($$XDG_RUNTIME_DIR/niri-dots-preview); see preview.sh
preview: all
	./preview.sh

install:
	for d in $(PROGRAMS); do $(MAKE) -C $$d install || exit 1; done

clean:
	for d in common $(PROGRAMS); do $(MAKE) -C $$d clean || exit 1; done

# docs/niri-dots-guide.pdf, read from the sources (needs graphviz and chromium)
docs:
	$(MAKE) -C settings
	python3 docs/make_pdf.py

# A real config.kdl already there is kept as config.kdl.<date>; an old symlink is replaced
config:
	mkdir -p "$(NIRI_DIR)"
	if [ -e "$(NIRI_DIR)/config.kdl" ] && [ ! -L "$(NIRI_DIR)/config.kdl" ]; then \
		mv "$(NIRI_DIR)/config.kdl" "$(NIRI_DIR)/config.kdl.$$(date +%Y%m%d-%H%M%S)"; fi
	ln -sfn "$(CURDIR)/niri/config.kdl" "$(NIRI_DIR)/config.kdl"

.PHONY: preview all test install clean config docs
