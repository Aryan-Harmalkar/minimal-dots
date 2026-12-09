PKGS     := wayland-client cairo pangocairo xkbcommon sdbus-c++ nlohmann_json tesseract lept
WP       := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
LAYER    := ../protocols/wlr-layer-shell-unstable-v1.xml
COPY     := ../protocols/wlr-screencopy-unstable-v1.xml
SHAPE    := $(WP)/staging/cursor-shape/cursor-shape-v1.xml
# needed only because layer-shell and cursor-shape reference their types
XDG      := $(WP)/stable/xdg-shell/xdg-shell.xml
TABLET   := $(WP)/stable/tablet/tablet-v2.xml
PROTOS   := $(LAYER) $(COPY) $(SHAPE) $(XDG) $(TABLET)
# $(PREFIX)/bin must be on $PATH: niri starts the programs by name
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -I../common -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS))
HEADERS  := $(patsubst %.xml,build/%-client-protocol.h,$(notdir $(LAYER) $(COPY) $(SHAPE)))

nshot: nshot.cpp $(wildcard ../common/*.hpp) $(HEADERS) build/proto.o build/fractional-scale-v1-client-protocol.h build/viewporter-client-protocol.h build/hidpi.o
	$(CXX) $(CXXFLAGS) -o $@ nshot.cpp build/proto.o build/hidpi.o $(LDLIBS)

build/%-client-protocol.h:
	mkdir -p build && wayland-scanner client-header $(filter %/$*.xml,$(PROTOS)) $@

build/proto.o: $(PROTOS)
	mkdir -p build
	for p in $(PROTOS); do wayland-scanner private-code $$p build/$$(basename $$p .xml).c && $(CC) -O2 -c build/$$(basename $$p .xml).c -o build/$$(basename $$p .xml).o || exit 1; done
	ld -r $(patsubst %.xml,build/%.o,$(notdir $(PROTOS))) -o $@

test: nshot
	./nshot --selftest

install: nshot
	install -Dm755 nshot $(DESTDIR)$(PREFIX)/bin/nshot

clean:
	rm -rf build nshot

.PHONY: test install clean

include ../common/hidpi.mk
