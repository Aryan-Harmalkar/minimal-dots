PKGS     := wayland-client cairo pangocairo libpulse sdbus-c++ nlohmann_json libcurl libturbojpeg
PROTO    := ../protocols/wlr-layer-shell-unstable-v1.xml
XDG      := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -I../common -Wall -Wextra -Wno-missing-field-initializers -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

nbar: nbar.cpp $(wildcard ../common/*.hpp) build/wlr-layer-shell-unstable-v1-client-protocol.h build/xdg-shell-client-protocol.h build/proto.o
	$(CXX) $(CXXFLAGS) -o $@ nbar.cpp build/proto.o $(LDLIBS)

build/wlr-layer-shell-unstable-v1-client-protocol.h: $(PROTO)
	mkdir -p build && wayland-scanner client-header $< $@

build/xdg-shell-client-protocol.h: $(XDG)
	mkdir -p build && wayland-scanner client-header $< $@

# layer-shell references xdg_popup, so its interface code is linked too
build/proto.o: $(PROTO)
	mkdir -p build
	wayland-scanner private-code $(PROTO) build/layer-shell.c
	wayland-scanner private-code $(XDG) build/xdg-shell.c
	$(CC) -O2 -c build/layer-shell.c -o build/ls.o
	$(CC) -O2 -c build/xdg-shell.c -o build/xs.o
	ld -r build/ls.o build/xs.o -o $@

test: nbar
	./nbar --selftest

install: nbar
	install -Dm755 nbar $(DESTDIR)$(PREFIX)/bin/nbar

clean:
	rm -rf build nbar

.PHONY: test install clean
