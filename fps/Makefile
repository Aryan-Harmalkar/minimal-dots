# $(PREFIX)/bin must be on $PATH; libnfps.so goes to $(PREFIX)/lib/niri-dots, found from nfps's own location
PREFIX   ?= $(HOME)/.local
CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra -I../common

all: nfps libnfps.so

nfps: nfps.cpp ../common/fps.hpp ../common/xdg.hpp
	$(CXX) $(CXXFLAGS) -o $@ nfps.cpp

libnfps.so: libnfps.cpp ../common/fps.hpp ../common/xdg.hpp
	$(CXX) $(CXXFLAGS) -fPIC -shared -o $@ libnfps.cpp

test: all
	./nfps --selftest

install: all
	install -Dm755 nfps $(DESTDIR)$(PREFIX)/bin/nfps
	install -Dm755 libnfps.so $(DESTDIR)$(PREFIX)/lib/niri-dots/libnfps.so

clean:
	rm -f nfps libnfps.so

.PHONY: all test install clean
