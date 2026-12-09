PKGS     := wayland-client cairo pangocairo libturbojpeg xkbcommon
PROTO    := ../protocols/wlr-layer-shell-unstable-v1.xml
XDG      := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -I../common -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

all: nwall nlive

nwall: nwall.cpp $(wildcard ../common/*.hpp) build/wlr-layer-shell-unstable-v1-client-protocol.h build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h build/proto.o build/hidpi.o
	$(CXX) $(CXXFLAGS) -o $@ nwall.cpp build/proto.o build/hidpi.o $(LDLIBS)

# the live wallpaper player: libmpv into EGL, its own process so nwall stays small
# libmpv: headers only, nlive dlopens it when a video plays
LIVE_PKGS := wayland-client wayland-egl egl glesv2 cairo libturbojpeg nlohmann_json
nlive: nlive.cpp scenes.hpp $(wildcard ../common/*.hpp) build/wlr-layer-shell-unstable-v1-client-protocol.h build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h build/proto.o build/hidpi.o
	$(CXX) $(CXXFLAGS) $(shell pkg-config --cflags $(LIVE_PKGS) mpv) -o $@ nlive.cpp build/proto.o build/hidpi.o $(shell pkg-config --libs $(LIVE_PKGS))

build/wlr-layer-shell-unstable-v1-client-protocol.h: $(PROTO)
	mkdir -p build && wayland-scanner client-header $< $@

# layer-shell references xdg_popup, so its interface code is linked too
build/proto.o: $(PROTO) Makefile
	mkdir -p build
	wayland-scanner private-code $(PROTO) build/layer-shell.c
	wayland-scanner private-code $(XDG) build/xdg-shell.c
	$(CC) -O2 -c build/layer-shell.c -o build/ls.o
	$(CC) -O2 -c build/xdg-shell.c -o build/xs.o
	ld -r build/ls.o build/xs.o -o $@

test: nwall nlive
	./nwall --selftest
	./nlive --selftest

install: nwall nlive
	install -Dm755 nwall $(DESTDIR)$(PREFIX)/bin/nwall
	install -Dm755 nlive $(DESTDIR)$(PREFIX)/bin/nlive

clean:
	rm -rf build nwall nlive

.PHONY: all test install clean

include ../common/hidpi.mk
