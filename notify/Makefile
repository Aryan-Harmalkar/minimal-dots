PKGS     := wayland-client cairo pangocairo librsvg-2.0 libturbojpeg sdbus-c++
PROTO    := ../protocols/wlr-layer-shell-unstable-v1.xml
XDG      := $(shell pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
DBUS_DIR ?= $(or $(XDG_DATA_HOME),$(HOME)/.local/share)/dbus-1/services
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -I../common -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))

nnotify: nnotify.cpp $(wildcard ../common/*.hpp) build/wlr-layer-shell-unstable-v1-client-protocol.h build/proto.o build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h build/hidpi.o
	$(CXX) $(CXXFLAGS) -o $@ nnotify.cpp build/proto.o build/hidpi.o $(LDLIBS)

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

test: nnotify
	./nnotify --selftest

# D-Bus activation: the user services dir wins over mako's/plasma's system files
install: nnotify
	install -Dm755 nnotify $(DESTDIR)$(PREFIX)/bin/nnotify
	install -d $(DESTDIR)$(DBUS_DIR)
	sed "s|@BIN@|$(PREFIX)/bin/nnotify|" org.freedesktop.Notifications.service.in > $(DESTDIR)$(DBUS_DIR)/org.freedesktop.Notifications.service

clean:
	rm -rf build nnotify

.PHONY: test install clean

include ../common/hidpi.mk
