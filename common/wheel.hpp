// Scrolling from wl_pointer, shared by niri-dots programs. A wheel sends one axis event per notch; a touchpad sends
// many small ones (about a pixel each), so a swipe would scroll dozens of steps if every event counted as one.
// Needs wl_seat version 5 or later for axis_source: call source() from .axis_source, then steps() / pixels() in .axis.
#pragma once
#include <wayland-client.h>

struct Wheel {
    uint32_t src = WL_POINTER_AXIS_SOURCE_WHEEL;
    double acc = 0;

    void source(uint32_t s) { src = s; }
    bool smooth() const { return src == WL_POINTER_AXIS_SOURCE_FINGER || src == WL_POINTER_AXIS_SOURCE_CONTINUOUS; }

    // Whole steps (+ down, - up): one per wheel notch, one per `unit` pixels of touchpad movement.
    int steps(double v, double unit) {
        if (!smooth()) { acc = 0; return v > 0 ? 1 : v < 0 ? -1 : 0; }
        acc += v;
        int n = int(acc / unit);
        acc -= n * unit;
        return n;
    }

    // Pixels to scroll a view: `step` per wheel notch, the finger's own movement on a touchpad.
    double pixels(double v, double step) const { return smooth() ? v : v > 0 ? step : v < 0 ? -step : 0; }
};
