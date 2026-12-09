PKGS     := wayland-client cairo pangocairo libturbojpeg xkbcommon
WP       := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
DATA     := $(WP)/staging/ext-data-control/ext-data-control-v1.xml
LAYER    := ../protocols/wlr-layer-shell-unstable-v1.xml
XDG      := $(WP)/stable/xdg-shell/xdg-shell.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -I../common -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))
HEADERS  := build/ext-data-control-v1-client-protocol.h build/wlr-layer-shell-unstable-v1-client-protocol.h

nclip: nclip.cpp $(wildcard ../common/*.hpp) $(HEADERS) build/proto.o build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h build/hidpi.o
	$(CXX) $(CXXFLAGS) -o $@ nclip.cpp build/proto.o build/hidpi.o $(LDLIBS)

build/ext-data-control-v1-client-protocol.h: $(DATA)
	mkdir -p build && wayland-scanner client-header $< $@

build/wlr-layer-shell-unstable-v1-client-protocol.h: $(LAYER)
	mkdir -p build && wayland-scanner client-header $< $@

# layer-shell references xdg_popup, so its interface code is linked too
build/proto.o: $(DATA) $(LAYER)
	mkdir -p build
	wayland-scanner private-code $(DATA) build/data-control.c
	wayland-scanner private-code $(LAYER) build/layer-shell.c
	wayland-scanner private-code $(XDG) build/xdg-shell.c
	$(CC) -O2 -c build/data-control.c -o build/dc.o
	$(CC) -O2 -c build/layer-shell.c -o build/ls.o
	$(CC) -O2 -c build/xdg-shell.c -o build/xs.o
	ld -r build/dc.o build/ls.o build/xs.o -o $@

test: nclip
	./nclip --selftest

install: nclip
	install -Dm755 nclip $(DESTDIR)$(PREFIX)/bin/nclip

clean:
	rm -rf build nclip

.PHONY: test install clean

include ../common/hidpi.mk
