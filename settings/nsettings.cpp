// nsettings: the niri-dots settings window (Mod+Comma). Runs only while open.
// Sidebar of categories, cards of options; every change is saved to theme.conf at once and the running
// programs, GTK apps and niri follow it live.
//   nsettings apply   regenerate niri's include from theme.conf and reload niri (used after hand edits)
#include <cairo.h>
#include <gio/gio.h>
#include <pango/pangocairo.h>
#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "shm.hpp"
#include "wheel.hpp"
#include "font.hpp"
#include "image.hpp"
#include "theme.hpp"
#include "hidpi.hpp"
#include "preview.hpp"
#include "battery.hpp"
#include "kbd.hpp"
#include "wellbeing.hpp"
#define NIRI_DOTS_DEVICES_DBUS
#include "devices.hpp"
#define namespace namespace_  // the generated header uses a C++ keyword as a parameter name
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <strings.h>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

extern char** environ;

#ifndef NIRI_DOTS_VERSION
#define NIRI_DOTS_VERSION "unknown"
#endif

using json = nlohmann::json;
namespace fs = std::filesystem;

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
// Pages in sidebar order; GROUP_FIRST below marks where each group starts.
enum Page { APPEARANCE, FONTS, SIZES,
            BAR, MUSIC, PANEL, TOOLS, NOTIFICATIONS, DISPLAY,
            WALLPAPER, LIVE, LOCKSCREEN,
            SCREENTIME, BREAKS, LIMITS, TIMER, GAME, APPLOCK,
            BATTERY, SAVER, IDLE,
            KEYBOARD, CLIPBOARD, SCREENSHOTS, STORAGE, DEVICES, MEMORY, ABOUT, PAGE_COUNT };
constexpr int GROUP_COUNT = 6;
constexpr Page GROUP_FIRST[GROUP_COUNT] = {APPEARANCE, BAR, WALLPAPER, SCREENTIME, BATTERY, KEYBOARD};
constexpr int PROGRAM_COUNT = sizeof(theme_programs) / sizeof(*theme_programs);
constexpr int MODULE_COUNT = sizeof(bar_modules) / sizeof(*bar_modules);

struct Strings {
    std::string title = "Settings";
    std::string pages[PAGE_COUNT] = {"Appearance", "Fonts", "Sizes",
                                     "Bar", "Now playing", "Side panel", "Tools panel", "Notifications", "Displays",
                                     "Wallpaper", "Live wallpaper", "Lock screen",
                                     "Screen time", "Breaks", "App limits", "Timer", "Game mode", "App lock",
                                     "Battery", "Battery saver", "Idle & sleep",
                                     "Keyboard", "Clipboard", "Screenshots", "Storage", "External devices", "Memory", "About"};
    std::string icons[PAGE_COUNT] = {"󰏘", "󰛖", "󰁌",
                                     "󰕮", "󰝚", "󰍜", "󰙅", "󰂚", "󰍹",
                                     "󰸉", "󰕧", "󰌾",
                                     "󱎫", "󰾪", "󰔟", "󰔛", "󰊴", "󰌾",
                                     "󰁹", "󰌪", "󰒲",
                                     "󰌌", "󰅍", "󰹑", "󰋊", "󰕓", "󰍛", "󰋽"};
    std::string groups[GROUP_COUNT] = {"Look", "Desktop", "Wallpaper", "Focus", "Power", "System"};
    // search
    std::string search_hint = "Search settings", search_none = "Nothing matches", search_title = "Search", search_sep = "  ›  ";
    // appearance
    std::string theme_card = "Theme", mode = "Mode", mode_desc = "Also switches GTK apps";
    std::string modes[2] = {"Dark", "Light"};
    std::string accent = "Accent colour", accent_desc = "Highlights and active items";
    std::string panel_card = "Side panel", panel_corner = "Open from the top-right corner", panel_corner_desc = "Or Mod+Shift+C";
    std::string tools_card = "Tools panel", tools_edge = "Open from the left edge", tools_edge_desc = "Push the mouse into the left edge twice";
    std::string corner_delay = "Corner delay", corner_delay_desc = "How long the pointer rests in the corner first";
    std::string edge_window = "Push speed", edge_window_desc = "Both pushes must come within this", ms_int_fmt = "%d ms";
    std::string tools_rows_card = "Tools shown";
    std::string tools_names[TOOLS_ITEMS] = {"Screenshot region", "Screenshot screen", "Screenshot window", "Record full screen",
                                           "Record an area", "Transfer files", "Compress"};
    std::string timer_card = "Timer", timer_sound = "Ring when a countdown ends", timer_sound_desc = "Also shows a card, over fullscreen apps too";
    std::string timer_presets_card = "One-click lengths", preset_fmt = "Preset %d", timer_step = "Step", timer_step_desc = "What − and + change";
    std::string timer_default = "Starts at", timer_default_desc = "Before you pick a preset", min_fmt = "%d min", h_fmt = "%d h", h_min_fmt = "%d h %d min";
    std::string compress_card = "Compress", compress_q = "Starts on", compress_q_desc = "Quality picked when Compress opens";
    std::string compress_qs[3] = {"Lossless", "Visually lossless", "Small"};
    std::string panel_width = "Width", panel_open = "Open now", panel_show = "Show", width_fmt = "%d %%";
    std::string panel_notifs = "Notifications shown", tiles_card = "Tiles", sections_card = "Sections";
    std::string panel_names[PANEL_ITEMS] = {"Wi-Fi", "Bluetooth", "Sound", "Do Not Disturb", "Camera & mic", "Power profile", "Battery saver", "Stay awake",
                                   "Break reminders", "Timer", "Game mode", "Digital wellbeing", "System monitor", "Disk activity", "Calendar", "Network speed & data",
                                   "Volume & brightness", "Now playing", "Notifications", "Battery, CPU, RAM, time"};
    std::string fx_card = "Transitions", fx_speed = "Length", fx_speed_desc = "Each change picks one of the switched-on ones";
    std::string fx_all = "All", fx_none = "None", fx_pick = "Use", ms_fmt = "%.1f s";
    std::string fx_names[WALL_FX_COUNT] = {"Fade", "Slide left", "Slide right", "Slide up", "Slide down", "Circle", "Zoom in", "Blinds",
                                           "Blinds across", "Wipe right", "Wipe down", "Doors", "Diamond", "Clock", "Checker", "Dissolve",
                                           "Zoom out", "Cover left", "Cover up", "Dust", "Tilt away", "Slices", "Subject first"};
    std::string picker = "Picker (Mod+T)", picker_desc = "Grid, a strip of cards, or a fan of slices";
    std::string picker_opts[3] = {"Grid", "Strip", "Fan"}, picker_keys[3] = {"grid", "strip", "fan"};
    std::string game_card = "Game mode", game_profile = "Power profile", game_dnd = "Do Not Disturb", game_dnd_desc = "Silence notifications";
    std::string game_hide = "Hide the bar", game_pause = "Pause idle lock", game_pause_desc = "No lock or screen-off while playing";
    std::string game_toggle = "Game mode now", game_toggle_desc = "Mod+Shift+G, or the 󰊴 bar item", game_switch = "Switch";
    std::string applock_card = "App lock", applock_toggle = "Lock / unlock current app",
                applock_toggle_desc = "Pins focus to the active app on this workspace", applock_key = "Mod+K",
                applock_pw = "Require password to unlock",
                applock_pw_desc = "Uses your login password (same as lock screen)",
                applock_rules_card = "While locked",
                applock_switch = "Switching apps and workspaces is blocked",
                applock_switch_desc = "Other windows, Alt+Tab, Overview and launchers stay disabled",
                applock_close = "Closing the app is blocked",
                applock_close_desc = "Alt+F4 is disabled; closing from inside keeps the screen locked";
    std::string profiles[3] = {"Saver", "Balanced", "Turbo"};
    const char* profile_keys[3] = {"power-saver", "balanced", "performance"};
    std::string limit_card = "Daily app limits", limit_off = "Off";
    std::string break_card = "Break reminders", break_on = "Remind me", break_on_desc = "Shows over fullscreen apps and games";
    std::string break_every = "Every", break_len = "Break length", break_sound = "Sound", break_sound_desc = "Off: the screen flashes twice instead";
    std::string break_wait = "Wait button", break_waits = "Waits allowed", break_wait_opts[3] = {"1 min", "2 min", "5 min"};
    std::string break_waits_opts[4] = {"None", "1", "2", "3"}, break_stats_fmt = "Today: %d taken · %d skipped";
    std::string secs_fmt = "%d s", mins_secs_fmt = "%d min %d s";
    std::string saver_card = "Battery saver", saver_level = "Level", saver_level_desc = "Off puts everything back as it was";
    std::string saver_levels[3] = {"Off", "Medium", "Max"};
    std::string saver_medium_card = "Medium and Max", saver_max_card = "Max also", saver_keep_card = "Max never pauses";
    std::string saver_medium_names[SAVER_MEDIUM] = {"Power saver profile", "60 Hz screen", "Dim the screen", "Keyboard light off",
                                                    "Still wallpaper", "Slow background apps", "Calmer bar", "Game overlay off", "Screen off sooner"};
    std::string saver_max_names[SAVER_MAX] = {"No wallpaper", "No animations", "Brightness limit", "Wi-Fi off if unused",
                                              "Bluetooth off if unused", "Pause background apps", "Minimal bar"};
    std::string saver_dim = "Dim by", saver_cap = "Brightness at most", saver_idle_m = "Screen off after (Medium)",
                saver_idle_x = "Screen off after (Max)";
    std::string saver_keep_none = "No background apps running", saver_keep_desc = "Paused apps get no messages until opened or Max ends";
    std::string bat_card = "Battery", bat_warn = "Low-battery warnings", bat_warn_desc = "At 20 %, 10 % and 5 % while unplugged";
    std::string bat_info = "Battery health", bat_status = "Status", bat_health = "Health", bat_health_fmt = "%d %%",
                bat_cap_fmt = "%.2f of %.2f Ah when new", bat_cycles = "Charge cycles", bat_model = "Model";
    std::string st_charging = "Charging", st_full = "Full", st_held = "Plugged in, held at %d %%", st_plugged = "Plugged in",
                st_discharging = "On battery";
    std::string bat_limit = "Charge limit", bat_limit_desc = "80 % is gentler on the battery";
    std::string bat_once = "Charge to 100 % once", bat_once_desc = "For a trip; the limit comes back after", bat_once_btn = "Charge";
    std::string bat_follow = "Profile follows charger", bat_follow_desc = "asusd switches the power profile on plug / unplug";
    std::string bat_history = "Health history", bat_history_empty = "One point a day from today on", bat_unknown = "–";
    std::string ov_card = "Overlay", ov_now = "Show / hide", ov_now_desc = "Mod+O; shows changes live, for a preview", ov_switch = "Preview";
    std::string ov_where = "Position", ov_x = "Across", ov_y = "Down", ov_opacity = "Background", ov_layout = "Layout", ov_items_card = "Overlay shows";
    std::string ov_spots[6] = {"↖", "↑", "↗", "↙", "↘", "Custom"};
    const char* ov_spot_keys[6] = {"top-left", "top", "top-right", "bottom-left", "bottom-right", "custom"};
    std::string ov_layouts[2] = {"Column", "Row"};
    std::string ov_style = "Style", ov_alpha = "Opacity", ov_alpha_desc = "Text and background together", ov_size = "Size";
    std::string ov_styles[5] = {"Minimal", "Pills", "Outline", "Shadow", "Bars"};
    const char* ov_style_keys[5] = {"minimal", "pills", "outline", "shadow", "bars"};
    std::string ov_pick = "Use", ov_all = "All", ov_none = "None";
    std::string ov_fps_note = "FPS caps at the refresh rate; run a game with nfps for its real FPS";
    std::string ov_border = "Border", ov_border_w = "Border width", ov_corner = "Corners";
    std::string ov_borders[3] = {"None", "Subtle", "Accent"};
    const char* ov_border_keys[3] = {"none", "subtle", "accent"};
    std::string ov_names[OVERLAY_ITEMS] = {"CPU + temp", "iGPU + temp", "NVIDIA GPU + temp", "Fan speeds", "RAM", "Battery", "Clock", "Network speed", "FPS"};
    std::string wb_overview = "Overview", wb_today = "Today", wb_yesterday = "Yesterday", wb_week = "Last 7 days";
    std::string wb_total = "Total", wb_avg = "Daily average", wb_top_fmt = "%d. %s", wb_days = "By day", wb_nothing = "Nothing recorded";
    std::string wb_day_fmt = "%A, %d %b", wb_options = "Options", wb_report = "Weekly report", wb_report_desc = "A notification with last week's totals";
    std::string dur_hm = "%dh %02dm", dur_m = "%dm";
    std::string kb_card = "Backlight", kb_bright = "Brightness", kb_none = "No keyboard backlight found";
    std::string kb_levels[4] = {"Off", "Low", "Medium", "High"}, kb_level_fmt = "%d";
    std::string kb_fx_card = "Lighting", kb_mode = "Effect", kb_colour = "Colour", kb_speed = "Speed";
    std::map<uint32_t, std::string> kb_modes = {{0, "Static"}, {1, "Breathe"}, {2, "Colour cycle"}, {3, "Rainbow"}, {4, "Star"},
                                                {5, "Rain"}, {6, "Highlight"}, {7, "Laser"}, {8, "Ripple"}, {10, "Pulse"}, {11, "Comet"}, {12, "Flash"}};
    std::string kb_speeds[3] = {"Low", "Med", "High"}, kb_speed_names[3] = {"Slow", "Medium", "Fast"};
    std::string kb_colour2 = "Second colour", kb_sat = "Saturation", kb_follow = "Use the accent colour", kb_follow_desc = "Follows it, also from the wallpaper", hex_fmt = "#%06x";
    std::string kb_when = "Lit while", kb_awake = "Awake", kb_sleep = "Asleep", kb_boot = "Booting", kb_shutdown = "Shutting down";
    std::string bat_suspend = "Suspend at", bat_suspend_desc = "Locks first, then sleeps", pct_fmt = "%d %%";
    std::string accent_auto = "Accent from wallpaper", accent_auto_desc = "Picks it from every new wallpaper";
    std::string size_card = "Size", everything = "Interface size", everything_desc = "Scales every niri-dots program";
    std::string programs[PROGRAM_COUNT] = {"Bar & popups", "Notifications", "Launcher", "Clipboard", "Wallpaper picker",
                                           "Lock screen", "Power menu", "Screenshot hints", "Settings"};
    std::string reset = "Reset", reset_sizes = "Reset all sizes";
    // fonts
    std::string font_card = "Font", family = "Family", text_size = "Text size", text_size_desc = "On top of the interface size";
    std::string weight = "Weight", preview_card = "Preview";
    std::string weights[4] = {"Light", "Regular", "Medium", "Bold"};
    const char* weight_keys[4] = {"light", "regular", "medium", "bold"};
    std::string preview1 = "The quick brown fox jumps over the lazy dog", preview2 = "0123456789  ·  Sat 28 Nov  10:42  󰕾 45%  󰖩 Home";
    // display
    std::string builtin = "Built-in display", external = "External display";
    std::string resolution = "Resolution", disp_scale = "Scale", vrr = "Adaptive sync", vrr_desc = "Variable refresh rate";
    std::string enabled = "Enabled";
    std::string arrange_card = "Multiple displays", arrange = "Mode", position = "External display is";
    std::string arrange_modes[4] = {"Extend", "External only", "Laptop only", "Mirror"};
    std::string positions[4] = {"Left", "Right", "Above", "Below"};
    std::string no_external = "No external display connected", ports = "Ports: ";
    std::string no_mirror = "Mirror needs wl-mirror: niri can't duplicate displays itself";
    std::string mode_fmt = "%d × %d  ·  %.0f Hz";
    // bar
    std::string bar_card = "Style", bar_style = "Bar style", items_card = "Items";
    // now playing (the bar's music popup)
    std::string music_look_card = "Look", music_style = "Style", music_style_desc = "The popup of the bar's music item";
    std::string music_styles[3] = {"Compact", "Cover", "Ambient"}, music_style_keys[3] = {"compact", "cover", "ambient"};
    std::string music_colours = "Colours", music_colours_desc = "From album art: the cover's strongest colour";
    std::string music_colour_opts[2] = {"Theme accent", "From album art"};
    std::string music_motion_card = "Motion", music_motion = "Animations", music_motion_desc = "Opening, track changes, play / pause";
    std::string music_motions[3] = {"Full", "Subtle", "Off"}, music_motion_keys[3] = {"full", "subtle", "off"};
    std::string music_smooth = "Smooth progress", music_smooth_desc = "Moves every frame while open; off: once a second";
    std::string music_show_card = "Show";
    std::string music_show_names[MUSIC_ITEMS] = {"Album name", "Shuffle & repeat", "Player name & switcher", "Volume", "Playing bars"};
    std::string music_show_descs[MUSIC_ITEMS] = {"Under the artist", "When the player has them", "Arrows with two or more players",
                                                 "The player's own volume", "Small moving bars while it plays"};
    std::string clock_card = "Clock & calendar", clock_24h = "24-hour clock", clock_24h_desc = "Off: 1:30 PM", clock_secs = "Show seconds";
    std::string week_start = "Weeks start on", week_days[2] = {"Sunday", "Monday"};
    std::string styles[3] = {"Fixed", "Floating", "Minimal"};
    const char* style_keys[3] = {"fixed", "floating", "minimal"};
    std::string modules[MODULE_COUNT] = {"Workspaces", "Music", "Clock", "Network speed", "Data usage", "System monitor", "Volume",
                                         "Brightness", "Network", "Bluetooth", "Background apps", "Timer (while running)", "Notifications", "Digital wellbeing", "Game mode", "Power mode", "Battery"};
    std::string tray_card = "Background apps in the bar", tray_none = "No background apps running";
    std::string windows_card = "Windows", windows_max = "Open new windows maximized", windows_max_desc = "Mod+D gives a column its normal width back";
    std::string disk_card = "Disk alerts", disk_health = "Drive problems", disk_health_desc = "Wear, errors or the drive's own warning";
    std::string disk_write = "Heavy writing", disk_write_desc = "Names the app that wrote the most", disk_write_at = "Warn at", disk_write_fmt = "%d GB in 10 min";
    // wallpaper
    std::string wall_card = "Current wallpaper", change_wall = "Change…", no_wall = "No wallpaper set";
    std::string slideshow = "Slideshow", slideshow_desc = "A new still wallpaper this often; rests while a live one plays";
    std::string slide_opts[5] = {"Off", "5 min", "15 min", "30 min", "1 hour"};
    std::string lock_wall_card = "Lock screen wallpaper", lock_same = "Same as desktop", lock_same_desc = "Off: pick a still image for the lock and login screens";
    std::string live_card = "Live wallpaper", live_on = "Live wallpapers", live_on_desc = "Play videos picked in the Live tab (Mod+T)";
    std::string live_pause = "Pause when", live_pause_desc = "Stops decoding while covered";
    std::vector<std::string> live_pause_opts = {"Never", "Maximized", "Any window"};
    std::string live_battery = "Pause on battery", live_battery_desc = "Shows the still frame until you plug in";
    std::string live_scaling = "Scaling", live_scaling_desc = "Fill crops the edges, Fit keeps them";
    std::vector<std::string> live_scaling_opts = {"Fill", "Fit", "Stretch"};
    std::string live_hwdec = "Hardware decoding", live_hwdec_desc = "Decode on the GPU (least CPU); turn off if the video glitches";
    // notifications
    std::string notif_card = "Notifications", dnd = "Do not disturb", dnd_desc = "Only critical notifications appear";
    std::string notif_popup = "Popup time", notif_popup_desc = "When the app doesn't set its own";
    std::string history = "History", history_fmt = "%u notifications", clear = "Clear";
    // lock
    std::string lock_after = "Lock after idle", lock_sleep = "Lock before sleep";
    std::string screen_off = "Turn screen off after", screen_off_desc = "Any key or mouse move wakes it";
    std::string lock_sleep_desc = "Also when the lid closes", lock_now = "Lock now", never = "Never", minutes_fmt = "%d min";
    std::string idle_card = "When idle", lock_screen_card = "Lock", lock_now_desc = "Mod+Alt+L";
    // clipboard
    std::string clip_card = "Clipboard history", clip_len = "Keep", clip_len_fmt = "%d copies", clip_open = "Open history",
                clip_open_desc = "Mod+V", clip_open_btn = "Open", clip_clear = "Clear history", clip_clear_desc = "Removes every saved copy";
    std::string clip_secret = "Passwords are never kept", clip_secret_desc = "Copies password managers mark as secret are skipped";
    std::string confirm = "Click again";
    // screenshots
    std::string shot_card = "Screenshots & recordings", shot_audio = "Record sound", shot_audio_desc = "What you hear, not the microphone";
    std::string shot_dir = "Screenshots go to", rec_dir = "Recordings go to", open_folder = "Open";
    std::string shot_keys_card = "Keys";
    std::vector<std::pair<std::string, std::string>> shot_keys = {{"Region, screen or window", "Print"}, {"Whole screen", "Ctrl+Print"},
        {"Focused window", "Alt+Print"}, {"Copy text from the screen", "Mod+Shift+X"}, {"Start / stop recording", "Mod+Shift+R"}};
    // storage
    std::string cache_card = "Caches", cache_sep = "  ·  ", size_fmt_mb = "%.1f MB", size_fmt_gb = "%.2f GB";
    std::string cache_names[3] = {"Wallpaper copies", "Depth maps", "Album art"};
    std::string cache_descs[3] = {"Screen-size, picker and colour copies; made again when needed",
                                  "For the subject-first transition; about 1 s each to make again", "Covers of songs that played"};
    // memory
    std::string mem_card = "Memory now", mem_used = "In use", mem_avail = "Available", mem_swap = "Swap", mem_zram = "zram",
                mem_zram_desc = "Compressed swap in RAM", mem_none = "None", gb_of_fmt = "%.1f of %.1f GB", gb_fmt = "%.1f GB";
    std::string oom_card = "When memory runs out", oom_on = "on", oom_off = "off", oom_missing = "not installed";
    std::string oom_names[3] = {"Kernel OOM killer", "systemd-oomd", "earlyoom"};
    std::string oom_descs[3] = {"Always there; acts only once memory is gone, often after a freeze",
                                "Closes the heaviest app when memory pressure stays high", "Closes the biggest process when free memory runs low"};
    std::string oom_how_card = "Turn one on (in a terminal)";
    std::string oom_cmds[2] = {"sudo systemctl enable --now systemd-oomd", "sudo pacman -S earlyoom && sudo systemctl enable --now earlyoom"};
    std::string mem_keys_card = "Keys", mem_kill = "Close the app using the most memory", mem_kill_desc = "Press twice: the first press names it",
                mem_kill_key = "Ctrl+Alt+Esc";
    // external devices & USB security gate
    std::string dev_gate_card = "Security gate", dev_gate_status = "Protection backend",
                dev_gate_active = "Active (usbguard)", dev_gate_inactive = "Off", dev_gate_missing = "Setup required",
                dev_gate_pw = "Password lock on new devices",
                dev_gate_pw_desc = "Prompt on plug; reject hides until replug",
                dev_gate_scope = "Protect",
                dev_gate_scope_desc = "Storage, BadUSB, RNDIS network, vendor",
                dev_gate_hid = "Strict USB keyboards & mice",
                dev_gate_hid_desc = "Also prompt for new USB HID input",
                dev_gate_sd = "Gate SD card slots",
                dev_gate_sd_desc = "Prompt for non-USB SD/MMC cards",
                dev_gate_timeout = "Auto-reject timeout",
                dev_gate_timeout_desc = "Rejects if unanswered",
                dev_gate_setup_card = "Turn protection on (in a terminal)",
                dev_gate_setup_cmd = "sudo pacman -S usbguard && sudo make -C system install-usbguard",
                dev_list_card = "Connected external devices", dev_none = "No external devices connected",
                dev_trusted_card = "Trusted USB rules", dev_history_card = "Recent gate activity",
                dev_open = "Open", dev_eject = "Eject", dev_block = "Block", dev_allow = "Allow",
                dev_forget = "Forget", dev_disconnect = "Disconnect", dev_displays_btn = "Displays";
    std::string dev_scopes[3] = {"Storage", "Suspicious", "All USB"}, dev_scope_keys[3] = {"storage", "suspicious", "all"};
    // about
    std::string about_card = "niri-dots", version = "Version", niri = "niri", theme_file = "Theme file";
    std::string programs_card = "Programs", running = "running", stopped = "not running";
    std::string daemons[5] = {"nbar", "nnotify", "nwall", "nidle", "nclip"};
    std::string hint = "↑↓ move   ←→ change   Esc back";
    std::string search = "󰍉", chevron = "󰅀";
} txt;

