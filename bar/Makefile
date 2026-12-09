PKGS     := wayland-client cairo pangocairo libpulse sdbus-c++ nlohmann_json libcurl libturbojpeg
PROTO    := ../protocols/wlr-layer-shell-unstable-v1.xml
XDG      := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
IDLE     := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/staging/ext-idle-notify/ext-idle-notify-v1.xml
SCOPY    := ../protocols/wlr-screencopy-unstable-v1.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -I../common -Wall -Wextra -Wno-missing-field-initializers -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

nbar: nbar.cpp $(wildcard ../common/*.hpp) build/wlr-layer-shell-unstable-v1-client-protocol.h build/xdg-shell-client-protocol.h build/ext-idle-notify-v1-client-protocol.h build/wlr-screencopy-unstable-v1-client-protocol.h build/proto.o build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h build/hidpi.o
	$(CXX) $(CXXFLAGS) -o $@ nbar.cpp build/proto.o build/hidpi.o $(LDLIBS)

build/wlr-layer-shell-unstable-v1-client-protocol.h: $(PROTO)
	mkdir -p build && wayland-scanner client-header $< $@

build/xdg-shell-client-protocol.h: $(XDG)
	mkdir -p build && wayland-scanner client-header $< $@

build/ext-idle-notify-v1-client-protocol.h: $(IDLE)
	mkdir -p build && wayland-scanner client-header $< $@

build/wlr-screencopy-unstable-v1-client-protocol.h: $(SCOPY)
	mkdir -p build && wayland-scanner client-header $< $@

# layer-shell references xdg_popup, so its interface code is linked too
build/proto.o: $(PROTO) $(IDLE) $(SCOPY)
	mkdir -p build
	wayland-scanner private-code $(PROTO) build/layer-shell.c
	wayland-scanner private-code $(XDG) build/xdg-shell.c
	wayland-scanner private-code $(IDLE) build/idle-notify.c
	wayland-scanner private-code $(SCOPY) build/screencopy.c
	$(CC) -O2 -c build/layer-shell.c -o build/ls.o
	$(CC) -O2 -c build/xdg-shell.c -o build/xs.o
	$(CC) -O2 -c build/idle-notify.c -o build/in.o
	$(CC) -O2 -c build/screencopy.c -o build/sc.o
	ld -r build/ls.o build/xs.o build/in.o build/sc.o -o $@

test: nbar
	./nbar --selftest

install: nbar
	install -Dm755 nbar $(DESTDIR)$(PREFIX)/bin/nbar

clean:
	rm -rf build nbar

.PHONY: test install clean

include ../common/hidpi.mk
