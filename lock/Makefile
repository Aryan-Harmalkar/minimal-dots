PKGS     := wayland-client cairo pangocairo libturbojpeg xkbcommon pam sdbus-c++
PROTO    := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/staging/ext-session-lock/ext-session-lock-v1.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -I../common -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

nlock: nlock.cpp $(wildcard ../common/*.hpp) build/ext-session-lock-v1-client-protocol.h build/proto.o build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h build/hidpi.o
	$(CXX) $(CXXFLAGS) -o $@ nlock.cpp build/proto.o build/hidpi.o $(LDLIBS)

build/ext-session-lock-v1-client-protocol.h: $(PROTO)
	mkdir -p build && wayland-scanner client-header $< $@

build/proto.o: $(PROTO)
	mkdir -p build
	wayland-scanner private-code $(PROTO) build/ext-session-lock.c
	$(CC) -O2 -c build/ext-session-lock.c -o $@

test: nlock
	./nlock --selftest

install: nlock
	install -Dm755 nlock $(DESTDIR)$(PREFIX)/bin/nlock

clean:
	rm -rf build nlock

.PHONY: test install clean

include ../common/hidpi.mk
