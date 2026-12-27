// Shared look for every niri-dots program, loaded from $XDG_CONFIG_HOME/niri-dots/theme.conf
// (written by nsettings, hand edits welcome). Built-in values below are the defaults when the file is missing.
#pragma once
#include <cairo.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include "xdg.hpp"
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstring>

struct Palette {
    uint32_t surface = 0x1a1a1d, border = 0x2a2a2e, text = 0xd4d4d8,
             muted = 0x5a5a60, accent = 0x7aa2f7, warn = 0xf7768e;
    uint32_t background = 0x0e0e10;  // niri's backdrop, settings sidebar
};
inline Palette pal;
inline const Palette dark_palette{};
inline const Palette light_palette{0xf5f5f7, 0xd9d9de, 0x1d1d1f, 0x86868b, 0x2f6fde, 0xd93a4a, 0xe8e8ed};

// One display as niri should configure it; empty / 0 fields leave niri's own choice.
struct OutputPref {
    std::string mode;      // "1920x1080@144.003"
    double scale = 0;
    bool vrr = false;      // false keeps niri's "on-demand" (only for windows that ask)
    bool enabled = true;
    std::string position;  // "x,y" in logical pixels
};

struct Theme {
    std::string mode = "dark";             // dark | light (sets the palette; accent stays yours)
    std::string font = "JetBrainsMono Nerd Font Propo";
    double font_scale = 1.0;               // text size on top of `scale`
    std::string font_weight = "regular";   // light | regular | medium | bold
    double scale = 1.0;                    // every size in every program
    std::map<std::string, double> scales;  // per program, on top of `scale`
    std::string bar_style = "fixed";       // fixed | floating | minimal
    std::map<std::string, bool> bar_show;  // bar items; missing = shown
    int idle_lock_min = 5;                 // lock after this many idle minutes, 0 = never
    int idle_screen_off_min = 10;          // turn the displays off after this many idle minutes, 0 = never
    bool lock_on_sleep = true;
    std::string lock_wallpaper;            // still image for nlock and the login screen; empty = the desktop's
    std::string scene_image;               // picture under the rain / petals scenes; empty = the last still wallpaper
    bool accent_auto = false;              // nwall sets the accent from each wallpaper
    std::vector<std::string> wall_fx;      // wallpaper transitions picked from at random; empty = all
    bool wall_fx_none = false;             // the user switched every transition off: change instantly
    int wall_fx_ms = 700;                  // transition length
    int slideshow_min = 0;                 // a new still wallpaper every this many minutes; 0 = off (nwall)
    std::string picker = "grid";           // Mod+T's look: grid | strip | fan
    // battery saver: 0 off, 1 medium, 2 max (nbar applies it; your own settings are never rewritten)
    int saver = 0;
    std::map<std::string, bool> saver_on;     // saver actions, switched in Settings; missing = on
    int saver_dim = 30, saver_cap = 30;       // medium: brightness this % lower; max: at most this %
    int saver_idle_medium = 2, saver_idle_max = 1;  // screen off after at most this many minutes
    std::vector<std::string> saver_keep;      // background apps max never pauses (tray titles)
    // break reminders (nbar): every break_every minutes of screen time, a break_len-second break
    bool break_on = false, break_sound = true;
    int break_every = 30, break_len = 60;
    int break_wait = 2, break_waits = 2;      // "Wait" delays the break this many minutes, at most this often
    std::map<std::string, int> app_limits;    // Digital wellbeing: app -> minutes a day before nbar's alert
    std::vector<std::string> tray_hidden = {"nm-applet"};  // background apps (item Ids) left out of the bar; they keep running
    bool windows_max = true;                  // new windows open maximized (niri include)
    bool disk_health_alert = true, disk_write_alert = true;  // nbar: drive problems, heavy writing
    int disk_write_gb = 2;                    // heavy writing: this much in 10 minutes
    bool timer_sound = true;                  // the timer rings when a countdown ends
    int timer_presets[6] = {5, 15, 25, 45, 60, 120};  // the countdown's one-click lengths, minutes
    int timer_step = 5, timer_default = 25;   // its − / + step and the length it starts with, minutes
    int notify_timeout = 5;                   // notification popups stay this many seconds (when the app leaves it to us)
    int clip_history = 50;                    // clipboard history: this many copies kept
    bool shot_audio = true;                   // screen recordings take the sound you hear
    bool clock_24h = true, clock_seconds = false;  // the bar's clock
    int week_start = 1;                       // calendar weeks start on: 0 Sunday, 1 Monday
    int corner_delay = 200;                   // ms the pointer rests in the hot corner before the side panel opens
    int edge_window = 1200;                   // ms: two pushes into the left edge within this open the tools panel
    // the bar's now-playing popup (nbar)
    std::string music_style = "compact";      // compact | cover | ambient (the cover blurred behind it)
    std::string music_colours = "theme";      // theme | art: its accent from the cover's strongest colour
    std::string music_motion = "full";        // full | subtle | off
    bool music_smooth = true;                 // the progress bar moves every frame while the popup is open
    std::map<std::string, bool> music_show;   // music.show.*; missing = the default in music_shows()
    // live (video) wallpaper, played by nlive
    bool live_enabled = true;
    std::string live_pause = "maximized";  // never | maximized | any: pause while a window covers the screen / any is open
    bool live_pause_battery = true;
    std::string live_scaling = "fill";     // fill | fit | stretch
    bool live_hwdec = true;                // decode on the GPU
    std::string game_profile = "performance";  // game mode (nbar)
    bool game_dnd = true, game_hide_bar = true, game_pause_idle = true;
    bool app_lock_password = false;        // require login password (PAM) to unlock an app (Mod+K)
    // external device security gate (usbguard + nlock PAM unlock prompt)
    bool device_gate = true;
    std::string device_gate_mode = "all";  // storage | suspicious | all
    bool device_gate_strict_hid = false;
    int device_gate_timeout = 45;          // seconds before prompt auto-rejects
    bool device_gate_mmc = true;           // also gate PCIe SD/MMC card readers when enabled
    bool bat_warnings = true;              // low-battery notifications and on-screen warning (nbar)
    int bat_suspend = 3;                   // suspend at this % while discharging, 0 = never
    // game overlay (Mod+O, drawn by nbar): where, how see-through, column or row, which items
    std::string ov_pos = "top-left";       // top-left | top-right | bottom-left | bottom-right | top | custom
    int ov_x = 2, ov_y = 2;                // custom position, % of the free space
    int ov_opacity = 70;                   // background, %
    int ov_alpha = 100;                    // the whole overlay (text too), %
    int ov_size = 100;                     // text and spacing, %
    std::string ov_style = "minimal";      // minimal | pills | outline | shadow | bars
    std::string ov_border = "none";        // none | subtle | accent
    int ov_border_w = 1, ov_corner = 10;   // border width, corner radius (px)
    bool ov_row = false;
    std::map<std::string, bool> ov_show;   // missing = shown, except those listed off in overlay_default_off
    bool wb_report = true;                 // digital wellbeing: a weekly summary notification
    bool kbd_accent = false;               // keyboard light follows the accent colour (nbar applies it)
    bool panel_corner = true;              // side panel opens from the top-right hot corner (nbar)
    int panel_width = 25;                  // side panel width, % of the screen
    bool tools_edge = true;                // pushing the mouse into the left edge twice opens the tools panel (nbar)
    std::map<std::string, bool> tools_show;  // tools panel rows; missing = shown
    int compress_quality = 1;              // ncopy compress starts on: 0 lossless, 1 visually lossless, 2 small
    int panel_notifs = 3;                  // notifications shown in the side panel
    std::map<std::string, bool> panel_show;  // side panel tiles and sections; missing = shown
    std::map<std::string, OutputPref> outputs;  // by connector name
};
inline Theme theme;

