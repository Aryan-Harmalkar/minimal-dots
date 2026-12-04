// load_image refuses what is not a small regular file, so an icon path can't make a program read forever.
#include "image.hpp"
#include "xdg.hpp"
#include <cassert>
#include <cstdio>

int main() {
    assert(!load_image("/dev/zero"));
    assert(!load_image("/nonexistent.png"));
    assert(!load_image("/"));
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 3, 2);
    std::string p = runtime_dir() + "/image_test.png";
    cairo_surface_write_to_png(s, p.c_str());
    cairo_surface_destroy(s);
    s = load_image(p);
    assert(s && cairo_image_surface_get_width(s) == 3);
    cairo_surface_destroy(s);
    std::filesystem::remove(p);
    puts("image selftest ok");
}
