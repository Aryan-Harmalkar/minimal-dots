// Tests for theme.hpp and night.hpp: make -C common test
#include "night.hpp"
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
    apply_mode("light");
    assert(pal.surface == light_palette.surface && pal.accent == 0xbb9af7);  // accent survives the mode switch
    assert(save_theme());
    load_theme();
    assert(theme.mode == "light" && pal.surface == light_palette.surface && pal.accent == 0xbb9af7);
    assert(theme.outputs["HDMI-A-1"].mode == "2560x1440@59.951" && theme.outputs["HDMI-A-1"].position == "1920,0");
    assert(!bar_shows("data") && bar_shows("clock") && theme.idle_lock_min == 10 && theme.idle_screen_off_min == 3);
    theme.night_enabled = true;
    theme.night_schedule = "hours";
    theme.night_from = 22 * 60 + 30;
    theme.night_to = 6 * 60;
    theme.night_temp = 3500;
    theme.night_lat = 51.51;
    theme.night_lon = -0.13;
    assert(save_theme());
    load_theme();
    assert(theme.night_enabled && theme.night_schedule == "hours" && theme.night_from == 1350 && theme.night_to == 360);
    assert(theme.night_temp == 3500 && std::abs(theme.night_lat - 51.51) < 1e-6 && std::abs(theme.night_lon + 0.13) < 1e-6);
    assert(write_niri_theme());
    std::ifstream n(niri_theme_path()); std::string all((std::istreambuf_iterator<char>(n)), {});
    assert(all.find("#bb9af7") != std::string::npos && all.find("output \"HDMI-A-1\"") != std::string::npos && all.find("position x=1920 y=0") != std::string::npos);
    std::filesystem::remove_all(d);

    // night light schedule, in UTC so the expected times hold anywhere
    setenv("TZ", "UTC", 1);
    tzset();
    auto utc = [](int y, int mo, int day, int h, int mi) { tm t{}; t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = day; t.tm_hour = h; t.tm_min = mi; return timegm(&t); };
    SunTimes s = sun_times(51.5074, -0.1278, utc(2026, 6, 21, 12, 0));  // London midsummer: 03:43 / 20:21 UTC
    assert(!s.polar && std::abs(s.rise - utc(2026, 6, 21, 3, 43)) < 180 && std::abs(s.set - utc(2026, 6, 21, 20, 21)) < 180);
    assert(sun_times(69.65, 18.96, utc(2026, 12, 21, 12, 0)).polar == -1 && sun_times(69.65, 18.96, utc(2026, 6, 21, 12, 0)).polar == 1);  // Tromsø
    double la, lo;
    assert(parse_iso6709("+2232+08822", la, lo) && std::abs(la - 22.5333) < 1e-3 && std::abs(lo - 88.3667) < 1e-3);
    assert(parse_iso6709("+404251-0740023", la, lo) && std::abs(la - 40.7142) < 1e-3 && std::abs(lo + 74.0064) < 1e-3);
    // hours 22:30 to 06:00 (still set above), fading over 30 min
    assert(night_strength(utc(2026, 6, 21, 12, 0), 1800) == 0 && night_strength(utc(2026, 6, 21, 22, 45), 1800) == 0.5);
    assert(night_strength(utc(2026, 6, 22, 2, 0), 1800) == 1 && night_strength(utc(2026, 6, 22, 5, 45), 1800) == 0.5);  // night began yesterday
    theme.night_enabled = false;
    assert(night_strength(utc(2026, 6, 22, 2, 0), 1800) == 0);
    theme.night_enabled = true;
    theme.night_schedule = "always";
    assert(night_strength(utc(2026, 6, 21, 12, 0), 1800) == 1);
    theme.night_schedule = "sun";  // London from the keys, sunset 20:21
    assert(night_strength(utc(2026, 6, 21, 21, 0), 1800) == 1 && night_strength(utc(2026, 6, 21, 12, 0), 1800) == 0);
    assert(night_strength(utc(2026, 6, 21, 20, 36), 1800) > 0.4 && night_strength(utc(2026, 6, 21, 20, 36), 1800) < 0.6);
    puts("theme selftest ok");
}
