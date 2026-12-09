# Crisp drawing on scaled screens (common/hidpi.hpp): fractional-scale-v1 and viewporter, generated into build/.
# A program's Makefile includes this at its end; its binary depends on both headers and links build/hidpi.o.
WP_DIR   := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
FRAC_XML := $(WP_DIR)/staging/fractional-scale/fractional-scale-v1.xml
VIEW_XML := $(WP_DIR)/stable/viewporter/viewporter.xml

build/fractional-scale-v1-client-protocol.h: $(FRAC_XML)
	mkdir -p build && wayland-scanner client-header $< $@

build/viewporter-client-protocol.h: $(VIEW_XML)
	mkdir -p build && wayland-scanner client-header $< $@

build/hidpi.o: $(FRAC_XML) $(VIEW_XML)
	mkdir -p build
	wayland-scanner private-code $(FRAC_XML) build/fractional-scale.c
	wayland-scanner private-code $(VIEW_XML) build/viewporter.c
	$(CC) -O2 -c build/fractional-scale.c -o build/fs.o
	$(CC) -O2 -c build/viewporter.c -o build/vp.o
	ld -r build/fs.o build/vp.o -o $@