// Wallpaper transitions by key (nwall draws them in this order, nsettings lists them).
inline const char* wall_transitions[] = {"fade", "slide-left", "slide-right", "slide-up", "slide-down", "circle", "zoom-in",
                                         "blinds", "blinds-h", "wipe-right", "wipe-down", "doors", "diamond", "clock",
                                         "checker", "dissolve", "zoom-out", "cover-left", "cover-up", "dust", "tilt", "slices", "reveal"};
inline constexpr int WALL_FX_COUNT = sizeof(wall_transitions) / sizeof(*wall_transitions);
inline bool wall_fx_on(const std::string& k) {
    return !theme.wall_fx_none && (theme.wall_fx.empty() || std::find(theme.wall_fx.begin(), theme.wall_fx.end(), k) != theme.wall_fx.end());
}

inline const char* bar_modules[] = {"workspaces", "music", "clock", "speed", "data", "sysmon", "volume", "brightness",
                                    "network", "bluetooth", "tray", "timer", "notifications", "screentime", "game", "power", "battery"};
// side panel: tiles first (PANEL_TILES of them), then sections
inline const char* panel_items[] = {"wifi", "bluetooth", "sound", "dnd", "privacy", "power", "saver", "awake", "breaks", "timer", "game",
                                    "screentime", "system", "disk", "calendar", "network", "sliders", "media", "notifications", "stats"};
inline constexpr int PANEL_ITEMS = sizeof(panel_items) / sizeof(*panel_items), PANEL_TILES = 15;
inline bool panel_shows(const std::string& m) { auto it = theme.panel_show.find(m); return it == theme.panel_show.end() || it->second; }
// battery saver actions: medium's run in both levels, max's only in max (Settings > Battery switches each one)
inline const char* saver_medium_actions[] = {"profile", "refresh", "dim", "keyboard", "wallpaper", "apps", "bar", "overlay", "idle"};
inline const char* saver_max_actions[] = {"nowall", "animations", "cap", "wifi", "bluetooth", "pause", "minibar"};
inline constexpr int SAVER_MEDIUM = sizeof(saver_medium_actions) / sizeof(*saver_medium_actions);
inline constexpr int SAVER_MAX = sizeof(saver_max_actions) / sizeof(*saver_max_actions);
inline const char* saver_levels[] = {"off", "medium", "max"};
inline bool saver_skips(const std::string& action) { auto it = theme.saver_on.find(action); return it != theme.saver_on.end() && !it->second; }
// True while the saver's level includes `action` and it isn't switched off.
inline bool saver_does(const std::string& action) {
    if (theme.saver <= 0 || saver_skips(action)) return false;
    for (auto a : saver_medium_actions) if (action == a) return true;
    for (auto a : saver_max_actions) if (action == a) return theme.saver >= 2;
    return false;
}
// tools panel (left edge), in its order: screenshot region / screen / window, record full / area, transfer, compress
inline const char* tools_items[] = {"region", "screen", "window", "record_full", "record_area", "transfer", "compress"};
inline constexpr int TOOLS_ITEMS = sizeof(tools_items) / sizeof(*tools_items);
inline bool tools_shows(const std::string& m) { auto it = theme.tools_show.find(m); return it == theme.tools_show.end() || it->second; }
inline const char* music_items[] = {"album", "shuffle", "player", "volume", "bars"};
inline constexpr int MUSIC_ITEMS = sizeof(music_items) / sizeof(*music_items);
inline bool music_shows(const std::string& m) {  // all shown by default but the volume row
    auto it = theme.music_show.find(m);
    return it == theme.music_show.end() ? m != "volume" : it->second;
}

inline const char* overlay_items[] = {"cpu", "gpu", "dgpu", "fans", "ram", "battery", "clock", "net", "fps"};
inline constexpr int OVERLAY_ITEMS = sizeof(overlay_items) / sizeof(*overlay_items);
inline bool overlay_shows(const std::string& m) {
    auto it = theme.ov_show.find(m);
    return it != theme.ov_show.end() ? it->second : m != "net" && m != "battery" && m != "fps";  // the rest are on by default
}

