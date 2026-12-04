// The theme's font for pango layouts: family, text size and weight from theme.conf, for every niri-dots program.
#pragma once
#include <pango/pangocairo.h>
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