struct Config {
    int win_w = 1200, win_h = 780;       // logical size of the window (16:10), shrunk to fit a smaller screen
    int screen_margin = 24;              // px kept free around it on the screen
    int sidebar_w = 254, side_pad = 14, nav_h = 40, nav_gap = 4;
    int pad = 32, gap = 24;              // content padding, space between cards
    int card_radius = 14, row_h = 58, row_pad = 18, header_h = 32, line_w = 1, radius = 18, nav_radius = 10;
    // the heights and widths above and below are minimums: fit_sizes() grows them to the text at the theme's font size
    int row_vpad = 8, ctl_vpad = 6, value_gap = 12, nav_icon_gap = 12;
    double label_frac = 0.6;  // a row's label and description take at most this much of it; the control has the rest
    double min_shrink = 0.6;  // a control too wide for its row shrinks its text, down to this much
    double title_pt = 15, page_pt = 21, header_pt = 9.5, label_pt = 10.5, desc_pt = 8.5, value_pt = 9.5, icon_pt = 13;
    double header_spacing = 1.5;  // pt between the capitals of a card title
    double preview_big = 1.3;            // font preview headline, relative to label_pt
    int slider_w = 220, value_w = 52, knob = 18, track_h = 4;
    int switch_w = 42, switch_h = 24, switch_inset = 3;
    int seg_h = 32, seg_pad = 14, swatch = 26, swatch_gap = 10;
    int btn_h = 32, btn_pad = 16, choice_w = 340;
    int pop_row_h = 34, pop_rows = 8, pop_pad = 6;
    int preview_h = 220;                 // wallpaper preview
    int saver_dim_max = 90, saver_idle_top = 30, saver_step = 5;  // battery saver sliders
    int break_every_min = 5, break_every_max = 120, break_len_min = 20, break_len_max = 900, break_len_step = 10;
    int break_wait_min[3] = {1, 2, 5};
    int disk_write_max = 20;  // heavy writing slider, GB
    int app_limit_rows = 6, app_limit_max = 480, app_limit_step = 15;  // app limits: the week's top apps (and any with a limit), minutes
    int tray_call_ms = 500;  // D-Bus calls to a background app wait at most this long
    int slide_min[5] = {0, 5, 15, 30, 60};  // slideshow choices, minutes (txt.slide_opts)
    std::vector<int> timer_lengths = {1, 2, 3, 5, 10, 15, 20, 25, 30, 40, 45, 50, 60, 75, 90, 120, 150, 180, 240};  // preset choices, min
    std::vector<int> timer_steps = {1, 5, 10, 15, 30};
    int clip_min = 10, clip_max = 500, clip_step = 10;          // clipboard history slider
    int popup_min = 2, popup_max = 30;                          // notification popup seconds
    int dev_timeout_min = 15, dev_timeout_max = 120, dev_timeout_step = 5;
    int corner_max = 1000, edge_min = 400, edge_max = 3000, zone_step = 50;  // hot zone sliders, ms
    int confirm_ms = 3000;                                      // a Clear button waits this long for its second click
    int search_h = 36, search_max = 40, group_h = 30;           // sidebar search field, results shown, group header
    double flash_alpha = 0.14;                                  // the row a search opened
    int ring_w = 2;                      // keyboard focus ring
    double scroll_step = 48;
    double card_alpha_dark = 0.55, card_alpha_light = 0.7, sidebar_alpha_dark = 0.9;
    double size_min = 0.5, size_max = 2.0, size_step = 0.05;   // sliders for interface / app sizes
    double text_min = 0.7, text_max = 2.0;
    std::vector<uint32_t> accents = {0x7aa2f7, 0xbb9af7, 0x7dcfff, 0x9ece6a, 0xe0af68, 0xff9e64, 0xf7768e, 0xc0caf5};
    std::vector<double> display_scales = {0.75, 1.0, 1.25, 1.5, 1.75, 2.0};
    std::vector<int> lock_minutes = {0, 1, 2, 3, 5, 10, 15, 30, 60};   // 0 = never
    int panel_w_min = 20, panel_w_max = 35;  // side panel width slider, % of the screen
    int panel_notifs_max = 6;
    int fx_ms_min = 300, fx_ms_max = 1500, fx_ms_step = 100;            // transition length slider
    int limit_min = 50, limit_max = 100, limit_step = 5;  // charge limit slider
    int wb_top = 3, wb_day_apps = 5, wb_chart_h = 80, wb_bar_fill = 50;  // digital wellbeing page (bar width in % of its column)
    int hue_steps = 12, hue_key_step = 10, sat_key_step = 10;  // keyboard colour picker
    int chart_h = 90, chart_pad = 12, chart_dot = 3;       // health history
    int suspend_max = 10;                                               // battery suspend slider: 0 (never) .. this %
    std::vector<std::string> builtin_prefixes = {"eDP", "LVDS", "DSI"};
    std::string drm_sys = "/sys/class/drm";
} cfg;

// ── small helpers ────────────────────────────────────────────────────────────
json niri(const json& req) { return json::parse(niri_call(req.dump()), nullptr, false); }

void niri_spawn(const std::vector<std::string>& cmd) { niri({{"Action", {{"Spawn", {{"command", cmd}}}}}}); }

bool running_process(const std::string& name) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/proc", ec)) {
        std::ifstream f(e.path() / "comm");
        std::string c;
        if (std::getline(f, c) && c == name) return true;
    }
    return false;
}

// GTK apps follow the mode: colour-scheme and the -dark variant of the GTK theme when one exists.
void set_gtk_mode(bool light) {
    GSettingsSchemaSource* src = g_settings_schema_source_get_default();
    GSettingsSchema* sch = src ? g_settings_schema_source_lookup(src, "org.gnome.desktop.interface", TRUE) : nullptr;
    if (!sch) return;
    bool ok = g_settings_schema_has_key(sch, "color-scheme") && g_settings_schema_has_key(sch, "gtk-theme");
    g_settings_schema_unref(sch);
    if (!ok) return;
    GSettings* g = g_settings_new("org.gnome.desktop.interface");
    g_settings_set_string(g, "color-scheme", light ? "prefer-light" : "prefer-dark");
    gchar* cur = g_settings_get_string(g, "gtk-theme");
    std::string t = cur;
    g_free(cur);
    bool dark_name = t.size() > 5 && t.ends_with("-dark");
    std::string want = light ? (dark_name ? t.substr(0, t.size() - 5) : t) : (dark_name ? t : t + "-dark");
    bool exists = false;
    std::vector<std::string> dirs = {data_home() + "/themes", home_dir() + "/.themes"};
    for (auto& d : data_dirs()) dirs.push_back(d + "/themes");
    for (auto& d : dirs) exists = exists || fs::is_directory(d + "/" + want);
    if (exists && want != t) g_settings_set_string(g, "gtk-theme", want.c_str());
    g_settings_sync();
    g_object_unref(g);
}

// Save the theme and bring niri's include in step (niri reloads only if it changed). The bar does the same on its
// own; doing it here too keeps niri in step when the bar isn't running.
std::function<void()> after_commit;  // work to do once a drag ends (the keyboard colour goes out then, not per pixel)
void commit() {
    if (after_commit) { auto f = std::move(after_commit); after_commit = nullptr; f(); }
    save_theme();
    sync_niri_theme();
}

// ── data the pages show ──────────────────────────────────────────────────────
struct Output {
    std::string name, title;
    bool builtin;
    std::vector<std::array<int, 3>> modes;  // width, height, refresh mHz
    int current = -1;
    double scale = 1, lw = 0, lh = 0;       // logical size
    bool vrr_supported = false;
};
std::vector<Output> outputs;
std::vector<std::string> ports;  // connector names that exist on this machine
std::vector<std::string> families;
std::string niri_version;
bool dnd = false;
uint32_t notif_count = 0;
std::unique_ptr<sdbus::IConnection> sbus;
std::unique_ptr<sdbus::IProxy> notifd;
cairo_surface_t* wall_preview;
cairo_surface_t* lock_preview;  // nulled when the lock wallpaper changes, decoded again on the next frame
std::string wall_path, wall_live;  // the still nwall shows; the video while a live wallpaper is chosen

bool is_builtin(const std::string& n) {
    for (auto& p : cfg.builtin_prefixes) if (n.starts_with(p)) return true;
    return false;
}

void read_outputs() {
    outputs.clear();
    json r = niri("Outputs");
    if (r.is_object() && r.contains("Ok"))
        for (auto& [name, o] : r["Ok"]["Outputs"].items()) {
            Output out{name, o.value("make", "") + " " + o.value("model", ""), is_builtin(name)};
            for (auto& m : o["modes"]) out.modes.push_back({m["width"], m["height"], m["refresh_rate"]});
            if (o["current_mode"].is_number()) out.current = o["current_mode"];
            if (o["logical"].is_object()) {
                out.scale = o["logical"]["scale"];
                out.lw = o["logical"]["width"];
                out.lh = o["logical"]["height"];
            }
            out.vrr_supported = o.value("vrr_supported", false);
            outputs.push_back(out);
        }
    std::sort(outputs.begin(), outputs.end(), [](auto& a, auto& b) { return a.builtin != b.builtin ? a.builtin : a.name < b.name; });
    ports.clear();
    std::error_code ec;
    for (auto& e : fs::directory_iterator(cfg.drm_sys, ec)) {  // card1-HDMI-A-1 → HDMI-A-1
        std::string n = e.path().filename();
        size_t d = n.find('-');
        if (n.rfind("card", 0) != 0 || d == std::string::npos) continue;
        std::string port = n.substr(d + 1);
        if (!is_builtin(port) && port.find("Writeback") == std::string::npos) ports.push_back(port);
    }
    std::sort(ports.begin(), ports.end());
    ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
}

