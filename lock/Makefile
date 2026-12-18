PKGS     := wayland-client cairo pangocairo libturbojpeg xkbcommon pam sdbus-c++
PROTO    := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/staging/ext-session-lock/ext-session-lock-v1.xml
LSH      := ../protocols/wlr-layer-shell-unstable-v1.xml
XDG      := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -I../common -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

nlock: nlock.cpp $(wildcard ../common/*.hpp) build/ext-session-lock-v1-client-protocol.h build/wlr-layer-shell-unstable-v1-client-protocol.h build/proto.o build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h build/hidpi.o
	$(CXX) $(CXXFLAGS) -o $@ nlock.cpp build/proto.o build/hidpi.o $(LDLIBS)

build/ext-session-lock-v1-client-protocol.h: $(PROTO)
	mkdir -p build && wayland-scanner client-header $< $@

build/wlr-layer-shell-unstable-v1-client-protocol.h: $(LSH)
	mkdir -p build && wayland-scanner client-header $< $@

build/proto.o: $(PROTO) $(LSH)
	mkdir -p build
	wayland-scanner private-code $(PROTO) build/ext-session-lock.c
	wayland-scanner private-code $(LSH) build/layer-shell.c
	wayland-scanner private-code $(XDG) build/xdg-shell.c
	$(CC) -O2 -c build/ext-session-lock.c -o build/sl.o
	$(CC) -O2 -c build/layer-shell.c -o build/ls.o
	$(CC) -O2 -c build/xdg-shell.c -o build/xs.o
	ld -r build/sl.o build/ls.o build/xs.o -o $@

test: nlock
	./nlock --selftest

install: nlock
	install -Dm755 nlock $(DESTDIR)$(PREFIX)/bin/nlock

clean:
	rm -rf build nlock

.PHONY: test install clean

include ../common/hidpi.mk