inline bool bar_shows(const std::string& m) { auto it = theme.bar_show.find(m); return it == theme.bar_show.end() || it->second; }

inline void apply_mode(const std::string& m) {  // swaps every colour except the accent
    uint32_t accent = pal.accent;
    pal = m == "light" ? light_palette : dark_palette;
    pal.accent = accent;
    theme.mode = m == "light" ? "light" : "dark";
}

// Programs that read a per-program scale ("scale.<name>" in the file).
inline const char* theme_programs[] = {"bar", "notify", "launcher", "clipboard", "wallpaper", "lock", "power", "screenshot", "settings"};
constexpr double scale_min = 0.5, scale_max = 3.0;

inline std::string theme_path() { return config_home() + "/niri-dots/theme.conf"; }

inline std::string hex_colour(uint32_t c) {
    char b[8];
    snprintf(b, sizeof b, "#%06x", c & 0xffffff);
    return b;
}

inline bool parse_colour(const std::string& s, uint32_t& out) {
    if (s.size() != 7 || s[0] != '#') return false;
    char* end;
    unsigned long v = strtoul(s.c_str() + 1, &end, 16);
    if (*end) return false;
    out = v;
    return true;
}

inline std::pair<uint32_t*, const char*> palette_keys[] = {
    {&pal.surface, "surface"}, {&pal.border, "border"}, {&pal.text, "text"}, {&pal.muted, "muted"},
    {&pal.accent, "accent"}, {&pal.warn, "warn"}, {&pal.background, "background"}};