void read_families() {
    PangoFontFamily** fams;
    int n;
    pango_font_map_list_families(pango_cairo_font_map_get_default(), &fams, &n);
    std::set<std::string> names;
    for (int i = 0; i < n; i++) names.insert(pango_font_family_get_name(fams[i]));
    g_free(fams);
    families.assign(names.begin(), names.end());
    std::sort(families.begin(), families.end(), [](auto& a, auto& b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
}

void read_notifications() {
    try {
        if (!sbus) {
            sbus = sdbus::createSessionBusConnection();
            notifd = sdbus::createProxy(*sbus, sdbus::ServiceName{"org.freedesktop.Notifications"}, sdbus::ObjectPath{"/org/freedesktop/Notifications"});
        }
        bool up = false;  // ask only a running daemon, so opening settings doesn't start it
        auto dbus = sdbus::createProxy(*sbus, sdbus::ServiceName{"org.freedesktop.DBus"}, sdbus::ObjectPath{"/org/freedesktop/DBus"});
        dbus->callMethod("NameHasOwner").onInterface("org.freedesktop.DBus").withArguments(std::string("org.freedesktop.Notifications")).storeResultsTo(up);
        if (up) notifd->callMethod("State").onInterface("org.niridots.Notifications").storeResultsTo(dnd, notif_count);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nsettings: notifications: %s\n", e.what()); }
}

void notif_call(const char* method, bool arg = false) {
    try {
        if (std::string(method) == "SetDnd") notifd->callMethod(method).onInterface("org.niridots.Notifications").withArguments(arg);
        else notifd->callMethod(method).onInterface("org.niridots.Notifications");
    } catch (const sdbus::Error& e) { fprintf(stderr, "nsettings: notifications: %s\n", e.what()); }
    read_notifications();
}

void read_wallpaper(int w, int h) {
    std::ifstream f(state_home() + "/nwall/current");
    std::getline(f, wall_path);
    std::ifstream lf(state_home() + "/nwall/live");
    wall_live.clear();
    std::getline(lf, wall_live);
    if (wall_preview) cairo_surface_destroy(wall_preview);
    wall_preview = wall_path.empty() ? nullptr : to_cover(load_image(wall_path, w), w, h);
}

// ── immediate-mode widgets: every frame re-registers what can be clicked or focused ──
struct Hit {
    double x0, y0, x1, y1;
    int id;  // focus id, -1 = mouse only
    std::function<void(double, double)> press;
    std::function<void(double, double)> drag;  // while the button is held (sliders)
    std::function<void(int)> step;             // ←/→ when focused
    std::function<void()> activate;            // Enter / Space when focused
    bool disabled = false;
};
std::vector<Hit> hits;
int next_id, focus_id = -1;
bool content_focus;   // false: the sidebar has the keyboard
Page page = APPEARANCE;
double scroll, content_h;
double focus_y0, focus_y1;  // focused widget, to scroll it into view
std::function<void(double, double)> dragging;
bool dirty = true, running = true;

struct Popover {
    bool open = false, filterable = false;
    std::vector<std::string> items;
    std::vector<int> shown;
    int sel = 0;
    double x = 0, y = 0, w = 0, scroll = 0;
    std::string filter;
    std::function<void(int)> pick;
} pop;

int W, H, BW, BH;  // logical size, buffer pixels
double S = 1;
cairo_t* cr;
PangoLayout* L;

std::pair<int, int> text_size(const std::string& s) {
    pango_layout_set_text(L, s.c_str(), -1);
    int w, h;
    pango_layout_get_pixel_size(L, &w, &h);
    return {w, h};
}

// align: 0 left, 1 centre, 2 right; vertically centred in [y, y+h]
int text(double x, double y, double h, const std::string& s, uint32_t c, int align = 0, int maxw = -1) {
    pango_layout_set_width(L, maxw > 0 ? maxw * PANGO_SCALE : -1);
    pango_layout_set_ellipsize(L, maxw > 0 ? PANGO_ELLIPSIZE_END : PANGO_ELLIPSIZE_NONE);
    auto [w, th] = text_size(s);
    rgb(cr, c);
    cairo_move_to(cr, align == 0 ? x : align == 1 ? x - w / 2.0 : x - w, y + (h - th) / 2.0);
    pango_cairo_show_layout(cr, L);
    pango_layout_set_width(L, -1);
    return w;
}

void fill(uint32_t c, double alpha = 1) {
    cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, alpha);
    cairo_fill(cr);
}

void add_hit(Hit h, bool focusable = true) {
    h.id = focusable && !h.disabled ? next_id++ : -1;
    if (h.id >= 0 && h.id == focus_id && content_focus) {
        double r = cfg.ring_w * 2;
        round_rect(cr, h.x0 - r, h.y0 - r, h.x1 - h.x0 + 2 * r, h.y1 - h.y0 + 2 * r, cfg.nav_radius);
        rgb(cr, pal.accent);
        cairo_set_line_width(cr, cfg.ring_w);
        cairo_stroke(cr);
        focus_y0 = h.y0;
        focus_y1 = h.y1;
    }
    if (h.disabled) h.press = nullptr, h.drag = nullptr, h.step = nullptr, h.activate = nullptr;
    hits.push_back(std::move(h));
}

// value in [lo, hi]; changes live while dragging, saves on release (or on every key step)
double cy, cx0, cx1;  // layout cursor and content column
double label_end;     // where the current row's label text ends; its control stays right of it
double room_left() { double l = label_end + cfg.row_pad; label_end = cx0; return l; }  // once per row

void slider(double right, double y, double v, double lo, double hi, double step, const std::string& label,
            std::function<void(double)> set, bool disabled = false) {
    double w = std::clamp<double>(right - cfg.value_w - room_left(), cfg.knob * 2.0, cfg.slider_w), x = right - cfg.value_w - w, cy = y + cfg.row_h / 2.0, r = cfg.knob / 2.0;
    double t = std::clamp((v - lo) / (hi - lo), 0.0, 1.0);
    round_rect(cr, x, cy - cfg.track_h / 2.0, w, cfg.track_h, cfg.track_h / 2.0);
    fill(pal.border);
    round_rect(cr, x, cy - cfg.track_h / 2.0, std::max<double>(cfg.track_h, w * t), cfg.track_h, cfg.track_h / 2.0);
    fill(disabled ? pal.muted : pal.accent);
    cairo_arc(cr, x + w * t, cy, r, 0, 2 * M_PI);
    fill(disabled ? pal.muted : pal.text);
    set_font(L, cfg.value_pt);
    text(right, y, cfg.row_h, label, disabled ? pal.muted : pal.text, 2);
    auto at = [=](double px) { return std::clamp(std::round((lo + (px - x) / w * (hi - lo)) / step) * step, lo, hi); };
    add_hit({x - r, cy - r, x + w + r, cy + r, 0,
             [=](double px, double) { set(at(px)); },
             [=](double px, double) { set(at(px)); },
             [=](int dir) { set(std::clamp(std::round((v + dir * step) / step) * step, lo, hi)); commit(); },
             nullptr, disabled});
}

void toggle(double right, double y, bool on, std::function<void(bool)> set, bool disabled = false) {
    double x = right - cfg.switch_w, sy = y + (cfg.row_h - cfg.switch_h) / 2.0, r = cfg.switch_h / 2.0;
    round_rect(cr, x, sy, cfg.switch_w, cfg.switch_h, r);
    fill(on && !disabled ? pal.accent : pal.border);
    cairo_arc(cr, on ? x + cfg.switch_w - r : x + r, sy + r, r - cfg.switch_inset, 0, 2 * M_PI);
    fill(disabled ? pal.muted : on ? pal.surface : pal.text);
    add_hit({x, sy, x + cfg.switch_w, sy + cfg.switch_h, 0, [=](double, double) { set(!on); }, nullptr,
             [=](int dir) { if ((dir > 0) != on) set(dir > 0); }, [=] { set(!on); }, disabled});
}

void segmented(double right, double y, const std::vector<std::string>& opts, int sel, std::function<void(int)> pick,
               std::vector<bool> disabled = {}) {
    double pt = cfg.value_pt, room = right - room_left();
    std::vector<int> ws;
    double total = 0;
    for (int pass = 0; pass < 2; pass++) {  // too wide for the row (big text): smaller text, never over the label
        set_font(L, pt, true);  // measured bold: the selected one is drawn bold
        ws.clear();
        total = 0;
        for (auto& o : opts) { ws.push_back(text_size(o).first + 2 * cfg.seg_pad); total += ws.back(); }
        if (total <= room) break;
        pt = std::max(cfg.value_pt * cfg.min_shrink, pt * (room - opts.size() * 2 * cfg.seg_pad) / (total - opts.size() * 2 * cfg.seg_pad));
    }
    double x = right - total, sy = y + (cfg.row_h - cfg.seg_h) / 2.0;
    round_rect(cr, x, sy, total, cfg.seg_h, cfg.seg_h / 2.0);
    fill(pal.border, 0.6);
    double cx = x;
    bool all_off = disabled.size() >= opts.size() && std::find(disabled.begin(), disabled.end(), false) == disabled.end();
    for (size_t i = 0; i < opts.size(); i++) {
        bool off = i < disabled.size() && disabled[i];
        if (int(i) == sel) {
            round_rect(cr, cx + 2, sy + 2, ws[i] - 4, cfg.seg_h - 4, (cfg.seg_h - 4) / 2.0);
            fill(all_off ? pal.muted : pal.accent);
        }
        set_font(L, pt, int(i) == sel);
        text(cx + ws[i] / 2.0, sy, cfg.seg_h, opts[i], int(i) == sel ? pal.surface : off ? pal.muted : pal.text, 1);
        if (!off) add_hit({cx, sy, cx + ws[i], sy + cfg.seg_h, 0, [=](double, double) { pick(int(i)); }, nullptr, nullptr, nullptr}, false);
        cx += ws[i];
    }
    // one keyboard stop for the whole control: ←/→ walk the enabled options (no press: the segments take clicks)
    add_hit({x, sy, x + total, sy + cfg.seg_h, 0, nullptr, nullptr, [=](int dir) {
                 int n = opts.size(), start = sel < 0 ? (dir > 0 ? n - 1 : 0) : sel;
                 for (int i = (start + dir + n) % n; i != start; i = (i + dir + n) % n)
                     if (!(size_t(i) < disabled.size() && disabled[i])) { pick(i); return; }
             }, nullptr, all_off});
}

void button(double right, double y, const std::string& label, std::function<void()> click, bool accent = false) {
    set_font(L, cfg.value_pt, true);
    double w = text_size(label).first + 2 * cfg.btn_pad, x = right - w, by = y + (cfg.row_h - cfg.btn_h) / 2.0;
    (void)accent;  // every row button is text in the accent: the row's one action, no pill
    text(x + w / 2, by, cfg.btn_h, label, pal.accent, 1);
    add_hit({x, by, x + w, by + cfg.btn_h, 0, [=](double, double) { click(); }, nullptr, nullptr, click});
}

void open_pop(double x, double y, double w, std::vector<std::string> items, int sel, bool filterable, std::function<void(int)> pick) {
    pop.open = true;
    pop.filterable = filterable;
    pop.items = std::move(items);
    pop.shown.clear();
    for (size_t i = 0; i < pop.items.size(); i++) pop.shown.push_back(int(i));
    pop.sel = sel >= 0 && sel < int(pop.items.size()) ? sel : 0;
    pop.x = x; pop.y = y; pop.w = w;
    pop.scroll = std::max(0, pop.sel - cfg.pop_rows / 2) * double(cfg.pop_row_h);
    pop.filter.clear();
    pop.pick = std::move(pick);
}

void choice(double right, double y, const std::string& label, std::vector<std::string> items, int sel,
            bool filterable, std::function<void(int)> pick, bool disabled = false) {
    double w = std::min<double>(cfg.choice_w, right - room_left()), x = right - w, by = y + (cfg.row_h - cfg.btn_h) / 2.0;
    round_rect(cr, x, by, w, cfg.btn_h, cfg.nav_radius);
    fill(pal.border, disabled ? 0.4 : 1);
    set_font(L, cfg.value_pt);
    text(x + cfg.btn_pad, by, cfg.btn_h, label, disabled ? pal.muted : pal.text, 0, int(w - 2 * cfg.btn_pad - cfg.icon_pt * 2));
    text(right - cfg.btn_pad, by, cfg.btn_h, txt.chevron, pal.muted, 2);
    auto open = [=] { open_pop(x, by + cfg.btn_h + cfg.pop_pad, w, items, sel, filterable, pick); };
    add_hit({x, by, right, by + cfg.btn_h, 0, [=](double, double) { open(); }, nullptr,
             [=](int dir) { pick(std::clamp(sel + dir, 0, int(items.size()) - 1)); }, open, disabled});
}

// ── page layout: cards with rows ─────────────────────────────────────────────

// A card of `rows` rows; `below` / `above` add free space under / over them (charts, previews).
void caps_text(double x, double y, double h, const std::string& s, int maxw) {  // small spaced capitals, muted
    set_font(L, cfg.header_pt);
    std::string head = s;
    for (auto& ch : head) ch = char(toupper((unsigned char)ch));
    PangoAttrList* spaced = pango_attr_list_new();
    pango_attr_list_insert(spaced, pango_attr_letter_spacing_new(int(cfg.header_spacing * PANGO_SCALE)));
    pango_layout_set_attributes(L, spaced);
    text(x, y, h, head, pal.muted, 0, maxw);
    pango_layout_set_attributes(L, nullptr);
    pango_attr_list_unref(spaced);
}

// Search: every card title and row label of every page, gathered by drawing each page once, unseen.
struct Found { Page page; std::string title, where, desc; double y; };  // y: in the page, from its top
std::vector<Found> found_index;
bool indexing;
std::string index_card;
std::string live(const std::string& v) { return indexing ? "" : v; }  // a reading, not a fixed text: kept out of the index
double flash_y = -1;  // the row a search opened, lit until the next click or key
Page flash_page;

double card(const std::string& title, int rows, double below = 0, double above = 0) {
    if (indexing) {
        index_card = title;
        if (title != txt.pages[page]) found_index.push_back({page, title, txt.pages[page], "", cy + cfg.header_h + above});  // not twice
    }
    caps_text(cx0 + cfg.row_pad, cy, cfg.header_h, title, int(cx1 - cx0 - 2 * cfg.row_pad));
    cy += cfg.header_h;
    double h = rows * cfg.row_h + below + above, top = cy;
    round_rect(cr, cx0, top, cx1 - cx0, h, cfg.card_radius);
    fill(pal.background, theme.mode == "light" ? cfg.card_alpha_light : cfg.card_alpha_dark);
    for (int i = 1; i < rows; i++) {  // separators between rows
        cairo_rectangle(cr, cx0 + cfg.row_pad, top + above + i * cfg.row_h, cx1 - cx0 - 2 * cfg.row_pad, cfg.line_w);
        fill(pal.border);
    }
    cy += h + cfg.gap;
    return top;
}

// Row label (and optional description) on the left; returns the right edge for the control.
double label(double y, const std::string& l, const std::string& desc = "", bool disabled = false) {
    if (indexing && !l.empty()) found_index.push_back({page, l, txt.pages[page] + txt.search_sep + index_card, desc, y});
    if (!indexing && page == flash_page && std::abs(y + scroll - flash_y) < 1) {  // just opened from a search
        round_rect(cr, cx0 + cfg.line_w, y + cfg.line_w, cx1 - cx0 - 2 * cfg.line_w, cfg.row_h - 2 * cfg.line_w, cfg.card_radius / 2.0);
        fill(pal.accent, cfg.flash_alpha);
    }
    double mw = (cx1 - cx0 - 2 * cfg.row_pad) * cfg.label_frac;
    set_font(L, cfg.label_pt);
    label_end = cx0 + cfg.row_pad + std::min<double>(mw, text_size(l).first);
    if (!desc.empty()) { set_font(L, cfg.desc_pt); label_end = std::max(label_end, cx0 + cfg.row_pad + std::min<double>(mw, text_size(desc).first)); set_font(L, cfg.label_pt); }
    if (desc.empty()) text(cx0 + cfg.row_pad, y, cfg.row_h, l, disabled ? pal.muted : pal.text, 0, mw);
    else {
        auto [w, lh] = text_size(l);
        set_font(L, cfg.desc_pt);
        auto [dw, dh] = text_size(desc);
        double top = y + (cfg.row_h - lh - dh) / 2.0;
        set_font(L, cfg.label_pt);
        text(cx0 + cfg.row_pad, top, lh, l, disabled ? pal.muted : pal.text, 0, mw);
        set_font(L, cfg.desc_pt);
        text(cx0 + cfg.row_pad, top + lh, dh, desc, pal.muted, 0, mw);
    }
    return cx1 - cfg.row_pad;
}

std::string pct(double v) { return std::to_string(int(std::round(v * 100))) + "%"; }

void page_appearance() {
    double t = card(txt.theme_card, 3);
    double r = label(t, txt.mode, txt.mode_desc);
    segmented(r, t, {txt.modes[0], txt.modes[1]}, theme.mode == "light", [](int i) {
        apply_mode(i ? "light" : "dark");
        set_gtk_mode(i);
        commit();
    });
    double y = t + cfg.row_h;
    r = label(y, txt.accent, txt.accent_desc);
    double n = cfg.accents.size(), rad = cfg.swatch / 2.0, sc = y + cfg.row_h / 2.0;
    for (size_t i = 0; i < cfg.accents.size(); i++) {
        double sx = r - (n - i) * (cfg.swatch + cfg.swatch_gap) + cfg.swatch_gap + rad;
        cairo_arc(cr, sx, sc, rad - cfg.ring_w - 1, 0, 2 * M_PI);
        fill(cfg.accents[i]);
        if (cfg.accents[i] == pal.accent) {
            cairo_arc(cr, sx, sc, rad, 0, 2 * M_PI);
            rgb(cr, pal.text);
            cairo_set_line_width(cr, cfg.ring_w);
            cairo_stroke(cr);
        }
        uint32_t c = cfg.accents[i];
        add_hit({sx - rad, sc - rad, sx + rad, sc + rad, 0, [c](double, double) { pal.accent = c; theme.accent_auto = false; commit(); }, nullptr, nullptr, nullptr}, false);
    }
    double x0 = r - n * (cfg.swatch + cfg.swatch_gap) + cfg.swatch_gap;
    add_hit({x0, sc - rad, r, sc + rad, 0, nullptr, nullptr, [](int dir) {  // keyboard: walk the swatches
                 int k = cfg.accents.size(), i = int(std::find(cfg.accents.begin(), cfg.accents.end(), pal.accent) - cfg.accents.begin());
                 pal.accent = cfg.accents[((i < k ? i + dir : 0) % k + k) % k];
                 theme.accent_auto = false;
                 commit();
             }, nullptr});
    y += cfg.row_h;
    r = label(y, txt.accent_auto, txt.accent_auto_desc);
    toggle(r, y, theme.accent_auto, [](bool on) {
        theme.accent_auto = on;
        commit();
        if (on) niri_spawn({"pkill", "-USR1", "-x", "nwall"});  // redraw picks the accent now
    });
}

void page_sizes() {
    double t = card(txt.size_card, PROGRAM_COUNT + 2), r;
    r = label(t, txt.everything, txt.everything_desc);
    slider(r, t, theme.scale, cfg.size_min, cfg.size_max, cfg.size_step, pct(theme.scale), [](double v) { theme.scale = v; dirty = true; });
    for (int i = 0; i < PROGRAM_COUNT; i++) {
        double ry = t + (i + 1) * cfg.row_h;
        std::string key = theme_programs[i];
        double v = theme.scales.count(key) ? theme.scales[key] : 1.0;
        r = label(ry, txt.programs[i]);
        slider(r, ry, v, cfg.size_min, cfg.size_max, cfg.size_step, pct(v), [key](double nv) { theme.scales[key] = nv; dirty = true; });
    }
    double ry = t + (PROGRAM_COUNT + 1) * cfg.row_h;
    r = label(ry, txt.reset_sizes);
    button(r, ry, txt.reset, [] { theme.scale = 1; theme.scales.clear(); commit(); });
}

void page_fonts() {
    double t = card(txt.font_card, 3);
    double r = label(t, txt.family);
    int sel = int(std::find(families.begin(), families.end(), theme.font) - families.begin());
    choice(r, t, theme.font, families, sel < int(families.size()) ? sel : -1, true, [](int i) { theme.font = families[i]; commit(); });
    double y = t + cfg.row_h;
    r = label(y, txt.text_size, txt.text_size_desc);
    slider(r, y, theme.font_scale, cfg.text_min, cfg.text_max, cfg.size_step, pct(theme.font_scale), [](double v) { theme.font_scale = v; dirty = true; });
    y += cfg.row_h;
    r = label(y, txt.weight);
    int w = 1;
    for (int i = 0; i < 4; i++) if (theme.font_weight == txt.weight_keys[i]) w = i;
    segmented(r, y, {txt.weights[0], txt.weights[1], txt.weights[2], txt.weights[3]}, w, [](int i) { theme.font_weight = txt.weight_keys[i]; commit(); });

    t = card(txt.preview_card, 2);
    int maxw = int(cx1 - cx0 - 2 * cfg.row_pad);
    set_font(L, cfg.label_pt * cfg.preview_big);
    text(cx0 + cfg.row_pad, t, cfg.row_h, txt.preview1, pal.text, 0, maxw);
    set_font(L, cfg.label_pt);
    text(cx0 + cfg.row_pad, t + cfg.row_h, cfg.row_h, txt.preview2, pal.muted, 0, maxw);
}

std::string mode_label(const std::array<int, 3>& m) {
    char b[64];
    snprintf(b, sizeof b, txt.mode_fmt.c_str(), m[0], m[1], m[2] / 1000.0);
    return b;
}

std::string mode_key(const std::array<int, 3>& m) {  // niri's mode string
    char b[64];
    snprintf(b, sizeof b, "%dx%d@%.3f", m[0], m[1], m[2] / 1000.0);
    return b;
}

// Puts the external display next to the built-in one: 0 left, 1 right, 2 above, 3 below.
void place_external(int where) {
    Output *in = nullptr, *ex = nullptr;
    for (auto& o : outputs) (o.builtin ? in : ex) = &o;
    if (!in || !ex) return;
    int iw = int(in->lw), ih = int(in->lh), ew = int(ex->lw), eh = int(ex->lh);
    int x = where == 0 ? -ew : where == 1 ? iw : 0, y = where == 2 ? -eh : where == 3 ? ih : 0;
    theme.outputs[in->name].position = "0,0";
    theme.outputs[ex->name].position = std::to_string(x) + "," + std::to_string(y);
}

int external_position() {
    for (auto& o : outputs) {
        if (o.builtin || !theme.outputs.count(o.name)) continue;
        const std::string& p = theme.outputs[o.name].position;
        size_t c = p.find(',');
        int x = atoi(p.c_str()), y = c == std::string::npos ? 0 : atoi(p.c_str() + c + 1);
        return x < 0 ? 0 : y < 0 ? 2 : y > 0 ? 3 : 1;
    }
    return 1;
}

void apply_display() {
    commit();
    read_outputs();
}

void output_card(const Output& o) {
    std::string name = o.name;
    OutputPref& p = theme.outputs[name];
    bool can_disable = !o.builtin;
    int rows = 2 + (o.vrr_supported ? 1 : 0) + (can_disable ? 1 : 0);
    double t = card((o.builtin ? txt.builtin : txt.external) + "  ·  " + o.title + "  (" + name + ")", rows);
    double y = t, r;
    if (can_disable) {
        r = label(y, txt.enabled);
        toggle(r, y, p.enabled, [name](bool on) { theme.outputs[name].enabled = on; apply_display(); });
        y += cfg.row_h;
    }
    r = label(y, txt.resolution);
    std::vector<std::string> labels;
    for (auto& m : o.modes) labels.push_back(mode_label(m));
    auto modes = o.modes;
    choice(r, y, o.current >= 0 ? labels[o.current] : "", labels, o.current, false,
           [name, modes](int i) { theme.outputs[name].mode = mode_key(modes[i]); apply_display(); });
    y += cfg.row_h;
    r = label(y, txt.disp_scale);
    std::vector<std::string> sl;
    int si = -1;
    for (size_t i = 0; i < cfg.display_scales.size(); i++) {
        sl.push_back(pct(cfg.display_scales[i]));
        if (std::abs(cfg.display_scales[i] - o.scale) < 0.01) si = int(i);
    }
    choice(r, y, pct(o.scale), sl, si, false, [name](int i) { theme.outputs[name].scale = cfg.display_scales[i]; apply_display(); });
    y += cfg.row_h;
    if (o.vrr_supported) {
        r = label(y, txt.vrr, txt.vrr_desc);
        toggle(r, y, p.vrr, [name](bool on) { theme.outputs[name].vrr = on; apply_display(); });
    }
}

void page_display() {
    const Output *in = nullptr, *ex = nullptr;
    for (auto& o : outputs) (o.builtin ? in : ex) = &o;
    auto list = outputs;  // the cards may re-read outputs while drawing
    for (auto& o : list) output_card(o);
    bool has_ext = ex != nullptr;
    if (!has_ext) {  // nothing plugged in: keep the options visible, greyed out
        double t = card(txt.external, 1);
        std::string p;
        for (auto& port : ports) p += (p.empty() ? "" : ", ") + port;
        label(t, txt.no_external, live(txt.ports + p), true);
    }
    double t = card(txt.arrange_card, 2);
    double r = label(t, txt.arrange, has_ext ? txt.no_mirror : "", !has_ext);
    int mode = 0;
    std::string in_name = in ? in->name : "", ex_name = ex ? ex->name : "";
    if (has_ext && in) {
        bool in_on = !theme.outputs.count(in_name) || theme.outputs[in_name].enabled;
        bool ex_on = !theme.outputs.count(ex_name) || theme.outputs[ex_name].enabled;
        mode = !in_on ? 1 : !ex_on ? 2 : 0;
    }
    std::vector<std::string> modes(txt.arrange_modes, txt.arrange_modes + 4);
    std::vector<bool> off = {!has_ext, !has_ext, !has_ext, true};  // mirror: niri can't
    segmented(r, t, modes, has_ext ? mode : -1, [in_name, ex_name](int i) {
        if (in_name.empty() || ex_name.empty()) return;
        theme.outputs[in_name].enabled = i != 1;
        theme.outputs[ex_name].enabled = i != 2;
        if (i == 0) place_external(external_position());
        apply_display();
    }, off);
    double y = t + cfg.row_h;
    bool pos_ok = has_ext && mode == 0;
    r = label(y, txt.position, "", !pos_ok);
    std::vector<std::string> ps(txt.positions, txt.positions + 4);
    segmented(r, y, ps, pos_ok ? external_position() : -1, [](int i) { place_external(i); apply_display(); }, std::vector<bool>(4, !pos_ok));

    t = card(txt.windows_card, 1);
    r = label(t, txt.windows_max, txt.windows_max_desc);
    toggle(r, t, theme.windows_max, [](bool on) { theme.windows_max = on; commit(); });  // commit writes the niri include
}

// Two switches per row: n items with their theme keys, names and show map (missing key = shown)
void switch_grid(double t, const char* const* keys, const std::string* names, int n, std::map<std::string, bool>& show) {
    double mid = (cx0 + cx1) / 2;
    for (int i = 0; i < n; i++) {
        double ry = t + (i / 2) * cfg.row_h, left = i % 2 ? mid : cx0;
        set_font(L, cfg.label_pt);
        text(left + cfg.row_pad, ry, cfg.row_h, names[i], pal.text, 0, int(mid - cx0 - 3 * cfg.row_pad - cfg.switch_w));
        std::string key = keys[i];
        auto it = show.find(key);
        toggle((i % 2 ? cx1 : mid) - cfg.row_pad, ry, it == show.end() || it->second, [key, &show](bool on) { show[key] = on; commit(); });
    }
}

std::string ms_label(int ms) { char b[24]; snprintf(b, sizeof b, txt.ms_int_fmt.c_str(), ms); return b; }

void page_tools() {
    double t = card(txt.tools_card, 2);
    double r = label(t, txt.tools_edge, txt.tools_edge_desc);
    toggle(r, t, theme.tools_edge, [](bool on) { theme.tools_edge = on; commit(); });
    double y = t + cfg.row_h;
    r = label(y, txt.edge_window, txt.edge_window_desc, !theme.tools_edge);
    slider(r, y, theme.edge_window, cfg.edge_min, cfg.edge_max, cfg.zone_step * 2, ms_label(theme.edge_window),
           [](double v) { theme.edge_window = int(v); dirty = true; }, !theme.tools_edge);
    switch_grid(card(txt.tools_rows_card, (TOOLS_ITEMS + 1) / 2), tools_items, txt.tools_names, TOOLS_ITEMS, theme.tools_show);
    t = card(txt.compress_card, 1);
    r = label(t, txt.compress_q, txt.compress_q_desc);
    segmented(r, t, {txt.compress_qs[0], txt.compress_qs[1], txt.compress_qs[2]}, theme.compress_quality,
              [](int i) { theme.compress_quality = i; commit(); });
}

// The bar's now-playing popup (theme music.*): nbar follows each change at once, also while the popup is open.
void page_music() {
    double t = card(txt.music_look_card, 2);
    double r = label(t, txt.music_style, txt.music_style_desc);
    int si = int(std::find(txt.music_style_keys, txt.music_style_keys + 3, theme.music_style) - txt.music_style_keys);
    segmented(r, t, {txt.music_styles[0], txt.music_styles[1], txt.music_styles[2]}, si, [](int i) { theme.music_style = txt.music_style_keys[i]; commit(); });
    double y = t + cfg.row_h;
    r = label(y, txt.music_colours, txt.music_colours_desc);
    segmented(r, y, {txt.music_colour_opts[0], txt.music_colour_opts[1]}, theme.music_colours == "art", [](int i) { theme.music_colours = i ? "art" : "theme"; commit(); });
    t = card(txt.music_motion_card, 2);
    r = label(t, txt.music_motion, txt.music_motion_desc);
    int mi = int(std::find(txt.music_motion_keys, txt.music_motion_keys + 3, theme.music_motion) - txt.music_motion_keys);
    segmented(r, t, {txt.music_motions[0], txt.music_motions[1], txt.music_motions[2]}, mi, [](int i) { theme.music_motion = txt.music_motion_keys[i]; commit(); });
    y = t + cfg.row_h;
    r = label(y, txt.music_smooth, txt.music_smooth_desc);
    toggle(r, y, theme.music_smooth, [](bool on) { theme.music_smooth = on; commit(); });
    t = card(txt.music_show_card, MUSIC_ITEMS);
    for (int i = 0; i < MUSIC_ITEMS; i++) {
        y = t + i * cfg.row_h;
        r = label(y, txt.music_show_names[i], txt.music_show_descs[i]);
        std::string key = music_items[i];
        toggle(r, y, music_shows(key), [key](bool on) { theme.music_show[key] = on; commit(); });
    }
}

void page_panel() {
    double t = card(txt.panel_card, 5);
    double r = label(t, txt.panel_corner, txt.panel_corner_desc);
    toggle(r, t, theme.panel_corner, [](bool on) { theme.panel_corner = on; commit(); });
    double y = t + cfg.row_h;
    r = label(y, txt.corner_delay, txt.corner_delay_desc, !theme.panel_corner);
    slider(r, y, theme.corner_delay, 0, cfg.corner_max, cfg.zone_step, ms_label(theme.corner_delay),
           [](double v) { theme.corner_delay = int(v); dirty = true; }, !theme.panel_corner);
    y += cfg.row_h;
    r = label(y, txt.panel_width);
    char b[16];
    snprintf(b, sizeof b, txt.width_fmt.c_str(), theme.panel_width);
    slider(r, y, theme.panel_width, cfg.panel_w_min, cfg.panel_w_max, 1, b, [](double v) { theme.panel_width = int(v); dirty = true; });
    y += cfg.row_h;
    r = label(y, txt.panel_notifs);
    slider(r, y, theme.panel_notifs, 1, cfg.panel_notifs_max, 1, std::to_string(theme.panel_notifs), [](double v) { theme.panel_notifs = int(v); dirty = true; });
    y += cfg.row_h;
    r = label(y, txt.panel_open);
    button(r, y, txt.panel_show, [] { niri_spawn({"pkill", "--signal", "SIGRTMIN+3", "-x", "nbar"}); running = false; }, true);
    switch_grid(card(txt.tiles_card, (PANEL_TILES + 1) / 2), panel_items, txt.panel_names, PANEL_TILES, theme.panel_show);
    switch_grid(card(txt.sections_card, (PANEL_ITEMS - PANEL_TILES + 1) / 2), panel_items + PANEL_TILES, txt.panel_names + PANEL_TILES,
                PANEL_ITEMS - PANEL_TILES, theme.panel_show);
}

std::string length_label(int min) {  // 25 min, 1 h, 1 h 30 min
    char b[32];
    if (min < 60) snprintf(b, sizeof b, txt.min_fmt.c_str(), min);
    else if (min % 60) snprintf(b, sizeof b, txt.h_min_fmt.c_str(), min / 60, min % 60);
    else snprintf(b, sizeof b, txt.h_fmt.c_str(), min / 60);
    return b;
}

// The side panel's Timer: its one-click lengths, the − / + step, where it starts, the ring (theme timer.*)
void page_timer() {
    std::vector<std::string> lengths;
    for (int m : cfg.timer_lengths) lengths.push_back(length_label(m));
    double t = card(txt.timer_presets_card, 6);
    for (int i = 0; i < 6; i++) {
        double y = t + i * cfg.row_h;
        char b[32];
        snprintf(b, sizeof b, txt.preset_fmt.c_str(), i + 1);
        double r = label(y, b);
        int sel = int(std::find(cfg.timer_lengths.begin(), cfg.timer_lengths.end(), theme.timer_presets[i]) - cfg.timer_lengths.begin());
        choice(r, y, length_label(theme.timer_presets[i]), lengths, sel < int(lengths.size()) ? sel : -1, false,
               [i](int k) { theme.timer_presets[i] = cfg.timer_lengths[k]; commit(); });
    }
    t = card(txt.timer_card, 3);
    double r = label(t, txt.timer_step, txt.timer_step_desc);
    std::vector<std::string> steps;
    int si = -1;
    for (size_t i = 0; i < cfg.timer_steps.size(); i++) {
        steps.push_back(length_label(cfg.timer_steps[i]));
        if (cfg.timer_steps[i] == theme.timer_step) si = int(i);
    }
    segmented(r, t, steps, si, [](int i) { theme.timer_step = cfg.timer_steps[i]; commit(); });
    double y = t + cfg.row_h;
    r = label(y, txt.timer_default, txt.timer_default_desc);
    int di = int(std::find(cfg.timer_lengths.begin(), cfg.timer_lengths.end(), theme.timer_default) - cfg.timer_lengths.begin());
    choice(r, y, length_label(theme.timer_default), lengths, di < int(lengths.size()) ? di : -1, false,
           [](int k) { theme.timer_default = cfg.timer_lengths[k]; commit(); });
    y += cfg.row_h;
    r = label(y, txt.timer_sound, txt.timer_sound_desc);
    toggle(r, y, theme.timer_sound, [](bool on) { theme.timer_sound = on; commit(); });
}

extern std::vector<std::pair<std::string, std::string>> tray_ids;  // read_tray_apps(), below

void page_bar() {
    double t = card(txt.bar_card, 1);
    double r = label(t, txt.bar_style);
    int s = 0;
    for (int i = 0; i < 3; i++) if (theme.bar_style == txt.style_keys[i]) s = i;
    segmented(r, t, {txt.styles[0], txt.styles[1], txt.styles[2]}, s, [](int i) { theme.bar_style = txt.style_keys[i]; commit(); });
    t = card(txt.clock_card, 3);
    r = label(t, txt.clock_24h, txt.clock_24h_desc);
    toggle(r, t, theme.clock_24h, [](bool on) { theme.clock_24h = on; commit(); });
    double cyy = t + cfg.row_h;
    r = label(cyy, txt.clock_secs);
    toggle(r, cyy, theme.clock_seconds, [](bool on) { theme.clock_seconds = on; commit(); });
    cyy += cfg.row_h;
    r = label(cyy, txt.week_start);
    segmented(r, cyy, {txt.week_days[0], txt.week_days[1]}, theme.week_start, [](int i) { theme.week_start = i; commit(); });
    t = card(txt.items_card, MODULE_COUNT);
    for (int i = 0; i < MODULE_COUNT; i++) {
        double y = t + i * cfg.row_h;
        r = label(y, txt.modules[i]);
        std::string key = bar_modules[i];
        toggle(r, y, bar_shows(key), [key](bool on) { theme.bar_show[key] = on; commit(); });
    }

    // background apps (the bar's tray): running ones, and hidden ones even when not running; switched off = hidden
    std::vector<std::pair<std::string, std::string>> apps = tray_ids;
    for (auto& id : theme.tray_hidden)
        if (std::none_of(apps.begin(), apps.end(), [&](auto& x) { return x.first == id; })) apps.push_back({id, ""});
    t = card(txt.tray_card, std::max<int>(1, apps.size()));
    if (apps.empty()) label(t, txt.tray_none);
    for (size_t i = 0; i < apps.size(); i++) {
        const std::string id = apps[i].first;
        double y = t + i * cfg.row_h;
        bool hidden = std::find(theme.tray_hidden.begin(), theme.tray_hidden.end(), id) != theme.tray_hidden.end();
        r = label(y, apps[i].second.empty() ? id : apps[i].second, apps[i].second.empty() || apps[i].second == id ? "" : id);
        toggle(r, y, !hidden, [id](bool on) {
            std::erase(theme.tray_hidden, id);
            if (!on) theme.tray_hidden.push_back(id);
            commit();
        });
    }
}

// A wallpaper preview filling the card's width at y; returns the y below it.
double preview(double y, cairo_surface_t* img) {
    double px = cx0 + cfg.row_pad, py = y + cfg.row_pad;
    cairo_save(cr);
    round_rect(cr, px, py, cx1 - cx0 - 2 * cfg.row_pad, cfg.preview_h, cfg.nav_radius);
    cairo_clip(cr);
    if (img) {
        cairo_translate(cr, px, py);
        cairo_scale(cr, 1 / S, 1 / S);  // the preview is decoded at pixel size
        cairo_set_source_surface(cr, img, 0, 0);
        cairo_paint(cr);
    } else {
        rgb(cr, pal.border);
        cairo_paint(cr);
    }
    cairo_restore(cr);
    return py + cfg.preview_h;
}

void card_transitions();
void page_wallpaper() {
    double pw = cx1 - cx0 - 2 * cfg.row_pad;
    double t = card(txt.wall_card, 3, 0, cfg.preview_h + cfg.row_pad);
    if (!wall_preview || cairo_image_surface_get_width(wall_preview) != int(pw * S)) read_wallpaper(int(pw * S), int(cfg.preview_h * S));
    double y = preview(t, wall_preview);
    double r = label(y, wall_path.empty() ? txt.no_wall : fs::path(wall_live.empty() ? wall_path : wall_live.substr(wall_live.find(':') + 1)).filename().string());
    button(r, y, txt.change_wall, [] { niri_spawn({"nwall", "pick"}); running = false; }, true);
    y += cfg.row_h;  // slideshow, same choices as the picker's footer (wallpaper.slideshow)
    r = label(y, txt.slideshow, txt.slideshow_desc);
    int ss = -1;
    for (int i = 0; i < 5; i++) if (theme.slideshow_min == cfg.slide_min[i]) ss = i;
    segmented(r, y, std::vector<std::string>(txt.slide_opts, txt.slide_opts + 5), ss, [](int i) {
        theme.slideshow_min = cfg.slide_min[i];
        commit();
        niri_spawn({"pkill", "-USR2", "-x", "nwall"});  // nwall starts, changes or stops its timer
    });
    y += cfg.row_h;  // the picker's look (wallpaper.picker)
    r = label(y, txt.picker, txt.picker_desc);
    int pk = 0;
    for (int i = 0; i < 3; i++) if (theme.picker == txt.picker_keys[i]) pk = i;
    segmented(r, y, std::vector<std::string>(txt.picker_opts, txt.picker_opts + 3), pk, [](int i) { theme.picker = txt.picker_keys[i]; commit(); });
    card_transitions();
}

// lock screen: the desktop's still, or an own image picked in `nwall pick lock`; and locking now
void page_lockscreen() {
    double pw = cx1 - cx0 - 2 * cfg.row_pad, y, r;
    double t = card(txt.lock_wall_card, 2, 0, cfg.preview_h + cfg.row_pad);
    if (!lock_preview || cairo_image_surface_get_width(lock_preview) != int(pw * S)) {
        if (lock_preview) cairo_surface_destroy(lock_preview);
        std::string lp = lock_wallpaper_path();
        lock_preview = lp.empty() ? nullptr : to_cover(load_image(lp, int(pw * S)), int(pw * S), int(cfg.preview_h * S));
    }
    y = preview(t, lock_preview);
    bool same = theme.lock_wallpaper.empty();
    r = label(y, same ? txt.lock_same : fs::path(theme.lock_wallpaper).filename().string());
    button(r, y, txt.change_wall, [] { niri_spawn({"nwall", "pick", "lock"}); running = false; }, true);
    y += cfg.row_h;
    r = label(y, txt.lock_same, txt.lock_same_desc);
    toggle(r, y, same, [](bool on) {
        if (!on) { niri_spawn({"nwall", "pick", "lock"}); running = false; return; }  // off = choose an image
        theme.lock_wallpaper.clear();
        commit();
        if (lock_preview) cairo_surface_destroy(lock_preview);
        lock_preview = nullptr;
    });
    t = card(txt.lock_screen_card, 1);
    r = label(t, txt.lock_now, txt.lock_now_desc);
    button(r, t, txt.lock_now, [] { niri_spawn({"nlock"}); running = false; }, true);
}

// live wallpaper: everything below the switch greys out while it is off
void page_live() {
    double t = card(txt.live_card, 5), y, r;
    bool off = !theme.live_enabled;
    r = label(t, txt.live_on, txt.live_on_desc);
    toggle(r, t, theme.live_enabled, [](bool on) { theme.live_enabled = on; commit(); niri_spawn({"pkill", "-USR2", "-x", "nwall"}); });
    y = t + cfg.row_h;
    r = label(y, txt.live_pause, txt.live_pause_desc, off);
    int pi = theme.live_pause == "never" ? 0 : theme.live_pause == "any" ? 2 : 1;
    segmented(r, y, txt.live_pause_opts, pi, [](int i) { theme.live_pause = i == 0 ? "never" : i == 2 ? "any" : "maximized"; commit(); },
              std::vector<bool>(3, off));
    y += cfg.row_h;
    r = label(y, txt.live_battery, txt.live_battery_desc, off);
    toggle(r, y, theme.live_pause_battery, [](bool on) { theme.live_pause_battery = on; commit(); }, off);
    y += cfg.row_h;
    r = label(y, txt.live_scaling, txt.live_scaling_desc, off);
    int si = theme.live_scaling == "fit" ? 1 : theme.live_scaling == "stretch" ? 2 : 0;
    segmented(r, y, txt.live_scaling_opts, si, [](int i) { theme.live_scaling = i == 1 ? "fit" : i == 2 ? "stretch" : "fill"; commit(); },
              std::vector<bool>(3, off));
    y += cfg.row_h;
    r = label(y, txt.live_hwdec, txt.live_hwdec_desc, off);
    toggle(r, y, theme.live_hwdec, [](bool on) { theme.live_hwdec = on; commit(); }, off);
}

void card_transitions() {
    int rows = (WALL_FX_COUNT + 1) / 2;
    double t = card(txt.fx_card, rows + 2), r, y;
    r = label(t, txt.fx_speed, txt.fx_speed_desc);
    char b[16];
    snprintf(b, sizeof b, txt.ms_fmt.c_str(), theme.wall_fx_ms / 1000.0);
    slider(r, t, theme.wall_fx_ms, cfg.fx_ms_min, cfg.fx_ms_max, cfg.fx_ms_step, b, [](double v) { theme.wall_fx_ms = int(v); dirty = true; });
    y = t + cfg.row_h;
    r = label(y, txt.fx_pick);
    button(r, y, txt.fx_none, [] { theme.wall_fx.clear(); theme.wall_fx_none = true; commit(); });
    set_font(L, cfg.value_pt, true);
    button(r - text_size(txt.fx_none).first - 2 * cfg.btn_pad - cfg.row_pad, y, txt.fx_all, [] { theme.wall_fx.clear(); theme.wall_fx_none = false; commit(); });
    y += cfg.row_h;
    double mid = (cx0 + cx1) / 2;
    for (int i = 0; i < WALL_FX_COUNT; i++) {  // two columns of switches
        double ry = y + (i / 2) * cfg.row_h, left = i % 2 ? mid : cx0;
        set_font(L, cfg.label_pt);
        text(left + cfg.row_pad, ry, cfg.row_h, txt.fx_names[i], pal.text);
        std::string key = wall_transitions[i];
        toggle((i % 2 ? cx1 : mid) - cfg.row_pad, ry, wall_fx_on(key), [key](bool on) {
            std::vector<std::string> v;
            for (int k = 0; k < WALL_FX_COUNT; k++)
                if (wall_transitions[k] == key ? on : wall_fx_on(wall_transitions[k])) v.push_back(wall_transitions[k]);
            theme.wall_fx_none = v.empty();
            theme.wall_fx = int(v.size()) == WALL_FX_COUNT ? std::vector<std::string>{} : v;  // all = the default list
            commit();
        });
    }
}

// Charge limit: asusd when it runs (no root), else the kernel file if writable.
std::unique_ptr<sdbus::IConnection> ybus_settings;
std::unique_ptr<sdbus::IProxy> asusd;
bool asusd_ready() {
    if (asusd) return true;
    try {
        if (!ybus_settings) ybus_settings = sdbus::createSystemBusConnection();
        asusd = sdbus::createProxy(*ybus_settings, sdbus::ServiceName{"xyz.ljones.Asusd"}, sdbus::ObjectPath{"/xyz/ljones"});
        asusd->getProperty("ChargeControlEndThreshold").onInterface("xyz.ljones.Platform");
        return true;
    } catch (const sdbus::Error&) { asusd.reset(); return false; }
}

void set_charge_limit(int pct) {
    if (asusd_ready()) {
        try { asusd->setProperty("ChargeControlEndThreshold").onInterface("xyz.ljones.Platform").toValue(uint8_t(pct)); return; }
        catch (const sdbus::Error& e) { fprintf(stderr, "nsettings: charge limit: %s\n", e.what()); }
    }
    std::ofstream f(find_battery() + "/charge_control_end_threshold");
    f << pct;
    if (!f) fprintf(stderr, "nsettings: charge limit: no asusd and the kernel file needs root\n");
}

// ── keyboard backlight: brightness via logind (any laptop), effects via asusd Aura (ASUS) ──
using Rgb = sdbus::Struct<uint8_t, uint8_t, uint8_t>;
using ModeData = sdbus::Struct<uint32_t, uint32_t, Rgb, Rgb, std::string, std::string>;
using ZonePower = sdbus::Struct<uint32_t, bool, bool, bool, bool>;
using LedPower = sdbus::Struct<std::vector<ZonePower>>;
std::unique_ptr<sdbus::IProxy> aura, login_session;
constexpr const char* AURA = "xyz.ljones.Aura";

bool system_bus() {
    if (ybus_settings) return true;
    try { ybus_settings = sdbus::createSystemBusConnection(); return true; } catch (const sdbus::Error&) { return false; }
}

sdbus::IProxy* aura_proxy() {  // the asusd object with the Aura interface (named after the model, so looked up)
    static bool tried;
    if (aura || tried || !system_bus()) return aura.get();
    tried = true;
    try {
        auto root = sdbus::createProxy(*ybus_settings, sdbus::ServiceName{"xyz.ljones.Asusd"}, sdbus::ObjectPath{"/"});
        std::map<sdbus::ObjectPath, std::map<std::string, std::map<std::string, sdbus::Variant>>> objs;
        root->callMethod("GetManagedObjects").onInterface("org.freedesktop.DBus.ObjectManager").storeResultsTo(objs);
        for (auto& [path, ifs] : objs)
            if (ifs.count(AURA)) { aura = sdbus::createProxy(*ybus_settings, sdbus::ServiceName{"xyz.ljones.Asusd"}, path); break; }
    } catch (const sdbus::Error&) {}
    return aura.get();
}

void kbd_set_level(int lv) {
    std::string dir = find_kbd_led();
    if (dir.empty() || !system_bus()) return;
    try {
        if (!login_session) login_session = sdbus::createProxy(*ybus_settings, sdbus::ServiceName{"org.freedesktop.login1"}, sdbus::ObjectPath{"/org/freedesktop/login1/session/auto"});
        login_session->callMethod("SetBrightness").onInterface("org.freedesktop.login1.Session")
            .withArguments(std::string("leds"), std::filesystem::path(dir).filename().string(), uint32_t(lv));
    } catch (const sdbus::Error& e) { fprintf(stderr, "nsettings: keyboard light: %s\n", e.what()); }
    dirty = true;
}

template <class T> T aura_get(const char* prop, T def) {
    try { return aura_proxy() ? aura->getProperty(prop).onInterface(AURA).get<T>() : def; } catch (const sdbus::Error&) { return def; }
}
template <class T> void aura_set(const char* prop, const T& v) {
    try { if (aura_proxy()) aura->setProperty(prop).onInterface(AURA).toValue(v); } catch (const sdbus::Error& e) { fprintf(stderr, "nsettings: %s: %s\n", prop, e.what()); }
    dirty = true;
}

// hue 0..360, sat 0..1 at full value <-> 0xRRGGBB
uint32_t hs_rgb(double h, double sat) {
    double c = sat, x = c * (1 - std::fabs(std::fmod(h / 60, 2) - 1)), m = 1 - c, r = 0, g = 0, b = 0;
    int k = int(h / 60) % 6;
    if (k == 0) r = c, g = x; else if (k == 1) r = x, g = c; else if (k == 2) g = c, b = x;
    else if (k == 3) g = x, b = c; else if (k == 4) r = x, b = c; else r = c, b = x;
    auto byte = [m](double v) { return uint32_t(std::lround((v + m) * 255)); };
    return byte(r) << 16 | byte(g) << 8 | byte(b);
}
void rgb_hs(uint32_t c, double& h, double& sat) {
    double r = (c >> 16) / 255.0, g = (c >> 8 & 255) / 255.0, b = (c & 255) / 255.0;
    double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    sat = mx > 0 ? d / mx : 0;
    h = d == 0 ? 0 : mx == r ? 60 * std::fmod((g - b) / d + 6, 6) : mx == g ? 60 * ((b - r) / d + 2) : 60 * ((r - g) / d + 4);
}

// What the picker shows while dragging (sent to asusd on release); -1 = show the keyboard's colour.
int64_t kb_shown[2] = {-1, -1};

// Two rows for colour `which` (0 = first, 1 = breathe's second): preview + hue bar, saturation bar.
void colour_picker(double& y, int which, const ModeData& md, bool disabled) {
    const Rgb& cur = which == 0 ? md.get<2>() : md.get<3>();
    uint32_t c = kb_shown[which] >= 0 ? uint32_t(kb_shown[which]) : uint32_t(cur.get<0>()) << 16 | uint32_t(cur.get<1>()) << 8 | cur.get<2>();
    double h, sat;
    rgb_hs(c, h, sat);
    char hex[16];
    snprintf(hex, sizeof hex, txt.hex_fmt.c_str(), c);
    auto send = [which, md](uint32_t col) {
        after_commit = [which, md, col] {  // on release
            ModeData d = md;
            Rgb v{uint8_t(col >> 16), uint8_t(col >> 8 & 255), uint8_t(col & 255)};
            (which == 0 ? d.get<2>() : d.get<3>()) = v;
            aura_set("LedModeData", d);
            kb_shown[which] = -1;
        };
    };
    auto bar = [&](double yy, auto stop_colour, double t, auto on_pos) {  // a gradient track with a knob
        double right = cx1 - cfg.row_pad, x1 = right - cfg.value_w, x0 = x1 - cfg.slider_w, cy = yy + cfg.row_h / 2.0, hh = cfg.track_h * 2.5;
        cairo_pattern_t* g = cairo_pattern_create_linear(x0, 0, x1, 0);
        for (int i = 0; i <= cfg.hue_steps; i++) {
            uint32_t sc = stop_colour(double(i) / cfg.hue_steps);
            cairo_pattern_add_color_stop_rgb(g, double(i) / cfg.hue_steps, (sc >> 16) / 255.0, (sc >> 8 & 255) / 255.0, (sc & 255) / 255.0);
        }
        round_rect(cr, x0, cy - hh / 2, x1 - x0, hh, hh / 2);
        cairo_set_source(cr, g);
        if (disabled) cairo_paint_with_alpha(cr, 0.3); else cairo_fill(cr);
        cairo_new_path(cr);
        cairo_pattern_destroy(g);
        cairo_arc(cr, x0 + (x1 - x0) * t, cy, cfg.knob / 2.0, 0, 2 * M_PI);
        fill(disabled ? pal.muted : pal.text);
        auto at = [x0, x1](double px) { return std::clamp((px - x0) / (x1 - x0), 0.0, 1.0); };
        add_hit({x0 - cfg.knob, cy - cfg.knob, x1 + cfg.knob, cy + cfg.knob, 0,
                 [=](double px, double) { on_pos(at(px)); }, [=](double px, double) { on_pos(at(px)); },
                 [=](int dir) { on_pos(std::clamp(t + dir * 0.03, 0.0, 1.0)); commit(); }, nullptr, disabled});
        return right;
    };
    double r = label(y, which == 0 ? txt.kb_colour : txt.kb_colour2, hex, disabled);
    double right = bar(y, [](double t) { return hs_rgb(t * 359.9, 1); }, h / 360.0,
                       [which, sat, send](double t) { uint32_t col = hs_rgb(t * 359.9, std::max(sat, 0.05)); kb_shown[which] = col; send(col); dirty = true; });
    cairo_new_sub_path(cr);  // preview
    cairo_arc(cr, right - cfg.swatch / 2.0, y + cfg.row_h / 2.0, cfg.swatch / 2.0 - 1, 0, 2 * M_PI);
    fill(c);
    (void)r;
    y += cfg.row_h;
    label(y, txt.kb_sat, "", disabled);
    bar(y, [h](double t) { return hs_rgb(h, t); }, sat,
        [which, h, send](double t) { uint32_t col = hs_rgb(h, t); kb_shown[which] = col; send(col); dirty = true; });
    y += cfg.row_h;
}

void page_keyboard() {
    std::string dir = find_kbd_led();
    if (dir.empty()) { label(card(txt.kb_card, 1), txt.kb_none, "", true); return; }
    int mx = std::max(1, kbd_read(dir, "max_brightness")), lv = std::max(0, kbd_read(dir, "brightness"));
    double t = card(txt.kb_card, 1);
    double r = label(t, txt.kb_bright);
    if (mx == 3) segmented(r, t, {txt.kb_levels[0], txt.kb_levels[1], txt.kb_levels[2], txt.kb_levels[3]}, lv, [](int i) { kbd_set_level(i); });
    else {
        char b[16];
        snprintf(b, sizeof b, txt.kb_level_fmt.c_str(), lv);
        slider(r, t, lv, 0, mx, 1, b, [](double v) { kbd_set_level(int(v)); });
    }
    if (!aura_proxy()) return;  // effects need asusd

    auto modes = aura_get<std::vector<uint32_t>>("SupportedBasicModes", {});
    ModeData md = aura_get<ModeData>("LedModeData", ModeData{});
    uint32_t mode = aura_get<uint32_t>("LedMode", 0);
    bool has_colour = mode == 0 || mode == 1, has_speed = mode != 0;
    t = card(txt.kb_fx_card, 1 + (has_colour ? 1 + 2 * (mode == 1 ? 2 : 1) : 0) + (has_speed ? 1 : 0));
    double y = t;
    r = label(y, txt.kb_mode);
    std::vector<std::string> names;
    int sel = -1;
    for (size_t i = 0; i < modes.size(); i++) {
        names.push_back(txt.kb_modes.count(modes[i]) ? txt.kb_modes[modes[i]] : std::to_string(modes[i]));
        if (modes[i] == mode) sel = int(i);
    }
    segmented(r, y, names, sel, [modes](int i) { aura_set("LedMode", modes[i]); });
    y += cfg.row_h;
    if (has_colour) {  // any colour: hue and saturation bars (keyboards light at full value)
        r = label(y, txt.kb_follow, txt.kb_follow_desc);
        toggle(r, y, theme.kbd_accent, [md](bool on) {
            theme.kbd_accent = on;
            if (on) {  // apply now; nbar keeps it in step afterwards
                ModeData d = md;
                d.get<2>() = Rgb{uint8_t(pal.accent >> 16), uint8_t(pal.accent >> 8 & 255), uint8_t(pal.accent & 255)};
                aura_set("LedModeData", d);
            }
            commit();
        });
        y += cfg.row_h;
        for (int which = 0; which < (mode == 1 ? 2 : 1); which++)  // breathe fades between two colours
            colour_picker(y, which, md, theme.kbd_accent && which == 0);
    }
    if (has_speed) {
        r = label(y, txt.kb_speed);
        int si = 1;
        for (int i = 0; i < 3; i++) if (md.get<4>() == txt.kb_speeds[i]) si = i;
        segmented(r, y, {txt.kb_speed_names[0], txt.kb_speed_names[1], txt.kb_speed_names[2]}, si, [md](int i) {
            ModeData d = md;
            d.get<4>() = txt.kb_speeds[i];
            aura_set("LedModeData", d);
        });
    }

    // when it is lit: one switch per state, for every zone at once
    LedPower lp = aura_get<LedPower>("LedPower", LedPower{});
    auto& zones = lp.get<0>();
    if (zones.empty()) return;
    t = card(txt.kb_when, 2);
    std::string labels[4] = {txt.kb_awake, txt.kb_sleep, txt.kb_boot, txt.kb_shutdown};
    double mid = (cx0 + cx1) / 2;
    for (int i = 0; i < 4; i++) {
        double ry = t + (i / 2) * cfg.row_h, left = i % 2 ? mid : cx0;
        set_font(L, cfg.label_pt);
        text(left + cfg.row_pad, ry, cfg.row_h, labels[i], pal.text);
        // ZonePower is (zone, boot, awake, sleep, shutdown)
        int field = i == 0 ? 2 : i == 1 ? 3 : i == 2 ? 1 : 4;
        auto get = [](const ZonePower& z, int f) { return f == 1 ? z.get<1>() : f == 2 ? z.get<2>() : f == 3 ? z.get<3>() : z.get<4>(); };
        bool on = get(zones[0], field);
        toggle((i % 2 ? cx1 : mid) - cfg.row_pad, ry, on, [lp, field](bool v) {
            LedPower n = lp;
            for (auto& z : n.get<0>()) {
                if (field == 1) z.get<1>() = v; else if (field == 2) z.get<2>() = v; else if (field == 3) z.get<3>() = v; else z.get<4>() = v;
            }
            aura_set("LedPower", n);
        });
    }
}

void card_battery() {
    BatteryInfo b = read_battery();
    if (!b.present) return;
    bool can_once = asusd_ready();
    int rows = 4 + (b.limit >= 0 ? 1 : 0) + (can_once ? 2 : 0);
    double t = card(txt.bat_info, rows, cfg.chart_h + 2 * cfg.chart_pad);
    char s[96];
    if (b.status == "Charging") snprintf(s, sizeof s, "%s", txt.st_charging.c_str());
    else if (b.status == "Full") snprintf(s, sizeof s, "%s", txt.st_full.c_str());
    else if (b.ac && b.limit > 0) snprintf(s, sizeof s, txt.st_held.c_str(), b.limit);
    else snprintf(s, sizeof s, "%s", (b.ac ? txt.st_plugged : txt.st_discharging).c_str());
    double r = label(t, txt.bat_status, live(s));
    set_font(L, cfg.value_pt, true);
    text(r, t, cfg.row_h, std::to_string(b.percent) + "%", pal.text, 2);
    double y = t + cfg.row_h;
    char cap[64] = "";
    if (b.health >= 0) snprintf(cap, sizeof cap, txt.bat_cap_fmt.c_str(), b.full_ah, b.design_ah);
    r = label(y, txt.bat_health, live(cap));
    char h[16];
    snprintf(h, sizeof h, txt.bat_health_fmt.c_str(), (b.health + 5) / 10);
    set_font(L, cfg.value_pt, true);
    text(r, y, cfg.row_h, b.health >= 0 ? h : txt.bat_unknown, b.health >= 800 ? pal.accent : pal.warn, 2);
    y += cfg.row_h;
    r = label(y, txt.bat_cycles);
    set_font(L, cfg.value_pt);
    text(r, y, cfg.row_h, b.cycles >= 0 ? std::to_string(b.cycles) : txt.bat_unknown, pal.text, 2);
    y += cfg.row_h;
    r = label(y, txt.bat_model);
    text(r, y, cfg.row_h, b.model.empty() ? txt.bat_unknown : b.model, pal.text, 2);
    y += cfg.row_h;
    if (b.limit >= 0) {
        r = label(y, txt.bat_limit, txt.bat_limit_desc);
        char l[16];
        snprintf(l, sizeof l, txt.pct_fmt.c_str(), b.limit);
        slider(r, y, b.limit, cfg.limit_min, cfg.limit_max, cfg.limit_step, l, [](double v) { set_charge_limit(int(v)); dirty = true; });
        y += cfg.row_h;
    }
    if (can_once) {
        r = label(y, txt.bat_once, txt.bat_once_desc);
        button(r, y, txt.bat_once_btn, [] {
            try { asusd->callMethod("OneShotFullCharge").onInterface("xyz.ljones.Platform"); dirty = true; }
            catch (const sdbus::Error& e) { fprintf(stderr, "nsettings: full charge: %s\n", e.what()); }
        });
        y += cfg.row_h;
        // asusd's own profile switching on plug / unplug: it overrides the profile you chose (and nbar restores at login)
        static int follows = -1;  // read once, a D-Bus call per frame is too much
        if (follows < 0) {
            try { follows = asusd->getProperty("ChangePlatformProfileOnAc").onInterface("xyz.ljones.Platform").get<bool>(); }
            catch (const sdbus::Error&) { follows = 0; }
        }
        r = label(y, txt.bat_follow, txt.bat_follow_desc);
        toggle(r, y, follows == 1, [](bool on) {
            try {
                for (auto prop : {"ChangePlatformProfileOnAc", "ChangePlatformProfileOnBattery"})
                    asusd->setProperty(prop).onInterface("xyz.ljones.Platform").toValue(on);
                follows = on;
            } catch (const sdbus::Error& e) { fprintf(stderr, "nsettings: profile on AC: %s\n", e.what()); }
            dirty = true;
        });
        y += cfg.row_h;
    }
    // health history chart
    double x0 = cx0 + cfg.row_pad, x1 = cx1 - cfg.row_pad, y0 = y + 2 * cfg.chart_pad, y1 = y + cfg.chart_h;  // title above, dates below
    set_font(L, cfg.desc_pt);
    text(x0, y, cfg.chart_pad * 2, txt.bat_history, pal.muted);
    auto pts = read_health_log();
    if (pts.size() < 2) { text(x0, y0, y1 - y0, txt.bat_history_empty, pal.muted); return; }
    int lo = 1000;
    for (auto& p : pts) lo = std::min(lo, p.health);
    lo = std::max(0, lo - 50);  // a little room under the lowest point
    auto px = [&](size_t i) { return x0 + (x1 - x0) * double(i) / (pts.size() - 1); };
    auto py = [&](int hh) { return y1 - (y1 - y0 - cfg.chart_pad) * double(std::min(hh, 1000) - lo) / (1000 - lo); };
    cairo_new_path(cr);
    for (size_t i = 0; i < pts.size(); i++) cairo_line_to(cr, px(i), py(pts[i].health));
    rgb(cr, pal.accent);
    cairo_set_line_width(cr, cfg.line_w * 2);
    cairo_stroke(cr);
    cairo_arc(cr, px(pts.size() - 1), py(pts.back().health), cfg.chart_dot, 0, 2 * M_PI);
    fill(pal.accent);
    set_font(L, cfg.desc_pt);
    text(x0, y1, cfg.chart_pad * 2, pts.front().day, pal.muted);
    text(x1, y1, cfg.chart_pad * 2, pts.back().day, pal.muted, 2);
}

// ── digital wellbeing ──
std::string d_title(int days_ago) {
    if (days_ago == 0) return txt.wb_today;
    if (days_ago == 1) return txt.wb_yesterday;
    return wb_date(days_ago, txt.wb_day_fmt.c_str());
}
int wb_sel = 1;  // the day shown under the chart, in days ago (1 = yesterday)

std::string dur(int64_t ms) { return wb_dur(ms, txt.dur_hm, txt.dur_m); }
std::vector<std::map<std::string, int64_t>> wb_days() {  // [0] today .. [6] six days ago
    std::vector<std::map<std::string, int64_t>> days;
    for (int d = 0; d < 7; d++) days.push_back(wb_load(wb_date(d)));
    return days;
}

void page_screentime() {
    auto days = wb_days();
    auto value = [&](double y, const std::string& v, bool strong = false) {
        set_font(L, cfg.value_pt, strong);
        text(cx1 - cfg.row_pad, y, cfg.row_h, v, strong ? pal.text : pal.muted, 2);
    };
    double t = card(txt.wb_overview, 2);
    label(t, txt.wb_today);
    value(t, dur(wb_total(days[0])), true);
    label(t + cfg.row_h, txt.wb_yesterday);
    value(t + cfg.row_h, dur(wb_total(days[1])));

    WbWeek w = wb_week(days);
    auto top = wb_top(w.apps, cfg.wb_top);
    t = card(txt.wb_week, 2 + int(top.size()));
    label(t, txt.wb_total);
    value(t, dur(w.total), true);
    label(t + cfg.row_h, txt.wb_avg);
    value(t + cfg.row_h, dur(w.avg));
    for (size_t i = 0; i < top.size(); i++) {
        char b[160];
        snprintf(b, sizeof b, txt.wb_top_fmt.c_str(), int(i + 1), top[i].first.c_str());
        label(t + (2 + i) * cfg.row_h, b);
        value(t + (2 + i) * cfg.row_h, dur(top[i].second));
    }

    // chart: oldest left, today right; click a day for its apps below
    auto apps = wb_top(days[wb_sel], cfg.wb_day_apps);
    int rows = 1 + std::max<int>(1, apps.size());
    t = card(txt.wb_days, rows, 0, cfg.wb_chart_h + cfg.row_h);
    int64_t peak = 1;
    for (auto& d : days) peak = std::max(peak, wb_total(d));
    double x0 = cx0 + cfg.row_pad, x1 = cx1 - cfg.row_pad, cw = (x1 - x0) / 7, bw = cw * cfg.wb_bar_fill / 100.0, base = t + cfg.wb_chart_h;
    for (int i = 0; i < 7; i++) {
        int d = 6 - i;
        double h = std::max(double(cfg.track_h), (cfg.wb_chart_h - cfg.row_pad) * double(wb_total(days[d])) / peak), x = x0 + i * cw + (cw - bw) / 2;
        round_rect(cr, x, base - h, bw, h, std::min(bw, h) / 4);
        fill(d == wb_sel ? pal.accent : pal.border);
        set_font(L, cfg.desc_pt, d == wb_sel);
        text(x0 + i * cw + cw / 2, base, cfg.row_h, wb_date(d, "%a"), d == wb_sel ? pal.text : pal.muted, 1);
        add_hit({x0 + i * cw, t, x0 + (i + 1) * cw, base + cfg.row_h, 0, [d](double, double) { wb_sel = d; dirty = true; }, nullptr,
                 [](int dir) { wb_sel = std::clamp(wb_sel - dir, 0, 6); dirty = true; }, nullptr}, i == 0);
    }
    double y = base + cfg.row_h;
    label(y, d_title(wb_sel));
    value(y, dur(wb_total(days[wb_sel])), true);
    y += cfg.row_h;
    if (apps.empty()) label(y, txt.wb_nothing, "", true);
    for (auto& [a, ms] : apps) {
        label(y, a);
        value(y, dur(ms));
        y += cfg.row_h;
    }

    t = card(txt.wb_options, 1);
    double r = label(t, txt.wb_report, txt.wb_report_desc);
    toggle(r, t, theme.wb_report, [](bool on) { theme.wb_report = on; commit(); });
}

// break reminders: nbar counts the screen time and shows the alert (theme break.*)
void page_breaks() {
    bool off = !theme.break_on;
    double t = card(txt.break_card, 6), r, y;
    std::string stats = txt.break_on_desc;  // on: today's breaks (nbar's break clock file)
    {
        std::ifstream f(state_home() + "/niri-dots/breaks");
        int64_t skip;
        int taken = 0, skipped = 0;
        std::string day;
        if (f >> skip >> skip >> skip >> skip >> skip >> skip >> taken >> skipped >> day && day == wb_date(0) && theme.break_on) {
            char sb[96];
            snprintf(sb, sizeof sb, txt.break_stats_fmt.c_str(), taken, skipped);
            stats = sb;
        }
    }
    r = label(t, txt.break_on, stats);
    toggle(r, t, theme.break_on, [](bool on) { theme.break_on = on; commit(); });
    y = t + cfg.row_h;
    r = label(y, txt.break_every, "", off);
    char b[48];
    snprintf(b, sizeof b, txt.minutes_fmt.c_str(), theme.break_every);
    slider(r, y, theme.break_every, cfg.break_every_min, cfg.break_every_max, cfg.saver_step, b,
           [](double v) { theme.break_every = int(v); dirty = true; }, off);
    y += cfg.row_h;
    r = label(y, txt.break_len, "", off);
    int sec = theme.break_len;
    if (sec < 60) snprintf(b, sizeof b, txt.secs_fmt.c_str(), sec);
    else if (sec % 60 == 0) snprintf(b, sizeof b, txt.minutes_fmt.c_str(), sec / 60);
    else snprintf(b, sizeof b, txt.mins_secs_fmt.c_str(), sec / 60, sec % 60);
    slider(r, y, sec, cfg.break_len_min, cfg.break_len_max, cfg.break_len_step, b,
           [](double v) { theme.break_len = int(v); dirty = true; }, off);
    y += cfg.row_h;
    r = label(y, txt.break_wait, "", off);
    int wi = -1;
    for (int i = 0; i < 3; i++) if (theme.break_wait == cfg.break_wait_min[i]) wi = i;
    segmented(r, y, {txt.break_wait_opts[0], txt.break_wait_opts[1], txt.break_wait_opts[2]}, wi,
              [](int i) { theme.break_wait = cfg.break_wait_min[i]; commit(); }, {off, off, off});
    y += cfg.row_h;
    r = label(y, txt.break_waits, "", off);
    segmented(r, y, {txt.break_waits_opts[0], txt.break_waits_opts[1], txt.break_waits_opts[2], txt.break_waits_opts[3]},
              std::clamp(theme.break_waits, 0, 3), [](int i) { theme.break_waits = i; commit(); }, {off, off, off, off});
    y += cfg.row_h;
    r = label(y, txt.break_sound, txt.break_sound_desc, off);
    toggle(r, y, theme.break_sound, [](bool on) { theme.break_sound = on; commit(); }, off);
}

// daily app limits: nbar shows an alert when the app in use reaches its time today (theme limit.<app>)
void page_limits() {
    WbWeek w = wb_week(wb_days());
    std::vector<std::string> limit_list;
    for (auto& [a, ms] : wb_top(w.apps, cfg.app_limit_rows)) limit_list.push_back(a);
    for (auto& [a, m] : theme.app_limits) if (std::find(limit_list.begin(), limit_list.end(), a) == limit_list.end()) limit_list.push_back(a);
    double t = card(txt.limit_card, std::max<int>(1, limit_list.size())), r;
    if (limit_list.empty()) label(t, txt.wb_nothing, "", true);
    for (size_t i = 0; i < limit_list.size(); i++) {
        const std::string app = limit_list[i];
        double ry = t + i * cfg.row_h;
        auto it = theme.app_limits.find(app);
        int m = it == theme.app_limits.end() ? 0 : it->second;
        r = label(ry, app);
        slider(r, ry, m, 0, cfg.app_limit_max, cfg.app_limit_step, m ? dur(m * 60000LL) : txt.limit_off, [app](double v) {
            if (v > 0) theme.app_limits[app] = int(v); else theme.app_limits.erase(app);
            dirty = true;
        });
    }
}

void page_game() {
    double t = card(txt.game_card, 5);
    double r = label(t, txt.game_toggle, txt.game_toggle_desc);
    button(r, t, txt.game_switch, [] { niri_spawn({"pkill", "--signal", "SIGRTMIN+2", "-x", "nbar"}); }, true);
    double y = t + cfg.row_h;
    r = label(y, txt.game_profile);
    int sel = -1;
    for (int i = 0; i < 3; i++) if (theme.game_profile == txt.profile_keys[i]) sel = i;
    segmented(r, y, {txt.profiles[0], txt.profiles[1], txt.profiles[2]}, sel, [](int i) { theme.game_profile = txt.profile_keys[i]; commit(); });
    y += cfg.row_h;
    r = label(y, txt.game_dnd, txt.game_dnd_desc);
    toggle(r, y, theme.game_dnd, [](bool on) { theme.game_dnd = on; commit(); });
    y += cfg.row_h;
    r = label(y, txt.game_hide);
    toggle(r, y, theme.game_hide_bar, [](bool on) { theme.game_hide_bar = on; commit(); });
    y += cfg.row_h;
    r = label(y, txt.game_pause, txt.game_pause_desc);
    toggle(r, y, theme.game_pause_idle, [](bool on) { theme.game_pause_idle = on; commit(); });

    // overlay: where and how it looks; Preview shows it so every change is visible as you make it
    bool custom = theme.ov_pos == "custom";
    t = card(txt.ov_card, 12);
    r = label(t, txt.ov_now, txt.ov_now_desc);
    button(r, t, txt.ov_switch, [] { niri_spawn({"pkill", "--signal", "SIGRTMIN+4", "-x", "nbar"}); }, true);
    y = t + cfg.row_h;
    r = label(y, txt.ov_where);
    int sel2 = 0;
    for (int i = 0; i < 6; i++) if (theme.ov_pos == txt.ov_spot_keys[i]) sel2 = i;
    segmented(r, y, std::vector<std::string>(txt.ov_spots, txt.ov_spots + 6), sel2, [](int i) { theme.ov_pos = txt.ov_spot_keys[i]; commit(); });
    y += cfg.row_h;
    int* xy[2] = {&theme.ov_x, &theme.ov_y};
    const std::string* xyn[2] = {&txt.ov_x, &txt.ov_y};
    for (int i = 0; i < 2; i++, y += cfg.row_h) {
        r = label(y, *xyn[i], "", !custom);
        int* v = xy[i];
        slider(r, y, *v, 0, 100, 1, pct(*v / 100.0), [v](double n) { *v = int(n); dirty = true; }, !custom);
    }
    r = label(y, txt.ov_style);
    int si = 0;
    for (int i = 0; i < 5; i++) if (theme.ov_style == txt.ov_style_keys[i]) si = i;
    segmented(r, y, std::vector<std::string>(txt.ov_styles, txt.ov_styles + 5), si, [](int i) { theme.ov_style = txt.ov_style_keys[i]; commit(); });
    y += cfg.row_h;
    r = label(y, txt.ov_opacity);
    slider(r, y, theme.ov_opacity, 0, 100, 5, pct(theme.ov_opacity / 100.0), [](double n) { theme.ov_opacity = int(n); dirty = true; });
    y += cfg.row_h;
    r = label(y, txt.ov_alpha, txt.ov_alpha_desc);
    slider(r, y, theme.ov_alpha, 10, 100, 5, pct(theme.ov_alpha / 100.0), [](double n) { theme.ov_alpha = int(n); dirty = true; });
    y += cfg.row_h;
    r = label(y, txt.ov_size);
    slider(r, y, theme.ov_size, 60, 200, 10, pct(theme.ov_size / 100.0), [](double n) { theme.ov_size = int(n); dirty = true; });
    y += cfg.row_h;
    r = label(y, txt.ov_border);
    int bi = 0;
    for (int i = 0; i < 3; i++) if (theme.ov_border == txt.ov_border_keys[i]) bi = i;
    segmented(r, y, {txt.ov_borders[0], txt.ov_borders[1], txt.ov_borders[2]}, bi, [](int i) { theme.ov_border = txt.ov_border_keys[i]; commit(); });
    y += cfg.row_h;
    r = label(y, txt.ov_border_w, "", theme.ov_border == "none");
    slider(r, y, theme.ov_border_w, 1, 6, 1, std::to_string(theme.ov_border_w) + " px", [](double n) { theme.ov_border_w = int(n); dirty = true; }, theme.ov_border == "none");
    y += cfg.row_h;
    r = label(y, txt.ov_corner);
    slider(r, y, theme.ov_corner, 0, 30, 1, std::to_string(theme.ov_corner) + " px", [](double n) { theme.ov_corner = int(n); dirty = true; });
    y += cfg.row_h;
    r = label(y, txt.ov_layout);
    segmented(r, y, {txt.ov_layouts[0], txt.ov_layouts[1]}, theme.ov_row, [](int i) { theme.ov_row = i == 1; commit(); });

    t = card(txt.ov_items_card, (OVERLAY_ITEMS + 1) / 2 + 2);
    r = label(t, txt.ov_pick);
    button(r, t, txt.ov_none, [] { for (auto m : overlay_items) theme.ov_show[m] = false; commit(); });
    set_font(L, cfg.value_pt, true);
    button(r - text_size(txt.ov_none).first - 2 * cfg.btn_pad - cfg.row_pad, t, txt.ov_all, [] { for (auto m : overlay_items) theme.ov_show[m] = true; commit(); });
    double mid = (cx0 + cx1) / 2;
    for (int i = 0; i < OVERLAY_ITEMS; i++) {
        double ry = t + cfg.row_h + (i / 2) * cfg.row_h, left = i % 2 ? mid : cx0;
        set_font(L, cfg.label_pt);
        text(left + cfg.row_pad, ry, cfg.row_h, txt.ov_names[i], pal.text, 0, int(mid - cx0 - 2 * cfg.row_pad - cfg.switch_w - 8));
        std::string key = overlay_items[i];
        toggle((i % 2 ? cx1 : mid) - cfg.row_pad, ry, overlay_shows(key), [key](bool on) { theme.ov_show[key] = on; commit(); });
    }
    label(t + cfg.row_h + (OVERLAY_ITEMS + 1) / 2 * cfg.row_h, "", txt.ov_fps_note);
}

void row_value(double right, double y, const std::string& v, uint32_t c);
void page_applock() {
    double t = card(txt.applock_card, 2);
    double r = label(t, txt.applock_toggle, txt.applock_toggle_desc);
    row_value(r, t, txt.applock_key, 0);
    double y = t + cfg.row_h;
    r = label(y, txt.applock_pw, txt.applock_pw_desc);
    toggle(r, y, theme.app_lock_password, [](bool on) { theme.app_lock_password = on; commit(); });

    t = card(txt.applock_rules_card, 2);
    label(t, txt.applock_switch, txt.applock_switch_desc);
    label(t + cfg.row_h, txt.applock_close, txt.applock_close_desc);
}

std::vector<std::string> tray_names;  // background apps running now (the bar's tray), for Max's never-pause list
std::vector<std::pair<std::string, std::string>> tray_ids;  // the same apps' Ids and titles, for the bar's hide list

void read_tray_apps() {
    tray_names.clear();
    tray_ids.clear();
    try {
        if (!sbus) sbus = sdbus::createSessionBusConnection();
        auto w = sdbus::createProxy(*sbus, sdbus::ServiceName{"org.kde.StatusNotifierWatcher"}, sdbus::ObjectPath{"/StatusNotifierWatcher"});
        auto items = w->getProperty("RegisteredStatusNotifierItems").onInterface("org.kde.StatusNotifierWatcher").get<std::vector<std::string>>();
        for (auto& it : items) {  // "service/path"
            size_t sl = it.find('/');
            auto p = sdbus::createProxy(*sbus, sdbus::ServiceName{it.substr(0, sl)}, sdbus::ObjectPath{sl == std::string::npos ? "/StatusNotifierItem" : it.substr(sl)});
            sdbus::Variant v;  // a hung (or battery-saver-paused) app must not freeze Settings
            p->callMethod("Get").onInterface("org.freedesktop.DBus.Properties").withTimeout(std::chrono::milliseconds(cfg.tray_call_ms))
                .withArguments(std::string("org.kde.StatusNotifierItem"), std::string("Title")).storeResultsTo(v);
            std::string title = v.containsValueOfType<std::string>() ? v.get<std::string>() : "";
            if (!title.empty() && std::find(tray_names.begin(), tray_names.end(), title) == tray_names.end()) tray_names.push_back(title);
            p->callMethod("Get").onInterface("org.freedesktop.DBus.Properties").withTimeout(std::chrono::milliseconds(cfg.tray_call_ms))
                .withArguments(std::string("org.kde.StatusNotifierItem"), std::string("Id")).storeResultsTo(v);
            if (v.containsValueOfType<std::string>() && !v.get<std::string>().empty()) tray_ids.push_back({v.get<std::string>(), title});
        }
    } catch (const sdbus::Error&) {}  // no bar running (no watcher), or an app gone meanwhile
    for (auto& k : theme.saver_keep)  // kept apps stay listed even when not running
        if (std::find(tray_names.begin(), tray_names.end(), k) == tray_names.end()) tray_names.push_back(k);
}

void page_battery() {
    card_battery();  // health first, then the warnings
    double t = card(txt.bat_card, 2), r, y;
    r = label(t, txt.bat_warn, txt.bat_warn_desc);
    toggle(r, t, theme.bat_warnings, [](bool on) { theme.bat_warnings = on; commit(); });
    y = t + cfg.row_h;
    r = label(y, txt.bat_suspend, txt.bat_suspend_desc);
    char b[16];
    snprintf(b, sizeof b, txt.pct_fmt.c_str(), theme.bat_suspend);
    slider(r, y, theme.bat_suspend, 0, cfg.suspend_max, 1, theme.bat_suspend ? b : txt.never, [](double v) { theme.bat_suspend = int(v); dirty = true; });
}

// battery saver: the level, then a switch per action (nbar, nwall, nidle and niri follow theme.conf)
void page_saver() {
    double t = card(txt.saver_card, 1), r, y;
    char b[16];
    r = label(t, txt.saver_level, txt.saver_level_desc);
    segmented(r, t, {txt.saver_levels[0], txt.saver_levels[1], txt.saver_levels[2]}, theme.saver, [](int i) { theme.saver = i; commit(); });
    auto minutes = [](int m) { char b[24]; snprintf(b, sizeof b, txt.minutes_fmt.c_str(), m); return std::string(b); };

    t = card(txt.saver_medium_card, (SAVER_MEDIUM + 1) / 2 + 2);
    switch_grid(t, saver_medium_actions, txt.saver_medium_names, SAVER_MEDIUM, theme.saver_on);
    y = t + (SAVER_MEDIUM + 1) / 2 * cfg.row_h;
    r = label(y, txt.saver_dim, "", saver_skips("dim"));
    snprintf(b, sizeof b, txt.pct_fmt.c_str(), theme.saver_dim);
    slider(r, y, theme.saver_dim, 0, cfg.saver_dim_max, cfg.saver_step, b, [](double v) { theme.saver_dim = int(v); dirty = true; }, saver_skips("dim"));
    y += cfg.row_h;
    r = label(y, txt.saver_idle_m, "", saver_skips("idle"));
    slider(r, y, theme.saver_idle_medium, 1, cfg.saver_idle_top, 1, minutes(theme.saver_idle_medium),
           [](double v) { theme.saver_idle_medium = int(v); dirty = true; }, saver_skips("idle"));

    t = card(txt.saver_max_card, (SAVER_MAX + 1) / 2 + 2);
    switch_grid(t, saver_max_actions, txt.saver_max_names, SAVER_MAX, theme.saver_on);
    y = t + (SAVER_MAX + 1) / 2 * cfg.row_h;
    r = label(y, txt.saver_cap, "", saver_skips("cap"));
    snprintf(b, sizeof b, txt.pct_fmt.c_str(), theme.saver_cap);
    slider(r, y, theme.saver_cap, cfg.saver_step, 100, cfg.saver_step, b, [](double v) { theme.saver_cap = int(v); dirty = true; }, saver_skips("cap"));
    y += cfg.row_h;
    r = label(y, txt.saver_idle_x, "", saver_skips("idle"));
    slider(r, y, theme.saver_idle_max, 1, cfg.saver_idle_top, 1, minutes(theme.saver_idle_max),
           [](double v) { theme.saver_idle_max = int(v); dirty = true; }, saver_skips("idle"));

    // Max never pauses: a switch per background app (on = keep it running)
    int n = std::max<int>(1, tray_names.size());
    t = card(txt.saver_keep_card, (n + 1) / 2 + 1);
    label(t, txt.saver_keep_desc, "", true);
    if (tray_names.empty()) label(t + cfg.row_h, txt.saver_keep_none, "", true);
    double mid = (cx0 + cx1) / 2;
    for (size_t i = 0; i < tray_names.size(); i++) {
        double ry = t + (1 + i / 2) * cfg.row_h, left = i % 2 ? mid : cx0;
        set_font(L, cfg.label_pt);
        text(left + cfg.row_pad, ry, cfg.row_h, tray_names[i], pal.text, 0, int(mid - cx0 - 3 * cfg.row_pad - cfg.switch_w));
        std::string name = tray_names[i];
        bool kept = std::find(theme.saver_keep.begin(), theme.saver_keep.end(), name) != theme.saver_keep.end();
        toggle((i % 2 ? cx1 : mid) - cfg.row_pad, ry, kept, [name](bool on) {
            std::erase(theme.saver_keep, name);
            if (on) theme.saver_keep.push_back(name);
            commit();
        });
    }
}

void page_notifications() {
    double t = card(txt.notif_card, 3);
    double r = label(t, txt.dnd, txt.dnd_desc);
    toggle(r, t, dnd, [](bool on) { notif_call("SetDnd", on); });
    double y = t + cfg.row_h;
    char b[64];
    snprintf(b, sizeof b, txt.history_fmt.c_str(), notif_count);
    r = label(y, txt.history, live(b));
    button(r, y, txt.clear, [] { notif_call("Clear"); });
    y += cfg.row_h;
    r = label(y, txt.notif_popup, txt.notif_popup_desc);
    snprintf(b, sizeof b, txt.secs_fmt.c_str(), theme.notify_timeout);
    slider(r, y, theme.notify_timeout, cfg.popup_min, cfg.popup_max, 1, b, [](double v) { theme.notify_timeout = int(v); dirty = true; });
}

// nbar's disk alerts (the Disk tile shows the drive's health)
void card_disk() {
    bool off = !theme.disk_write_alert;
    char b[64];
    double t = card(txt.disk_card, 3), r, y;
    r = label(t, txt.disk_health, txt.disk_health_desc);
    toggle(r, t, theme.disk_health_alert, [](bool on) { theme.disk_health_alert = on; commit(); });
    y = t + cfg.row_h;
    r = label(y, txt.disk_write, txt.disk_write_desc);
    toggle(r, y, theme.disk_write_alert, [](bool on) { theme.disk_write_alert = on; commit(); });
    y += cfg.row_h;
    r = label(y, txt.disk_write_at, "", off);
    snprintf(b, sizeof b, txt.disk_write_fmt.c_str(), theme.disk_write_gb);
    slider(r, y, theme.disk_write_gb, 1, cfg.disk_write_max, 1, b, [](double v) { theme.disk_write_gb = int(v); dirty = true; }, off);
}

void page_idle() {
    double t = card(txt.idle_card, 3);
    double r = label(t, txt.lock_after);
    int idx = 0;
    for (size_t i = 0; i < cfg.lock_minutes.size(); i++) if (cfg.lock_minutes[i] && cfg.lock_minutes[i] <= theme.idle_lock_min) idx = int(i);
    char b[32];
    snprintf(b, sizeof b, txt.minutes_fmt.c_str(), theme.idle_lock_min);
    slider(r, t, idx, 0, cfg.lock_minutes.size() - 1, 1, theme.idle_lock_min ? b : txt.never,
           [](double v) { theme.idle_lock_min = cfg.lock_minutes[size_t(v)]; dirty = true; });
    double y = t + cfg.row_h;
    int sidx = 0;
    for (size_t i = 0; i < cfg.lock_minutes.size(); i++) if (cfg.lock_minutes[i] && cfg.lock_minutes[i] <= theme.idle_screen_off_min) sidx = int(i);
    char sb[32];
    snprintf(sb, sizeof sb, txt.minutes_fmt.c_str(), theme.idle_screen_off_min);
    r = label(y, txt.screen_off, txt.screen_off_desc);
    slider(r, y, sidx, 0, cfg.lock_minutes.size() - 1, 1, theme.idle_screen_off_min ? sb : txt.never,
           [](double v) { theme.idle_screen_off_min = cfg.lock_minutes[size_t(v)]; dirty = true; });
    y += cfg.row_h;
    r = label(y, txt.lock_sleep, txt.lock_sleep_desc);
    toggle(r, y, theme.lock_on_sleep, [](bool on) { theme.lock_on_sleep = on; commit(); });
}

// ── system pages ──
int64_t mono_now() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void row_value(double right, double y, const std::string& v, uint32_t c = 0) {  // a value at the row's right end
    set_font(L, cfg.value_pt);
    text(right, y, cfg.row_h, v, c ? c : pal.muted, 2);
}

// A Clear button that asks once: the first click makes it "Click again" for cfg.confirm_ms.
std::string confirm_key;
int64_t confirm_at;
void confirm_act_button(double right, double y, const std::string& key, const std::string& lbl, std::function<void()> act) {
    bool armed = confirm_key == key && mono_now() - confirm_at < cfg.confirm_ms;
    button(right, y, armed ? txt.confirm : lbl, [key, act, armed] {
        if (armed) { confirm_key.clear(); act(); } else { confirm_key = key; confirm_at = mono_now(); }
        dirty = true;
    });
}
void confirm_button(double right, double y, const std::string& key, std::function<void()> act) {
    confirm_act_button(right, y, key, txt.clear, std::move(act));
}

void page_clipboard() {
    double t = card(txt.clip_card, 4), r, y;
    r = label(t, txt.clip_len);
    char b[32];
    snprintf(b, sizeof b, txt.clip_len_fmt.c_str(), theme.clip_history);
    slider(r, t, theme.clip_history, cfg.clip_min, cfg.clip_max, cfg.clip_step, b, [](double v) { theme.clip_history = int(v); dirty = true; });
    y = t + cfg.row_h;
    r = label(y, txt.clip_open, txt.clip_open_desc);
    button(r, y, txt.clip_open_btn, [] { niri_spawn({"nclip", "pick"}); running = false; });
    y += cfg.row_h;
    r = label(y, txt.clip_clear, txt.clip_clear_desc);
    confirm_button(r, y, "clipboard", [] { niri_spawn({"nclip", "clear"}); });
    y += cfg.row_h;
    label(y, txt.clip_secret, txt.clip_secret_desc);
}

// Where nshot saves (the same XDG folders it uses), the recording sound, and its keys.
void page_screenshots() {
    double t = card(txt.shot_card, 3), r, y;
    r = label(t, txt.shot_audio, txt.shot_audio_desc);
    toggle(r, t, theme.shot_audio, [](bool on) { theme.shot_audio = on; commit(); });
    y = t + cfg.row_h;
    for (auto [name, dir] : {std::pair{txt.shot_dir, user_dir("PICTURES", "Pictures") + "/Screenshots"},
                             std::pair{txt.rec_dir, user_dir("VIDEOS", "Videos") + "/Recordings"}}) {
        r = label(y, name, live(dir));
        button(r, y, txt.open_folder, [dir] { niri_spawn({"xdg-open", dir}); running = false; });
        y += cfg.row_h;
    }
    t = card(txt.shot_keys_card, int(txt.shot_keys.size()));
    for (size_t i = 0; i < txt.shot_keys.size(); i++) {
        y = t + i * cfg.row_h;
        r = label(y, txt.shot_keys[i].first);
        row_value(r, y, txt.shot_keys[i].second);
    }
}

std::string size_label(uintmax_t bytes) {
    char b[32];
    if (bytes >= (uintmax_t(1) << 30)) snprintf(b, sizeof b, txt.size_fmt_gb.c_str(), bytes / 1073741824.0);
    else snprintf(b, sizeof b, txt.size_fmt_mb.c_str(), bytes / 1048576.0);
    return b;
}

uintmax_t dir_size(const fs::path& d) {
    std::error_code ec;
    uintmax_t n = 0;
    for (auto it = fs::recursive_directory_iterator(d, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec)) n += it->file_size(ec);
    return n;
}

std::vector<fs::path> cache_dirs(int i) {  // the caches the Storage page can clear: they are all made again when needed
    std::string c = cache_home();
    if (i == 0) return {c + "/nwall/screen", c + "/nwall/mid", c + "/nwall/thumbs", c + "/nwall/colours"};
    if (i == 1) return {c + "/nwall/depth"};
    return {c + "/nbar/art"};
}
uintmax_t cache_sizes[3];  // read when the page opens

void read_storage() {
    for (int i = 0; i < 3; i++) {
        cache_sizes[i] = 0;
        for (auto& d : cache_dirs(i)) cache_sizes[i] += dir_size(d);
    }
}

void page_storage() {
    card_disk();
    double t = card(txt.cache_card, 3);
    for (int i = 0; i < 3; i++) {
        double y = t + i * cfg.row_h;
        double r = label(y, txt.cache_names[i] + live(txt.cache_sep + size_label(cache_sizes[i])), txt.cache_descs[i]);
        confirm_button(r, y, "cache" + std::to_string(i), [i] {
            std::error_code ec;
            for (auto& d : cache_dirs(i)) fs::remove_all(d, ec);
            read_storage();
        });
    }
}

struct DevState {
    bool usbguard_ok = false;
    std::vector<ExtDrive> drives;
    std::vector<ExtUsb> usbs;
    std::vector<ExtDisplay> displays;
    std::vector<ExtBt> bts;
    std::vector<ExtTb> tbs;
    std::vector<UsbRuleSpec> rules;
    std::vector<GateEvent> events;
} ext_devs;

int dev_pw_fd = -1;
pid_t dev_pw_pid = 0;
uint32_t dev_pw_usb_id = 0;
std::string dev_pw_name, dev_pw_detail;

void read_devices() {
    ext_devs = {};
    system_bus();
    ext_devs.usbguard_ok = usbguard_available(ybus_settings.get());
    ext_devs.usbs = read_usb_devices();
    ext_devs.drives = read_external_drives();
    enrich_drives_udisks(ext_devs.drives, ybus_settings.get());
    ext_devs.displays = read_external_displays();
    ext_devs.bts = read_bt_external(ybus_settings.get());
    ext_devs.tbs = read_thunderbolt_devices();
    ext_devs.events = read_gate_events();
    if (!ext_devs.usbguard_ok) return;
    auto ug_devs = usbguard_list_devices("match", ybus_settings.get());
    for (auto& u : ext_devs.usbs) {
        std::string vp = u.vid + ":" + u.pid;
        for (auto& g : ug_devs) {
            if (g.vid_pid == vp && (g.via_port.empty() || g.via_port == u.sysname)) {
                u.usbguard_id = g.id;
                u.usbguard_target = g.target;
                break;
            }
        }
    }
    for (auto& r : usbguard_list_rules(ybus_settings.get())) {
        if (r.target != "allow") continue;
        if (r.vid_pid.rfind("1d6b:", 0) == 0) continue;  // skip internal root hubs
        bool hub_only = r.ifaces.size() == 1 && usb_base_class(r.ifaces[0]) == "09";
        if (!hub_only) ext_devs.rules.push_back(r);
    }
}

bool ext_yielded = false;
void set_keyboard_exclusive(bool on);

void start_dev_allow_prompt(uint32_t ug_id, const std::string& name, const std::string& detail) {
    if (dev_pw_fd >= 0) return;
    if (!theme.device_gate) {
        usbguard_apply_device(ug_id, 0, false, nullptr, ybus_settings.get());
        read_devices();
        return;
    }
    int pfd[2];
    if (pipe2(pfd, O_NONBLOCK) != 0) return;
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    set_keyboard_exclusive(false);  // yield overlay focus before mapping nlock
    std::string fds = std::to_string(pfd[1]), tout = std::to_string(theme.device_gate_timeout);
    const char* argv[] = {"nlock", "--unlock-device", name.c_str(), "--detail", detail.c_str(),
                          "--timeout", tout.c_str(), "--fd", fds.c_str(), nullptr};
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    sigset_t none, def;
    sigemptyset(&none);
    sigemptyset(&def);
    sigaddset(&def, SIGCHLD);  // reset SIG_IGN so PAM unix_chkpwd waitpid() succeeds
    posix_spawnattr_setsigmask(&a, &none);
    posix_spawnattr_setsigdefault(&a, &def);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSID);
    pid_t pid = 0;
    int rc = posix_spawnp(&pid, "nlock", nullptr, &a, const_cast<char* const*>(argv), environ);
    posix_spawnattr_destroy(&a);
    close(pfd[1]);
    if (rc != 0) {
        close(pfd[0]);
        if (!ext_yielded) set_keyboard_exclusive(true);
        return;
    }
    dev_pw_pid = pid;
    dev_pw_fd = pfd[0];
    dev_pw_usb_id = ug_id;
    dev_pw_name = name;
    dev_pw_detail = detail;
}

void open_page(Page p);
void page_devices() {
    double t = card(txt.dev_gate_card, 6), r, y = t;
    std::string st_txt = ext_devs.usbguard_ok ? (theme.device_gate ? txt.dev_gate_active : txt.dev_gate_inactive) : txt.dev_gate_missing;
    r = label(y, txt.dev_gate_status);
    row_value(r, y, live(st_txt), ext_devs.usbguard_ok ? (theme.device_gate ? pal.accent : 0) : pal.warn);
    y += cfg.row_h;
    r = label(y, txt.dev_gate_pw, txt.dev_gate_pw_desc);
    toggle(r, y, theme.device_gate, [](bool on) { theme.device_gate = on; commit(); });
    y += cfg.row_h;
    bool off = !theme.device_gate;
    int si = 1;
    for (int i = 0; i < 3; i++) if (theme.device_gate_mode == txt.dev_scope_keys[i]) si = i;
    r = label(y, txt.dev_gate_scope, txt.dev_gate_scope_desc, off);
    segmented(r, y, {txt.dev_scopes[0], txt.dev_scopes[1], txt.dev_scopes[2]}, si,
              [](int i) { theme.device_gate_mode = txt.dev_scope_keys[i]; commit(); }, {off, off, off});
    y += cfg.row_h;
    bool hid_off = off || theme.device_gate_mode != "suspicious";
    r = label(y, txt.dev_gate_hid, txt.dev_gate_hid_desc, hid_off);
    toggle(r, y, theme.device_gate_strict_hid, [](bool on) { theme.device_gate_strict_hid = on; commit(); }, hid_off);
    y += cfg.row_h;
    r = label(y, txt.dev_gate_sd, txt.dev_gate_sd_desc, off);
    toggle(r, y, theme.device_gate_mmc, [](bool on) { theme.device_gate_mmc = on; commit(); }, off);
    y += cfg.row_h;
    char tb[24];
    snprintf(tb, sizeof tb, "%d s", theme.device_gate_timeout);
    r = label(y, txt.dev_gate_timeout, txt.dev_gate_timeout_desc, off);
    slider(r, y, theme.device_gate_timeout, cfg.dev_timeout_min, cfg.dev_timeout_max, cfg.dev_timeout_step, tb,
           [](double v) { theme.device_gate_timeout = int(v); dirty = true; }, off);

    if (!indexing && !ext_devs.usbguard_ok) {
        double st = card(txt.dev_gate_setup_card, 1);
        label(st, txt.dev_gate_setup_card, txt.dev_gate_setup_cmd);
    }

    // Connected external devices (omits fixed internal laptop hardware).
    int n_devs = int(ext_devs.drives.size() + ext_devs.usbs.size() + ext_devs.displays.size() + ext_devs.bts.size() + ext_devs.tbs.size());
    double dt = card(txt.dev_list_card, std::max(1, n_devs));
    if (n_devs == 0) {
        label(dt, txt.dev_none, "", true);
    } else {
        double dy = dt;
        for (auto& d : ext_devs.drives) {
            std::string title = dev_trim(d.label.empty() ? (d.vendor + " " + d.model) : d.label);
            if (title.empty()) title = d.dev_name;
            std::string desc = d.bus + " · " + format_dev_bytes(d.size_bytes);
            if (!d.fs_type.empty()) desc += " · " + d.fs_type;
            if (!d.mount_point.empty()) desc += " · " + d.mount_point;
            double dr = label(dy, live(title), live(desc));
            ExtDrive copy = d;
            confirm_act_button(dr, dy, "eject_" + d.dev_name, txt.dev_eject, [copy] {
                udisks_eject_drive(copy, nullptr, ybus_settings.get());
                read_devices();
            });
            if (!d.mount_point.empty()) {
                set_font(L, cfg.value_pt, true);
                double w1 = text_size(confirm_key == "eject_" + d.dev_name ? txt.confirm : txt.dev_eject).first + 2 * cfg.btn_pad;
                std::string mp = d.mount_point;
                button(dr - w1 - cfg.row_pad / 2.0, dy, txt.dev_open, [mp] { niri_spawn({"xdg-open", mp}); });
            }
            dy += cfg.row_h;
        }
        for (auto& u : ext_devs.usbs) {
            if (u.cls == USB_HUB) continue;
            std::string title = dev_trim(u.product.empty() ? (u.vendor + " " + u.vid + ":" + u.pid) : u.product);
            std::string desc = u.category + " · " + u.vid + ":" + u.pid;
            if (!u.speed.empty()) desc += " · " + u.speed;
            if (!u.power.empty()) desc += " · " + u.power;
            desc += u.authorized ? " · Active" : " · Blocked";
            double ur = label(dy, live(title), live(desc));
            if (u.usbguard_id > 0) {
                uint32_t gid = u.usbguard_id;
                std::string nm = title, ds = u.category + " · " + u.vid + ":" + u.pid;
                if (u.authorized) {
                    confirm_act_button(ur, dy, "usb_" + u.sysname, txt.dev_block, [gid] {
                        usbguard_apply_device(gid, 1, false, nullptr, ybus_settings.get());
                        read_devices();
                    });
                } else {
                    button(ur, dy, txt.dev_allow, [gid, nm, ds] { start_dev_allow_prompt(gid, nm, ds); });
                }
            } else {
                row_value(ur, dy, u.authorized ? "On" : "Blocked", u.authorized ? pal.accent : pal.warn);
            }
            dy += cfg.row_h;
        }
        for (auto& dp : ext_devs.displays) {
            std::string title = dp.name + (dp.model.empty() ? "" : " · " + dp.model);
            double dr = label(dy, live(title), live("Display · " + dp.mode));
            button(dr, dy, txt.dev_displays_btn, [] { open_page(DISPLAY); });
            dy += cfg.row_h;
        }
        for (auto& bt : ext_devs.bts) {
            std::string title = bt.name.empty() ? bt.addr : bt.name;
            std::string desc = "Bluetooth · " + bt.addr + (bt.battery >= 0 ? " · " + std::to_string(bt.battery) + "%" : "");
            double br = label(dy, live(title), live(desc));
            std::string p = bt.path;
            button(br, dy, txt.dev_disconnect, [p] { bt_disconnect_external(p, ybus_settings.get()); read_devices(); });
            dy += cfg.row_h;
        }
        for (auto& tb : ext_devs.tbs) {
            std::string title = tb.name.empty() ? tb.sysname : tb.name;
            std::string desc = "Thunderbolt" + (tb.vendor.empty() ? "" : " · " + tb.vendor);
            double tr = label(dy, live(title), live(desc));
            row_value(tr, dy, tb.authorized ? "Allowed" : "Blocked", tb.authorized ? pal.accent : pal.warn);
            dy += cfg.row_h;
        }
    }

    if (!indexing && !ext_devs.rules.empty()) {
        double rt = card(txt.dev_trusted_card, int(ext_devs.rules.size()));
        for (size_t i = 0; i < ext_devs.rules.size(); i++) {
            auto& rl = ext_devs.rules[i];
            double ry = rt + i * cfg.row_h;
            std::string title = rl.name.empty() ? (rl.vid_pid.empty() ? "USB Rule #" + std::to_string(rl.id) : rl.vid_pid) : rl.name;
            std::string desc = rl.vid_pid + (rl.serial.empty() ? "" : " · S/N " + rl.serial);
            double rr = label(ry, live(title), live(desc));
            uint32_t rid = rl.id;
            confirm_act_button(rr, ry, "rule_" + std::to_string(rid), txt.dev_forget, [rid] {
                usbguard_remove_rule(rid, ybus_settings.get());
                read_devices();
            });
        }
    }

    if (!indexing && !ext_devs.events.empty()) {
        size_t n = std::min<size_t>(ext_devs.events.size(), 6);
        double et = card(txt.dev_history_card, int(n));
        for (size_t i = 0; i < n; i++) {
            auto& ev = ext_devs.events[i];
            double ey = et + i * cfg.row_h;
            double er = label(ey, live(ev.name), live(ev.detail));
            std::string act = ev.action == "reject" ? "Rejected" : ev.action == "trust" ? "Trusted" : ev.action == "auto" ? "Auto" : "Allowed";
            row_value(er, ey, act, ev.action == "reject" ? pal.warn : ev.action == "trust" ? pal.accent : 0);
        }
    }
}

struct MemInfo { double total = 0, avail = 0, swap_total = 0, swap_free = 0; bool zram = false; } mem;

void read_memory() {  // GB
    mem = {};
    std::ifstream f("/proc/meminfo");
    std::string k;
    double v;
    std::string unit;
    while (f >> k >> v >> unit) {
        v /= 1048576.0;  // kB
        if (k == "MemTotal:") mem.total = v;
        else if (k == "MemAvailable:") mem.avail = v;
        else if (k == "SwapTotal:") mem.swap_total = v;
        else if (k == "SwapFree:") mem.swap_free = v;
    }
    std::ifstream sw("/proc/swaps");
    for (std::string line; std::getline(sw, line);) mem.zram = mem.zram || line.rfind("/dev/zram", 0) == 0;
}

// What happens when memory runs out: the state of each OOM killer, what it does, how to turn it on, and the key.
void page_memory() {
    char b[64];
    double t = card(txt.mem_card, 3), r, y;
    r = label(t, txt.mem_used);
    snprintf(b, sizeof b, txt.gb_of_fmt.c_str(), mem.total - mem.avail, mem.total);
    row_value(r, t, b, pal.text);
    y = t + cfg.row_h;
    r = label(y, txt.mem_swap);
    snprintf(b, sizeof b, txt.gb_of_fmt.c_str(), mem.swap_total - mem.swap_free, mem.swap_total);
    row_value(r, y, mem.swap_total > 0 ? b : txt.mem_none);
    y += cfg.row_h;
    r = label(y, txt.mem_zram, txt.mem_zram_desc);
    row_value(r, y, mem.zram ? txt.oom_on : txt.mem_none);

    t = card(txt.oom_card, 3);
    bool oomd = fs::exists("/usr/lib/systemd/systemd-oomd"), early = fs::exists("/usr/bin/earlyoom");
    std::string state[3] = {txt.oom_on, running_process("systemd-oomd") ? txt.oom_on : oomd ? txt.oom_off : txt.oom_missing,
                            running_process("earlyoom") ? txt.oom_on : early ? txt.oom_off : txt.oom_missing};
    for (int i = 0; i < 3; i++) {
        y = t + i * cfg.row_h;
        r = label(y, txt.oom_names[i], txt.oom_descs[i]);
        row_value(r, y, state[i], state[i] == txt.oom_on ? pal.accent : 0);
    }
    t = card(txt.oom_how_card, 2);
    for (int i = 0; i < 2; i++) label(t + i * cfg.row_h, txt.oom_names[i + 1], txt.oom_cmds[i]);
    t = card(txt.mem_keys_card, 1);
    r = label(t, txt.mem_kill, txt.mem_kill_desc);
    row_value(r, t, txt.mem_kill_key);
}

void page_about() {
    double t = card(txt.about_card, 3);
    double r = label(t, txt.version);
    set_font(L, cfg.value_pt);
    text(r, t, cfg.row_h, NIRI_DOTS_VERSION, pal.muted, 2);
    r = label(t + cfg.row_h, txt.niri);
    set_font(L, cfg.value_pt);
    text(r, t + cfg.row_h, cfg.row_h, niri_version, pal.muted, 2);
    r = label(t + 2 * cfg.row_h, txt.theme_file);
    set_font(L, cfg.value_pt);
    text(r, t + 2 * cfg.row_h, cfg.row_h, theme_path(), pal.muted, 2);
    t = card(txt.programs_card, 5);
    for (int i = 0; i < 5; i++) {
        double y = t + i * cfg.row_h;
        r = label(y, txt.daemons[i]);
        bool on = running_process(txt.daemons[i]);
        set_font(L, cfg.value_pt);
        int w = text(r, y, cfg.row_h, on ? txt.running : txt.stopped, pal.muted, 2);
        cairo_arc(cr, r - w - cfg.swatch_gap, y + cfg.row_h / 2.0, cfg.track_h, 0, 2 * M_PI);
        fill(on ? pal.accent : pal.warn);
    }
}

void (*pages[PAGE_COUNT])() = {page_appearance, page_fonts, page_sizes,
                               page_bar, page_music, page_panel, page_tools, page_notifications, page_display,
                               page_wallpaper, page_live, page_lockscreen,
                               page_screentime, page_breaks, page_limits, page_timer, page_game, page_applock,
                               page_battery, page_saver, page_idle,
                               page_keyboard, page_clipboard, page_screenshots, page_storage, page_devices, page_memory, page_about};

void page_entered() {  // what a page shows that is read once, not every frame
    if (page == DISPLAY) read_outputs();
    if (page == NOTIFICATIONS) read_notifications();
    if (page == SAVER || page == BAR) read_tray_apps();
    if (page == STORAGE) read_storage();
    if (page == DEVICES) read_devices();
    if (page == MEMORY) read_memory();
}

// ── wayland ──────────────────────────────────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
wl_seat* seat;
zwlr_layer_shell_v1* lsh;
wl_surface* surf;
zwlr_layer_surface_v1* lsurf;
bool configured;

void set_keyboard_exclusive(bool on) {
    if (!lsurf || !surf || !dpy) return;
    zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, on ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE
                                                               : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    wl_surface_commit(surf);
    wl_display_roundtrip(dpy);
}

Buf bufs[2];
Scale sc;    // surf's screen scale (hidpi.hpp)
int SW, SH;  // surf's size in logical px; BW x BH is its buffer

// The screen the window opened on (niri's focused one then), logical; 0 = unknown.
int screen_w, screen_h;

// The ui scale there: the theme's, or less so the full width fits (the pages are laid out for it); a short screen
// keeps the scale and scrolls instead.
double settings_scale(double s, int sw) { return sw > 0 ? std::min(s, double(sw - 2 * cfg.screen_margin) / cfg.win_w) : s; }

// The window in surface pixels: cfg.win_w × win_h at scale S, no taller than the screen allows.
std::pair<int, int> window_px() {
    int w = int(cfg.win_w * S), h = int(cfg.win_h * S);
    if (screen_h > 0) h = std::min(h, screen_h - 2 * cfg.screen_margin);
    return {w, h};
}

void resize() {  // the window's own scale may have changed
    static bool asked;
    if (!asked) { asked = true; std::tie(screen_w, screen_h) = focused_screen(); }
    double s = settings_scale(ui_scale("settings"), screen_w);
    if (s == S && configured) return;
    S = s;
    auto [w, h] = window_px();
    zwlr_layer_surface_v1_set_size(lsurf, w, h);
    wl_surface_commit(surf);
}

double nav_icon_w;  // the sidebar's icon column, from the widest page icon

// cfg's sizes in use: the configured numbers are minimums, grown so the text fits at the theme's font and font.scale.
void fit_sizes() {
    static const Config design = cfg;
    cfg.row_h = std::max(design.row_h, text_h(cfg.label_pt) + text_h(cfg.desc_pt) + 2 * cfg.row_vpad);
    cfg.header_h = std::max(design.header_h, text_h(cfg.header_pt, true) + 2 * cfg.ctl_vpad);
    cfg.nav_h = std::max(design.nav_h, text_h(cfg.label_pt, true) + 2 * cfg.row_vpad);
    cfg.seg_h = std::max(design.seg_h, text_h(cfg.value_pt) + 2 * cfg.ctl_vpad);
    cfg.btn_h = std::max(design.btn_h, text_h(cfg.value_pt) + 2 * cfg.ctl_vpad);
    cfg.pop_row_h = std::max(design.pop_row_h, text_h(cfg.value_pt) + 2 * cfg.ctl_vpad);
    set_font(L, cfg.value_pt);
    cfg.value_w = std::max(design.value_w, int(text_size("100 px").first) + cfg.value_gap);
    set_font(L, cfg.icon_pt);
    nav_icon_w = 0;
    for (auto& i : txt.icons) nav_icon_w = std::max(nav_icon_w, double(text_size(i).first));
    nav_icon_w += cfg.nav_icon_gap;
    set_font(L, cfg.label_pt, true);
    double widest = 0;
    for (auto& p : txt.pages) widest = std::max(widest, double(text_size(p).first));
    set_font(L, cfg.desc_pt);
    double hint = text_size(txt.hint).first + 2 * cfg.side_pad;
    cfg.sidebar_w = std::max({design.sidebar_w, int(4 * cfg.side_pad + nav_icon_w + widest), int(hint)});
}

double side_scroll;   // the sidebar's list, scrolled when it doesn't fit
bool side_follow;     // bring the chosen page into view (after a keyboard move)
bool search_on;       // the search field has the keyboard
std::string query;
int search_sel;

int group_of(int p) {
    int g = 0;
    for (int i = 0; i < GROUP_COUNT; i++) if (p >= GROUP_FIRST[i]) g = i;
    return g;
}

void open_page(Page p) {
    page = p;
    scroll = 0;
    focus_id = -1;
    content_focus = false;
    search_on = false;
    query.clear();
    page_entered();
}

void draw_sidebar() {
    round_rect(cr, 0, 0, W, H, cfg.radius);
    cairo_clip(cr);
    cairo_rectangle(cr, 0, 0, cfg.sidebar_w, H);
    fill(pal.background, theme.mode == "light" ? 1 : cfg.sidebar_alpha_dark);
    double x = cfg.side_pad, y = cfg.pad, fw = cfg.sidebar_w - 2 * x;
    set_font(L, cfg.title_pt, true);
    double th = std::max<double>(cfg.nav_h, text_h(cfg.title_pt, true));
    text(x + cfg.side_pad / 2.0, y, th, txt.title, pal.text);
    y += th + cfg.nav_gap * 2;

    // search field: click it, or type / or Ctrl+F
    round_rect(cr, x, y, fw, cfg.search_h, cfg.search_h / 2.0);
    fill(pal.border, search_on ? 1 : 0.6);
    set_font(L, cfg.icon_pt);
    text(x + cfg.side_pad, y, cfg.search_h, txt.search, search_on ? pal.accent : pal.muted);
    set_font(L, cfg.label_pt);
    std::string shown = query.empty() ? txt.search_hint : query;
    int tw = text(x + cfg.side_pad + nav_icon_w, y, cfg.search_h, shown, query.empty() ? pal.muted : pal.text, 0, int(fw - nav_icon_w - 2 * cfg.side_pad));
    if (search_on) {  // caret
        double cx = x + cfg.side_pad + nav_icon_w + (query.empty() ? 0 : tw) + cfg.line_w;
        cairo_rectangle(cr, cx, y + cfg.search_h / 4.0, cfg.ring_w, cfg.search_h / 2.0);
        fill(pal.accent);
    }
    add_hit({x, y, x + fw, y + cfg.search_h, 0, [](double, double) { search_on = true; content_focus = false; }, nullptr, nullptr, nullptr}, false);
    y += cfg.search_h + cfg.nav_gap * 2;

    // the pages under their group names; scrolls when the window is short (the key hint then goes)
    double top = y, list_h = PAGE_COUNT * (cfg.nav_h + cfg.nav_gap) + GROUP_COUNT * cfg.group_h;
    bool fits = top + list_h + cfg.nav_h <= H - cfg.pad;
    double room = (fits ? H - cfg.pad : H - cfg.side_pad) - top;
    if (side_follow) {
        double py = page * (cfg.nav_h + cfg.nav_gap) + (group_of(page) + 1) * cfg.group_h;
        side_scroll = std::clamp(side_scroll, py + cfg.nav_h - room, py - cfg.group_h);
        side_follow = false;
    }
    side_scroll = std::clamp(side_scroll, 0.0, std::max(0.0, list_h - room));
    cairo_save(cr);
    cairo_rectangle(cr, 0, top, cfg.sidebar_w, room);
    cairo_clip(cr);
    y = top - side_scroll;
    bool results = search_on && !query.empty();
    for (int i = 0; i < PAGE_COUNT; i++) {
        for (int g = 0; g < GROUP_COUNT; g++)
            if (GROUP_FIRST[g] == i) { caps_text(x + cfg.side_pad / 2.0, y, cfg.group_h, txt.groups[g], int(fw)); y += cfg.group_h; }
        bool on = i == page && !results;
        if (on) {
            round_rect(cr, x, y, fw, cfg.nav_h, cfg.nav_radius);
            fill(pal.border, content_focus ? 0.6 : 1);
        }
        set_font(L, cfg.icon_pt);
        text(x + cfg.side_pad, y, cfg.nav_h, txt.icons[i], on ? pal.accent : pal.muted);
        set_font(L, cfg.label_pt, on);
        text(x + cfg.side_pad + nav_icon_w, y, cfg.nav_h, txt.pages[i], on ? pal.text : pal.muted, 0, int(fw - cfg.side_pad - nav_icon_w));
        if (y + cfg.nav_h > top && y < top + room)
            add_hit({x, std::max(y, top), x + fw, std::min(y + cfg.nav_h, top + room), 0, [i](double, double) { open_page(Page(i)); }, nullptr, nullptr, nullptr}, false);
        y += cfg.nav_h + cfg.nav_gap;
    }
    cairo_restore(cr);
    if (!fits) return;
    set_font(L, cfg.desc_pt);
    text(cfg.sidebar_w / 2.0, H - cfg.pad - cfg.nav_h, cfg.nav_h, txt.hint, pal.muted, 1, int(fw));
}

// Matching index entries for q, best first: a title starting with it, then containing it, then its description
// (a row is not found just because its page's name matches: the page itself is).
std::vector<int> search_in(const std::vector<Found>& idx, const std::string& q, size_t max) {
    auto lower = [](std::string t) { std::transform(t.begin(), t.end(), t.begin(), ::tolower); return t; };
    std::string lq = lower(q);
    std::vector<std::pair<int, int>> hit;  // score, index
    for (size_t i = 0; i < idx.size() && !lq.empty(); i++) {
        std::string t = lower(idx[i].title), rest = lower(idx[i].desc);
        int sc = t.rfind(lq, 0) == 0 ? 3 : t.find(lq) != std::string::npos ? 2 : rest.find(lq) != std::string::npos ? 1 : 0;
        if (sc) hit.push_back({sc, int(i)});
    }
    std::stable_sort(hit.begin(), hit.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::vector<int> out;
    for (auto& h : hit) if (out.size() < max) out.push_back(h.second);
    return out;
}

// Every page drawn once onto a 1-pixel surface to collect its cards and rows (the first search does it).
void build_index() {
    found_index.clear();
    auto keep_hits = std::move(hits);
    int keep_next = next_id;
    Page keep_page = page;
    double keep_scroll = scroll, kcy = cy, kx0 = cx0, kx1 = cx1;
    cairo_t* keep_cr = cr;
    PangoLayout* keep_L = L;
    cairo_surface_t* ms = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cr = cairo_create(ms);
    L = pango_cairo_create_layout(cr);
    indexing = true;
    scroll = 0;
    for (int p = 0; p < PAGE_COUNT; p++) {
        page = Page(p);
        index_card.clear();
        found_index.push_back({page, txt.pages[p], txt.groups[group_of(p)], "", 0});
        hits.clear();
        next_id = 0;
        cx0 = cfg.sidebar_w + cfg.pad;
        cx1 = W - cfg.pad;
        cy = cfg.pad + std::max<double>(cfg.nav_h, text_h(cfg.page_pt, true)) + cfg.gap / 2.0;
        pages[p]();
    }
    indexing = false;
    g_object_unref(L);
    cairo_destroy(cr);
    cairo_surface_destroy(ms);
    cr = keep_cr; L = keep_L;
    hits = std::move(keep_hits);
    next_id = keep_next;
    page = keep_page;
    scroll = keep_scroll; cy = kcy; cx0 = kx0; cx1 = kx1;
}

void open_found(const Found& f) {  // go to the row, scrolled into view and lit
    open_page(f.page);
    side_follow = true;  // the page may be below the sidebar's fold
    flash_page = f.page;
    flash_y = f.y;
    scroll = std::max(0.0, f.y - cfg.pad - cfg.header_h - cfg.row_h);
}

void draw_results() {
    if (found_index.empty()) build_index();
    std::vector<int> res = search_in(found_index, query, cfg.search_max);
    search_sel = std::clamp(search_sel, 0, std::max(0, int(res.size()) - 1));
    double t = card(txt.search_title, std::max<int>(1, res.size()));
    if (res.empty()) label(t, txt.search_none, "", true);
    for (size_t i = 0; i < res.size(); i++) {
        const Found& f = found_index[res[i]];
        double y = t + i * cfg.row_h;
        if (int(i) == search_sel) {
            round_rect(cr, cx0 + cfg.line_w, y + cfg.line_w, cx1 - cx0 - 2 * cfg.line_w, cfg.row_h - 2 * cfg.line_w, cfg.card_radius / 2.0);
            fill(pal.border);
        }
        double r = label(y, f.title, f.where);
        set_font(L, cfg.icon_pt);
        text(r, y, cfg.row_h, txt.icons[f.page], pal.muted, 2);
        add_hit({cx0, y, cx1, y + cfg.row_h, 0, [f](double, double) { open_found(f); }, nullptr, nullptr, nullptr}, false);
    }
}

void draw_popover() {
    if (!pop.open) return;
    int n = std::min<int>(pop.shown.size(), cfg.pop_rows);
    double extra = pop.filterable ? cfg.pop_row_h : 0, h = n * cfg.pop_row_h + extra + 2 * cfg.pop_pad;
    pop.y = std::min(pop.y, H - h - cfg.pop_pad);  // keep it inside the window
    round_rect(cr, pop.x, pop.y, pop.w, h, cfg.nav_radius);
    fill(pal.surface);
    round_rect(cr, pop.x, pop.y, pop.w, h, cfg.nav_radius);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);
    double ry = pop.y + cfg.pop_pad;
    set_font(L, cfg.value_pt);
    if (pop.filterable) {
        text(pop.x + cfg.btn_pad, ry, cfg.pop_row_h, pop.filter.empty() ? txt.search : txt.search + "  " + pop.filter, pop.filter.empty() ? pal.muted : pal.text);
        ry += cfg.pop_row_h;
    }
    int first = int(pop.scroll / cfg.pop_row_h);
    for (int k = 0; k < n && first + k < int(pop.shown.size()); k++) {
        int i = first + k;
        double yy = ry + k * cfg.pop_row_h;
        if (i == pop.sel) {
            round_rect(cr, pop.x + cfg.pop_pad, yy, pop.w - 2 * cfg.pop_pad, cfg.pop_row_h, cfg.nav_radius / 2.0);
            fill(pal.accent);
        }
        text(pop.x + cfg.btn_pad, yy, cfg.pop_row_h, pop.items[pop.shown[i]], i == pop.sel ? pal.surface : pal.text, 0, int(pop.w - 2 * cfg.btn_pad));
    }
}

// The whole window into cr (W × H logical, scaled by S): the screen buffer, or a --preview PNG.
void paint() {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, S, S);
    L = pango_cairo_create_layout(cr);
    fit_sizes();
    hits.clear();
    next_id = 0;
    focus_y0 = focus_y1 = -1;

    round_rect(cr, 0, 0, W, H, cfg.radius);
    fill(pal.surface);
    cairo_save(cr);
    draw_sidebar();
    cairo_restore(cr);

    // content column, scrolled
    cairo_save(cr);
    cairo_rectangle(cr, cfg.sidebar_w, 0, W - cfg.sidebar_w, H);
    cairo_clip(cr);
    cx0 = cfg.sidebar_w + cfg.pad;
    cx1 = W - cfg.pad;
    cy = cfg.pad - scroll;
    bool results = search_on && !query.empty();
    set_font(L, cfg.page_pt, true);
    double ph = std::max<double>(cfg.nav_h, text_h(cfg.page_pt, true));
    text(cx0, cy, ph, results ? txt.search_title : txt.pages[page], pal.text);
    cy += ph + cfg.gap / 2.0;
    size_t content_first = hits.size();
    if (results) draw_results(); else pages[page]();
    content_h = cy + scroll;
    cairo_restore(cr);
    for (size_t i = content_first; i < hits.size(); i++)  // rows scrolled out of view take no clicks
        if (hits[i].y1 < 0 || hits[i].y0 > H) hits[i].press = nullptr, hits[i].drag = nullptr;

    round_rect(cr, cfg.line_w / 2.0, cfg.line_w / 2.0, W - cfg.line_w, H - cfg.line_w, cfg.radius);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);
    draw_popover();
    g_object_unref(L);
}

