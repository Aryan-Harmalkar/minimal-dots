// Tests for theme.hpp: make -C common test
#include "theme.hpp"
#include "battery.hpp"
#include "session.hpp"
#include "wellbeing.hpp"
#include <cassert>
int main() {
    std::string d = runtime_dir() + "/themetest";
    setenv("XDG_CONFIG_HOME", d.c_str(), 1);
    std::filesystem::remove_all(d);
    load_theme();  // no file: defaults
    assert(pal.accent == 0x7aa2f7 && theme.scale == 1.0 && ui_scale("bar") == 1.0);
    assert(theme.music_style == "compact" && theme.music_motion == "full" && theme.music_smooth && !music_shows("volume") && music_shows("player"));
    assert(fit_scale(1.2, 860, 600, 1920, 1080, 24) == 1.2);                    // room enough: unchanged
    assert(std::abs(fit_scale(1.0, 860, 600, 800, 600, 24) - 752.0 / 860) < 1e-9);    // a narrow screen: width decides
    assert(std::abs(fit_scale(1.2, 860, 700, 1366, 768, 24) - 720.0 / 700) < 1e-9);  // a short screen: height decides
    assert(fit_scale(1.2, 860, 600, 0, 0, 24) == 1.2);                          // outside niri: unchanged
    assert(place_beside("-1920,0", 1920, 1080, 1366, 768) == "-1366,0");    // a smaller monitor on the left port
    assert(place_beside("1920,0", 1920, 1080, 2560, 1440) == "1920,0" && place_beside("0,-1080", 1920, 1080, 2560, 1440) == "0,-1440");
    assert(place_beside("-1920,200", 1920, 1080, 1366, 768) == "-1366,200");  // its offset along the side is kept
    assert(place_beside("-1920,0", 0, 0, 1366, 768) == "-1920,0");            // sizes unknown: as saved
    assert(fit_top(216, 540, 1080, 24) == 216 && fit_top(216, 588, 768, 24) == 156 && fit_top(216, 760, 768, 24) == 24);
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
    theme.lock_wallpaper = "/no/such dir/lock.png";
    std::string art = d + "/art #3.png";  // " #" inside an existing file name is not a comment
    std::ofstream(art) << "x";
    theme.scene_image = art;
    theme.tools_edge = false;
    theme.tools_show["compress"] = false;
    theme.timer_presets[5] = 150; theme.timer_step = 15; theme.timer_default = 90;
    theme.notify_timeout = 8; theme.clip_history = 120; theme.shot_audio = false;
    theme.clock_24h = false; theme.clock_seconds = true; theme.week_start = 0;
    theme.music_style = "ambient"; theme.music_colours = "art"; theme.music_motion = "off"; theme.music_smooth = false;
    theme.music_show["volume"] = true; theme.music_show["bars"] = false;
    theme.corner_delay = 350; theme.edge_window = 900;
    theme.compress_quality = 2;
    theme.idle_screen_off_min = 3;
    theme.accent_auto = true;
    theme.wall_fx = {"fade", "doors"};
    theme.wall_fx_ms = 450;
    theme.slideshow_min = 15;
    theme.saver = 2;
    theme.break_on = true;
    theme.break_every = 45;
    theme.break_len = 120;
    theme.break_wait = 5;
    theme.picker = "fan";
    theme.break_waits = 1;
    theme.app_limits = {{"Minecraft", 120}, {"Kitty", 0}};  // 0 = no limit: not written
    theme.tray_hidden = {"nm-applet", "blueman"};
    theme.windows_max = false;
    theme.disk_write_gb = 5;
    theme.timer_sound = false;
    theme.saver_on["wifi"] = false;
    theme.saver_dim = 40;
    theme.saver_keep = {"Spotify", "Telegram"};
    theme.live_enabled = false;
    theme.live_pause = "any";
    theme.live_scaling = "fit";
    theme.game_profile = "balanced";
    theme.game_hide_bar = false;
    theme.app_lock_password = true;
    theme.device_gate = true;
    theme.device_gate_mode = "all";
    theme.device_gate_strict_hid = true;
    theme.device_gate_timeout = 60;
    theme.device_gate_mmc = false;
    theme.bat_suspend = 0;
    theme.panel_show["media"] = false;
    theme.panel_notifs = 5;
    theme.ov_pos = "custom";
    theme.ov_style = "pills";
    theme.ov_alpha = 60;
    theme.ov_x = 40;
    theme.ov_show["net"] = true;
    theme.ov_show["cpu"] = false;
    apply_mode("light");
    assert(pal.surface == light_palette.surface && pal.accent == 0xbb9af7);  // accent survives the mode switch
    assert(save_theme());
    load_theme();
    assert(theme.mode == "light" && pal.surface == light_palette.surface && pal.accent == 0xbb9af7);
    assert(theme.outputs["HDMI-A-1"].mode == "2560x1440@59.951" && theme.outputs["HDMI-A-1"].position == "1920,0");
    assert(theme.scene_image == art && scene_image_path() == art);
    assert(theme.timer_presets[5] == 150 && theme.timer_presets[0] == 5 && theme.timer_step == 15 && theme.timer_default == 90);
    assert(theme.music_style == "ambient" && theme.music_colours == "art" && theme.music_motion == "off" && !theme.music_smooth);
    assert(music_shows("volume") && !music_shows("bars") && music_shows("album"));
    assert(theme.notify_timeout == 8 && theme.clip_history == 120 && !theme.shot_audio && !theme.clock_24h && theme.clock_seconds);
    assert(theme.week_start == 0 && theme.corner_delay == 350 && theme.edge_window == 900);
    assert(!theme.tools_edge && !tools_shows("compress") && tools_shows("region") && theme.compress_quality == 2 && theme.lock_wallpaper == "/no/such dir/lock.png" && lock_wallpaper_path() != theme.lock_wallpaper);  // missing file: the desktop's
    assert(!bar_shows("data") && bar_shows("clock") && theme.idle_lock_min == 10 && theme.idle_screen_off_min == 3 && theme.accent_auto);
    assert(wall_fx_on("doors") && !wall_fx_on("clock") && theme.wall_fx_ms == 450 && theme.slideshow_min == 15 && theme.saver == 2 && theme.saver_dim == 40 && theme.break_on && theme.break_every == 45 &&
           theme.break_len == 120 && theme.break_wait == 5 && theme.break_waits == 1 && theme.picker == "fan" &&
           theme.app_limits == std::map<std::string, int>{{"Minecraft", 120}} &&
           theme.tray_hidden == std::vector<std::string>{"nm-applet", "blueman"} && !theme.windows_max && theme.disk_write_gb == 5 && !theme.timer_sound &&
           theme.saver_keep.size() == 2 && saver_does("profile") && saver_does("nowall") && !saver_does("wifi") && !theme.live_enabled && theme.live_pause == "any" && theme.live_scaling == "fit" && theme.game_profile == "balanced" && !theme.game_hide_bar && theme.app_lock_password && theme.bat_suspend == 0 &&
           theme.device_gate && theme.device_gate_mode == "all" && theme.device_gate_strict_hid && theme.device_gate_timeout == 60 && !theme.device_gate_mmc);
    assert(!panel_shows("media") && panel_shows("wifi") && theme.panel_notifs == 5);
    assert(theme.ov_pos == "custom" && theme.ov_x == 40 && theme.ov_style == "pills" && theme.ov_alpha == 60 && overlay_shows("net") && !overlay_shows("cpu") && overlay_shows("gpu") && !overlay_shows("battery"));
    theme.wall_fx.clear();
    theme.wall_fx_none = true;
    assert(save_theme());
    load_theme();
    assert(theme.wall_fx_none && !wall_fx_on("fade"));
    theme.wall_fx_none = false;
    assert(save_theme());
    load_theme();
    assert(wall_fx_on("clock") && theme.wall_fx.empty());  // "all"
    theme.saver_keep.clear();  // an empty list is written as "key =   # comment": read back empty, not as the comment
    theme.tray_hidden.clear();
    assert(save_theme());
    load_theme();
    assert(theme.saver_keep.empty() && theme.tray_hidden.empty());
    theme.windows_max = true;
    bool changed = false;
    assert(write_niri_theme(&changed) && changed);
    assert(write_niri_theme(&changed) && !changed);  // same text: no rewrite, so no niri reload
    std::ifstream n(niri_theme_path()); std::string all((std::istreambuf_iterator<char>(n)), {});
    assert(all.find(hex_colour(pal.background)) != std::string::npos && all.find("output \"HDMI-A-1\"") != std::string::npos && all.find("position x=1920 y=0") != std::string::npos);
    assert(all.find("open-maximized true") != std::string::npos);
    setenv("XDG_STATE_HOME", d.c_str(), 1);  // battery health history: one line a day
    BatteryInfo b;
    b.health = 968;
    b.cycles = 3;
    assert(log_health_today(b) && !log_health_today(b));
    auto hl = read_health_log();
    assert(hl.size() == 1 && hl[0].health == 968 && hl[0].cycles == 3 && hl[0].day.size() == 10);
    b.health = -1;
    std::filesystem::remove_all(d);
    assert(!log_health_today(b));  // unknown health: nothing written
    WbWeek wk = wb_week({{{"Firefox", 3600000}, {"Kitty", 600000}}, {{"Firefox", 1800000}, {"Nemo", 60000}}});
    assert(wk.total == 6060000 && wk.avg == 3030000 && wk.apps["Firefox"] == 5400000);
    auto tp = wb_top(wk.apps, 2);
    assert(tp.size() == 2 && tp[0].first == "Firefox" && tp[1].first == "Kitty");
    assert(wb_dur(125 * 60000, "%dh %02dm", "%dm") == "2h 05m" && wb_dur(59999, "%dh %02dm", "%dm") == "0m");
    session_set("dnd", "on");
    session_set("bluetooth", "off");
    session_set("dnd", "off");
    assert(session_get("dnd") == "off" && session_get("bluetooth") == "off" && session_get("missing", "x") == "x");
    std::filesystem::remove_all(d);
    puts("theme selftest ok");
}