// Reads theme.conf over the built-in defaults; unknown keys and bad values are ignored.
inline void load_theme() {
    pal = Palette{};
    theme = Theme{};
    {  // the mode picks the base palette; colour keys in the file override it
        std::ifstream m(theme_path());
        for (std::string line; std::getline(m, line);)
            if (line.rfind("mode", 0) == 0 && line.find("light") != std::string::npos) pal = light_palette;
    }
    std::ifstream f(theme_path());
    for (std::string line; std::getline(f, line);) {
        line = line.substr(0, line.find('#') == 0 ? 0 : line.size());
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string s) {
            s.erase(0, s.find_first_not_of(" \t"));
            s.erase(s.find_last_not_of(" \t\r") + 1);
            return s;
        };
        std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        bool path = k == "lock.wallpaper" || k == "scene.image";  // a file name may contain " #": keep it when it exists
        if ((v == "#" || v.rfind("# ", 0) == 0) && !(path && std::filesystem::exists(v))) v.clear();  // an empty value, then a comment (colours are "#rrggbb")
        else if (size_t c = v.find(" #"); c != std::string::npos && !(path && std::filesystem::exists(v)))
            v = trim(v.substr(0, c));  // trailing comment
        auto yes = [](const std::string& x) { return x == "true" || x == "yes" || x == "1" || x == "on"; };
        if (k == "font" && !v.empty()) theme.font = v;
        else if (k == "mode") theme.mode = v == "light" ? "light" : "dark";
        else if (k == "font.scale") theme.font_scale = std::clamp(atof(v.c_str()), scale_min, scale_max);
        else if (k == "font.weight") theme.font_weight = v;
        else if (k == "accent.auto") theme.accent_auto = yes(v);
        else if (k == "wallpaper.transitions") {
            theme.wall_fx.clear();
            theme.wall_fx_none = v == "none";
            std::istringstream l(v);
            for (std::string t; std::getline(l, t, ',');) {
                t.erase(0, t.find_first_not_of(' '));
                t.erase(t.find_last_not_of(' ') + 1);
                if (t != "all" && t != "none" && !t.empty()) theme.wall_fx.push_back(t);
            }
        }
        else if (k == "wallpaper.transition_ms") theme.wall_fx_ms = std::clamp(atoi(v.c_str()), 100, 3000);
        else if (k == "wallpaper.slideshow") theme.slideshow_min = std::clamp(atoi(v.c_str()), 0, 24 * 60);
        else if (k == "wallpaper.picker") theme.picker = v == "strip" || v == "fan" ? v : "grid";
        else if (k == "saver.level") theme.saver = v == "max" ? 2 : v == "medium" ? 1 : 0;
        else if (k == "break.on") theme.break_on = yes(v);
        else if (k == "break.every") theme.break_every = std::clamp(atoi(v.c_str()), 5, 240);
        else if (k == "break.length") theme.break_len = std::clamp(atoi(v.c_str()), 10, 3600);
        else if (k == "break.wait") theme.break_wait = std::clamp(atoi(v.c_str()), 1, 15);
        else if (k == "break.waits") theme.break_waits = std::clamp(atoi(v.c_str()), 0, 5);
        else if (k == "break.sound") theme.break_sound = yes(v);
        else if (k == "tray.hidden") {
            theme.tray_hidden.clear();
            std::istringstream l(v);
            for (std::string t; std::getline(l, t, ',');) if (!t.empty()) theme.tray_hidden.push_back(t);
        }
        else if (k == "windows.open_maximized") theme.windows_max = yes(v);
        else if (k == "disk.health_alert") theme.disk_health_alert = yes(v);
        else if (k == "disk.write_alert") theme.disk_write_alert = yes(v);
        else if (k == "disk.write_gb") theme.disk_write_gb = std::clamp(atoi(v.c_str()), 1, 50);
        else if (k == "timer.sound") theme.timer_sound = yes(v);
        else if (k == "timer.presets") {
            std::istringstream l(v);
            int i = 0;
            for (std::string t; i < 6 && std::getline(l, t, ',');) if (int m = atoi(t.c_str()); m > 0) theme.timer_presets[i++] = std::min(m, 600);
        }
        else if (k == "timer.step") theme.timer_step = std::clamp(atoi(v.c_str()), 1, 60);
        else if (k == "timer.default") theme.timer_default = std::clamp(atoi(v.c_str()), 1, 600);
        else if (k == "notify.timeout") theme.notify_timeout = std::clamp(atoi(v.c_str()), 1, 60);
        else if (k == "clipboard.history") theme.clip_history = std::clamp(atoi(v.c_str()), 5, 500);
        else if (k == "shot.record_audio") theme.shot_audio = yes(v);
        else if (k == "clock.24h") theme.clock_24h = yes(v);
        else if (k == "clock.seconds") theme.clock_seconds = yes(v);
        else if (k == "calendar.week_start") theme.week_start = v == "sunday" || v == "0" ? 0 : 1;
        else if (k == "panel.corner_delay") theme.corner_delay = std::clamp(atoi(v.c_str()), 0, 2000);
        else if (k == "tools.edge_window") theme.edge_window = std::clamp(atoi(v.c_str()), 300, 5000);
        else if (k == "music.style") theme.music_style = v == "cover" || v == "ambient" ? v : "compact";
        else if (k == "music.colours") theme.music_colours = v == "art" ? "art" : "theme";
        else if (k == "music.motion") theme.music_motion = v == "subtle" || v == "off" ? v : "full";
        else if (k == "music.smooth") theme.music_smooth = yes(v);
        else if (k.rfind("music.show.", 0) == 0) theme.music_show[k.substr(11)] = yes(v);
        else if (k.rfind("limit.", 0) == 0) { if (int m = std::clamp(atoi(v.c_str()), 0, 1440)) theme.app_limits[k.substr(6)] = m; }
        else if (k.rfind("saver.do.", 0) == 0) theme.saver_on[k.substr(9)] = yes(v);
        else if (k == "saver.dim") theme.saver_dim = std::clamp(atoi(v.c_str()), 0, 90);
        else if (k == "saver.cap") theme.saver_cap = std::clamp(atoi(v.c_str()), 5, 100);
        else if (k == "saver.idle_medium") theme.saver_idle_medium = std::clamp(atoi(v.c_str()), 1, 60);
        else if (k == "saver.idle_max") theme.saver_idle_max = std::clamp(atoi(v.c_str()), 1, 60);
        else if (k == "saver.keep") {
            theme.saver_keep.clear();
            std::istringstream l(v);
            for (std::string t; std::getline(l, t, ',');) if (!t.empty()) theme.saver_keep.push_back(t);
        }
        else if (k == "live.enabled") theme.live_enabled = yes(v);
        else if (k == "live.pause") theme.live_pause = v;
        else if (k == "live.pause_on_battery") theme.live_pause_battery = yes(v);
        else if (k == "live.scaling") theme.live_scaling = v;
        else if (k == "live.hwdec") theme.live_hwdec = yes(v);
        else if (k == "game.profile") theme.game_profile = v;
        else if (k == "game.dnd") theme.game_dnd = yes(v);
        else if (k == "game.hide_bar") theme.game_hide_bar = yes(v);
        else if (k == "game.pause_idle") theme.game_pause_idle = yes(v);
        else if (k == "app_lock.password") theme.app_lock_password = yes(v);
        else if (k == "device_gate.enabled") theme.device_gate = yes(v);
        else if (k == "device_gate.mode") theme.device_gate_mode = (v == "storage" || v == "all") ? v : "suspicious";
        else if (k == "device_gate.strict_hid") theme.device_gate_strict_hid = yes(v);
        else if (k == "device_gate.timeout") theme.device_gate_timeout = std::clamp(atoi(v.c_str()), 15, 120);
        else if (k == "device_gate.sd_cards") theme.device_gate_mmc = yes(v);
        else if (k == "battery.warnings") theme.bat_warnings = yes(v);
        else if (k == "panel.hot_corner") theme.panel_corner = yes(v);
        else if (k == "tools.left_edge") theme.tools_edge = yes(v);
        else if (k.rfind("tools.show.", 0) == 0) theme.tools_show[k.substr(11)] = yes(v);
        else if (k == "compress.quality") theme.compress_quality = std::clamp(atoi(v.c_str()), 0, 2);
        else if (k == "wellbeing.weekly_report") theme.wb_report = yes(v);
        else if (k == "overlay.position") theme.ov_pos = v;
        else if (k == "overlay.x") theme.ov_x = std::clamp(atoi(v.c_str()), 0, 100);
        else if (k == "overlay.y") theme.ov_y = std::clamp(atoi(v.c_str()), 0, 100);
        else if (k == "overlay.opacity") theme.ov_opacity = std::clamp(atoi(v.c_str()), 0, 100);
        else if (k == "overlay.layout") theme.ov_row = v == "row";
        else if (k == "overlay.alpha") theme.ov_alpha = std::clamp(atoi(v.c_str()), 10, 100);
        else if (k == "overlay.size") theme.ov_size = std::clamp(atoi(v.c_str()), 60, 200);
        else if (k == "overlay.style") theme.ov_style = v;
        else if (k == "overlay.border") theme.ov_border = v;
        else if (k == "overlay.border_width") theme.ov_border_w = std::clamp(atoi(v.c_str()), 1, 6);
        else if (k == "overlay.corner") theme.ov_corner = std::clamp(atoi(v.c_str()), 0, 30);
        else if (k.rfind("overlay.show.", 0) == 0) theme.ov_show[k.substr(13)] = yes(v);
        else if (k == "keyboard.follow_accent") theme.kbd_accent = yes(v);
        else if (k == "panel.width_percent") theme.panel_width = std::clamp(atoi(v.c_str()), 15, 50);
        else if (k == "panel.notifications") theme.panel_notifs = std::clamp(atoi(v.c_str()), 1, 6);
        else if (k.rfind("panel.show.", 0) == 0) theme.panel_show[k.substr(11)] = yes(v);
        else if (k == "battery.suspend_percent") theme.bat_suspend = std::clamp(atoi(v.c_str()), 0, 50);
        else if (k == "bar.style") theme.bar_style = v;
        else if (k.rfind("bar.show.", 0) == 0) theme.bar_show[k.substr(9)] = yes(v);
        else if (k == "idle.lock_minutes") theme.idle_lock_min = std::max(0, atoi(v.c_str()));
        else if (k == "idle.lock_on_sleep") theme.lock_on_sleep = yes(v);
        else if (k == "lock.wallpaper") theme.lock_wallpaper = v;
        else if (k == "scene.image") theme.scene_image = v;
        else if (k == "idle.screen_off_minutes") theme.idle_screen_off_min = std::max(0, atoi(v.c_str()));
        else if (k.rfind("output.", 0) == 0 && k.rfind('.') > 7) {  // output.<name>.<field>; names may contain dots
            std::string name = k.substr(7, k.rfind('.') - 7), field = k.substr(k.rfind('.') + 1);
            OutputPref& o = theme.outputs[name];
            if (field == "mode") o.mode = v;
            else if (field == "scale") o.scale = std::clamp(atof(v.c_str()), 0.0, scale_max);
            else if (field == "vrr") o.vrr = yes(v);
            else if (field == "enabled") o.enabled = yes(v);
            else if (field == "position") o.position = v;
        }
        else if (k == "scale") theme.scale = std::clamp(atof(v.c_str()), scale_min, scale_max);
        else if (k.rfind("scale.", 0) == 0) theme.scales[k.substr(6)] = std::clamp(atof(v.c_str()), scale_min, scale_max);
        else for (auto& [field, name] : palette_keys) if (k == name) parse_colour(v, *field);
    }
}