void draw() {
    dirty = false;
    if (!configured) return;
    Buf* bf = get_buf(shm, bufs, BW, BH);
    if (!bf) { dirty = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)bf->data, CAIRO_FORMAT_ARGB32, BW, BH, BW * 4);
    cr = cairo_create(cs);
    cairo_scale(cr, double(BW) / SW, double(BH) / SH);  // the screen's scale; paint adds the ui scale
    paint();
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    wl_surface_attach(surf, bf->b, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, BW, BH);
    scale_show(sc, SW, SH);
    wl_surface_commit(surf);
    bf->busy = true;

    // keep the keyboard focus visible
    if (content_focus && focus_y0 >= 0) {
        double old = scroll;
        if (focus_y0 < cfg.pad) scroll += focus_y0 - cfg.pad;
        else if (focus_y1 > H - cfg.pad) scroll += focus_y1 - (H - cfg.pad);
        scroll = std::clamp(scroll, 0.0, std::max(0.0, content_h - H + cfg.pad));
        if (scroll != old) dirty = true;
    }
}

// ── input ────────────────────────────────────────────────────────────────────
void refilter() {
    pop.shown.clear();
    std::string f = pop.filter;
    std::transform(f.begin(), f.end(), f.begin(), ::tolower);
    for (size_t i = 0; i < pop.items.size(); i++) {
        std::string s = pop.items[i];
        std::transform(s.begin(), s.end(), s.begin(), ::tolower);
        if (s.find(f) != std::string::npos) pop.shown.push_back(int(i));
    }
    pop.sel = 0;
    pop.scroll = 0;
}

