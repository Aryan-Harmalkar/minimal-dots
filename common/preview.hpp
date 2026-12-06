// --preview: a program's paint function drawn into a PNG instead of its Wayland buffer, so layouts can be checked at
// any font and size without showing anything on screen (preview.sh renders every program this way).
#pragma once
#include <cairo.h>
#include <functional>
#include <string>

// w × h logical, s = the program's ui scale (paint applies it itself).
inline void preview_png(const std::string& path, double w, double h, double s, const std::function<void(cairo_t*)>& paint) {
    cairo_surface_t* cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, int(w * s + 0.5), int(h * s + 0.5));
    cairo_t* cr = cairo_create(cs);
    paint(cr);
    cairo_destroy(cr);
    cairo_surface_write_to_png(cs, path.c_str());
    cairo_surface_destroy(cs);
}
