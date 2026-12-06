// Freedesktop icon lookup (icon_theme.hpp) and rendering (SVG via librsvg, PNG/JPEG via image.hpp).
// Link librsvg-2.0 and libturbojpeg.
#pragma once
#include <librsvg/rsvg.h>
#include "icon_theme.hpp"
#include "image.hpp"

// Render an image file (svg/png/jpeg) into a size×size surface; nullptr if unreadable.
inline cairo_surface_t* render_icon(const std::string& path, int size) {
    if (path.ends_with(".svg")) {
        RsvgHandle* h = rsvg_handle_new_from_file(path.c_str(), nullptr);
        if (!h) return nullptr;
        cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
        cairo_t* cr = cairo_create(out);
        RsvgRectangle vp{0, 0, double(size), double(size)};
        bool ok = rsvg_handle_render_document(h, cr, &vp, nullptr);
        cairo_destroy(cr);
        g_object_unref(h);
        if (!ok) { cairo_surface_destroy(out); return nullptr; }
        return out;
    }
    return to_square(load_image(path), size, false);
}
