# make (as you): build nsddm and stage the theme in build/niri-dots with your colours, font and wallpaper.
# sudo make install: copy it to SDDM's theme folder and select it. Run both again after changing the theme.
PKGS      := cairo
CXXFLAGS  ?= -O2 -pipe
CXXFLAGS  += -std=c++20 -Wall -Wextra -I../common $(shell pkg-config --cflags $(PKGS))
THEME_DIR ?= /usr/share/sddm/themes/niri-dots
# sorts after other 99-* files in sddm.conf.d, so its [Theme] wins
CONF      ?= /etc/sddm.conf.d/99-niri-dots.conf
STAGE     := build/niri-dots

all: stage

nsddm: nsddm.cpp $(wildcard ../common/*.hpp)
	$(CXX) $(CXXFLAGS) -o $@ nsddm.cpp

stage: nsddm $(wildcard theme/*)
	mkdir -p $(STAGE)
	cp theme/* $(STAGE)/
	./nsddm $(STAGE)

test: nsddm
	./nsddm --selftest

# preview without logging out (opens as a window)
preview: stage
	sddm-greeter-qt6 --test-mode --theme $(CURDIR)/$(STAGE)

install:
	test -f $(STAGE)/theme.conf || { echo "run make first, as yourself"; exit 1; }
	rm -rf $(DESTDIR)$(THEME_DIR)
	install -d $(DESTDIR)$(THEME_DIR)
	install -m644 $(STAGE)/* $(DESTDIR)$(THEME_DIR)/
	install -d $(DESTDIR)$(dir $(CONF))
	printf '[Theme]\nCurrent=niri-dots\n' > $(DESTDIR)$(CONF)

# SDDM goes back to the theme it had before (its own default when none was set)
uninstall:
	rm -rf $(DESTDIR)$(THEME_DIR)
	rm -f $(DESTDIR)$(CONF)

clean:
	rm -rf build nsddm

.PHONY: all stage test preview install uninstall clean
