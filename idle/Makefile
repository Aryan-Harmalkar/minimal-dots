PKGS     := wayland-client sdbus-c++
PROTO    := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/staging/ext-idle-notify/ext-idle-notify-v1.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -I../common -Ibuild $(shell pkg-config --cflags cairo) $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

nidle: nidle.cpp build/ext-idle-notify-v1-client-protocol.h build/proto.o
	$(CXX) $(CXXFLAGS) -o $@ nidle.cpp build/proto.o $(LDLIBS)

build/ext-idle-notify-v1-client-protocol.h: $(PROTO)
	mkdir -p build && wayland-scanner client-header $< $@

build/proto.o: $(PROTO)
	mkdir -p build
	wayland-scanner private-code $(PROTO) build/ext-idle-notify.c
	$(CC) -O2 -c build/ext-idle-notify.c -o $@

install: nidle
	install -Dm755 nidle $(DESTDIR)$(PREFIX)/bin/nidle

clean:
	rm -rf build nidle

.PHONY: install clean
