PKGS     := wayland-client
PROTO    := ../protocols/wlr-gamma-control-unstable-v1.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -I../common -Ibuild $(shell pkg-config --cflags cairo) $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

nnight: nnight.cpp $(wildcard ../common/*.hpp) build/wlr-gamma-control-unstable-v1-client-protocol.h build/proto.o
	$(CXX) $(CXXFLAGS) -o $@ nnight.cpp build/proto.o $(LDLIBS)

build/wlr-gamma-control-unstable-v1-client-protocol.h: $(PROTO)
	mkdir -p build && wayland-scanner client-header $< $@

build/proto.o: $(PROTO)
	mkdir -p build
	wayland-scanner private-code $(PROTO) build/gamma-control.c
	$(CC) -O2 -c build/gamma-control.c -o $@

test: nnight
	./nnight --selftest

install: nnight
	install -Dm755 nnight $(DESTDIR)$(PREFIX)/bin/nnight

clean:
	rm -rf build nnight

.PHONY: test install clean
