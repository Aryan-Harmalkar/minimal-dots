CXXFLAGS ?= -O2 -pipe
CXXFLAGS += -std=c++20 -Wall -Wextra

test: xdg_test theme_test image_test wheel_test
	./xdg_test
	./theme_test
	./image_test
	./wheel_test

xdg_test: xdg_test.cpp xdg.hpp
	$(CXX) $(CXXFLAGS) -o $@ xdg_test.cpp

theme_test: theme_test.cpp theme.hpp xdg.hpp battery.hpp session.hpp wellbeing.hpp
	$(CXX) $(CXXFLAGS) $(shell pkg-config --cflags cairo) -o $@ theme_test.cpp

image_test: image_test.cpp image.hpp xdg.hpp
	$(CXX) $(CXXFLAGS) $(shell pkg-config --cflags cairo libturbojpeg) -o $@ image_test.cpp $(shell pkg-config --libs cairo libturbojpeg)

wheel_test: wheel_test.cpp wheel.hpp
	$(CXX) $(CXXFLAGS) -o $@ wheel_test.cpp

clean:
	rm -f xdg_test theme_test image_test wheel_test

.PHONY: test clean
