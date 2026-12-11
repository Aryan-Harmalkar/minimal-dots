// Colours picked from pictures: the accent from the wallpaper (nwall) and from album art (nbar's now-playing popup).
#pragma once
#include <cairo.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

// The most present vivid colour: a hue histogram of a sample grid, weighted by saturation x value.
struct AccentPick {
    int hue_bins = 24, samples = 160;          // samples along the longer side
    double min_sat = 0.3, min_val = 0.3;       // greys and near-blacks don't vote
    double sat_lo = 0.45, sat_hi = 0.75;       // the accent's saturation is kept in this range
    double val_dark = 0.95, val_light = 0.62;  // its brightness, so it reads on dark / light surfaces
};

inline void rgb_hsv(double r, double g, double b, double& h, double& s, double& v) {  // r g b in 0..1, h in 0..360
    double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    v = mx;
    s = mx > 0 ? d / mx : 0;
    h = d == 0 ? 0 : mx == r ? 60 * std::fmod((g - b) / d + 6, 6) : mx == g ? 60 * ((b - r) / d + 2) : 60 * ((r - g) / d + 4);
}

inline uint32_t hsv_rgb(double h, double s, double v) {
    double c = v * s, x = c * (1 - std::fabs(std::fmod(h / 60, 2) - 1)), m = v - c, r = 0, g = 0, b = 0;
    int k = int(h / 60) % 6;
    if (k == 0) r = c, g = x; else if (k == 1) r = x, g = c; else if (k == 2) g = c, b = x;
    else if (k == 3) g = x, b = c; else if (k == 4) r = x, b = c; else r = c, b = x;
    auto byte = [m](double t) { return uint32_t(std::lround((t + m) * 255)); };
    return byte(r) << 16 | byte(g) << 8 | byte(b);
}

// The image's most present vivid colour, adjusted to read as an accent in `light` or dark mode; 0 = nothing vivid.
inline uint32_t vivid_accent(cairo_surface_t* img, bool light, const AccentPick& c = {}) {
    cairo_surface_flush(img);
    int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img), stride = cairo_image_surface_get_stride(img);
    const unsigned char* d = cairo_image_surface_get_data(img);
    std::vector<double> wt(c.hue_bins), rs(c.hue_bins), gs(c.hue_bins), bs(c.hue_bins);
    int step = std::max(1, std::max(w, h) / c.samples);
    for (int y = 0; y < h; y += step)
        for (int x = 0; x < w; x += step) {
            uint32_t px;
            memcpy(&px, d + size_t(y) * stride + size_t(x) * 4, 4);
            double r = (px >> 16 & 255) / 255.0, g = (px >> 8 & 255) / 255.0, b = (px & 255) / 255.0, hu, s, v;
            rgb_hsv(r, g, b, hu, s, v);
            if (s < c.min_sat || v < c.min_val) continue;
            int bin = int(hu / 360 * c.hue_bins) % c.hue_bins;
            double k = s * v;
            wt[bin] += k; rs[bin] += r * k; gs[bin] += g * k; bs[bin] += b * k;
        }
    int best = int(std::max_element(wt.begin(), wt.end()) - wt.begin());
    if (wt[best] <= 0) return 0;
    double hu, s, v;
    rgb_hsv(rs[best] / wt[best], gs[best] / wt[best], bs[best] / wt[best], hu, s, v);
    return hsv_rgb(hu, std::clamp(s, c.sat_lo, c.sat_hi), light ? c.val_light : c.val_dark);
}