void pop_move(int d) {
    if (pop.shown.empty()) return;
    pop.sel = std::clamp(pop.sel + d, 0, int(pop.shown.size()) - 1);
    if (pop.sel * cfg.pop_row_h < pop.scroll) pop.scroll = pop.sel * cfg.pop_row_h;
    if ((pop.sel + 1) * cfg.pop_row_h > pop.scroll + cfg.pop_rows * cfg.pop_row_h) pop.scroll = (pop.sel + 1 - cfg.pop_rows) * cfg.pop_row_h;
}

void pop_pick() {
    pop.open = false;
    if (pop.sel < int(pop.shown.size())) pop.pick(pop.shown[pop.sel]);
}

Hit* hit_at(double x, double y) {
    for (auto it = hits.rbegin(); it != hits.rend(); ++it)
        if (it->press && x >= it->x0 && x <= it->x1 && y >= it->y0 && y <= it->y1) return &*it;
    return nullptr;
}

Hit* focused() {
    for (auto& h : hits) if (h.id == focus_id && h.id >= 0) return &h;
    return nullptr;
}

double px, py;

void press(double x, double y) {
    flash_y = -1;  // the row a search lit stays lit until the next click or key
    if (pop.open) {
        int n = std::min<int>(pop.shown.size(), cfg.pop_rows);
        double top = pop.y + cfg.pop_pad + (pop.filterable ? cfg.pop_row_h : 0);
        bool inside = x >= pop.x && x <= pop.x + pop.w && y >= pop.y && y <= top + n * cfg.pop_row_h + cfg.pop_pad;
        if (inside && y >= top && y < top + n * cfg.pop_row_h) {
            pop.sel = int(pop.scroll / cfg.pop_row_h) + int((y - top) / cfg.pop_row_h);
            pop_pick();
        } else if (!inside) pop.open = false;
        resize();
        dirty = true;
        return;
    }
    if (Hit* h = hit_at(x, y)) {
        if (h->id >= 0) { focus_id = h->id; content_focus = true; }
        auto drag = h->drag;
        h->press(x, y);
        if (drag) dragging = drag;  // saved on release
        resize();
    }
    dirty = true;
}

