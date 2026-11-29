CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra

test: xdg_test theme_test
	./xdg_test
	./theme_test

xdg_test: xdg_test.cpp xdg.hpp
	$(CXX) $(CXXFLAGS) -o $@ xdg_test.cpp

theme_test: theme_test.cpp theme.hpp xdg.hpp battery.hpp session.hpp wellbeing.hpp
	$(CXX) $(CXXFLAGS) $(shell pkg-config --cflags cairo) -o $@ theme_test.cpp

clean:
	rm -f xdg_test theme_test

.PHONY: test clean
