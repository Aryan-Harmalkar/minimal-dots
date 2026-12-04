// PNG/JPEG loading into cairo surfaces, shared by niri-dots programs. Link libturbojpeg.
#pragma once
#include <cairo.h>
#include <turbojpeg.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

constexpr uintmax_t image_max_bytes = 64u << 20;  // refuse bigger files: an icon path can point anywhere, even /dev/zero

// shortcut: PNG/JPEG only, add webp if a source ever needs it
// min_w > 0: JPEGs decode at the smallest libjpeg scale (1/2, 1/4, 1/8 …) that is still at least min_w wide,
// which is much faster and lighter for wallpapers and thumbnails.
inline cairo_surface_t* load_image(const std::string& path, int min_w = 0) {
    std::error_code ec;
    uintmax_t size = std::filesystem::file_size(path, ec);  // fails for anything but a regular file
    if (ec || size < 8 || size > image_max_bytes) return nullptr;
    std::ifstream f(path, std::ios::binary);
    std::string d(8, '\0');
    if (!f.read(d.data(), 8)) return nullptr;
    if (d.compare(1, 3, "PNG") == 0) {
        cairo_surface_t* s = cairo_image_surface_create_from_png(path.c_str());
        if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
        cairo_surface_destroy(s);
        return nullptr;
    }
    if (uint8_t(d[0]) != 0xFF || uint8_t(d[1]) != 0xD8) return nullptr;
    d.resize(size);
    if (!f.read(d.data() + 8, size - 8)) return nullptr;
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    cairo_surface_t* s = nullptr;
    auto* buf = reinterpret_cast<const unsigned char*>(d.data());
    if (tj && tj3DecompressHeader(tj, buf, d.size()) == 0) {
        int w = tj3Get(tj, TJPARAM_JPEGWIDTH), h = tj3Get(tj, TJPARAM_JPEGHEIGHT);
        if (min_w > 0) {
            int n = 0;
            tjscalingfactor* f = tj3GetScalingFactors(&n);
            tjscalingfactor best{1, 1};
            for (int i = 0; i < n; i++)
                if (TJSCALED(w, f[i]) >= min_w && TJSCALED(w, f[i]) < TJSCALED(w, best)) best = f[i];
            tj3SetScalingFactor(tj, best);
            w = TJSCALED(w, best);
            h = TJSCALED(h, best);
        }
        s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        cairo_surface_flush(s);
        if (tj3Decompress8(tj, buf, d.size(), cairo_image_surface_get_data(s), cairo_image_surface_get_stride(s), TJPF_BGRA) != 0) {
            cairo_surface_destroy(s);
            s = nullptr;
        } else cairo_surface_mark_dirty(s);
    }
    tj3Destroy(tj);
    return s;
}

// Scale src to cover a w×h rectangle, cropping the overflow. Takes ownership of src.
inline cairo_surface_t* to_cover(cairo_surface_t* src, int w, int h) {
    if (!src) return nullptr;
    int sw = cairo_image_surface_get_width(src), sh = cairo_image_surface_get_height(src);
    cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t* cr = cairo_create(out);
    double k = std::max(double(w) / sw, double(h) / sh);
    cairo_translate(cr, (w - sw * k) / 2, (h - sh * k) / 2);
    cairo_scale(cr, k, k);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(src);
    return out;
}

// Scale src into a size×size square: cover crops the overflow, otherwise it fits inside. Takes ownership of src.
inline cairo_surface_t* to_square(cairo_surface_t* src, int size, bool cover) {
    if (!src) return nullptr;
    int w = cairo_image_surface_get_width(src), h = cairo_image_surface_get_height(src);
    cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    cairo_t* cr = cairo_create(out);
    double k = cover ? double(size) / std::min(w, h) : double(size) / std::max(w, h);
    cairo_translate(cr, (size - w * k) / 2, (size - h * k) / 2);
    cairo_scale(cr, k, k);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(src);
    return out;
}