void search_key(xkb_keysym_t sym, const char* utf8) {  // typing in the search field
    if (sym == XKB_KEY_Escape) { if (query.empty()) search_on = false; query.clear(); }
    else if (sym == XKB_KEY_BackSpace) { while (!query.empty() && (query.back() & 0xc0) == 0x80) query.pop_back(); if (!query.empty()) query.pop_back(); }
    else if (sym == XKB_KEY_Up) search_sel = std::max(0, search_sel - 1);
    else if (sym == XKB_KEY_Down || sym == XKB_KEY_Tab) search_sel++;
    else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        if (found_index.empty()) build_index();
        auto res = search_in(found_index, query, cfg.search_max);
        if (search_sel < int(res.size())) open_found(found_index[res[search_sel]]);
    } else if (utf8[0] && (unsigned char)utf8[0] >= 0x20) { query += utf8; search_sel = 0; scroll = 0; }
    dirty = true;
}

void handle_key(xkb_keysym_t sym, const char* utf8) {
    flash_y = -1;
    if (search_on && !pop.open) { search_key(sym, utf8); return; }
    if (sym == XKB_KEY_slash && !pop.open) { search_on = true; content_focus = false; dirty = true; return; }
    if (pop.open) {
        switch (sym) {
        case XKB_KEY_Escape: pop.open = false; break;
        case XKB_KEY_Up: pop_move(-1); break;
        case XKB_KEY_Down: pop_move(1); break;
        case XKB_KEY_Page_Up: pop_move(-cfg.pop_rows); break;
        case XKB_KEY_Page_Down: pop_move(cfg.pop_rows); break;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter: pop_pick(); resize(); break;
        case XKB_KEY_BackSpace: if (!pop.filter.empty()) { pop.filter.pop_back(); refilter(); } break;
        default:
            if (pop.filterable && utf8[0] && (unsigned char)utf8[0] >= 0x20) { pop.filter += utf8; refilter(); }
        }
        dirty = true;
        return;
    }
    if (!content_focus) {
        switch (sym) {
        case XKB_KEY_Escape: case XKB_KEY_q: running = false; return;
        case XKB_KEY_Up: case XKB_KEY_k: page = Page((page + PAGE_COUNT - 1) % PAGE_COUNT); scroll = 0; side_follow = true; break;
        case XKB_KEY_Down: case XKB_KEY_j: page = Page((page + 1) % PAGE_COUNT); scroll = 0; side_follow = true; break;
        case XKB_KEY_Right: case XKB_KEY_l: case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_Tab:
            content_focus = true;
            focus_id = 0;
            break;
        default: return;
        }
        page_entered();
        dirty = true;
        return;
    }
    Hit* f = focused();
    switch (sym) {
    case XKB_KEY_Escape: case XKB_KEY_ISO_Left_Tab: content_focus = false; break;
    case XKB_KEY_Up: case XKB_KEY_k: focus_id = std::max(0, focus_id - 1); break;
    case XKB_KEY_Down: case XKB_KEY_j: case XKB_KEY_Tab: focus_id = std::min(next_id - 1, focus_id + 1); break;
    case XKB_KEY_Left: case XKB_KEY_h: case XKB_KEY_minus: if (f && f->step) f->step(-1); break;
    case XKB_KEY_Right: case XKB_KEY_l: case XKB_KEY_plus: case XKB_KEY_equal: if (f && f->step) f->step(1); break;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space: if (f && f->activate) f->activate(); break;
    default: return;
    }
    resize();
    dirty = true;
}

