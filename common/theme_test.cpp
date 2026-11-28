// Tests for theme.hpp: make -C common test
#include "theme.hpp"
#include <cassert>
int main() {
    std::string d = runtime_dir() + "/themetest";
    setenv("XDG_CONFIG_HOME", d.c_str(), 1);
    std::filesystem::remove_all(d);
    load_theme();  // no file: defaults
    assert(pal.accent == 0x7aa2f7 && theme.scale == 1.0 && ui_scale("bar") == 1.0);
    std::filesystem::create_directories(d + "/niri-dots");
    { std::ofstream f(theme_path()); f << "# comment\naccent = #bb9af7   # purple\nscale = 1.25\nscale.bar = 1.2\nscale.lock = 9\nwarn = nonsense\nfont = Inter\nbar.style = minimal\n"; }
    load_theme();
    assert(pal.accent == 0xbb9af7 && pal.warn == 0xf7768e);  // bad colour keeps the default
    assert(theme.scale == 1.25 && std::abs(ui_scale("bar") - 1.5) < 1e-9 && ui_scale("lock") == scale_max && ui_scale("notify") == 1.25);
    assert(theme.font == "Inter" && theme.bar_style == "minimal");
    assert(save_theme());
    Palette before = pal; Theme tb = theme;
    load_theme();  // round trip
    assert(pal.accent == before.accent && theme.scale == tb.scale && theme.scales["bar"] == tb.scales["bar"] && theme.font == "Inter");
    theme.outputs["HDMI-A-1"] = {"2560x1440@59.951", 1.25, false, true, "1920,0"};
    theme.bar_show["data"] = false;
    theme.idle_lock_min = 10;
    theme.idle_screen_off_min = 3;
    theme.accent_auto = true;
    apply_mode("light");
    assert(pal.surface == light_palette.surface && pal.accent == 0xbb9af7);  // accent survives the mode switch
    assert(save_theme());
    load_theme();
    assert(theme.mode == "light" && pal.surface == light_palette.surface && pal.accent == 0xbb9af7);
    assert(theme.outputs["HDMI-A-1"].mode == "2560x1440@59.951" && theme.outputs["HDMI-A-1"].position == "1920,0");
    assert(!bar_shows("data") && bar_shows("clock") && theme.idle_lock_min == 10 && theme.idle_screen_off_min == 3 && theme.accent_auto);
    assert(write_niri_theme());
    std::ifstream n(niri_theme_path()); std::string all((std::istreambuf_iterator<char>(n)), {});
    assert(all.find(hex_colour(pal.background)) != std::string::npos && all.find("output \"HDMI-A-1\"") != std::string::npos && all.find("position x=1920 y=0") != std::string::npos);
    std::filesystem::remove_all(d);
    puts("theme selftest ok");
}