// The lock screen's image: lock.wallpaper while that file exists, else the still nwall shows on the desktop.
inline std::string lock_wallpaper_path() {
    if (!theme.lock_wallpaper.empty() && std::filesystem::is_regular_file(theme.lock_wallpaper)) return theme.lock_wallpaper;
    std::string p;
    std::ifstream f(state_home() + "/nwall/current");
    std::getline(f, p);
    return p;
}

// The picture interactive wallpapers draw over: scene.image while that file exists, else the last still wallpaper
// nwall showed (its "static" state file), else none.
inline std::string scene_image_path() {
    if (!theme.scene_image.empty() && std::filesystem::is_regular_file(theme.scene_image)) return theme.scene_image;
    std::string p;
    std::ifstream f(state_home() + "/nwall/static");
    std::getline(f, p);
    return std::filesystem::is_regular_file(p) ? p : "";
}

inline double ui_scale(const std::string& program) {
    auto it = theme.scales.find(program);
    return std::clamp(theme.scale * (it == theme.scales.end() ? 1.0 : it->second), scale_min, scale_max);
}

// Writes the whole file (atomically) from the current values.
inline bool save_theme() {
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(2);
    o << "# niri-dots theme. The settings panel (Mod+Comma) writes this file; hand edits are fine too.\n"
      << "# Running programs pick changes up live, the others when they next open.\n\n"
      << "mode = " << theme.mode << "   # dark | light\n"
      << "font = " << theme.font << "\n"
      << "font.scale = " << theme.font_scale << "   # text size\n"
      << "font.weight = " << theme.font_weight << "   # light | regular | medium | bold\n"
      << "accent.auto = " << (theme.accent_auto ? "true" : "false") << "   # accent follows the wallpaper (nwall)\n\n"
      << "scale = " << theme.scale << "   # every program\n";
    for (auto p : theme_programs) {
        auto it = theme.scales.find(p);
        o << "scale." << p << " = " << (it == theme.scales.end() ? 1.0 : it->second) << "\n";
    }
    o << "\nbar.style = " << theme.bar_style << "   # fixed | floating | minimal\n";
    for (auto m : bar_modules) o << "bar.show." << m << " = " << (bar_shows(m) ? "true" : "false") << "\n";
    o << "\nidle.lock_minutes = " << theme.idle_lock_min << "   # 0 = never\n"
      << "idle.lock_on_sleep = " << (theme.lock_on_sleep ? "true" : "false") << "\n"
      << "idle.screen_off_minutes = " << theme.idle_screen_off_min << "   # 0 = never\n"
      << "lock.wallpaper = " << theme.lock_wallpaper << "\n"
      << "# picture under the rain / petals wallpapers; empty = last still wallpaper\n"
      << "scene.image = " << theme.scene_image << "\n\n";
    o << "wallpaper.transitions = ";
    if (theme.wall_fx_none) o << "none";
    else if (theme.wall_fx.empty()) o << "all";
    else for (size_t i = 0; i < theme.wall_fx.size(); i++) o << (i ? "," : "") << theme.wall_fx[i];
    o << "   # all | none | comma list\n"
      << "wallpaper.transition_ms = " << theme.wall_fx_ms << "\n"
      << "wallpaper.slideshow = " << theme.slideshow_min << "   # minutes between still wallpapers, 0 = off\n"
      << "wallpaper.picker = " << theme.picker << "   # Mod+T: grid | strip | fan\n\n"
      << "break.on = " << (theme.break_on ? "true" : "false") << "   # break reminders\n"
      << "break.every = " << theme.break_every << "   # minutes of screen time between breaks\n"
      << "break.length = " << theme.break_len << "   # seconds\n"
      << "break.wait = " << theme.break_wait << "   # minutes \"Wait\" delays it\n"
      << "break.waits = " << theme.break_waits << "   # times you can wait before the break must start\n"
      << "break.sound = " << (theme.break_sound ? "true" : "false") << "\n"
      << "\n"
      << "saver.level = " << saver_levels[std::clamp(theme.saver, 0, 2)] << "   # battery saver: off | medium | max\n"
      << "saver.dim = " << theme.saver_dim << "   # medium: brightness this % lower\n"
      << "saver.cap = " << theme.saver_cap << "   # max: brightness at most this %\n"
      << "saver.idle_medium = " << theme.saver_idle_medium << "\n"
      << "saver.idle_max = " << theme.saver_idle_max << "   # screen off after at most N minutes\n"
      << "saver.keep = ";
    for (size_t i = 0; i < theme.saver_keep.size(); i++) o << (i ? "," : "") << theme.saver_keep[i];
    o << "   # background apps max never pauses\n";
    for (auto a : saver_medium_actions) o << "saver.do." << a << " = " << (saver_skips(a) ? "false" : "true") << "\n";
    for (auto a : saver_max_actions) o << "saver.do." << a << " = " << (saver_skips(a) ? "false" : "true") << "\n";
    for (auto& [a, m] : theme.app_limits) if (m > 0) o << "limit." << a << " = " << m << "   # minutes a day\n";
    o << "tray.hidden = ";
    for (size_t i = 0; i < theme.tray_hidden.size(); i++) o << (i ? "," : "") << theme.tray_hidden[i];
    o << "   # background apps left out of the bar (item Ids)\n"
      << "windows.open_maximized = " << (theme.windows_max ? "true" : "false") << "\n"
      << "disk.health_alert = " << (theme.disk_health_alert ? "true" : "false") << "\n"
      << "disk.write_alert = " << (theme.disk_write_alert ? "true" : "false") << "\n"
      << "disk.write_gb = " << theme.disk_write_gb << "   # heavy writing: GB in 10 minutes\n"
      << "timer.sound = " << (theme.timer_sound ? "true" : "false") << "\n"
      << "timer.presets = ";
    for (int i = 0; i < 6; i++) o << (i ? "," : "") << theme.timer_presets[i];
    o << "   # minutes, the six one-click lengths\n"
      << "timer.step = " << theme.timer_step << "   # minutes the - / + buttons change\n"
      << "timer.default = " << theme.timer_default << "   # minutes\n"
      << "notify.timeout = " << theme.notify_timeout << "   # seconds a popup stays (unless the app says)\n"
      << "clipboard.history = " << theme.clip_history << "   # copies kept\n"
      << "shot.record_audio = " << (theme.shot_audio ? "true" : "false") << "   # recordings take the sound you hear\n"
      << "clock.24h = " << (theme.clock_24h ? "true" : "false") << "\n"
      << "clock.seconds = " << (theme.clock_seconds ? "true" : "false") << "\n"
      << "calendar.week_start = " << (theme.week_start ? "monday" : "sunday") << "\n"
      << "music.style = " << theme.music_style << "   # now-playing popup: compact | cover | ambient\n"
      << "music.colours = " << theme.music_colours << "   # theme | art (the cover's strongest colour)\n"
      << "music.motion = " << theme.music_motion << "   # full | subtle | off\n"
      << "music.smooth = " << (theme.music_smooth ? "true" : "false") << "   # progress moves every frame while open\n";
    for (auto m : music_items) o << "music.show." << m << " = " << (music_shows(m) ? "true" : "false") << "\n";
    o << "\n"
      << "live.enabled = " << (theme.live_enabled ? "true" : "false") << "\n"
      << "live.pause = " << theme.live_pause << "   # never | maximized | any\n"
      << "live.pause_on_battery = " << (theme.live_pause_battery ? "true" : "false") << "\n"
      << "live.scaling = " << theme.live_scaling << "   # fill | fit | stretch\n"
      << "live.hwdec = " << (theme.live_hwdec ? "true" : "false") << "\n\n"
      << "game.profile = " << theme.game_profile << "   # power-saver | balanced | performance\n"
      << "game.dnd = " << (theme.game_dnd ? "true" : "false") << "\n"
      << "game.hide_bar = " << (theme.game_hide_bar ? "true" : "false") << "\n"
      << "game.pause_idle = " << (theme.game_pause_idle ? "true" : "false") << "\n\n"
      << "app_lock.password = " << (theme.app_lock_password ? "true" : "false") << "   # require your password to unlock an app (Mod+K)\n"
      << "device_gate.enabled = " << (theme.device_gate ? "true" : "false") << "   # ask password before allowing external devices\n"
      << "device_gate.mode = " << theme.device_gate_mode << "   # storage | suspicious | all\n"
      << "device_gate.strict_hid = " << (theme.device_gate_strict_hid ? "true" : "false") << "\n"
      << "device_gate.timeout = " << theme.device_gate_timeout << "   # seconds before prompt rejects\n"
      << "device_gate.sd_cards = " << (theme.device_gate_mmc ? "true" : "false") << "\n\n"
      << "battery.warnings = " << (theme.bat_warnings ? "true" : "false") << "\n"
      << "battery.suspend_percent = " << theme.bat_suspend << "   # 0 = never\n\n"
      << "overlay.position = " << theme.ov_pos << "   # top-left | top-right | bottom-left | bottom-right | top | custom\n"
      << "overlay.x = " << theme.ov_x << "\noverlay.y = " << theme.ov_y << "   # custom position, % of the free space\n"
      << "overlay.opacity = " << theme.ov_opacity << "   # background\noverlay.alpha = " << theme.ov_alpha << "   # everything\n"
      << "overlay.size = " << theme.ov_size << "\noverlay.style = " << theme.ov_style << "   # minimal | pills | outline | shadow | bars\n"
      << "overlay.border = " << theme.ov_border << "   # none | subtle | accent\noverlay.border_width = " << theme.ov_border_w << "\noverlay.corner = " << theme.ov_corner << "\n"
      << "overlay.layout = " << (theme.ov_row ? "row" : "column") << "\n";
    for (auto m : overlay_items) o << "overlay.show." << m << " = " << (overlay_shows(m) ? "true" : "false") << "\n";
    o << "wellbeing.weekly_report = " << (theme.wb_report ? "true" : "false") << "\n"
      << "keyboard.follow_accent = " << (theme.kbd_accent ? "true" : "false") << "\n"
      << "panel.hot_corner = " << (theme.panel_corner ? "true" : "false") << "   # top-right corner opens the side panel\n"
      << "panel.width_percent = " << theme.panel_width << "\n"
      << "tools.left_edge = " << (theme.tools_edge ? "true" : "false") << "   # left edge twice opens the tools panel\n"
      << "panel.corner_delay = " << theme.corner_delay << "   # ms resting in the corner before the panel opens\n"
      << "tools.edge_window = " << theme.edge_window << "   # ms for the two pushes into the left edge\n";
    for (auto m : tools_items) o << "tools.show." << m << " = " << (tools_shows(m) ? "true" : "false") << "\n";
    o << "compress.quality = " << theme.compress_quality << "   # 0 lossless, 1 visually lossless, 2 small\n"
      << "panel.notifications = " << theme.panel_notifs << "\n";
    for (auto m : panel_items) o << "panel.show." << m << " = " << (panel_shows(m) ? "true" : "false") << "\n";
    o << "\n";
    for (auto& [name, op] : theme.outputs) {
        if (!op.mode.empty()) o << "output." << name << ".mode = " << op.mode << "\n";
        if (op.scale > 0) o << "output." << name << ".scale = " << op.scale << "\n";
        o << "output." << name << ".vrr = " << (op.vrr ? "true" : "false") << "\n"
          << "output." << name << ".enabled = " << (op.enabled ? "true" : "false") << "\n";
        if (!op.position.empty()) o << "output." << name << ".position = " << op.position << "\n";
    }
    if (!theme.outputs.empty()) o << "\n";
    for (auto& [field, name] : palette_keys) o << name << " = " << hex_colour(*field) << "\n";
    std::string path = theme_path(), tmp = path + ".tmp";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    {
        std::ofstream out(tmp);
        out << o.str();
        if (!out) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

// For long-running programs: an inotify fd on the theme folder (editors replace files, so watch the dir).
inline int watch_theme() {
    std::string dir = theme_path().substr(0, theme_path().rfind('/'));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd >= 0) inotify_add_watch(fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE);
    return fd;
}

// Drains the watch; true when theme.conf itself changed.
inline bool theme_changed(int fd) {
    alignas(inotify_event) char buf[4096];
    bool hit = false;
    for (ssize_t n; (n = read(fd, buf, sizeof buf)) > 0;)
        for (char* p = buf; p < buf + n;) {
            auto* e = reinterpret_cast<inotify_event*>(p);
            if (e->len && std::string(e->name) == "theme.conf") hit = true;
            p += sizeof(inotify_event) + e->len;
        }
    return hit;
}

// niri can't read theme.conf, so its colours go into an include next to config.kdl.
inline std::string niri_theme_path() { return config_home() + "/niri/niri-dots-theme.kdl"; }

// *changed tells whether the text differed from the file (an unchanged file isn't rewritten).
inline std::string niri_call(const std::string& json);

// Battery saver: each output's lowest refresh rate of at least 59 Hz at its current size, as niri's mode string.
inline std::map<std::string, std::string> saver_modes() {
    std::map<std::string, std::string> out;
    try {
        nlohmann::json r = nlohmann::json::parse(niri_call("\"Outputs\""), nullptr, false);
        if (!r.is_object() || !r.contains("Ok")) return out;
        for (auto& [name, o] : r["Ok"]["Outputs"].items()) {
            if (!o["current_mode"].is_number()) continue;
            auto& cur = o["modes"][o["current_mode"].get<size_t>()];
            int w = cur["width"], h = cur["height"], best = 0;
            for (auto& m : o["modes"]) {
                int hz = m["refresh_rate"];
                if (m["width"] == w && m["height"] == h && hz >= 59000 && (!best || hz < best)) best = hz;
            }
            char b[48];
            if (best) { snprintf(b, sizeof b, "%dx%d@%.3f", w, h, best / 1000.0); out[name] = b; }
        }
    } catch (const nlohmann::json::exception&) {}  // niri's reply not as expected: no refresh change
    return out;
}

// A screen saved beside the main one (the one at 0,0, aw x ah) keeps its side and its offset along that side, but
// takes its distance from today's sizes (w x h): another monitor on the same port lands right next to it.
inline std::string place_beside(const std::string& saved, int aw, int ah, int w, int h) {
    size_t c = saved.find(',');
    if (c == std::string::npos || aw <= 0 || ah <= 0 || w <= 0 || h <= 0) return saved;
    int x = atoi(saved.c_str()), y = atoi(saved.c_str() + c + 1);
    if (x < 0) x = -w;
    else if (x > 0) x = aw;
    else if (y < 0) y = -h;
    else if (y > 0) y = ah;
    return std::to_string(x) + "," + std::to_string(y);
}

inline bool write_niri_theme(bool* changed = nullptr) {
    std::string path = niri_theme_path(), tmp = path + ".tmp";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ostringstream o;
    {
        o << "// Generated by niri-dots (nbar / nsettings) from " << theme_path() << "; edit that file, not this one.\n"
          << "overview {\n"
          << "    backdrop-color \"" << hex_colour(pal.background) << "\"\n"
          << "}\n";
        if (theme.windows_max) o << "window-rule {\n    open-maximized true\n}\n";  // Settings > Display > Windows
        if (saver_does("animations")) o << "animations {\n    off\n}\n";  // battery saver max
        auto low = saver_does("refresh") ? saver_modes() : std::map<std::string, std::string>{};
        for (auto& [name, mode] : low)  // saver on a screen never set in Display: its own block
            if (!theme.outputs.count(name)) o << "output \"" << name << "\" {\n    mode \"" << mode << "\"\n}\n";
        // the screens connected now: today's logical sizes and modes (settings are kept per port, monitors change)
        nlohmann::json now = nlohmann::json::parse(niri_call("\"Outputs\""), nullptr, false);
        const nlohmann::json* outs = now.is_object() && now.contains("Ok") && now["Ok"].is_object() && now["Ok"].contains("Outputs") ? &now["Ok"]["Outputs"] : nullptr;
        auto size_of = [&](const std::string& n) -> std::pair<int, int> {
            if (!outs || !outs->contains(n) || !(*outs)[n]["logical"].is_object()) return {0, 0};
            auto& lg = (*outs)[n]["logical"];
            return {lg.value("width", 0), lg.value("height", 0)};
        };
        auto has_mode = [&](const std::string& n, const std::string& mode) {  // unknown: keep the saved mode
            if (!outs || !outs->contains(n) || !(*outs)[n]["modes"].is_array()) return true;
            for (auto& m : (*outs)[n]["modes"]) {
                char b[48];
                snprintf(b, sizeof b, "%dx%d@%.3f", m.value("width", 0), m.value("height", 0), m.value("refresh_rate", 0) / 1000.0);
                if (mode == b) return true;
            }
            return false;
        };
        std::pair<int, int> main_size{0, 0};
        for (auto& [name, op] : theme.outputs) if (op.position == "0,0") main_size = size_of(name);
        for (auto& [name, op] : theme.outputs) {  // displays (set in nsettings > Display)
            o << "output \"" << name << "\" {\n";
            if (!op.enabled) o << "    off\n";
            if (low.count(name)) o << "    mode \"" << low[name] << "\"\n";  // battery saver: your mode is kept in theme.conf
            else if (!op.mode.empty() && has_mode(name, op.mode)) o << "    mode \"" << op.mode << "\"\n";  // another monitor: its own
            if (op.scale > 0) o << "    scale " << op.scale << "\n";
            o << "    variable-refresh-rate" << (op.vrr ? "" : " on-demand=true") << "\n";
            auto [w, h] = size_of(name);
            std::string pos = op.position == "0,0" ? op.position : place_beside(op.position, main_size.first, main_size.second, w, h);
            if (size_t c = pos.find(','); c != std::string::npos)
                o << "    position x=" << atoi(pos.c_str()) << " y=" << atoi(pos.c_str() + c + 1) << "\n";
            o << "}\n";
        }
    }
    std::ifstream in(path);
    std::string old((std::istreambuf_iterator<char>(in)), {});
    if (changed) *changed = old != o.str();
    if (old == o.str()) return true;
    {
        std::ofstream f(tmp);
        f << o.str();
        if (!f) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

// A connection to niri's IPC socket, -1 outside niri.
inline int niri_connect() {
    const char* p = getenv("NIRI_SOCKET");
    int fd = p ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
    if (fd < 0) return -1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, p, sizeof a.sun_path - 1);
    if (connect(fd, (sockaddr*)&a, sizeof a) != 0) { close(fd); return -1; }
    return fd;
}

// One request line (JSON) to niri; returns niri's reply line, "" when niri isn't there.
inline std::string niri_call(const std::string& json) {
    int fd = niri_connect();
    if (fd < 0) return "";
    std::string req = json + "\n", reply;
    if (write(fd, req.data(), req.size()) == ssize_t(req.size())) {
        char b[4096];
        for (ssize_t n; reply.find('\n') == std::string::npos && (n = read(fd, b, sizeof b)) > 0;) reply.append(b, n);
    }
    close(fd);
    return reply;
}

inline void niri_request(const std::string& json) { niri_call(json); }  // reply ignored

// The clock's strftime format from theme clock.24h / clock.seconds (seconds only where the clock ticks every second).
inline std::string time_format(bool seconds_ok = true) {
    bool sec = seconds_ok && theme.clock_seconds;
    return theme.clock_24h ? (sec ? "%H:%M:%S" : "%H:%M") : (sec ? "%I:%M:%S %p" : "%I:%M %p");
}

// The screen a new window opens on (niri's focused output), logical size; {0, 0} outside niri.
inline std::pair<int, int> focused_screen() {
    nlohmann::json r = nlohmann::json::parse(niri_call("\"FocusedOutput\""), nullptr, false);
    if (!r.is_object() || !r.contains("Ok") || !r["Ok"].is_object() || !r["Ok"]["FocusedOutput"].is_object()) return {0, 0};
    auto& lg = r["Ok"]["FocusedOutput"]["logical"];
    if (!lg.is_object()) return {0, 0};
    return {lg.value("width", 0), lg.value("height", 0)};
}

// UI scale s, smaller if needed so a w x h window (logical) fits an sw x sh screen with `margin` px free all round.
inline double fit_scale(double s, double w, double h, int sw, int sh, double margin) {
    if (sw <= 0 || sh <= 0 || w <= 0 || h <= 0) return s;  // screen unknown: as it is
    return std::max(0.1, std::min({s, (sw - 2 * margin) / w, (sh - 2 * margin) / h}));
}

// Top margin of a top-anchored window h px tall: the wanted one, less on a short screen, never under `margin`.
inline int fit_top(int want, int h, int sh, int margin) {
    return sh > 0 ? std::max(margin, std::min(want, sh - h - margin)) : want;
}

// Asks niri to re-read its config: it doesn't reliably notice when an include is replaced.
inline void niri_reload() { niri_request("{\"Action\":{\"LoadConfigFile\":{}}}"); }

// niri's include in step with the theme; a reload only when its text changed (each one re-reads niri's whole config).
inline void sync_niri_theme() {
    bool changed = false;
    if (write_niri_theme(&changed) && changed) niri_reload();
}

inline void rgb(cairo_t* cr, uint32_t c) {
    cairo_set_source_rgb(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0);
}

inline void round_rect(cairo_t* cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}