xkb_context* xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
xkb_keymap* keymap;
xkb_state* kstate;

const wl_keyboard_listener kb_lis = {
    .keymap = [](void*, wl_keyboard*, uint32_t fmt, int32_t fd, uint32_t size) {
        if (fmt == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
            void* m = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (m != MAP_FAILED) {
                if (kstate) xkb_state_unref(kstate);
                if (keymap) xkb_keymap_unref(keymap);
                keymap = xkb_keymap_new_from_string(xkb, (const char*)m, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
                kstate = keymap ? xkb_state_new(keymap) : nullptr;
                munmap(m, size);
            }
        }
        close(fd);
    },
    .enter = [](void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {},
    .leave = [](void*, wl_keyboard*, uint32_t, wl_surface*) {},
    .key = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t st) {
        if (!kstate || st != WL_KEYBOARD_KEY_STATE_PRESSED) return;
        char utf8[16] = {};
        xkb_state_key_get_utf8(kstate, key + 8, utf8, sizeof utf8);
        xkb_keysym_t sym = xkb_state_key_get_one_sym(kstate, key + 8);
        if (sym == XKB_KEY_f && xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) {
            search_on = true;  // Ctrl+F
            content_focus = false;
            dirty = true;
            return;
        }
        handle_key(sym, utf8);
    },
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t group) {
        if (kstate) xkb_state_update_mask(kstate, dep, lat, lck, 0, 0, group);
    },
    .repeat_info = [](void*, wl_keyboard*, int32_t, int32_t) {},
};

