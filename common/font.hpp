// The theme's font for pango layouts: family, text size and weight from theme.conf, for every niri-dots program.
#pragma once
#include <pango/pangocairo.h>
#include <algorithm>
#include <initializer_list>
#include <map>
#include <string>
#include "theme.hpp"

// Text made safe for pango markup.
inline std::string esc(const std::string& s) {
    char* e = g_markup_escape_text(s.c_str(), -1);
    std::string r(e);
    g_free(e);
    return r;
}

inline PangoWeight theme_weight(bool bold) {
    if (bold) return PANGO_WEIGHT_BOLD;
    const std::string& w = theme.font_weight;
    return w == "light" ? PANGO_WEIGHT_LIGHT : w == "medium" ? PANGO_WEIGHT_MEDIUM : w == "bold" ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL;
}

// pt is the program's design size; font.scale and the weight setting apply on top.

inline void set_font(PangoLayout* L, double pt, bool bold = false) {
    PangoFontDescription* fd = pango_font_description_from_string(theme.font.c_str());
    pango_font_description_set_size(fd, int(pt * theme.font_scale * PANGO_SCALE));
    pango_font_description_set_weight(fd, theme_weight(bold));
    pango_layout_set_font_description(L, fd);
    pango_font_description_free(fd);
}

inline void set_font_light(PangoLayout* L, double pt) {  // big numbers: the theme's font in a light weight
    set_font(L, pt);
    PangoFontDescription* fd = pango_font_description_copy(pango_layout_get_font_description(L));
    pango_font_description_set_weight(fd, PANGO_WEIGHT_LIGHT);
    pango_layout_set_font_description(L, fd);
    pango_font_description_free(fd);
}

// Height of one line of text at design size pt, measured in the theme's font, size and weight (logical px). Rows and
// boxes that hold text must be at least this tall, or a bigger font / font.scale spills text out of them.
inline int text_h(double pt, bool bold = false) {
    static std::map<std::string, int> cache;
    std::string key = theme.font + "|" + theme.font_weight + "|" + std::to_string(theme.font_scale) + "|" + std::to_string(pt) + (bold ? "b" : "");
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t* cr = cairo_create(s);
    PangoLayout* L = pango_cairo_create_layout(cr);
    set_font(L, pt, bold);
    pango_layout_set_text(L, "Ag\u00c9y\U000f00af", -1);  // tall + deep letters and a Nerd Font icon
    int w, h;
    pango_layout_get_pixel_size(L, &w, &h);
    g_object_unref(L);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    return cache[key] = h;
}

// Layouts are designed for text at 100 %. Above that, the sizes that hold text grow with it, so a bigger font.scale
// makes a window bigger instead of squeezing its text into overlaps.
inline double text_growth() { return std::max(1.0, theme.font_scale); }

// Each size becomes its design value × text_growth(). Call after load_theme(); pass {&cfg.x, design.x} pairs.
inline void grow_sizes(std::initializer_list<std::pair<int*, int>> sizes) {
    double k = text_growth();
    for (auto [v, d] : sizes) *v = int(d * k + 0.5);
}
