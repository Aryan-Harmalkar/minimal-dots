// --preview: a program's paint function drawn into a PNG instead of its Wayland buffer, so layouts can be checked at
// any font and size without showing anything on screen (preview.sh renders every program this way).
#pragma once
#include <cairo.h>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <tuple>
#include <utility>

// The screen a full-screen preview fills, in pixels: $NIRI_DOTS_PREVIEW_SCREEN ("1366x768"), else 1920×1080.
inline std::pair<int, int> preview_screen() {
    int w = 1920, h = 1080;
    if (const char* s = getenv("NIRI_DOTS_PREVIEW_SCREEN")) sscanf(s, "%dx%d", &w, &h);
    return {w, h};
}

// w × h logical, s = the program's ui scale (paint applies it itself).
inline void preview_png(const std::string& path, double w, double h, double s, const std::function<void(cairo_t*)>& paint) {
    cairo_surface_t* cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, int(w * s + 0.5), int(h * s + 0.5));
    cairo_t* cr = cairo_create(cs);
    paint(cr);
    cairo_destroy(cr);
    cairo_surface_write_to_png(cs, path.c_str());
    cairo_surface_destroy(cs);
}
