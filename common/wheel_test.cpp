// Wheel: a notch is one step, a touchpad swipe is counted in `unit` pixels.
#include "wheel.hpp"
#include <cassert>
#include <cstdio>

int main() {
    Wheel w;
    assert(w.steps(15, 147) == 1 && w.steps(-10, 147) == -1 && w.pixels(15, 48) == 48);  // wheel notches
    w.source(WL_POINTER_AXIS_SOURCE_FINGER);
    int n = 0;
    for (int i = 0; i < 60; i++) n += w.steps(5, 147);  // a 300 px swipe: two rows, not sixty
    assert(n == 2 && w.pixels(5, 48) == 5);
    for (int i = 0; i < 60; i++) n += w.steps(-5, 147);
    assert(n == 0);
    puts("wheel selftest ok");
}
