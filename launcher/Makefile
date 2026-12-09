PKGS     := wayland-client cairo pangocairo librsvg-2.0 libturbojpeg xkbcommon nlohmann_json
PROTO    := ../protocols/wlr-layer-shell-unstable-v1.xml
XDG      := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -I../common -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

nlaunch: nlaunch.cpp $(wildcard ../common/*.hpp) build/wlr-layer-shell-unstable-v1-client-protocol.h build/proto.o build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h build/hidpi.o
	$(CXX) $(CXXFLAGS) -o $@ nlaunch.cpp build/proto.o build/hidpi.o $(LDLIBS)

build/wlr-layer-shell-unstable-v1-client-protocol.h: $(PROTO)
	mkdir -p build && wayland-scanner client-header $< $@

# layer-shell references xdg_popup, so its interface code is linked too
build/proto.o: $(PROTO)
	mkdir -p build
	wayland-scanner private-code $(PROTO) build/layer-shell.c
	wayland-scanner private-code $(XDG) build/xdg-shell.c
	$(CC) -O2 -c build/layer-shell.c -o build/ls.o
	$(CC) -O2 -c build/xdg-shell.c -o build/xs.o
	ld -r build/ls.o build/xs.o -o $@

test: nlaunch
	./nlaunch --selftest

install: nlaunch
	install -Dm755 nlaunch $(DESTDIR)$(PREFIX)/bin/nlaunch

clean:
	rm -rf build nlaunch

.PHONY: test install clean

include ../common/hidpi.mk