Wheel wheel;
const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t x, wl_fixed_t y) { px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S; },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) {},
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S;
        if (dragging) { dragging(px, py); dirty = true; }
    },
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t st) {
        if (button != BTN_LEFT) return;
        if (st == WL_POINTER_BUTTON_STATE_PRESSED) press(px, py);
        else if (dragging) {  // slider released: save once, not on every motion event
            dragging = nullptr;
            commit();
            resize();
            dirty = true;
        }
    },
    .axis = [](void*, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t v) {
        if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
        double d = wheel.pixels(wl_fixed_to_double(v), cfg.scroll_step);
        if (pop.open) { if (int n = wheel.steps(wl_fixed_to_double(v), cfg.pop_row_h)) pop_move(n); }
        else if (px > cfg.sidebar_w) scroll = std::clamp(scroll + d, 0.0, std::max(0.0, content_h - H + cfg.pad));
        else side_scroll += d;  // draw_sidebar clamps it
        dirty = true;
    },
    .frame = [](void*, wl_pointer*) {},
    .axis_source = [](void*, wl_pointer*, uint32_t s) { wheel.source(s); },
    .axis_stop = [](void*, wl_pointer*, uint32_t, uint32_t) {},
    .axis_discrete = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_value120 = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_relative_direction = [](void*, wl_pointer*, uint32_t, uint32_t) {},
    .warp = [](void*, wl_pointer*, wl_fixed_t, wl_fixed_t) {},
};

wl_keyboard* kb;
wl_pointer* ptr;
const wl_seat_listener seat_lis = {
    .capabilities = [](void*, wl_seat* s, uint32_t caps) {
        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kb) { kb = wl_seat_get_keyboard(s); wl_keyboard_add_listener(kb, &kb_lis, nullptr); }
        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) { ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(ptr, &ptr_lis, nullptr); }
    },
    .name = [](void*, wl_seat*, const char*) {},
};

const zwlr_layer_surface_v1_listener lsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        SW = w; SH = h; BW = sc.px(w); BH = sc.px(h); W = int(w / S); H = int(h / S); configured = true; dirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { running = false; },
};

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
        std::string i = iface;
        if (hidpi_global(r, name, iface)) return;
        if (i == wl_compositor_interface.name) comp = (wl_compositor*)wl_registry_bind(r, name, &wl_compositor_interface, 4);
        else if (i == wl_shm_interface.name) shm = (wl_shm*)wl_registry_bind(r, name, &wl_shm_interface, 1);
        else if (i == zwlr_layer_shell_v1_interface.name) lsh = (zwlr_layer_shell_v1*)wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u));
        else if (i == wl_seat_interface.name && !seat) {
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, std::min(ver, 5u));
            wl_seat_add_listener(seat, &seat_lis, nullptr);
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t) {},
};

void index_offscreen() {  // the search index with no window (the surface is kept: the process ends soon after)
    cr = cairo_create(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1));
    L = pango_cairo_create_layout(cr);
    fit_sizes();
    W = cfg.win_w;
    H = cfg.win_h;
    build_index();
}

// `nsettings --index`: every page, card and row as "group<TAB>page<TAB>where<TAB>title<TAB>description" lines (docs/)
void print_index() {
    load_theme();
    index_offscreen();
    for (auto& f : found_index)
        printf("%s\t%s\t%s\t%s\t%s\n", txt.groups[group_of(f.page)].c_str(), txt.pages[f.page].c_str(), f.where.c_str(),
               f.title.c_str(), f.desc.c_str());
}

void selftest() {
    std::string d = runtime_dir() + "/nsettings-test";
    setenv("XDG_CONFIG_HOME", d.c_str(), 1);
    load_theme();
    outputs = {{"eDP-1", "Panel", true, {{1920, 1080, 144003}}, 0, 1.0, 1920, 1080},
               {"HDMI-A-1", "TV", false, {{2560, 1440, 59951}}, 0, 1.25, 2048, 1152}};
    place_external(1);  // right of the laptop
    assert(theme.outputs["eDP-1"].position == "0,0" && theme.outputs["HDMI-A-1"].position == "1920,0");
    assert(external_position() == 1);
    place_external(0);  // left: its logical width to the left
    assert(theme.outputs["HDMI-A-1"].position == "-2048,0" && external_position() == 0);
    place_external(2);
    assert(theme.outputs["HDMI-A-1"].position == "0,-1152" && external_position() == 2);
    assert(mode_key({1920, 1080, 144003}) == "1920x1080@144.003" && mode_label({1920, 1080, 59951}) == "1920 × 1080  ·  60 Hz");
    assert(is_builtin("eDP-1") && !is_builtin("HDMI-A-1"));
    {  // search: titles first, then page / card / text; nothing for an empty or unknown query
        std::vector<Found> idx = {{TIMER, "Step", "Timer  ›  Timer", "What − and + change", 0}, {CLIPBOARD, "Clipboard history", "System", "", 0},
                                  {MEMORY, "earlyoom", "Memory  ›  When memory runs out", "Closes the biggest process", 0}};
        auto r = search_in(idx, "clip", 10);
        assert(r.size() == 1 && r[0] == 1);
        r = search_in(idx, "biggest", 10);  // its description
        assert(r.size() == 1 && r[0] == 2);
        assert(search_in(idx, "system", 10).empty());  // a page or group name alone finds no rows
        assert(search_in(idx, "", 10).empty() && search_in(idx, "zzz", 10).empty());
    }
    {  // the real pages, drawn unseen: their rows are found by name, on the right page
        index_offscreen();
        auto on = [](const std::string& q, Page p) {
            for (int i : search_in(found_index, q, cfg.search_max)) if (found_index[i].page == p) return true;
            return false;
        };
        assert(on("animations", MUSIC) && on("playing bars", MUSIC));
        assert(on("weeks start", BAR) && on("oom", MEMORY) && on("clipboard history", CLIPBOARD) && on("preset", TIMER));
        assert(on("popup time", NOTIFICATIONS) && on("corner delay", PANEL) && on("record sound", SCREENSHOTS) && on("depth maps", STORAGE));
        assert(on("require password", APPLOCK) && on("app lock", APPLOCK));
        assert(on("external devices", DEVICES) && on("password lock on new devices", DEVICES));
    }
    std::error_code ec;
    std::filesystem::remove_all(d, ec);
    puts("selftest ok");
}

// `nsettings --preview DIR`: every page at full height (and an open list) as PNGs, nothing on screen. The data
// readers below only read (niri, fontconfig, the notification daemon).
void preview(const std::string& dir) {
    S = ui_scale("settings");
    read_outputs();
    read_families();
    read_notifications();
    read_tray_apps();
    niri_version = "preview";
    auto [psw, psh] = preview_screen();  // on a small screen: as resize() and window_px() do
    S = settings_scale(S, psw);
    int ww = cfg.win_w, wh = std::min(cfg.win_h, int((psh - 2 * cfg.screen_margin) / S));
    auto shot = [&](const std::string& name) {
        W = ww;
        H = wh;
        for (int pass = 0; pass < 2; pass++) {  // the first pass measures the page, the second draws all of it
            cairo_surface_t* cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, int(W * S), int(H * S));
            cr = cairo_create(cs);
            paint();
            cairo_destroy(cr);
            if (pass) cairo_surface_write_to_png(cs, (dir + "/" + name + ".png").c_str());
            cairo_surface_destroy(cs);
            H = std::max(wh, int(content_h + cfg.pad));
        }
    };
    for (int p = 0; p < PAGE_COUNT; p++) {
        page = Page(p);
        std::string n = std::to_string(p) + "-" + txt.pages[p];
        std::replace(n.begin(), n.end(), ' ', '_');
        std::replace(n.begin(), n.end(), '&', '+');
        page_entered();
        if (p == DEVICES) {  // sample devices only for offscreen preview
            ext_devs = {};
            ext_devs.usbguard_ok = true;
            ext_devs.drives = {{"sdb", "/dev/sdb", "SanDisk", "Extreme", "exfat", "BACKUP", "/run/media/BACKUP", "USB", "", "", {}, 64ULL << 30, true, false, false, false}};
            ext_devs.usbs = {{"1-2", "", "2a7a", "9005", "", "CASUE", "USB KB", "12 Mbps", "100mA", "removable", true, false, "00", {"03:01:01"}, USB_HID, "Input (HID)", 12, "allow"}};
            ext_devs.bts = {{"/org/bluez/hci0/dev_AA", "WH-1000XM5", "AA:BB:CC:DD:EE:FF", "audio-headphones", 85, true}};
            ext_devs.rules = {{14, "allow", "0781:5580", "AA01", "SanDisk Extreme", "", "2-1", {}, true}};
            ext_devs.events = {{0, "Flipper Zero", "Composite HID (BadUSB) · 0483:5740", "reject"}};
        }
        shot(n);
    }
    search_on = true;  // a search typed into the sidebar
    query = "time";
    shot("search-time");
    search_on = false;
    query.clear();
    page = Page(1);  // Fonts with its family list open
    pop = {};
    pop.open = true;
    pop.filterable = true;
    pop.items = families;
    pop.x = cfg.sidebar_w + cfg.pad;
    pop.y = 200;
    pop.w = cfg.choice_w;
    refilter();
    shot("1-Fonts-list");
}

int main(int argc, char** argv) {
    signal(SIGCHLD, SIG_IGN);  // auto-reap spawned unlock prompts / apps
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "--selftest") { selftest(); return 0; }
    if (cmd == "--index") { print_index(); return 0; }
    load_theme();
    if (cmd == "--preview" && argc > 2) { preview(argv[2]); return 0; }
    if (cmd == "apply") { bool ok = write_niri_theme(); niri_reload(); return ok ? 0 : 1; }
    int lock = open((runtime_dir() + "/nsettings.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) != 0) {  // second Mod+Comma closes the open window
        char b[16] = {};
        if (pread(lock, b, sizeof b - 1, 0) > 0 && atoi(b) > 0) kill(atoi(b), SIGTERM);
        return 0;
    }
    std::string pid = std::to_string(getpid());
    if (lock >= 0 && (ftruncate(lock, 0) != 0 || pwrite(lock, pid.data(), pid.size(), 0) < 0)) perror("nsettings: lock");

    read_outputs();
    read_families();
    read_notifications();
    json v = niri("Version");
    if (v.is_object() && v.contains("Ok")) niri_version = v["Ok"].value("Version", "");

    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nsettings: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lsh) { fprintf(stderr, "nsettings: compositor lacks wl_shm or layer-shell\n"); return 1; }
    surf = wl_compositor_create_surface(comp);
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nsettings");
    zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_lis, nullptr);
    scale_attach(sc, surf, [](Scale&) { BW = sc.px(SW); BH = sc.px(SH); dirty = true; });
    S = 0;  // force the first resize
    resize();
    int theme_fd = watch_theme();
    int udev_fd = open_udev_monitor_fd();
    sigset_t ss;
    sigemptyset(&ss);
    sigaddset(&ss, SIGUSR1);
    sigaddset(&ss, SIGUSR2);
    sigprocmask(SIG_BLOCK, &ss, nullptr);
    int sig_fd = signalfd(-1, &ss, SFD_CLOEXEC | SFD_NONBLOCK);

    while (running) {
        wl_display_dispatch_pending(dpy);
        if (dirty) draw();
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        pollfd fds[5] = {{wl_display_get_fd(dpy), POLLIN, 0}, {theme_fd, POLLIN, 0}, {udev_fd, POLLIN, 0},
                         {dev_pw_fd, POLLIN, 0}, {sig_fd, POLLIN, 0}};
        if (poll(fds, 5, -1) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        if ((fds[1].revents & POLLIN) && theme_changed(theme_fd) && !dragging) {  // edited elsewhere: show the file
            load_theme();
            resize();
            dirty = true;
        }
        if (udev_fd >= 0 && (fds[2].revents & POLLIN)) {
            if (!drain_udev_monitor(udev_fd).empty() && page == DEVICES) { read_devices(); dirty = true; }
        }
        if (dev_pw_fd >= 0 && (fds[3].revents & (POLLIN | POLLHUP))) {
            char b[16];
            ssize_t n = read(dev_pw_fd, b, sizeof b);
            char res = 'R';
            bool done = n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR);
            if (n > 0) for (ssize_t i = 0; i < n; i++) if (b[i] == 'A' || b[i] == 'T' || b[i] == 'R') { res = b[i]; done = true; break; }
            if (done) {
                close(dev_pw_fd);
                dev_pw_fd = -1;
                dev_pw_pid = 0;
                if (!ext_yielded) set_keyboard_exclusive(true);
                if (res == 'A' || res == 'T') {
                    usbguard_apply_device(dev_pw_usb_id, 0, res == 'T', nullptr, ybus_settings.get());
                    log_gate_event({0, dev_pw_name, dev_pw_detail, res == 'T' ? "trust" : "allow"});
                }
                if (page == DEVICES) { read_devices(); dirty = true; }
            }
        }
        if (sig_fd >= 0 && (fds[4].revents & POLLIN)) {
            signalfd_siginfo si{};
            while (read(sig_fd, &si, sizeof si) == sizeof si) {
                if (si.ssi_signo == SIGUSR1) { ext_yielded = true; set_keyboard_exclusive(false); }
                else if (si.ssi_signo == SIGUSR2) { ext_yielded = false; if (dev_pw_fd < 0) set_keyboard_exclusive(true); }
            }
        }
    }
    if (dev_pw_pid > 0) kill(dev_pw_pid, SIGTERM);
    if (sig_fd >= 0) close(sig_fd);
    if (udev_fd >= 0) close(udev_fd);
    return 0;
}
