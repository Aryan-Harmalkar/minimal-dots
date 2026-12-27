// nbar: minimal niri bar. Raw Wayland layer-shell + cairo/pango, one thread,
// one poll loop (PulseAudio's mainloop drives every fd), redraws only on change.
//   SIGUSR1  hide / show          SIGUSR2  cycle style (fixed, floating, minimal)
//   SIGRTMIN+1  brightness changed: show the OSD (sent by the brightness keys)
//   SIGRTMIN+2  game mode on / off (Mod+Shift+G)
//   SIGRTMIN+3  side panel open / close (Mod+Shift+C)
//   SIGRTMIN+4  game overlay on / off (Mod+O)
//   SIGRTMIN+5  close the app using the most memory: first press names it, the second closes it (Ctrl+Alt+Escape)
//   SIGRTMIN+6  app lock on / off: pin focus to the current app (Mod+K)
//   SIGRTMIN+7  app lock reminder: show the locked OSD when a blocked key is pressed
#include <cairo.h>
#include <curl/curl.h>
#include <pango/pangocairo.h>
#include <pulse/pulseaudio.h>
#include <sdbus-c++/sdbus-c++.h>
#include <nlohmann/json.hpp>
#include <wayland-client.h>
#include "icon_theme.hpp"
#include "image.hpp"
#include "xdg.hpp"
#include "shm.hpp"
#include "wheel.hpp"
#include "font.hpp"
#include "colour.hpp"
#include "theme.hpp"
#include "battery.hpp"
#include "fps.hpp"
#include "kbd.hpp"
#include "session.hpp"
#include "wellbeing.hpp"
#define NIRI_DOTS_DEVICES_DBUS
#include "devices.hpp"
#include "preview.hpp"
#include "hidpi.hpp"
#include "output.hpp"
#include "xdg-shell-client-protocol.h"
#define namespace namespace_  // the generated header uses a C++ keyword as a parameter name
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "ext-idle-notify-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <list>
#include <cassert>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

using json = nlohmann::json;
namespace fs = std::filesystem;

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
enum Style { FIXED, FLOATING, MINIMAL, STYLE_COUNT };
const char* style_names[] = {"fixed", "floating", "minimal"};

struct Strings {
    std::string clock_date = "%a %d %b  ";  // then the time, as theme clock.24h / clock.seconds say
    std::string down = "↓", up = "↑", today = "today", month = "month";
    std::string vol = "󰕾", vol_muted = "󰖁 muted", bri = "󰃠";
    std::string wifi = "󰖩", ethernet = "󰈀", other_net = "󰛳", offline = "󰖪 offline";
    std::string saver = "󰌪 saver", balanced = "󰾅 balanced", turbo = "󰓅 turbo";
    std::string music = "󰝚", unknown_title = "Unknown title";
    std::string prev = "󰒮", play = "󰐊", pause = "󰏤", next = "󰒭";
    std::string shuffle = "󰒝", repeat = "󰑖", repeat_one = "󰑘", player_prev = "󰅁", player_next = "󰅂", music_vol = "󰕾";
    std::string wifi_title = "Wi-Fi", scanning = "Scanning…", wifi_off = "Wi-Fi is off";
    std::string connected = "connected", lock = "󰌾", forget = "󰆴", settings = "󰒓  Network settings";
    std::string osd_muted = "󰖁", rec = "󰑊", short_sep = "·";
    std::string mem_icon = "󰍛", mem_ask = "Close %s · %.1f GB? Press again", mem_closed = "Closed %s · %.1f GB freed",
                mem_none = "No app to close";
    std::string app_lock_on = "Locked to %s", app_lock_off = "App unlocked",
                app_lock_none = "No app to lock", app_lock_closed = "%s closed",
                app_lock_shield_sub = "Locked · press Mod+K to unlock",
                app_lock_unlock_btn = "Unlock", app_lock_no_auth = "Cannot run nlock",
                dev_allow_title = "Device allowed", dev_reject_title = "Device rejected",
                dev_reject_body = "%s removed until replugged", dev_no_auth = "Cannot run nlock for device",
                dev_connected_title = "External device connected", dev_err_title = "Device action failed",
                dev_trusted_fmt = "%s · %s (trusted)", dev_auto_fmt = "%s · %s (allowed)",
                dev_blocked_fmt = "%s · %s (blocked)", dev_hint_fmt = "%s · %s (enable USBGuard in Settings to gate)",
                dev_waiting_fmt = "%s waiting for password approval",
                dev_display_title = "External display connected", dev_tb_title = "Thunderbolt device connected";
    std::string audio_output = "Output", audio_input = "Input", audio_apps = "Playing";
    std::string cal_title_fmt = "%B %Y", cal_prev = "󰅁", cal_next = "󰅂";
    std::string weekdays[7] = {"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};  // Monday first; the calendar starts on theme calendar.week_start
    std::string mic = "󰍬", mic_muted = "󰍭", app = "󰝚", app_muted = "󰝛";
    std::string bt_on = "󰂯", bt_off = "󰂲", bt_connected_icon = "󰂱", bt_title = "Bluetooth";
    std::string bt_searching = "Searching…", bt_disabled = "Bluetooth is off", bt_connected = "Connected";
    std::string bt_busy = "Connecting…", bt_paired = "Paired", bt_battery = "󰥉 %d%%", bt_settings = "󰒓  Bluetooth settings";
    std::map<std::string, std::string> bt_icons = {{"audio-headset", "󰋋"}, {"audio-headphones", "󰋋"}, {"audio-card", "󰓃"},
        {"input-mouse", "󰍽"}, {"input-keyboard", "󰌌"}, {"input-gaming", "󰊴"}, {"phone", "󰏲"}, {"computer", "󰌢"}};
    std::string t_breaks = "Breaks", break_icon = "󰈈", break_title = "Time for a break", break_soon = "in %dm", break_now = "Now";
    std::string break_prompt_fmt = "%s on screen · %s break", break_start = "Start", break_wait_fmt = "Wait %d min",
                break_full_title = "Take a break", break_end_early = "End early", break_done = "Break done",
                break_done_sub = "Back to it", break_done_icon = "󰄬", break_stats_fmt = "%d taken · %d skipped today";
    std::string break_tips_eyes[3] = {"Look at something about 6 m away", "Blink slowly, then close your eyes for a moment",
                                      "Let your eyes rest on something far off"};
    std::string break_tips_body[4] = {"Stand up and stretch your arms over your head", "Roll your shoulders and turn your neck slowly",
                                      "Walk around for a minute", "Get a glass of water"};
    std::string break_sound_cmd = "canberra-gtk-play", break_done_sound = "complete";  // freedesktop sounds
    std::string break_sound_theme = "ocean", break_sound_id = "alarm-clock-elapsed";  // KDE Ocean's alarm; without Ocean, the theme's own
    std::string t_timer = "Timer", timer_sub = "Stopwatch · timer";
    std::string t_cam = "Camera", t_mic = "Mic", i_cam = "󰄀", i_cam_off = "󰗟", i_mic = "󰍬", i_mic_off = "󰍭", s_setup = "Set up";
    std::string cam_setup_title = "The camera switch needs a one-time setup",
                cam_setup_body = "In niri-dots: sudo make -C system install (lets the video group switch webcams off)";
    std::string t_saver = "Battery saver", saver_icon = "󰌪", saver_levels[3] = {"Off", "Medium", "Max"};
    std::string tray = "󰀻", tray_title = "Background apps", tray_none = "No background apps", tray_open = "Open", tray_quit = "Quit";
    std::string tray_more = "󰅂", tray_less = "󰅀", tray_check = "󰄬";
    std::vector<std::string> tray_quit_words = {"quit", "exit"}, tray_open_words = {"open", "show", "restore"};  // menu labels
    std::string bell = "󰂚", bell_dnd = "󰂛", notif_title = "Notifications", dnd_label = "Do not disturb";
    std::string no_notifs = "No notifications", clear_all = "󰎟  Clear all", now = "now", minutes = "m", hours = "h", days = "d";
    std::string charging = "󰂄", plugged = "󰚥";  // plugged: on the charger but not charging (held at the limit)
    // side panel
    std::string panel_date_fmt = "%A, %d %B", panel_settings = "󰒓", panel_power = "󰐥", more = "󰅂";
    std::string kbd = "󰌌";
    // tools panel (left edge, pushed into twice)
    std::string tools_title = "Tools", tools_shot = "SCREENSHOT", tools_rec = "RECORDING", tools_files = "FILES";
    std::string tools_names[7] = {"Region", "Screen", "Window", "Full screen", "Select area", "Transfer files", "Compress"},
                tools_icons[7] = {"󰹑", "󰍹", "󰖯", "󰑋", "󰑋", "󰆏", "󰗄"};
    std::string timer_icon = "󰔛", timer_tabs[2] = {"Stopwatch", "Timer"}, timer_start = "Start", timer_pause = "Pause",
                timer_resume = "Resume", timer_lap = "Lap", timer_reset = "Reset", timer_minus = "−%d", timer_plus = "+%d",
                timer_hours = "%dh", timer_hours_min = "%dh%02d",
                timer_lap_fmt = "Lap %d", timer_done = "Time's up", timer_body = "%s countdown", timer_more = "+%d min",
                timer_dismiss = "Dismiss", timer_sound_id = "alarm-clock-elapsed";
    std::string copy = "󰆏", copy_fmt = "%d%%";  // bar item while ncopy transfers
    std::string tools_stop = "Stop", tools_rec_dot = "●";
    std::string ov_cpu = "CPU", ov_igpu = "iGPU", ov_dgpu = "GPU", ov_ram = "RAM", ov_bat = "BAT", ov_time = "TIME", ov_net = "NET", ov_fans = "FANS", ov_rpm_fmt = "%.1fk  %.1fk", ov_fps = "FPS", ov_fps_fmt = "%d";
    std::string ov_asleep = "asleep", ov_pct_temp = "%d%%  %d°C", ov_pct = "%d%%", ov_time_fmt = "%H:%M";
    std::string i_disk = "󰋊", t_disk = "Disk", s_disk = "Read & write", d_title = "Disk activity", d_read_now = "Reading",
                d_write_now = "Writing", d_read_total = "Read since boot", d_write_total = "Written since boot",
                d_mount_fmt = "%.1f of %.1f GB";
    std::string d_ok = "Healthy", d_bad = "Check drive", d_tile_fmt = "Health %d%%", d_wear = "Wear", d_wear_fmt = "%d%% used",
                d_written = "Written in total", d_read = "Read in total", d_temp = "Temperature", d_temp_fmt = "%d °C",
                d_hours = "Powered on", d_hours_fmt = "%llu h", d_unsafe = "Unsafe shutdowns", d_errors = "Media errors",
                d_alert_title = "Drive needs attention", d_alert_fmt = "%s: %s", d_spare_low = "spare blocks low",
                d_worn_fmt = "%d%% worn", d_errors_fmt = "%llu media errors", d_burst_title = "Heavy disk writing",
                d_burst_fmt = "%s written in %d min, mostly by %s (%s)", d_burst_system = "system processes",
                d_icon = "drive-harddisk";
    std::string limit_icon = "󰔟", limit_title = "Daily limit reached", limit_body = "%s · %s of %s",
                limit_more = "%d more min", limit_ignore = "Ignore today", limit_of = "%s / %s";
    std::string t_sound = "Sound", s_sound = "Outputs & apps", t_cal = "Calendar", cal_fmt = "%a, %d %b", t_sys = "System",
                sys_fmt = "CPU %d%% · RAM %d%%", t_time = "Digital wellbeing", i_cal = "󰃭", p_net = "Network";
    std::string t_wifi = "Wi-Fi", t_bt = "Bluetooth", t_dnd = "Do Not Disturb", t_awake = "Stay awake", t_game = "Game mode", t_power = "Power";
    std::string s_on = "On", s_off = "Off", s_none = "Not connected", s_unavail = "Unavailable", s_awake = "Idle lock paused";
    std::string i_awake = "󰅶", i_awake_off = "󰾪", i_dnd = "󰂛", i_bell_on = "󰂚", i_power = "󰾅", i_wifi_off = "󰖪", i_music = "󰝚";
    std::string profile_names[3] = {"Saver", "Balanced", "Turbo"};
    std::string p_notifs = "Notifications", p_clear = "Clear all", p_no_notifs = "No notifications";
    std::string f_cpu = "CPU", f_gpu = "GPU", f_ram = "RAM", f_up = "Uptime", gpu = "󰢮", uptime = "󰔟";
    std::string st_icon = "󱎫", st_title = "Digital wellbeing", st_empty = "Nothing recorded", st_week_t = "This week", st_avg_fmt = "%s · %s a day",
                st_yesterday = "Yesterday", st_day_fmt = "%A, %d %b", st_report_title = "Your week", st_report_fmt = "%s in total, %s a day. Most used: %s", st_unknown = "Other";
    std::string dur_hm = "%dh %02dm", dur_m = "%dm";
    std::string game = "󰊴", game_on = "Game mode on", game_off = "Game mode off";
    std::string cpu = "󰻠", mem = "󰍛", temp = "󰔏", sys_title = "System", procs_title = "Processes";
    std::string mem_fmt = "%.1f / %.1f GB", temp_fmt = "%s %d°C", temp_sep = "  ·  ", proc_cpu_fmt = "%.1f%%";
    std::string bat_title = "Battery low", bat_body = "%d%% left, plug in the charger", bat_icon = "battery-caution";
    std::vector<std::string> battery = {"󰁺", "󰁻", "󰁼", "󰁽", "󰁾", "󰁿", "󰂀", "󰂁", "󰂂", "󰁹"};  // low to full
    std::vector<std::string> signal = {"󰤯", "󰤟", "󰤢", "󰤥", "󰤨"};                          // weak to strong
} txt;

struct Config {
    // text
    double text_pt = 10;     // bar text
    double popup_pt = 10;    // popup body
    double title_pt = 12;    // popup titles, control icons
    double small_pt = 8.5;   // popup captions
    double line_spacing = 1.4;  // line height / font size
    // bar, indexed by Style
    int bar_h[STYLE_COUNT] = {30, 32, 30};
    int bar_top[STYLE_COUNT] = {0, 8, 6};     // gap above the bar
    int bar_side[STYLE_COUNT] = {0, 10, 10};  // gap left/right of the bar
    int bar_pad[STYLE_COUNT] = {12, 14, 0};   // content inset from bar edge
    int bar_radius = 10;     // floating corners
    int pill_pad = 14;       // minimal: inset inside each pill
    int group_gap = 24;      // between groups (fixed, floating)
    int pill_gap = 8;        // between pills (minimal)
    int seg_gap = 12;        // between items in a group
    int ws_dot = 8, ws_active_w = 18, ws_gap = 6;
    int music_max_w = 380;
    int hit_slop = 3;        // extra clickable px around items
    // popups
    int popup_offset = 6;    // gap between bar and popup
    int screen_margin = 12;  // a short screen: popups and the tools panel shrink to keep this much free
    int popup_pad = 14;
    int popup_radius = 12;
    int music_w = 340;
    int wifi_w = 300;
    int wifi_rows = 6;
    int row_h = 30;
    int progress_h = 4;
    int btn = 32, btn_gap = 18;
    int switch_w = 34, switch_h = 18, switch_inset = 3;
    int notif_w = 340, notif_rows = 5, notif_row_h = 46;
    int bt_w = 320, bt_rows = 6;
    int tray_w = 320, tray_icon = 18, tray_menu_rows = 10, tray_btn_gap = 14;  // background apps popup
    int tray_call_ms = 500;  // D-Bus calls to an app wait at most this long: a hung app must not freeze the bar
    int sys_w = 320, sys_procs = 5, sys_label_w = 28;
    // side panel: width from theme panel.width (% of the screen), clamped to these
    double panel_min_w = 360, panel_max_w = 520;
    int panel_gap = 10, panel_radius = 20, panel_pad = 18, panel_header_h = 64, panel_btn_r = 17, panel_btn_gap = 44;
    int tile_h = 58, tile_gap = 10, tile_radius = 16, tile_icon_r = 16, tile_more_w = 26, card_radius = 16;
    // game overlay
    int ov_margin = 16, ov_pad = 10, ov_line_h = 20, ov_gap = 16, ov_label_gap = 8, ov_radius = 10, ov_bar_h = 3, ov_bar_gap = 2;
    double ov_pt = 9.5;
    // widest value each kind of item can show, so the box never changes size while values change
    std::string ov_sample_pt = "100%  100°C", ov_sample_p = "100%", ov_sample_fans = "9.9k  9.9k", ov_sample_time = "00:00",
                ov_sample_net = "↓999K ↑999K", ov_sample_fps = "999";
    int nv_awake_ticks = 5;  // NVML only after the GPU has been awake this many seconds in a row (a game, not a probe)
    int nv_idle_ms = 10000, nv_cooldown_ms = 30000;  // let the NVIDIA GPU sleep: drop NVML after this long at 0 %, retry after
    int panel_scroll_step = 60, scrollbar_w = 3;  // side panel: everything above the footer scrolls
    int disk_mounts = 5, mount_bar_h = 4;        // disk popup: partitions listed
    int ssd_rows = 8;                            // disk popup: health rows per drive (title, wear, ..., errors)
    int ssd_wear_warn = 80, ssd_temp_margin = 10;  // %: worn this much is a warning; °C under the drive's own warning
    int64_t ssd_check_ms = 3600000;              // drive health re-read (and alert) this often
    int ssd_call_ms = 2000;                      // udisks2 calls wait at most this long
    int disk_burst_s = 600;                      // heavy writing: this window ...
    int disk_burst_quiet_s = 3600;               // ... warns at most this often
    int limit_more_min = 15;                     // app limit alert: "15 more min"
    int slider_value_w = 62;  // room right of a panel slider for "100%"
    int slider_row_h = 44, slider_knob = 8, media_h = 76, panel_art = 52, notif_card_h = 62, notif_icon_r = 13, footer_h = 54;
    int panel_anim_ms = 240, panel_leave_ms = 350, corner_px = 2;
    // motion: panels glide a short way and fade (in and out), popups / OSD / cards rise into place
    int close_grace_ms = 500;  // a panel still closing this long after its glide is removed anyway
    int panel_close_ms = 160, panel_slide_px = 28, pop_anim_ms = 170, pop_rise_px = 6, card_anim_ms = 240, card_rise_px = 14;
    // tools panel: a 1 px strip on the left edge (clear of the bar and niri's top-left corner) counts pushes
    int edge_px = 1, edge_margin = 48, edge_hits = 2;  // the two pushes' window: theme tools.edge_window
    // hot corner / edge: the corner opens once the pointer rests in it this long (a fling past it doesn't), and a
    // panel they opened ignores clicks this long (a click meant for the app underneath doesn't hit a tile or tool)
    int zone_click_guard_ms = 450;  // the corner's rest time: theme panel.corner_delay
    int tools_w = 260, tools_row_h = 44, tools_section_h = 30, tools_spawn_ms = 200;  // spawn after the panel is gone
    const char* tools_cmd[7] = {"nshot", "nshot", "nshot", "nshot", "nshot", "ncopy", "ncopy"};
    const char* tools_args[7][2] = {{}, {"screen"}, {"window"}, {"record", "screen"}, {"record"}, {}, {"compress"}};
    int timer_w = 300, timer_big_h = 64, timer_laps = 5, timer_more_min = 5, timer_max_min = 600;  // presets, step, default: theme
    int timer_redraw_ms = 100;                        // the open card while running (tenths of a second)
    double timer_pt = 26;
    std::string copy_status = "ncopy-status";  // in $XDG_RUNTIME_DIR, written by ncopy while it transfers
    int copy_done_phases[3] = {6, 7, 8};        // ncopy's finished phases: done, failed, cancelled
    double panel_time_pt = 22, panel_card_alpha = 0.6, panel_bg_alpha = 0.97;
    std::string panel_settings_cmd = "nsettings", panel_power_cmd = "npower";
    int st_w = 320, st_rows = 6, st_name_w = 110, st_dur_w = 84, st_chart_h = 64;  // screen time popup
    double st_col_fill = 0.5;  // week chart: bar width as a share of its column
    int st_top_week = 3;       // most used apps in the week summary
    int st_idle_s = 120;       // no input this long: stop counting (and drop these seconds)
    int st_save_s = 60;
    std::string mem_col_sample = "1000.0M";  // widest memory text, sizes that column
    double sys_hot = 0.85;  // meters above this fraction turn warn colour
    // hwmon chips read for the popup, by name (not the NVIDIA GPU: reading it would wake it up)
    std::vector<std::pair<std::string, std::string>> temp_sensors = {{"k10temp", "CPU"}, {"coretemp", "CPU"}, {"zenpower", "CPU"}, {"amdgpu", "GPU"}};
    int audio_w = 340, audio_header_h = 26, audio_max_devices = 5, audio_max_apps = 6;
    int cal_cell = 36, cal_today_r = 14;  // day cell, highlight radius
    int vol_track_h = 4, vol_knob = 12, vol_pct_w = 50, app_name_w = 110, radio = 10;
    std::string bt_settings_cmd = "blueman-manager";
    int bt_pair_window_s = 60;   // only pairings you started in the popup this recently are accepted
    int bt_reread_ms = 300;      // at most this often re-read BlueZ while signals pour in (scanning)
    int bt_autoconnect_ms = 3000;  // a speaker that connected by itself with no audio this long: connect it from here
    // volume/brightness OSD
    int osd_w = 280, osd_h = 44, osd_bottom = 96;  // size, gap to the screen bottom
    int osd_pad = 16, osd_bar_h = 6, osd_gap = 12;
    int osd_ms = 1200;                             // shown this long after the last change
    int mem_osd_w = 440, mem_arm_ms = 4000;        // the close-biggest-app line: its width; the second press counts this long
    int app_lock_osd_w = 340, app_lock_pill_max_w = 180, app_lock_osd_ms = 1200;  // current-app lock OSD & bar pill
    int app_lock_shield_w = 380, app_lock_shield_pad = 24, app_lock_shield_radius = 16,
        app_lock_shield_chip = 36, app_lock_shield_btn_h = 34, app_lock_shield_btn_pad = 16, app_lock_shield_gap = 12;
    double app_lock_shield_alpha = 0.88, app_lock_chip_alpha = 0.14;
    double app_lock_shield_title_pt = 13, app_lock_shield_sub_pt = 9.5;
    std::vector<std::string> mem_spared = {"nbar", "nwall", "nidle", "nclip", "nnotify", "nlive", "ndepth"};  // never closed
    double osd_icon_pt = 14, osd_text_pt = 10;
    std::string rec_file = "nshot-rec";  // in $XDG_RUNTIME_DIR, written by nshot while recording: "<pid> <start> <path>"; SIGUSR1 stops
    int icon_gap = 10;       // icon to label in popup rows
    int line_w = 1;          // borders and separators
    int gap_artist = 12, gap_progress = 6, gap_times = 10;  // music popup vertical gaps
    int art_size = 64, art_radius = 10, art_gap = 14;     // album art square
    // now-playing popup (theme music.*): its styles, controls and motion
    int cover_radius = 12, cover_gap = 16;                    // cover style: the art across the top
    int music_top_h = 22, music_top_gap = 12;                 // the row with the playing bars, the player's name and switcher
    int eq_bars = 3, eq_bar_w = 3, eq_bar_gap = 2, eq_bar_h = 10;  // playing bars
    double eq_low = 0.3;                                      // a bar's lowest height (share of eq_bar_h)
    int eq_period_ms[3] = {900, 700, 1100};                   // each bar's beat
    double music_caps_spacing = 1.5;                          // the player's name: small spaced capitals (pt)
    int play_btn = 44, toggle_w = 32, toggle_dot = 4;         // the accent play button; shuffle / repeat and their "on" dot
    int seek_thumb = 12, seek_grow = 2, hover_ms = 150;       // over the progress bar: a handle shows, the bar thickens
    int press_ms = 120; double press_scale = 0.9;             // a clicked button dips
    int music_vol_gap = 10, music_vol_row = 24, music_vol_h = 3, music_vol_knob = 4;  // the player's own volume
    int ambient_px = 6;                                       // ambient: the cover shrunk to this and stretched back (the blur)
    double ambient_zoom = 1.3, ambient_alpha = 0.6, ambient_veil = 0.55;
    int cover_art_min = 200;                                  // cover style: a cached cover narrower than this is fetched bigger
    struct Motion { int open_ms; double rise_px, scale; int track_ms; double slide_px; int icon_ms; double icon_turn; };
    Motion motions[3] = {{220, 8, 0.96, 260, 14, 160, M_PI / 2}, {170, 6, 1, 200, 0, 120, 0}, {0, 0, 1, 0, 0, 0, 0}};  // full, subtle, off
    int seek_slop = 8;       // grab area above/below the progress bar
    // behaviour
    int vol_step = 5, bri_step = 5;  // percent per step
    double scroll_step = 10;         // touchpad pixels per volume / brightness / month step (a wheel notch is one)
    int bat_low = 15;                // % shown in warn colour
    std::vector<int> bat_warn = {20, 10, 5};  // notify at each; the last also keeps a warning on screen until plugged in
    int bat_sticky_from = 10;        // notifications at or below this stay until dismissed
    std::string idle_daemon = "nidle";  // paused (SIGUSR1) / resumed (SIGUSR2) by game mode
    int session_settle_ms = 5000;  // after restoring Bluetooth / power profile, wait this long before tracking changes
    std::string saver_file = "nbar-saver";  // next to the session file while the battery saver is on: what to restore
    std::string breaks_file = "breaks";     // next to the session file: the break clock, kept over restarts and reboots
    std::string timer_file = "timer";       // next to the session file: stopwatch and countdown, kept over restarts
    std::string limits_file = "limits";     // next to the session file: today's ignored / snoozed app limits
    std::string toggles_file = "nbar-toggles";  // next to the session file: Stay awake, overlay, hidden bar, kept over restarts and reboots
    std::string video_class = "0e";         // USB interface class of webcams (UVC)
    std::string usb_dir = "/sys/bus/usb/devices";
    int saver_tick_s = 60;                    // max's minimal bar redraws this often
    // break reminders: card size and gap under the bar; a break this long or longer says "stand up"
    int break_w = 580, break_h = 76, break_gap = 12, break_pad = 16, break_btn_h = 34, break_btn_pad = 16, break_radius = 20;
    int break_move_s = 120;          // a break this long or longer gets the move-about tips
    int64_t break_nag_ms = 60000;    // an unanswered prompt alerts again this often
    int break_done_ms = 2000, break_fade_ms = 600;  // "Break done" stays this long, fading out at the end
    int flash_ms = 150;              // sound off: the screen flashes twice, this long each way
    double flash_alpha = 0.55, break_ring_r = 130, break_ring_w = 3, break_chip_alpha = 0.16, break_label_spacing = 3;  // ring px; label letter spacing pt
    // full screen: one centred column sized to the screen. It is designed for a screen break_ref_h tall (logical);
    // others scale it by their shorter side within k_min..k_max (a portrait screen wraps the tip instead), and it
    // never takes more than break_fill of the height. break_lift: the column sits this share above centre.
    double break_ref_h = 860, break_k_min = 0.55, break_k_max = 1.7, break_fill = 0.82, break_lift = 0.03;
    double break_tip_slack = 1.12;   // a wrapped tip: each line about the same length, this much room for word ends
    std::string locker = "nlock";  // no break alert while it runs (the overlay layer would cover the lock screen)
    int64_t break_max_step_ms = 120000;  // a longer gap between steps (suspend, shutdown, no bar) is time away, not use
    int64_t break_save_ms = 60000;       // the break clock goes to disk this often (and at every break, skip, snooze, exit)
    int break_key_ms = 600;              // a card that took the keyboard answers keys only after this (a key held in a game doesn't)
    double break_count_pt = 20, break_full_alpha = 0.96, break_dim_k = 2.2;  // countdown size; full-screen break: shade, text scale
    std::string wall_daemon = "nwall";       // told (SIGUSR2) when the battery saver changes
    std::string game_file = "nbar-game";  // next to the session file while game mode is on: what to restore (kept over a reboot)
    int bri_min = 1;                 // % floor so the screen never goes black
    std::string settings_cmd = "nm-connection-editor";
    std::string art_cache = "nbar/art";  // under $XDG_CACHE_HOME (nlock reads it too)
    std::string usage_dir = "quickshell";  // under $XDG_DATA_HOME; same file as the old DARK_NIRI tracker, so totals carry over
    long art_max_bytes = 2 << 20;               // refuse bigger downloads (data budget)
    int art_timeout_s = 15;
    // shortcut: Spotify-only swap to its 64px cover (~3 KB instead of ~80 KB; 300 px for the cover style), other players
    // fetch their URL as-is
    std::string spotify_art_big = "ab67616d0000b273", spotify_art_small = "ab67616d00004851", spotify_art_mid = "ab67616d00001e02";
} cfg;

int line_h(double pt) { return std::max(int(pt * theme.font_scale * 96.0 / 72.0 * cfg.line_spacing + 0.5), text_h(pt)); }

// The layout is designed for text at 100 %: above that, every size that holds text grows with it, so a bigger
// font.scale makes the bar, popups, panels and OSD bigger instead of squeezing text out of them.
double FK = 1;  // that growth, for the few offsets written as numbers in the drawing code

void fit_sizes() {
    static const Config design = cfg;
    double k = FK = std::max(1.0, theme.font_scale);
    auto grow = [k](int& v, int d) { v = int(d * k + 0.5); };
    auto growd = [k](double& v, double d) { v = d * k; };
    const Config& d = design;
    for (int i = 0; i < STYLE_COUNT; i++) { grow(cfg.bar_h[i], d.bar_h[i]); grow(cfg.bar_pad[i], d.bar_pad[i]); }
    for (auto [v, dv] : {std::pair{&cfg.pill_pad, d.pill_pad}, {&cfg.group_gap, d.group_gap}, {&cfg.pill_gap, d.pill_gap}, {&cfg.seg_gap, d.seg_gap},
                         {&cfg.music_max_w, d.music_max_w}, {&cfg.popup_pad, d.popup_pad}, {&cfg.music_w, d.music_w}, {&cfg.wifi_w, d.wifi_w},
                         {&cfg.row_h, d.row_h}, {&cfg.btn, d.btn}, {&cfg.btn_gap, d.btn_gap}, {&cfg.switch_w, d.switch_w}, {&cfg.switch_h, d.switch_h},
                         {&cfg.notif_w, d.notif_w}, {&cfg.notif_row_h, d.notif_row_h}, {&cfg.bt_w, d.bt_w}, {&cfg.tray_w, d.tray_w},
                         {&cfg.tray_icon, d.tray_icon}, {&cfg.tray_btn_gap, d.tray_btn_gap}, {&cfg.sys_w, d.sys_w}, {&cfg.sys_label_w, d.sys_label_w},
                         {&cfg.panel_gap, d.panel_gap}, {&cfg.panel_pad, d.panel_pad}, {&cfg.panel_header_h, d.panel_header_h},
                         {&cfg.panel_btn_r, d.panel_btn_r}, {&cfg.panel_btn_gap, d.panel_btn_gap}, {&cfg.tile_h, d.tile_h}, {&cfg.tile_gap, d.tile_gap},
                         {&cfg.tile_icon_r, d.tile_icon_r}, {&cfg.tile_more_w, d.tile_more_w}, {&cfg.ov_pad, d.ov_pad}, {&cfg.ov_line_h, d.ov_line_h},
                         {&cfg.ov_gap, d.ov_gap}, {&cfg.ov_label_gap, d.ov_label_gap}, {&cfg.slider_value_w, d.slider_value_w},
                         {&cfg.slider_row_h, d.slider_row_h}, {&cfg.media_h, d.media_h}, {&cfg.panel_art, d.panel_art},
                         {&cfg.notif_card_h, d.notif_card_h}, {&cfg.notif_icon_r, d.notif_icon_r}, {&cfg.footer_h, d.footer_h},
                         {&cfg.tools_w, d.tools_w}, {&cfg.tools_row_h, d.tools_row_h}, {&cfg.tools_section_h, d.tools_section_h},
                         {&cfg.st_w, d.st_w}, {&cfg.st_name_w, d.st_name_w}, {&cfg.st_dur_w, d.st_dur_w}, {&cfg.st_chart_h, d.st_chart_h},
                         {&cfg.audio_w, d.audio_w}, {&cfg.audio_header_h, d.audio_header_h}, {&cfg.cal_cell, d.cal_cell},
                         {&cfg.cal_today_r, d.cal_today_r}, {&cfg.vol_pct_w, d.vol_pct_w}, {&cfg.app_name_w, d.app_name_w}, {&cfg.radio, d.radio},
                         {&cfg.osd_w, d.osd_w}, {&cfg.osd_h, d.osd_h}, {&cfg.osd_pad, d.osd_pad}, {&cfg.osd_gap, d.osd_gap},
                         {&cfg.app_lock_osd_w, d.app_lock_osd_w}, {&cfg.app_lock_pill_max_w, d.app_lock_pill_max_w},
                         {&cfg.app_lock_shield_w, d.app_lock_shield_w}, {&cfg.app_lock_shield_pad, d.app_lock_shield_pad},
                         {&cfg.app_lock_shield_chip, d.app_lock_shield_chip}, {&cfg.app_lock_shield_btn_h, d.app_lock_shield_btn_h},
                         {&cfg.app_lock_shield_btn_pad, d.app_lock_shield_btn_pad}, {&cfg.app_lock_shield_gap, d.app_lock_shield_gap},
                         {&cfg.icon_gap, d.icon_gap}, {&cfg.gap_artist, d.gap_artist}, {&cfg.gap_progress, d.gap_progress},
                         {&cfg.gap_times, d.gap_times}, {&cfg.art_size, d.art_size}, {&cfg.art_gap, d.art_gap},
                         {&cfg.cover_gap, d.cover_gap}, {&cfg.music_top_h, d.music_top_h}, {&cfg.music_top_gap, d.music_top_gap},
                         {&cfg.play_btn, d.play_btn}, {&cfg.toggle_w, d.toggle_w}, {&cfg.music_vol_gap, d.music_vol_gap},
                         {&cfg.music_vol_row, d.music_vol_row},
                         {&cfg.break_w, d.break_w}, {&cfg.break_h, d.break_h}, {&cfg.break_pad, d.break_pad},
                         {&cfg.break_btn_h, d.break_btn_h}, {&cfg.break_btn_pad, d.break_btn_pad},
                         {&cfg.timer_w, d.timer_w}, {&cfg.timer_big_h, d.timer_big_h}})
        grow(*v, dv);
    growd(cfg.panel_min_w, d.panel_min_w);
    growd(cfg.panel_max_w, d.panel_max_w);
}

// ── state ────────────────────────────────────────────────────────────────────
// Break reminders (theme break.*): screen time you are at counts towards the next break; never while idle or locked.
// The prompt asks (Start break / Wait), the break itself is a full-screen countdown, then "Break done".
enum BreakEvent { BREAK_NONE, BREAK_DUE, BREAK_NAG, BREAK_AUTO, BREAK_OVER, BREAK_TAKEN };
struct BreakState {
    int64_t active = 0;        // ms of screen time towards the next break
    int64_t last = 0;          // the previous step
    int64_t prompt = 0;        // > 0 while the prompt asks: when it last alerted
    int64_t end = 0;           // > 0 while the full-screen break runs: when it ends
    int64_t snooze_until = 0;  // after "Wait": the prompt comes back then
    int waits = 0;             // "Wait" pressed for this break
    int64_t done_until = 0;    // "Break done" shows until then
    int64_t away_since = 0;    // > 0 while idle: since when
    int taken = 0, skipped = 0;  // today's
    std::string day;
};
BreakState breaks;
void break_rest(BreakState& b) { b.active = b.prompt = b.end = b.snooze_until = 0; b.waits = 0; }  // a break taken: count from zero
void break_start(BreakState& b, int64_t now, int64_t len) { b.prompt = 0; b.end = now + len; }
bool break_wait(BreakState& b, int64_t now, int64_t wait, int max_waits) {  // false: no waits left
    if (b.waits >= max_waits) return false;
    b.prompt = 0;
    b.snooze_until = now + wait;
    b.waits++;
    return true;
}
void break_end_early(BreakState& b) { break_rest(b); b.skipped++; }
int64_t wall_ms() {  // the break clock: wall time, so a suspend or a stopped bar shows up as the gap it was
    timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}
void break_tick();
void break_click();
void break_hide();
enum BreakView { BV_NONE, BV_PROMPT, BV_FULL, BV_DONE };
void break_show(BreakView v);
void break_escape();
bool break_key(uint32_t key);
extern wl_surface* bsurf;
extern std::string alert_app;
extern bool alert_timer;
void draw_timer(cairo_t* cr, PangoLayout* L);
void timer_action(int a, int idx);
void timer_redraw_start();
std::string timer_text();
int64_t wall_ms();

// Stopwatch and countdown (the side panel's Timer tile, a bar item while running). Wall-clock ms, kept over restarts.
struct TimerState {
    int64_t sw_start = 0, sw_acc = 0;  // stopwatch: running since (0: paused / reset), time before that
    std::vector<int64_t> laps;         // newest first, at most cfg.timer_laps
    int lap_n = 0;                     // laps taken (numbers them)
    int64_t cd_total = 0, cd_end = 0, cd_left = 0;  // countdown: its length, end while running, time left while paused
};
TimerState tmr;
int timer_tab;  // card: 0 stopwatch, 1 countdown
int64_t sw_elapsed(const TimerState& t, int64_t now) { return t.sw_acc + (t.sw_start ? now - t.sw_start : 0); }
int64_t cd_remaining(const TimerState& t, int64_t now) { return t.cd_end ? std::max<int64_t>(0, t.cd_end - now) : t.cd_left ? t.cd_left : t.cd_total; }
bool cd_active(const TimerState& t) { return t.cd_end || t.cd_left; }
bool timer_active(const TimerState& t) { return t.sw_start || t.sw_acc || cd_active(t); }
void sw_toggle(TimerState& t, int64_t now) {
    if (t.sw_start) { t.sw_acc += now - t.sw_start; t.sw_start = 0; }
    else t.sw_start = now;
}
void sw_lap(TimerState& t, int64_t now, size_t keep) {
    if (!t.sw_start && !t.sw_acc) return;
    t.laps.insert(t.laps.begin(), sw_elapsed(t, now));
    t.lap_n++;
    if (t.laps.size() > keep) t.laps.resize(keep);
}
void sw_reset(TimerState& t) { t.sw_start = t.sw_acc = 0; t.laps.clear(); t.lap_n = 0; }
void cd_start(TimerState& t, int64_t ms, int64_t now) { t.cd_total = ms; t.cd_end = now + ms; t.cd_left = 0; }
void cd_toggle(TimerState& t, int64_t now) {
    if (t.cd_end) { t.cd_left = std::max<int64_t>(1000, t.cd_end - now); t.cd_end = 0; }
    else if (int64_t l = t.cd_left ? t.cd_left : t.cd_total; l > 0) { t.cd_end = now + l; t.cd_left = 0; }
}
void cd_add(TimerState& t, int64_t ms, int64_t now, int64_t max) {  // while running / paused: that time; else the length
    if (t.cd_end) t.cd_end = std::clamp(t.cd_end + ms, now + 1000, now + max);
    else if (t.cd_left) t.cd_left = std::clamp<int64_t>(t.cd_left + ms, 1000, max);
    else t.cd_total = std::clamp<int64_t>(t.cd_total + ms, 60000, max);
}
void cd_reset(TimerState& t) { t.cd_end = t.cd_left = 0; }
bool cd_done(TimerState& t, int64_t now) {  // ran out: stops, and the caller rings
    if (!t.cd_end || now < t.cd_end) return false;
    t.cd_end = t.cd_left = 0;
    return true;
}
std::string fmt_clock(int64_t ms, bool tenths) {  // 4:05:09, 12:34.5 or 12:34
    int64_t s = ms / 1000;
    char b[32];
    if (s >= 3600) snprintf(b, sizeof b, "%lld:%02lld:%02lld", (long long)(s / 3600), (long long)(s / 60 % 60), (long long)(s % 60));
    else if (tenths) snprintf(b, sizeof b, "%02lld:%02lld.%lld", (long long)(s / 60), (long long)(s % 60), (long long)(ms % 1000 / 100));
    else snprintf(b, sizeof b, "%02lld:%02lld", (long long)(s / 60), (long long)(s % 60));
    return b;
}

// One step of the break clock at `now` (ms). DUE: ask; NAG: ask again (unanswered for `nag`); AUTO: every wait used,
// so the break starts by itself; OVER: the full-screen break ran out; TAKEN: you were away a break's length while it
// asked or ran.
BreakEvent break_step(BreakState& b, int64_t now, bool away, int64_t every, int64_t len, int64_t nag, int max_waits) {
    int64_t dt = b.last ? std::max<int64_t>(0, now - b.last) : 0;
    b.last = now;
    if (dt > cfg.break_max_step_ms) {  // suspended, shut down or no bar meanwhile: you were away that long
        if (dt >= len) {
            bool asked = b.prompt || b.end;
            break_rest(b);
            if (asked) b.taken++;
            return asked ? BREAK_TAKEN : BREAK_NONE;
        }
        dt = 0;
    }
    if (b.end) {  // runs on its own, away or not
        if (now < b.end) return BREAK_NONE;
        break_rest(b);
        b.taken++;
        return BREAK_OVER;
    }
    if (b.prompt) {
        if (away || now - b.prompt < nag) return BREAK_NONE;
        b.prompt = now;
        return BREAK_NAG;
    }
    if (away) return BREAK_NONE;
    b.active += dt;
    if (now < b.snooze_until || b.active < every) return BREAK_NONE;
    b.snooze_until = 0;
    if (b.waits > 0 && b.waits >= max_waits) { break_start(b, now, len); return BREAK_AUTO; }
    b.prompt = now;
    return BREAK_DUE;
}

struct Ws {
    uint64_t id; int idx; bool active, focused, occupied; std::string output;
    bool operator==(const Ws&) const = default;
};
struct Music {
    std::string status, title, artist, album, trackid, art_url;
    int64_t len = 0, pos = 0;  // microseconds
    bool operator==(const Music&) const = default;
};
// The now-playing popup's extras, read only while it is open: shuffle and loop (-1: the player has none; loop 1 playlist,
// 2 track) and playerctld's players, the active one first.
struct MusicMore {
    int shuffle = -1, loop = -1;
    std::vector<std::string> players;
    bool operator==(const MusicMore&) const = default;
} mmore;
int64_t pos_at;                                       // mono ms when mus.pos was read: the progress counts on from there
int64_t track_t0, art_t0, pp_t0, hover_t0, press_t0;  // a track change, a late cover, play / pause, the seek hover, a click
int track_dir = 1, track_anim_dir = 1;                // the next skip's side (set by a click), the running change's
int press_act = -1;
bool seek_hover;
double seek_band_y0, seek_band_y1;
bool music_top();
int music_app();
struct Ap {
    std::string path, ssid; int strength; bool secure, active, saved = false; std::string conn;
    bool operator==(const Ap&) const = default;
};
std::vector<Ws> workspaces;
Music mus;
std::vector<Ap> aps;
struct Past { uint32_t id; std::string app, summary, body; int64_t time; };
std::vector<Past> notif_hist;
int notif_count = 0;
bool dnd_on = false;
std::string power, net_type, net_name, speed, data_day, data_month, clock_text;
int vol = -1, bat = -1, bri = -1;
bool muted = false, charging = false, wifi_on = false, ac = false;
bool game = false;  // game mode (Mod+Shift+G)
void game_toggle();
bool dirty = true;

template <class T> void set(T& a, const T& b) { if (a != b) { a = b; dirty = true; } }

// ── wayland ──────────────────────────────────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
zwlr_layer_shell_v1* lsh;
xdg_wm_base* wm;
wl_seat* seat;
wl_pointer* ptr;
double S = 1;  // ui scale from the theme (bar, popups, OSD)
bool hidden, pending_draw;

struct Hit { int x0, x1; int act; uint64_t arg; };
// One bar per screen, each with its own hot corner (top right) and left-edge strip.
struct Bar {
    OutputInfo info;
    wl_surface* surf = nullptr;
    zwlr_layer_surface_v1* lsurf = nullptr;
    int W = 0, H = 0;    // logical size (pixels / S)
    int BW = 0, BH = 0;  // buffer in pixels
    bool configured = false;
    Buf bufs[2];
    Scale scale;         // its screen's scale (hidpi.hpp): SW x SH is its logical size, BW x BH its buffer
    int SW = 0, SH = 0;
    std::vector<Hit> hits;
    wl_surface *csurf = nullptr, *esurf = nullptr;  // hot corner, left edge
    zwlr_layer_surface_v1 *clsurf = nullptr, *elsurf = nullptr;
    Buf cbufs[2], ebufs[2];
};
std::list<Bar> bars;  // a list: listeners keep pointers into it
Bar* popup_bar;       // the bar the open popup hangs off
Bar* panel_bar;       // the screen the side panel is on
// Each surface's screen scale (hidpi.hpp) and logical size; its buffer (…BW x …BH) is that size times the scale.
Scale psc, nsc, tsc, osc, vsc, bksc;  // popup, side panel, tools, OSD, game overlay, break
int PSW, PSH, NSW, NSH, TSW, TSH, OSW, OSH, VSW, VSH, BKSW, BKSH;

Bar* bar_of(wl_surface* s) {
    for (auto& b : bars) if (s && b.surf == s) return &b;
    return nullptr;
}

// Is o's left (dir -1) or right (dir 1) side the end of the desktop? The hot corner and the left-edge strip only go
// there: on a side shared with another screen the pointer would cross them on its way over.
// shortcut: rotated screens count with their unrotated size
bool desk_edge(const OutputInfo& o, int dir) {
    int ow = o.w / o.scale, oh = o.h / o.scale;
    for (auto& b : bars) {
        const OutputInfo& p = b.info;
        if (&p == &o || p.w <= 0) continue;
        int pw = p.w / p.scale, ph = p.h / p.scale;
        bool touches = dir < 0 ? p.x + pw == o.x : p.x == o.x + ow;
        if (touches && p.y < o.y + oh && o.y < p.y + ph) return false;
    }
    return true;
}
Style style = FIXED;

enum Pop { P_NONE, P_MUSIC, P_WIFI, P_NOTIF, P_BT, P_AUDIO, P_CAL, P_SYS, P_TIME, P_DISK, P_TRAY, P_TIMER };
wl_surface* psurf;
xdg_surface* pxs;
xdg_popup* ppop;
Pop pop = P_NONE;
int PW, PH;    // popup, logical
int PBW, PBH;  // popup buffer in pixels
double PS = 1;  // popup scale: S, less when the popup would not fit the screen below the bar
bool pconfigured, pdirty;
// game overlay surface
wl_surface* vsurf;
zwlr_layer_surface_v1* vlsurf;
int VBW, VBH;
bool ov_on, vconfigured, vdirty;
zwlr_screencopy_manager_v1* scm;

// side panel (hot corner top right, Mod+Shift+C) and its hot-corner surface
wl_surface* nsurf;
zwlr_layer_surface_v1* nlsurf;
int NW, NH, NBW, NBH;          // panel logical / pixels
bool nconfigured, ndirty, panel_open;
bool popup_from_panel;         // the open popup hangs off the panel (Wi-Fi / Bluetooth lists)
double panel_anchor_y0, panel_anchor_y1;
void panel_close_later();

pa_mainloop* ml;
pa_mainloop_api* api;

Buf pbufs[2], obufs[2], nbufs[2], vbufs[2];

enum Osd { OSD_VOL, OSD_BRI, OSD_BAT, OSD_GAME, OSD_MEM, OSD_LOCK };
void show_osd(Osd kind);

void bt_scan(bool on);
void close_popup() {
    if (pop == P_BT) bt_scan(false);
    if (popup_from_panel) { popup_from_panel = false; panel_close_later(); }  // pointer may be outside the panel now
    if (ppop) xdg_popup_destroy(ppop);
    if (pxs) xdg_surface_destroy(pxs);
    scale_detach(psc);
    if (psurf) wl_surface_destroy(psurf);
    ppop = nullptr; pxs = nullptr; psurf = nullptr;
    popup_bar = nullptr;
    pconfigured = false;
    for (auto& b : pbufs) buf_free(b);
    if (pop != P_NONE) { pop = P_NONE; dirty = true; }
}

void bar_destroy(Bar& b) {
    if (popup_bar == &b) close_popup();
    if (b.lsurf) zwlr_layer_surface_v1_destroy(b.lsurf);
    scale_detach(b.scale);
    if (b.surf) wl_surface_destroy(b.surf);
    b.lsurf = nullptr; b.surf = nullptr; b.configured = false;
    for (auto& f : b.bufs) buf_free(f);
    b.hits.clear();
}

void destroy_surface() { for (auto& b : bars) bar_destroy(b); }

const zwlr_layer_surface_v1_listener lsurf_lis = {
    .configure = [](void* d, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        auto* b = static_cast<Bar*>(d);
        b->SW = w; b->SH = h; b->BW = b->scale.px(w); b->BH = b->scale.px(h);
        b->W = int(w / S); b->H = int(h / S); b->configured = true; dirty = true;
        if (style == FIXED) {  // opaque hint lets the compositor skip blending
            wl_region* r = wl_compositor_create_region(comp);
            wl_region_add(r, 0, 0, b->SW, b->SH);
            wl_surface_set_opaque_region(b->surf, r);
            wl_region_destroy(r);
        }
    },
    .closed = [](void* d, zwlr_layer_surface_v1*) { bar_destroy(*static_cast<Bar*>(d)); },
};

void bar_create(Bar& b) {  // shortcut: scale 1 (HiDPI screens get the bar at their logical size)
    if (b.surf || !lsh) return;
    b.surf = wl_compositor_create_surface(comp);
    b.lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, b.surf, b.info.out, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "nbar");
    zwlr_layer_surface_v1_set_anchor(b.lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    int h = int(cfg.bar_h[style] * S), top = int(cfg.bar_top[style] * S), side = int(cfg.bar_side[style] * S);
    zwlr_layer_surface_v1_set_size(b.lsurf, 0, h);
    zwlr_layer_surface_v1_set_margin(b.lsurf, top, side, 0, side);
    zwlr_layer_surface_v1_set_exclusive_zone(b.lsurf, h);
    zwlr_layer_surface_v1_add_listener(b.lsurf, &lsurf_lis, &b);
    scale_attach(b.scale, b.surf, [](Scale& x) { auto* b = static_cast<Bar*>(x.data); b->BW = x.px(b->SW); b->BH = x.px(b->SH); dirty = true; }, &b);
    wl_surface_commit(b.surf);
}

void create_surface() { for (auto& b : bars) bar_create(b); }

// ── small helpers ────────────────────────────────────────────────────────────
std::string read_line(const std::string& path) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    char b[256];
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0) return {};
    std::string s(b, n);
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}


std::string col(uint32_t c, const std::string& s) {
    char b[8];
    snprintf(b, sizeof b, "#%06x", c);
    return std::string("<span foreground=\"") + b + "\">" + s + "</span>";
}

void spawn(const char* prog, const char* arg = nullptr, const char* arg2 = nullptr) {
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    sigset_t none, def;
    sigemptyset(&none);
    sigemptyset(&def);
    sigaddset(&def, SIGCHLD);  // we ignore SIGCHLD to auto-reap; the child must not inherit that
    posix_spawnattr_setsigmask(&a, &none);
    posix_spawnattr_setsigdefault(&a, &def);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSID);
    char* argv[] = {const_cast<char*>(prog), const_cast<char*>(arg), const_cast<char*>(arg2), nullptr};
    pid_t pid;
    if (posix_spawnp(&pid, prog, nullptr, &a, argv, environ) != 0) fprintf(stderr, "nbar: cannot run %s\n", prog);
    posix_spawnattr_destroy(&a);
}

// Formats match the old DARK_NIRI tracker (net_tracker.rs / sysinfo.sh).
std::string fmt_bytes(uint64_t b) {
    char s[32];
    double f = b;
    if (f >= 1099511627776.0) snprintf(s, sizeof s, "%.2f TB", f / 1099511627776.0);  // SSD lifetime totals
    else if (f >= 1073741824.0) snprintf(s, sizeof s, "%.3f GB", f / 1073741824.0);
    else if (f >= 1048576.0) snprintf(s, sizeof s, "%.1f MB", f / 1048576.0);
    else if (f >= 1024.0) snprintf(s, sizeof s, "%.0f KB", f / 1024.0);
    else snprintf(s, sizeof s, "%llu B", (unsigned long long)b);
    return s;
}

std::string fmt_speed(uint64_t b) {
    char s[32];
    if (b >= 1048576) snprintf(s, sizeof s, "%.1f MB/s", b / 1048576.0);
    else if (b >= 1024) snprintf(s, sizeof s, "%.0f KB/s", b / 1024.0);
    else snprintf(s, sizeof s, "%llu B/s", (unsigned long long)b);
    return s;
}

// Compact byte count for a narrow bar: 512B, 2K, 3.1M, 1.50G
std::string fmt_short(uint64_t b) {
    char s[16];
    double f = b;
    if (f >= 1073741824.0) snprintf(s, sizeof s, "%.2fG", f / 1073741824.0);
    else if (f >= 1048576.0) snprintf(s, sizeof s, "%.1fM", f / 1048576.0);
    else if (f >= 1024.0) snprintf(s, sizeof s, "%.0fK", f / 1024.0);
    else snprintf(s, sizeof s, "%lluB", (unsigned long long)b);
    return s;
}

std::string first_word(const std::string& s) { return s.substr(0, s.find(' ')); }  // the icon of "icon label"

std::string fmt_time(int64_t us) {
    char s[16];
    int64_t t = std::max<int64_t>(us, 0) / 1000000;
    snprintf(s, sizeof s, "%lld:%02lld", (long long)(t / 60), (long long)(t % 60));
    return s;
}

// ── network usage (same file + logic as DARK_NIRI net_tracker, so totals carry over) ──
struct Usage {
    std::string boot_id, date, month;
    uint64_t day = 0, mon = 0;
    std::map<std::string, uint64_t> ifaces;
} usage;
const std::string usage_dir = data_home() + "/" + cfg.usage_dir;
const std::string usage_path = usage_dir + "/network_usage.json";

uint64_t apply_usage(Usage& u, const std::map<std::string, uint64_t>& totals,
                     const std::string& boot, const std::string& date, const std::string& month) {
    bool new_boot = u.boot_id != boot;
    if (u.date != date) { u.day = 0; u.date = date; }
    if (u.month != month) { u.mon = 0; u.month = month; }
    uint64_t d = 0;
    for (auto& [name, t] : totals) {
        auto it = u.ifaces.find(name);
        if (it == u.ifaces.end()) { u.ifaces[name] = t; continue; }  // new iface: baseline only
        d += new_boot ? t : (t >= it->second ? t - it->second : t);  // reboot / counter reset
        it->second = t;
    }
    u.boot_id = boot;
    u.day += d;
    u.mon += d;
    return d;
}

void load_usage() {
    std::ifstream f(usage_path);
    json j = json::parse(f, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;
    try {
        usage.boot_id = j.value("boot_id", "");
        usage.date = j.value("date", "");
        usage.month = j.value("month", "");
        usage.day = j.value("day_bytes", uint64_t(0));
        usage.mon = j.value("month_bytes", uint64_t(0));
        if (j.contains("ifaces") && j["ifaces"].is_object())
            for (auto& [k, v] : j["ifaces"].items()) usage.ifaces[k] = v.get<uint64_t>();
    } catch (const json::exception& e) {
        fprintf(stderr, "nbar: bad %s: %s\n", usage_path.c_str(), e.what());
    }
}

void save_usage() {
    json j = {{"boot_id", usage.boot_id}, {"date", usage.date}, {"month", usage.month},
              {"day_bytes", usage.day}, {"month_bytes", usage.mon}, {"ifaces", usage.ifaces}};
    std::error_code ec;
    fs::create_directories(usage_dir, ec);
    std::string tmp = usage_path + ".tmp";
    {
        std::ofstream o(tmp);
        o << j.dump(2);
        if (!o) return;
    }
    rename(tmp.c_str(), usage_path.c_str());
}

bool is_physical(const fs::path& p) {
    std::string n = p.filename();
    for (auto pre : {"lo", "docker", "veth", "virbr", "br-", "tun", "wg", "tailscale", "dummy", "zt"})
        if (n.starts_with(pre)) return false;
    if (fs::exists(p / "device")) return true;
    for (auto pre : {"wlan", "wlp", "enp", "eth", "eno", "usb", "enx", "wwan", "wwp"})
        if (n.starts_with(pre)) return true;
    return false;
}

uint64_t prev_rx, prev_tx, rate_rx, rate_tx;  // last speed in bytes/s, for the compact text
double prev_t;
int ticks;

void tick_net() {
    std::map<std::string, uint64_t> totals;
    uint64_t rx = 0, tx = 0;
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/sys/class/net", ec)) {
        if (!is_physical(e.path())) continue;
        uint64_t r = strtoull(read_line(e.path() / "statistics/rx_bytes").c_str(), nullptr, 10);
        uint64_t t = strtoull(read_line(e.path() / "statistics/tx_bytes").c_str(), nullptr, 10);
        totals[e.path().filename()] = r + t;
        rx += r; tx += t;
    }
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    double now = ts.tv_sec + ts.tv_nsec / 1e9, dt = now - prev_t;
    if (prev_t > 0 && dt > 0.05) {
        uint64_t dr = rx >= prev_rx ? rx - prev_rx : 0, dtx = tx >= prev_tx ? tx - prev_tx : 0;
        rate_rx = dr / dt;
        rate_tx = dtx / dt;
        set(speed, col(pal.muted, txt.down) + " " + fmt_speed(dr / dt) + "  " + col(pal.muted, txt.up) + " " + fmt_speed(dtx / dt));
    }
    prev_rx = rx; prev_tx = tx; prev_t = now;

    time_t t = time(nullptr);
    char date[16], month[8];
    strftime(date, sizeof date, "%Y-%m-%d", localtime(&t));
    strftime(month, sizeof month, "%Y-%m", localtime(&t));
    apply_usage(usage, totals, read_line("/proc/sys/kernel/random/boot_id"), date, month);
    set(data_day, fmt_bytes(usage.day));
    set(data_month, fmt_bytes(usage.mon));
    // Baselines are saved with the totals, so a crash between saves loses nothing.
    if (++ticks % 60 == 0) save_usage();
}

// ── battery, backlight, clock ────────────────────────────────────────────────
std::string bat_dir, bl_dir, bl_name;
std::string kbd_dir, kbd_name;  // keyboard backlight, empty = none
int kbd_max, kbd_level;
pid_t rec_pid;
std::string rec_text;  // "mm:ss" while nshot records, empty otherwise
std::string copy_text;  // "45%" while ncopy transfers, empty otherwise
int bl_max;

// Highest warning reached at `pct`: index into cfg.bat_warn, -1 = none yet.
int bat_level(int pct) {
    int l = -1;
    for (size_t i = 0; i < cfg.bat_warn.size(); i++) if (pct <= cfg.bat_warn[i]) l = int(i);
    return l;
}

int bat_warned = -1;  // per discharge: each level warns once; plugging in resets
bool bat_alarm, bat_slept;
void show_osd(Osd kind);
void hide_osd();
void bat_notify(int pct);
void bat_suspend_now();

void check_battery() {
    if (bat < 0) return;
    if (charging) {
        if (bat_alarm) hide_osd();
        bat_warned = -1;
        bat_alarm = bat_slept = false;
        return;
    }
    if (bat_alarm && !theme.bat_warnings) { bat_alarm = false; hide_osd(); }  // switched off in Settings
    int l = bat_level(bat);
    if (l > bat_warned) {
        bat_warned = l;
        if (theme.bat_warnings) bat_notify(bat);
        if (theme.bat_warnings && l == int(cfg.bat_warn.size()) - 1) { bat_alarm = true; show_osd(OSD_BAT); }
    }
    static int shown = -1;
    if (bat_alarm && bat != shown) { shown = bat; show_osd(OSD_BAT); }  // keep its percentage current
    if (theme.bat_suspend > 0 && bat <= theme.bat_suspend && !bat_slept) { bat_slept = true; bat_suspend_now(); }
}

// ── screen time: the focused app per day, from niri's window events ─────────
std::map<uint64_t, std::string> win_app;  // window id -> app id
std::map<uint64_t, uint64_t> win_ws;      // window id -> workspace id
std::map<uint64_t, int> win_pid;          // window id -> pid (battery saver: apps with a window are never paused)
uint64_t focused_win = 0, focused_ws = 0; // currently focused window / workspace id (0 = none)
std::string focused_app_id;               // raw app_id of focused_win
void saver_apps();

struct AppLock {
    bool active = false;
    std::string app_id;              // locked app_id (empty = match strictly by win_id)
    uint64_t win_id = 0;             // primary locked window id (0 = closed, shield active)
    uint64_t ws_id = 0;
    std::set<uint64_t> allowed_wins; // primary window + child dialogs opened while locked
} app_lock;
enum LockStep { LOCK_ALLOW, LOCK_SNAP, LOCK_SHIELD };
std::string app_lock_text;
bool app_lock_osd_on = false;
int64_t app_lock_osd_at = 0;

uint64_t find_pinned_win(const AppLock& st, const std::map<uint64_t, std::string>& windows) {
    return st.win_id && windows.count(st.win_id) ? st.win_id : 0;
}

LockStep app_lock_on_focus(AppLock& st, bool has_focus, uint64_t id, uint64_t ws_id,
                           const std::map<uint64_t, std::string>& windows, uint64_t& snap_id) {
    if (!st.active) return LOCK_ALLOW;
    if (has_focus && st.win_id && (id == st.win_id || st.allowed_wins.count(id))) {
        if (id == st.win_id && ws_id) st.ws_id = ws_id;
        return LOCK_ALLOW;
    }
    snap_id = find_pinned_win(st, windows);
    if (snap_id) return LOCK_SNAP;
    st.win_id = 0;
    return LOCK_SHIELD;  // keep locked even if the app has no open window left
}

bool app_lock_on_close(AppLock& st, uint64_t closed_id) {
    if (!st.active) return false;
    st.allowed_wins.erase(closed_id);
    if (closed_id != st.win_id) return false;  // child dialog closed; primary window stays alive
    st.win_id = 0;
    return true;  // primary window closed: stay locked and raise the lock shield
}

std::string strip_kdl_comment(const std::string& line) {
    bool q = false;
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] == '"' && (i == 0 || line[i - 1] != '\\')) q = !q;
        else if (!q && line[i] == '/' && i + 1 < line.size() && line[i + 1] == '/') return line.substr(0, i);
    }
    return line;
}

int count_kdl_braces(const std::string& s) {
    bool q = false;
    int d = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '"' && (i == 0 || s[i - 1] != '\\')) q = !q;
        else if (!q && s[i] == '{') d++;
        else if (!q && s[i] == '}') d--;
    }
    return d;
}

// Generates a niri config include that disables recent-windows (Alt+Tab) and overrides navigation/spawn binds
// from config.kdl while app lock is active. Keeps unlock, screen lock, close/fullscreen, and media/volume/brightness.
std::string build_niri_lock_kdl(const std::string& config_kdl) {
    std::ostringstream out;
    out << "// Generated by nbar while app lock is active; removed on unlock.\n"
        << "recent-windows {\n    off\n}\n"
        << "binds {\n";
    std::istringstream in(config_kdl);
    int depth = 0;
    bool in_binds = false;
    for (std::string raw; std::getline(in, raw);) {
        std::string s = strip_kdl_comment(raw);
        size_t a = s.find_first_not_of(" \t\r");
        if (a == std::string::npos) continue;
        s = s.substr(a);
        if (!in_binds) {
            if (depth == 0 && (s.rfind("binds ", 0) == 0 || s.rfind("binds{", 0) == 0) && s.find('{') != std::string::npos)
                in_binds = true;
            depth += count_kdl_braces(s);
            continue;
        }
        int prev_depth = depth;
        depth += count_kdl_braces(s);
        if (depth <= 0) { in_binds = false; continue; }
        if (prev_depth != 1 || s.find('{') == std::string::npos) continue;
        size_t sp = s.find_first_of(" \t{");
        std::string key = s.substr(0, sp);
        bool keep = key == "Mod+K" || key == "Mod+Alt+L" || key == "Mod+F" ||
                    key == "Mod+Shift+E" || key == "Mod+Escape" ||
                    s.find("wpctl") != std::string::npos || s.find("playerctl") != std::string::npos ||
                    s.find("brightnessctl") != std::string::npos;
        if (!keep)
            out << "    " << key << " hotkey-overlay-title=null { spawn \"pkill\" \"--signal\" \"SIGRTMIN+7\" \"-x\" \"nbar\"; }\n";
    }
    out << "}\n";
    return out.str();
}

std::string niri_lock_path() { return config_home() + "/niri/niri-dots-lock.kdl"; }
std::string niri_config_path() { return config_home() + "/niri/config.kdl"; }

void sync_niri_lock(bool on) {
    std::string p = niri_lock_path();
    std::error_code ec;
    if (!on) {
        if (fs::exists(p, ec)) { fs::remove(p, ec); niri_reload(); }
        return;
    }
    std::ifstream cfg_in(niri_config_path());
    std::string cfg_txt((std::istreambuf_iterator<char>(cfg_in)), {});
    std::string content = build_niri_lock_kdl(cfg_txt);
    fs::create_directories(fs::path(p).parent_path(), ec);
    std::string tmp = p + ".tmp";
    {
        std::ofstream o(tmp);
        o << content;
        if (!o) return;
    }
    if (std::rename(tmp.c_str(), p.c_str()) == 0) niri_reload();
}
std::string st_app, st_day, st_total_text;  // app being counted (empty: none), date of st_today, bar text
int64_t st_since;                           // monotonic ms the current stretch began: suspend never counts
bool st_idle, st_changed;
std::map<std::string, int64_t> st_today;    // app -> ms today
std::vector<std::pair<std::string, int64_t>> st_top;  // popup: the selected day's top apps
int64_t st_week[7];                         // popup: ms per day, oldest first, today last
std::map<std::string, int64_t> st_days[7];  // popup: each day's apps (6 = today, live)
int st_sel = 6;                             // popup: the day being shown
WbWeek st_wk;                               // popup: the 7 days added up
int st_ticks;

int64_t st_now() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
std::string fmt_dur(int64_t ms) { return wb_dur(ms, txt.dur_hm, txt.dur_m); }

std::string app_label(const std::string& id) {  // com.mojang.minecraft -> Minecraft
    size_t dot = id.rfind('.');
    std::string n = dot == std::string::npos || dot + 1 == id.size() ? id : id.substr(dot + 1);
    if (n.empty()) return txt.st_unknown;
    n[0] = char(toupper(n[0]));
    return n;
}

void st_save() {
    if (!st_changed || st_day.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(wb_dir(), ec);
    std::string p = wb_dir() + "/" + st_day, tmp = p + ".tmp";
    {
        std::ofstream o(tmp);
        for (auto& [a, ms] : st_today) o << ms << " " << a << "\n";
    }
    std::filesystem::rename(tmp, p, ec);
    st_changed = false;
}

void st_flush(int64_t until) {  // book the running stretch up to `until`
    if (!st_app.empty() && !st_idle && until > st_since) {
        st_today[st_app] += until - st_since;
        st_changed = true;
    }
    st_since = std::max(st_since, until);
}

void st_focus(const std::string& app_id, bool any) {  // any = false: nothing focused
    st_flush(st_now());
    st_app = any ? app_label(app_id) : "";
}

void st_popup_data() {
    st_days[6] = st_today;
    st_top = wb_top(st_days[st_sel], cfg.st_rows);
    for (int d = 0; d < 7; d++) st_week[d] = wb_total(st_days[d]);
    st_wk = wb_week({st_days, st_days + 7});
    dirty = true;
}

void wb_weekly_report();

void st_tick() {
    std::string d = wb_date(0);
    st_flush(st_now());
    if (d != st_day) {  // start, or midnight: the old day is saved, a new one begins
        st_save();
        wb_weekly_report();
        st_today = wb_load(d);
        st_day = d;
    }
    if (++st_ticks % cfg.st_save_s == 0) st_save();
    int64_t total = 0;
    for (auto& [a, ms] : st_today) total += ms;
    set(st_total_text, fmt_dur(total));
    if (pop == P_TIME) st_popup_data();
}

const ext_idle_notification_v1_listener st_idle_lis = {
    .idled = [](void*, ext_idle_notification_v1*) {
        int64_t now = st_now();
        breaks.away_since = now - cfg.st_idle_s * 1000LL;
        breaks.active = std::max<int64_t>(0, breaks.active - cfg.st_idle_s * 1000LL);  // the idle wait wasn't screen time
        st_flush(now - cfg.st_idle_s * 1000LL);  // those idle seconds weren't use
        st_idle = true;
        st_since = now;
    },
    .resumed = [](void*, ext_idle_notification_v1*) {
        st_idle = false;
        st_since = st_now();
        if (breaks.away_since && !breaks.end && st_since - breaks.away_since >= theme.break_len * 1000LL) {  // you took one
            if (breaks.prompt) breaks.taken++;
            break_rest(breaks);
        }
        breaks.away_since = 0;
    },
};
ext_idle_notifier_v1* idle_notifier;

// ── system monitor (/proc, /sys) ─────────────────────────────────────────────
int cpu_pct = -1, mem_pct = -1, gpu_pct = -1;
std::string gpu_busy_file, uptime_text;  // gpu: the first card reporting gpu_busy_percent (AMD); NVIDIA is left asleep
uint64_t mem_used_kb, mem_total_kb, cpu_prev_total, cpu_prev_idle, cpu_delta;  // cpu_delta: jiffies of all CPUs per tick
struct Proc {
    std::string name;
    double cpu;      // % of the whole machine
    uint64_t rss_kb;
    bool operator==(const Proc&) const = default;
};
std::vector<Proc> procs;
std::map<int, uint64_t> proc_prev;  // pid -> cpu ticks at the last read
std::vector<std::pair<std::string, int>> temps;

// One /proc/<pid>/stat line; the name may hold spaces and ')'.
bool parse_stat(const std::string& line, std::string& name, uint64_t& ticks, uint64_t& rss_pages) {
    size_t l = line.find('('), r = line.rfind(')');
    if (l == std::string::npos || r == std::string::npos || r < l) return false;
    name = line.substr(l + 1, r - l - 1);
    std::istringstream f(line.substr(r + 1));
    std::vector<std::string> t;  // t[0] is field 3 (state)
    for (std::string x; t.size() < 22 && f >> x;) t.push_back(x);
    if (t.size() < 22) return false;
    ticks = strtoull(t[11].c_str(), nullptr, 10) + strtoull(t[12].c_str(), nullptr, 10);  // utime + stime
    rss_pages = strtoull(t[21].c_str(), nullptr, 10);
    return true;
}

void read_procs() {
    std::vector<Proc> v;
    std::map<int, uint64_t> now;
    uint64_t page_kb = sysconf(_SC_PAGESIZE) / 1024;
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator("/proc", ec)) {
        int pid = atoi(e.path().filename().c_str());
        std::string name;
        uint64_t ticks, rss;
        if (pid <= 0 || !parse_stat(read_line(e.path() / "stat"), name, ticks, rss)) continue;
        now[pid] = ticks;
        auto it = proc_prev.find(pid);
        double c = it != proc_prev.end() && cpu_delta && ticks >= it->second ? 100.0 * (ticks - it->second) / cpu_delta : 0;
        v.push_back({name, c, rss * page_kb});
    }
    proc_prev.swap(now);
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.cpu != b.cpu ? a.cpu > b.cpu : a.rss_kb > b.rss_kb; });
    if (v.size() > size_t(cfg.sys_procs)) v.resize(cfg.sys_procs);
    set(procs, v);
}

void read_temps() {
    std::vector<std::pair<std::string, int>> v;
    std::error_code ec;
    for (auto& [chip, label] : cfg.temp_sensors) {
        bool have = false;
        for (auto& t : v) have = have || t.first == label;
        if (have) continue;
        for (auto& e : std::filesystem::directory_iterator("/sys/class/hwmon", ec))
            if (read_line(e.path() / "name") == chip) {
                std::string t = read_line(e.path() / "temp1_input");
                if (!t.empty()) v.push_back({label, atoi(t.c_str()) / 1000});
                break;
            }
    }
    set(temps, v);
}

void tick_sys() {
    std::ifstream st("/proc/stat");
    std::string name;
    uint64_t f[8] = {}, total = 0;
    st >> name;
    for (auto& x : f) { st >> x; total += x; }
    uint64_t idle = f[3] + f[4];  // idle + iowait
    if (cpu_prev_total && total > cpu_prev_total) {
        cpu_delta = total - cpu_prev_total;
        set(cpu_pct, int(std::lround(100.0 * (cpu_delta - (idle - cpu_prev_idle)) / cpu_delta)));
    }
    cpu_prev_total = total;
    cpu_prev_idle = idle;
    std::ifstream mi("/proc/meminfo");
    uint64_t avail = 0;
    for (std::string k; mi >> k;) {
        uint64_t n;
        mi >> n;
        mi.ignore(64, '\n');
        if (k == "MemTotal:") mem_total_kb = n;
        else if (k == "MemAvailable:") { avail = n; break; }
    }
    if (mem_total_kb) {
        set(mem_used_kb, mem_total_kb - std::min(avail, mem_total_kb));
        set(mem_pct, int(std::lround(100.0 * mem_used_kb / mem_total_kb)));
    }
    if (gpu_busy_file.empty()) {
        std::error_code ec;
        for (auto& e : fs::directory_iterator("/sys/class/drm", ec))
            if (fs::exists(e.path() / "device/gpu_busy_percent")) { gpu_busy_file = e.path() / "device/gpu_busy_percent"; break; }
        if (gpu_busy_file.empty()) gpu_busy_file = "-";
    }
    if (gpu_busy_file != "-") set(gpu_pct, atoi(read_line(gpu_busy_file).c_str()));
    set(uptime_text, fmt_dur(int64_t(atof(read_line("/proc/uptime").c_str()) * 1000)));
    if (pop == P_SYS) { read_procs(); read_temps(); }
}

void session_track();

// ── disk activity for the side panel: counted once at login, then read only while the panel is open ──
int64_t mono_ms();
void popup_resize();
int64_t osd_t0, break_t0;  // when the OSD / the alert surface appeared
struct DiskIO { uint64_t rd = 0, wr = 0; };  // bytes since boot, all physical disks
std::vector<std::string> disks;              // physical block devices (they have a device/ link; loop, zram, dm don't)
DiskIO disk_prev;                             // at the last read
int64_t disk_prev_ms;
std::string disk_rd_now, disk_wr_now, disk_rd_total, disk_wr_total;
struct Mount { std::string where, text; double used; bool operator==(const Mount&) const = default; };
std::vector<Mount> mounts;  // real partitions (source under /dev), like df without the virtual ones

DiskIO disk_counters() {
    if (disks.empty()) {
        std::error_code ec;
        for (auto& e : fs::directory_iterator("/sys/block", ec))
            if (fs::exists(e.path() / "device")) disks.push_back(e.path().filename());
    }
    DiskIO d;
    std::ifstream f("/proc/diskstats");
    for (std::string line; std::getline(f, line);) {
        std::istringstream l(line);
        std::string major, minor, name;
        uint64_t v[7] = {};
        l >> major >> minor >> name;
        for (auto& x : v) l >> x;  // reads, merged, sectors read, ms, writes, merged, sectors written
        if (std::find(disks.begin(), disks.end(), name) != disks.end()) { d.rd += v[2] * 512; d.wr += v[6] * 512; }
    }
    return d;
}

void tick_disk() {
    DiskIO now = disk_counters();
    int64_t t = mono_ms();
    if (disk_prev_ms && t > disk_prev_ms && now.rd >= disk_prev.rd && now.wr >= disk_prev.wr) {  // a disk gone: counters drop, skip once
        double s = (t - disk_prev_ms) / 1000.0;
        set(disk_rd_now, fmt_speed(uint64_t((now.rd - disk_prev.rd) / s)));
        set(disk_wr_now, fmt_speed(uint64_t((now.wr - disk_prev.wr) / s)));
    }
    set(disk_rd_total, fmt_bytes(now.rd));  // the kernel counts since boot, as DARK_NIRI's monitor shows
    set(disk_wr_total, fmt_bytes(now.wr));
    std::vector<Mount> ms;
    std::set<std::string> seen;
    std::ifstream mf("/proc/mounts");
    for (std::string line; std::getline(mf, line) && int(ms.size()) < cfg.disk_mounts;) {
        std::istringstream l(line);
        std::string src, where;
        l >> src >> where;
        struct statvfs v;
        if (src.rfind("/dev/", 0) != 0 || !seen.insert(src).second || statvfs(where.c_str(), &v) != 0 || v.f_blocks == 0) continue;
        double total = double(v.f_blocks) * v.f_frsize, avail = double(v.f_bavail) * v.f_frsize;
        char b[64];
        snprintf(b, sizeof b, txt.d_mount_fmt.c_str(), (total - avail) / 1073741824.0, total / 1073741824.0);  // GiB, as df shows
        ms.push_back({where, b, (total - avail) / total});
    }
    if (ms != mounts) { mounts = ms; popup_resize(); }
    disk_prev = now;
    disk_prev_ms = t;
}

// Drive health from udisks2 (NVMe SMART, no root needed): at start, when the Disk popup opens, and hourly.
// shortcut: NVMe drives only (udisks2's NVMe.Controller); SATA SSDs (its Drive.Ata) would need their own attribute names.
struct Ssd {
    std::string model;
    int used = 0, spare = 100, spare_min = 0, temp = 0, temp_warn = 0;  // %, °C (0: unknown)
    uint64_t written = 0, read = 0, hours = 0, unsafe = 0, media_errors = 0;
    std::vector<std::string> critical;  // the drive's own warnings
};
std::vector<Ssd> ssds;
int64_t wall_ms();
int64_t ssd_read_at;  // wall ms

std::vector<std::string> ssd_problems(const Ssd& s) {  // empty: healthy
    std::vector<std::string> p = s.critical;
    char b[64];
    if (s.used >= cfg.ssd_wear_warn) { snprintf(b, sizeof b, txt.d_worn_fmt.c_str(), s.used); p.push_back(b); }
    if (s.spare <= s.spare_min) p.push_back(txt.d_spare_low);
    if (s.media_errors) { snprintf(b, sizeof b, txt.d_errors_fmt.c_str(), (unsigned long long)s.media_errors); p.push_back(b); }
    return p;
}

extern std::unique_ptr<sdbus::IConnection> ybus;
int64_t as_int(const sdbus::Variant& v);
void ssd_read() {
    ssd_read_at = wall_ms();
    if (!ybus) return;
    constexpr const char* UD = "org.freedesktop.UDisks2", *NVME = "org.freedesktop.UDisks2.NVMe.Controller";
    std::vector<Ssd> out;
    try {
        auto om = sdbus::createProxy(*ybus, sdbus::ServiceName{UD}, sdbus::ObjectPath{"/org/freedesktop/UDisks2"});
        std::map<sdbus::ObjectPath, std::map<std::string, std::map<std::string, sdbus::Variant>>> objs;
        om->callMethod("GetManagedObjects").onInterface("org.freedesktop.DBus.ObjectManager")
            .withTimeout(std::chrono::milliseconds(cfg.ssd_call_ms)).storeResultsTo(objs);
        for (auto& [path, ifs] : objs) {
            auto nv = ifs.find(NVME);
            if (nv == ifs.end()) continue;
            Ssd s;
            if (auto d = ifs.find("org.freedesktop.UDisks2.Drive"); d != ifs.end() && d->second.count("Model"))
                s.model = d->second.at("Model").get<std::string>();
            auto& np = nv->second;
            if (int k = np.count("SmartTemperature") ? int(as_int(np.at("SmartTemperature"))) : 0; k > 0) s.temp = k - 273;  // kelvin
            if (np.count("SmartPowerOnHours")) s.hours = as_int(np.at("SmartPowerOnHours"));
            if (np.count("SmartCriticalWarning")) s.critical = np.at("SmartCriticalWarning").get<std::vector<std::string>>();
            std::map<std::string, sdbus::Variant> a;
            sdbus::createProxy(*ybus, sdbus::ServiceName{UD}, path)->callMethod("SmartGetAttributes").onInterface(NVME)
                .withTimeout(std::chrono::milliseconds(cfg.ssd_call_ms)).withArguments(std::map<std::string, sdbus::Variant>{}).storeResultsTo(a);
            auto num = [&](const char* k) { return a.count(k) ? as_int(a.at(k)) : 0; };
            s.used = int(num("percent_used"));
            s.spare = int(num("avail_spare"));
            s.spare_min = int(num("spare_thresh"));
            s.written = num("total_data_written");
            s.read = num("total_data_read");
            s.unsafe = num("unsafe_shutdowns");
            s.media_errors = num("media_errors");
            if (int w = int(num("wctemp")); w > 0) s.temp_warn = w - 273;
            out.push_back(s);
        }
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: drive health: %s\n", e.what()); }
    if (out.size() != ssds.size() && pop == P_DISK) { ssds = out; popup_resize(); }
    ssds = out;
    if (pop == P_DISK) dirty = true;
}

std::string disk_sub() {  // the side panel tile
    if (ssds.empty()) return txt.s_disk;
    int worn = 0;
    for (auto& s : ssds) {
        if (!ssd_problems(s).empty()) return txt.d_bad;
        worn = std::max(worn, s.used);
    }
    char b[64];
    snprintf(b, sizeof b, txt.d_tile_fmt.c_str(), 100 - worn);
    return b;
}

void notify(const std::string& icon, const std::string& title, const std::string& body);

void ssd_alert() {  // a drive turning unhealthy: one notification per problem set, not again after a restart
    if (!theme.disk_health_alert) return;  // Settings > Notifications > Disk alerts
    std::string sig, body;
    for (auto& s : ssds) {
        auto p = ssd_problems(s);
        if (p.empty()) continue;
        std::string list;
        for (auto& x : p) list += (list.empty() ? "" : ", ") + x;
        char b[256];
        snprintf(b, sizeof b, txt.d_alert_fmt.c_str(), s.model.c_str(), list.c_str());
        body += (body.empty() ? "" : "\n") + std::string(b);
        sig += s.model + ":" + list + ";";
    }
    if (sig == session_get("ssd_alert", "")) return;
    session_set("ssd_alert", sig);
    if (!sig.empty()) notify(txt.d_icon, txt.d_alert_title, body);
}

// Heavy writing: every disk_burst_s, how much the disks took; over disk_burst_bytes, say so and who wrote most.
// Only your own processes can be read (/proc/PID/io); the rest is "system processes".
struct ProcWrite { std::string name; uint64_t bytes; };
std::map<int, ProcWrite> proc_writes() {
    std::map<int, ProcWrite> m;
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/proc", ec)) {
        int pid = atoi(e.path().filename().c_str());
        if (pid <= 0) continue;
        std::ifstream f(e.path() / "io");
        for (std::string k; f >> k;) {
            uint64_t v;
            f >> v;
            if (k == "write_bytes:") { m[pid] = {read_line(e.path() / "comm"), v}; break; }
        }
    }
    return m;
}

uint64_t burst_wr;
int64_t burst_at, burst_warned;  // wall ms
std::map<int, ProcWrite> burst_procs;

void burst_tick() {
    int64_t now = wall_ms();
    if (burst_at && now - burst_at < cfg.disk_burst_s * 1000LL) return;
    uint64_t wr = disk_counters().wr;
    auto procs = proc_writes();
    if (theme.disk_write_alert && burst_at && wr >= burst_wr && wr - burst_wr >= uint64_t(theme.disk_write_gb) << 30 &&
        now - burst_warned >= cfg.disk_burst_quiet_s * 1000LL) {
        std::map<std::string, uint64_t> by;  // per program, this window
        for (auto& [pid, p] : procs) {
            auto o = burst_procs.find(pid);
            uint64_t before = o != burst_procs.end() && o->second.name == p.name ? o->second.bytes : 0;
            if (p.bytes > before) by[p.name] += p.bytes - before;
        }
        auto top = std::max_element(by.begin(), by.end(), [](auto& a, auto& b) { return a.second < b.second; });
        bool mine = top != by.end() && top->second >= (wr - burst_wr) / 4;  // else mostly processes we can't read
        char b[256];
        snprintf(b, sizeof b, txt.d_burst_fmt.c_str(), fmt_bytes(wr - burst_wr).c_str(), int((now - burst_at) / 60000),
                 mine ? top->first.c_str() : txt.d_burst_system.c_str(), fmt_bytes(mine ? top->second : wr - burst_wr).c_str());
        notify(txt.d_icon, txt.d_burst_title, b);
        burst_warned = now;
    }
    burst_wr = wr;
    burst_procs = std::move(procs);
    burst_at = now;
}

void dev_gate_pump();

void tick_misc() {
    char b[64];
    time_t t = time(nullptr);
    strftime(b, sizeof b, (txt.clock_date + time_format()).c_str(), localtime(&t));
    set(clock_text, std::string(b));
    st_tick();
    session_track();
    if (!bat_dir.empty()) {
        std::string c = read_line(bat_dir + "/capacity");
        set(bat, c.empty() ? -1 : atoi(c.c_str()));
        set(charging, read_line(bat_dir + "/status") == "Charging");
        set(ac, ac_online());
        check_battery();
        static std::string logged;  // battery health history: one line a day (Settings draws it)
        char d[16];
        strftime(d, sizeof d, "%F", localtime(&t));
        if (logged != d) { logged = d; log_health_today(read_battery()); }
    }
    if (bl_max > 0) set(bri, int(atoi(read_line(bl_dir + "/brightness").c_str()) * 100.0 / bl_max + 0.5));
    if (kbd_max > 0) set(kbd_level, kbd_read(kbd_dir, "brightness"));
    std::istringstream rec(read_line(runtime_dir() + "/" + cfg.rec_file));
    long start = 0;
    rec_pid = 0;
    rec >> rec_pid >> start;
    std::string r;
    if (rec_pid > 0 && kill(rec_pid, 0) == 0) {
        long e = std::max(0L, long(t) - start);
        char b[32];
        snprintf(b, sizeof b, "%02ld:%02ld", e / 60, e % 60);
        r = b;
    } else rec_pid = 0;
    set(rec_text, r);
    std::string c;
    if (std::ifstream cf(runtime_dir() + "/" + cfg.copy_status); cf) {
        json j = json::parse(cf, nullptr, false);
        pid_t cp = j.is_object() ? j.value("pid", 0) : 0;
        int ph = j.is_object() ? j.value("phase", cfg.copy_done_phases[0]) : cfg.copy_done_phases[0];
        if (cp > 0 && std::find(std::begin(cfg.copy_done_phases), std::end(cfg.copy_done_phases), ph) == std::end(cfg.copy_done_phases) && kill(cp, 0) == 0) {
            double total = j.value("total", 0.0);
            char b[16];
            snprintf(b, sizeof b, txt.copy_fmt.c_str(), total > 0 ? int(j.value("done", 0.0) * 100 / total) : 0);
            c = b;
        }
    }
    dev_gate_pump();
    set(copy_text, c);
}

// ── niri IPC ─────────────────────────────────────────────────────────────────
void niri_send(int fd, const std::string& req) {
    std::string s = req + "\n";
    if (write(fd, s.data(), s.size()) < 0) perror("nbar: niri write");
}

void niri_focus(uint64_t id) {
    int fd = niri_connect();
    if (fd < 0) return;
    niri_send(fd, R"({"Action":{"FocusWorkspace":{"reference":{"Id":)" + std::to_string(id) + "}}}}");
    char b[64];
    (void)!read(fd, b, sizeof b);  // wait for the reply so niri handles it before we close
    close(fd);
}

void niri_focus_window(uint64_t id) {
    niri_request(R"({"Action":{"FocusWindow":{"id":)" + std::to_string(id) + "}}}");
}

void app_lock_show(bool on, const std::string& fmt, const std::string& name) {
    if (name.empty()) app_lock_text = fmt;
    else {
        char b[160];
        snprintf(b, sizeof b, fmt.c_str(), name.c_str());
        app_lock_text = b;
    }
    app_lock_osd_on = on;
    show_osd(OSD_LOCK);
}

pid_t unlock_pid = 0;
int unlock_fd = -1;
pa_io_event* unlock_io = nullptr;
pid_t dev_prompt_pid = 0;
int dev_prompt_fd = -1;
pa_io_event* dev_prompt_io = nullptr;

void app_lock_remind() {
    if (!app_lock.active || unlock_pid > 0 || dev_prompt_pid > 0) return;
    int64_t now = st_now();
    if (now - app_lock_osd_at < cfg.app_lock_osd_ms) return;
    app_lock_osd_at = now;
    app_lock_show(true, txt.app_lock_on, app_label(app_lock.app_id));
}

void lock_shield_show();
void lock_shield_hide();
void close_popup();
void panel_close();
void tools_close();
void niri_focus_window(uint64_t id);

bool settings_yielded = false;

pid_t lockfile_pid(const char* name) {
    int fd = open((runtime_dir() + "/" + name).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    pid_t pid = 0;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
        char b[16] = {};
        if (pread(fd, b, sizeof b - 1, 0) > 0) pid = atoi(b);
    }
    close(fd);
    return pid > 0 ? pid : 0;
}

void prepare_for_unlock_prompt() {
    close_popup();
    panel_close();
    tools_close();
    lock_shield_hide();
    // Dismiss any other exclusive overlay before nlock asks for keyboard focus.
    for (const char* lf : {"nkeys.lock", "nkeys-scripts.lock", "nlaunch.lock", "nclip-pick.lock", "npower.lock", "nwall-pick.lock", "nshot.lock"}) {
        if (pid_t p = lockfile_pid(lf); p > 0) kill(p, SIGTERM);
    }
    if (pid_t sp = lockfile_pid("nsettings.lock"); sp > 0) {
        kill(sp, SIGUSR1);
        settings_yielded = true;
    }
    if (dpy) wl_display_roundtrip(dpy);
}

void restore_after_unlock_prompt() {
    if (!settings_yielded) return;
    settings_yielded = false;
    if (pid_t sp = lockfile_pid("nsettings.lock"); sp > 0) kill(sp, SIGUSR2);
}

void app_lock_unlock() {
    if (unlock_pid > 0) kill(unlock_pid, SIGTERM);
    restore_after_unlock_prompt();
    app_lock = {};
    app_lock_osd_at = 0;
    lock_shield_hide();
    sync_niri_lock(false);
    app_lock_show(false, txt.app_lock_off, "");
    dirty = true;
}

void app_lock_prompt_unlock() {
    if (unlock_pid > 0) { kill(unlock_pid, SIGTERM); return; }
    prepare_for_unlock_prompt();
    int pfd[2];
    if (pipe2(pfd, O_NONBLOCK) != 0) {
        perror("nbar: pipe2");
        restore_after_unlock_prompt();
        if (app_lock.active && !find_pinned_win(app_lock, win_app)) lock_shield_show();
        return;
    }
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    std::string app = app_label(app_lock.app_id);
    std::string fds = std::to_string(pfd[1]);
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    sigset_t none, def;
    sigemptyset(&none);
    sigemptyset(&def);
    sigaddset(&def, SIGCHLD);
    posix_spawnattr_setsigmask(&a, &none);
    posix_spawnattr_setsigdefault(&a, &def);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSID);
    char* argv[] = {const_cast<char*>(cfg.locker.c_str()), const_cast<char*>("--unlock"), const_cast<char*>(app.c_str()),
                    const_cast<char*>("--fd"), const_cast<char*>(fds.c_str()), nullptr};
    pid_t pid = 0;
    int rc = posix_spawnp(&pid, cfg.locker.c_str(), nullptr, &a, argv, environ);
    posix_spawnattr_destroy(&a);
    close(pfd[1]);
    if (rc != 0) {
        close(pfd[0]);
        fprintf(stderr, "nbar: cannot run %s: %s\n", cfg.locker.c_str(), strerror(rc));
        restore_after_unlock_prompt();
        app_lock_show(false, txt.app_lock_no_auth, "");
        if (app_lock.active && !find_pinned_win(app_lock, win_app)) lock_shield_show();
        return;
    }
    unlock_pid = pid;
    unlock_fd = pfd[0];
    unlock_io = api->io_new(api, unlock_fd, pa_io_event_flags_t(PA_IO_EVENT_INPUT | PA_IO_EVENT_HANGUP),
        [](pa_mainloop_api* m, pa_io_event* e, int fd, pa_io_event_flags_t, void*) {
            char buf[16];
            ssize_t n = read(fd, buf, sizeof buf);
            bool ok = n > 0 && std::string_view(buf, n).find('1') != std::string_view::npos;
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR) || ok) {
                m->io_free(e);
                close(fd);
                unlock_io = nullptr;
                unlock_fd = -1;
                unlock_pid = 0;
                restore_after_unlock_prompt();
                if (ok && app_lock.active) app_lock_unlock();
                else if (app_lock.active) {
                    if (uint64_t snap = find_pinned_win(app_lock, win_app)) niri_focus_window(snap);
                    else { app_lock.win_id = 0; lock_shield_show(); }
                }
            }
        }, nullptr);
}

void app_lock_toggle() {
    if (app_lock.active) {
        if (theme.app_lock_password) app_lock_prompt_unlock();
        else app_lock_unlock();
    } else if (focused_win == 0 || !win_app.count(focused_win)) {
        app_lock_show(false, txt.app_lock_none, "");
    } else {
        close_popup();
        panel_close();
        tools_close();
        app_lock = {true, focused_app_id, focused_win, focused_ws, {focused_win}};
        app_lock_osd_at = st_now();
        sync_niri_lock(true);
        app_lock_show(true, txt.app_lock_on, app_label(app_lock.app_id));
        dirty = true;
    }
}

void handle_focus(bool any, uint64_t id, const std::string& app_id, uint64_t ws_id) {
    focused_win = any ? id : 0;
    focused_app_id = any ? app_id : "";
    focused_ws = any ? ws_id : 0;
    if (!any) {
        if (!st_app.empty()) st_focus("", false);
    } else if (app_label(app_id) != st_app) {
        st_focus(app_id, true);
    }
    if (unlock_pid > 0 || dev_prompt_pid > 0) return;  // pause snap/shield while nlock --unlock owns keyboard focus
    uint64_t snap = 0;
    LockStep step = app_lock_on_focus(app_lock, any, id, ws_id, win_app, snap);
    if (step == LOCK_ALLOW) {
        lock_shield_hide();
    } else if (step == LOCK_SNAP) {
        lock_shield_hide();
        niri_focus_window(snap);
        app_lock_remind();
    } else if (step == LOCK_SHIELD) {
        lock_shield_show();
    }
}

std::string niri_buf;

void niri_event(const std::string& line) {
    json j = json::parse(line, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;
    try {
        if (j.contains("WorkspacesChanged")) {
            std::vector<Ws> v;
            for (auto& w : j["WorkspacesChanged"]["workspaces"])
                v.push_back({w["id"], w["idx"], w["is_active"], w["is_focused"], !w["active_window_id"].is_null(),
                             w["output"].is_string() ? w["output"].get<std::string>() : ""});
            std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.output != b.output ? a.output < b.output : a.idx < b.idx; });
            set(workspaces, v);
        } else if (j.contains("WorkspaceActivated")) {
            uint64_t id = j["WorkspaceActivated"]["id"];
            bool focused = j["WorkspaceActivated"]["focused"];
            auto it = std::find_if(workspaces.begin(), workspaces.end(), [&](auto& w) { return w.id == id; });
            if (it == workspaces.end()) return;
            std::string out = it->output;
            for (auto& w : workspaces) {
                if (w.output == out) w.active = w.id == id;
                if (focused) w.focused = w.id == id;
            }
            if (app_lock.active && unlock_pid == 0 && dev_prompt_pid == 0 && focused && app_lock.ws_id && id != app_lock.ws_id) {
                if (uint64_t snap = find_pinned_win(app_lock, win_app)) {
                    niri_focus_window(snap);
                    app_lock_remind();
                }
            }
            dirty = true;
        } else if (j.contains("OverviewOpenedOrClosed")) {
            if (app_lock.active && j["OverviewOpenedOrClosed"]["is_open"].get<bool>()) {
                niri_request(R"({"Action":{"CloseOverview":{}}})");
                app_lock_remind();
            }
        } else if (j.contains("WindowsChanged")) {
            win_app.clear();
            win_ws.clear();
            win_pid.clear();
            bool any = false;
            uint64_t fid = 0, fws = 0;
            std::string focused;
            for (auto& w : j["WindowsChanged"]["windows"]) {
                uint64_t id = w["id"];
                uint64_t ws = w["workspace_id"].is_number_unsigned() ? w["workspace_id"].get<uint64_t>() : 0;
                std::string a = w["app_id"].is_string() ? w["app_id"].get<std::string>() : "";
                win_app[id] = a;
                if (ws) win_ws[id] = ws;
                if (w["pid"].is_number()) win_pid[id] = w["pid"];
                if (w["is_focused"].get<bool>()) { any = true; fid = id; fws = ws; focused = a; }
            }
            handle_focus(any, fid, focused, fws);
        } else if (j.contains("WindowOpenedOrChanged")) {
            auto& w = j["WindowOpenedOrChanged"]["window"];
            uint64_t id = w["id"].get<uint64_t>();
            uint64_t ws = w["workspace_id"].is_number_unsigned() ? w["workspace_id"].get<uint64_t>() : 0;
            std::string a = w["app_id"].is_string() ? w["app_id"].get<std::string>() : "";
            bool is_new = !win_app.count(id);
            bool fresh = !win_pid.count(id);
            win_app[id] = a;
            if (ws) win_ws[id] = ws; else win_ws.erase(id);
            if (w["pid"].is_number()) win_pid[id] = w["pid"];
            if (fresh && theme.saver > 0) saver_apps();  // a new window: its app is no background one
            if (is_new && app_lock.active && app_lock.win_id && ws == app_lock.ws_id && !app_lock.app_id.empty() && a == app_lock.app_id)
                app_lock.allowed_wins.insert(id);  // allow new child/dialog window opened while locked
            if (w["is_focused"].get<bool>()) handle_focus(true, id, a, ws);
            else if (app_lock.active && id == app_lock.win_id && ws && app_lock.ws_id && ws != app_lock.ws_id) {
                app_lock.ws_id = ws;  // track if compositor moved the locked window
            }
        } else if (j.contains("WindowClosed")) {
            uint64_t id = j["WindowClosed"]["id"].get<uint64_t>();
            win_app.erase(id);
            win_ws.erase(id);
            win_pid.erase(id);
            if (id == focused_win) { focused_win = 0; focused_ws = 0; focused_app_id.clear(); }
            if (app_lock_on_close(app_lock, id) && unlock_pid == 0 && dev_prompt_pid == 0) lock_shield_show();
            if (theme.saver > 0) saver_apps();  // its app may be a background one now
        } else if (j.contains("WindowFocusChanged")) {
            auto& idj = j["WindowFocusChanged"]["id"];
            if (idj.is_null()) handle_focus(false, 0, "", 0);
            else {
                uint64_t id = idj.get<uint64_t>();
                auto it = win_app.find(id);
                auto wit = win_ws.find(id);
                handle_focus(it != win_app.end(), id, it == win_app.end() ? "" : it->second, wit == win_ws.end() ? 0 : wit->second);
            }
        } else if (j.contains("WorkspaceActiveWindowChanged")) {
            auto& e = j["WorkspaceActiveWindowChanged"];
            uint64_t id = e["workspace_id"];
            for (auto& w : workspaces)
                if (w.id == id) set(w.occupied, !e["active_window_id"].is_null());
        }
    } catch (const json::exception& e) {
        fprintf(stderr, "nbar: niri event: %s\n", e.what());
    }
}

void niri_cb(pa_mainloop_api* a, pa_io_event* e, int fd, pa_io_event_flags_t, void*) {
    char b[16384];
    ssize_t n = read(fd, b, sizeof b);
    if (n <= 0) { a->io_free(e); close(fd); return; }  // niri gone; wayland will exit us too
    niri_buf.append(b, n);
    for (size_t p; (p = niri_buf.find('\n')) != std::string::npos;) {
        niri_event(niri_buf.substr(0, p));
        niri_buf.erase(0, p + 1);
    }
}

// ── pulseaudio (volume) ──────────────────────────────────────────────────────
pa_context* pctx;
pa_cvolume sink_cv;
std::string sink_name;
void pulse_connect();

void sink_cb(pa_context*, const pa_sink_info* i, int eol, void*) {
    if (eol || !i) return;
    sink_cv = i->volume;
    sink_name = i->name;
    int v = int((pa_cvolume_avg(&i->volume) * 100.0 + PA_VOLUME_NORM / 2) / PA_VOLUME_NORM);
    bool changed = vol >= 0 && (v != vol || bool(i->mute) != muted);  // vol < 0: first read after (re)connect
    set(vol, v);
    set(muted, bool(i->mute));
    if (changed) show_osd(OSD_VOL);
}

void query_sink() { pa_operation_unref(pa_context_get_sink_info_by_name(pctx, "@DEFAULT_SINK@", sink_cb, nullptr)); }

// ── camera & microphone switches (side panel) ──
// Mic: every input muted through PulseAudio, and kept muted while switched off. Camera: the webcam's USB device
// de-authorized, so no app can open it until it is switched on again; system/90-niri-dots-camera.rules lets the video
// group write `authorized`. Both are remembered (session file), so they stay off after a reboot.
bool mic_block, cam_block;
bool mic_all_muted;  // every input is muted now (by us or anyone): the tile says Off
void notify(const std::string& icon, const std::string& title, const std::string& body);

std::vector<std::string> cam_devs() {  // webcams plugged in now, and the ones switched off (their interfaces are gone)
    std::vector<std::string> v;
    std::istringstream kept(session_get("camera_devs"));
    for (std::string d; std::getline(kept, d, ',');) if (!d.empty()) v.push_back(d);
    std::error_code ec;
    for (auto& e : fs::directory_iterator(cfg.usb_dir, ec)) {
        std::string n = e.path().filename();
        size_t c = n.find(':');
        if (c == std::string::npos || read_line(e.path() / "bInterfaceClass") != cfg.video_class) continue;
        if (std::find(v.begin(), v.end(), n.substr(0, c)) == v.end()) v.push_back(n.substr(0, c));
    }
    return v;
}

bool cam_settable() {
    auto d = cam_devs();
    return !d.empty() && access((cfg.usb_dir + "/" + d[0] + "/authorized").c_str(), W_OK) == 0;
}

void cam_apply() {
    std::string list;
    for (auto& d : cam_devs()) {
        std::ofstream(cfg.usb_dir + "/" + d + "/authorized") << (cam_block ? "0" : "1");
        list += (list.empty() ? "" : ",") + d;
    }
    session_set("camera", cam_block ? "off" : "on");
    session_set("camera_devs", cam_block ? list : "");
    ndirty = true;
}

void cam_toggle() {
    if (!cam_settable()) { notify("camera-web", txt.cam_setup_title, txt.cam_setup_body); return; }
    cam_block = !cam_block;
    cam_apply();
}

extern pa_context* pctx;
int mic_n, mic_muted;  // counted while the list comes in
void mic_query() {
    if (!pctx) return;
    mic_n = mic_muted = 0;
    pa_operation_unref(pa_context_get_source_info_list(pctx, [](pa_context*, const pa_source_info* i, int eol, void*) {
        if (eol) { if (bool m = mic_n > 0 && mic_muted == mic_n; m != mic_all_muted) { mic_all_muted = m; ndirty = true; } return; }
        if (!i || i->monitor_of_sink != PA_INVALID_INDEX) return;
        mic_n++;
        mic_muted += i->mute != 0;
    }, nullptr));
}

void mic_apply() {  // every input (not the "Monitor of …" ones) muted or unmuted to match the switch
    if (!pctx) return;
    pa_operation_unref(pa_context_get_source_info_list(pctx, [](pa_context* c, const pa_source_info* i, int eol, void*) {
        if (eol || !i || i->monitor_of_sink != PA_INVALID_INDEX || bool(i->mute) == mic_block) return;
        pa_operation_unref(pa_context_set_source_mute_by_index(c, i->index, mic_block, nullptr, nullptr));
    }, nullptr));
}

// Popup lists: outputs, inputs (without monitors), playing apps. Built in temp vectors, swapped in at end-of-list.
struct AudioItem {
    uint32_t index;
    std::string name, label;  // pulse name (for defaults), what we show
    int vol;                  // percent
    bool mute;
    uint8_t channels;
    bool operator==(const AudioItem&) const = default;
};
std::vector<AudioItem> sinks, sources, apps, sinks_tmp, sources_tmp, apps_tmp;
std::string default_sink, default_source;
void popup_resize();

int percent(const pa_cvolume& v) { return int((pa_cvolume_avg(&v) * 100.0 + PA_VOLUME_NORM / 2) / PA_VOLUME_NORM); }

void refresh_audio() {
    if (!pctx) return;
    pa_operation_unref(pa_context_get_server_info(pctx, [](pa_context*, const pa_server_info* i, void*) {
        if (!i) return;
        set(default_sink, std::string(i->default_sink_name ? i->default_sink_name : ""));
        set(default_source, std::string(i->default_source_name ? i->default_source_name : ""));
    }, nullptr));
    pa_operation_unref(pa_context_get_sink_info_list(pctx, [](pa_context*, const pa_sink_info* i, int eol, void*) {
        if (eol) { set(sinks, sinks_tmp); sinks_tmp.clear(); popup_resize(); return; }
        sinks_tmp.push_back({i->index, i->name, i->description ? i->description : i->name, percent(i->volume), bool(i->mute), i->volume.channels});
    }, nullptr));
    pa_operation_unref(pa_context_get_source_info_list(pctx, [](pa_context*, const pa_source_info* i, int eol, void*) {
        if (eol) { set(sources, sources_tmp); sources_tmp.clear(); popup_resize(); return; }
        if (i->monitor_of_sink != PA_INVALID_INDEX) return;  // "Monitor of …" sources are not microphones
        sources_tmp.push_back({i->index, i->name, i->description ? i->description : i->name, percent(i->volume), bool(i->mute), i->volume.channels});
    }, nullptr));
    pa_operation_unref(pa_context_get_sink_input_info_list(pctx, [](pa_context*, const pa_sink_input_info* i, int eol, void*) {
        if (eol) { set(apps, apps_tmp); apps_tmp.clear(); popup_resize(); return; }
        const char* app = pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_NAME);
        apps_tmp.push_back({i->index, i->name ? i->name : "", app ? app : (i->name ? i->name : "?"), percent(i->volume), bool(i->mute), i->volume.channels});
    }, nullptr));
}

pa_cvolume cvolume(uint8_t channels, int pct) {
    pa_cvolume cv;
    pa_cvolume_set(&cv, channels ? channels : 2, pa_volume_t(std::clamp(pct, 0, 100) * double(PA_VOLUME_NORM) / 100));
    return cv;
}

// which: 0 output (default sink), 1 input (default source), 2 app
void audio_set_volume(int which, int idx, int pct) {
    if (!pctx) return;
    if (which == 2 && size_t(idx) < apps.size()) {
        pa_cvolume cv = cvolume(apps[idx].channels, pct);
        pa_operation_unref(pa_context_set_sink_input_volume(pctx, apps[idx].index, &cv, nullptr, nullptr));
        return;
    }
    auto& list = which == 0 ? sinks : sources;
    const std::string& def = which == 0 ? default_sink : default_source;
    for (auto& d : list) {
        if (d.name != def) continue;
        pa_cvolume cv = cvolume(d.channels, pct);
        if (which == 0) pa_operation_unref(pa_context_set_sink_volume_by_index(pctx, d.index, &cv, nullptr, nullptr));
        else pa_operation_unref(pa_context_set_source_volume_by_index(pctx, d.index, &cv, nullptr, nullptr));
    }
}

void audio_toggle_mute(int which, int idx) {
    if (!pctx) return;
    if (which == 2 && size_t(idx) < apps.size()) {
        pa_operation_unref(pa_context_set_sink_input_mute(pctx, apps[idx].index, !apps[idx].mute, nullptr, nullptr));
        return;
    }
    auto& list = which == 0 ? sinks : sources;
    const std::string& def = which == 0 ? default_sink : default_source;
    for (auto& d : list)
        if (d.name == def) {
            if (which == 0) pa_operation_unref(pa_context_set_sink_mute_by_index(pctx, d.index, !d.mute, nullptr, nullptr));
            else pa_operation_unref(pa_context_set_source_mute_by_index(pctx, d.index, !d.mute, nullptr, nullptr));
        }
}

void audio_set_default(int which, int idx) {  // PipeWire moves the streams that follow the default
    auto& list = which == 0 ? sinks : sources;
    if (!pctx || size_t(idx) >= list.size()) return;
    if (which == 0) pa_operation_unref(pa_context_set_default_sink(pctx, list[idx].name.c_str(), nullptr, nullptr));
    else pa_operation_unref(pa_context_set_default_source(pctx, list[idx].name.c_str(), nullptr, nullptr));
}

void pulse_state(pa_context* c, void*) {
    switch (pa_context_get_state(c)) {
    case PA_CONTEXT_READY:
        pa_context_set_subscribe_callback(c, [](pa_context*, pa_subscription_event_type_t t, uint32_t, void*) {
            if ((t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) == PA_SUBSCRIPTION_EVENT_SOURCE) {
                if (mic_block) mic_apply();  // a new / unmuted input while switched off
                mic_query();
            }
            query_sink();
            if (pop == P_AUDIO || (pop == P_MUSIC && music_shows("volume"))) refresh_audio();
        }, nullptr);
        pa_operation_unref(pa_context_subscribe(c, pa_subscription_mask_t(PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SERVER |
            PA_SUBSCRIPTION_MASK_SOURCE | PA_SUBSCRIPTION_MASK_SINK_INPUT), nullptr, nullptr));
        query_sink();
        if (mic_block) mic_apply();
        mic_query();
        break;
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED: {
        set(vol, -1);
        pa_context_unref(c);
        pctx = nullptr;
        timeval tv;
        gettimeofday(&tv, nullptr);
        tv.tv_sec += 2;
        api->time_new(api, &tv, [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) { a->time_free(e); pulse_connect(); }, nullptr);
        break;
    }
    default: break;
    }
}

void pulse_connect() {
    pctx = pa_context_new(api, "nbar");
    pa_context_set_state_callback(pctx, pulse_state, nullptr);
    pa_context_connect(pctx, nullptr, PA_CONTEXT_NOFAIL, nullptr);
}

void volume_step(int dir) {
    if (!pctx || sink_name.empty()) return;
    pa_cvolume cv = sink_cv;
    pa_volume_t step = PA_VOLUME_NORM * cfg.vol_step / 100;
    if (dir > 0) pa_cvolume_inc_clamp(&cv, step, PA_VOLUME_NORM);
    else pa_cvolume_dec(&cv, step);
    pa_operation_unref(pa_context_set_sink_volume_by_name(pctx, sink_name.c_str(), &cv, nullptr, nullptr));
}

void volume_mute() {
    if (pctx && !sink_name.empty())
        pa_operation_unref(pa_context_set_sink_mute_by_name(pctx, sink_name.c_str(), !muted, nullptr, nullptr));
}

// ── D-Bus: music (playerctld), power profiles, NetworkManager, logind ────────
std::unique_ptr<sdbus::IConnection> sbus, ybus;
std::unique_ptr<sdbus::IProxy> mpris, ppd, nm, wdev, login;
std::string wifi_dev;
constexpr const char* PLAYER = "org.mpris.MediaPlayer2.Player";
constexpr const char* PPD = "net.hadess.PowerProfiles";
constexpr const char* NM = "org.freedesktop.NetworkManager";
constexpr const char* WIFI = "org.freedesktop.NetworkManager.Device.Wireless";
using Props = std::map<std::string, sdbus::Variant>;
using ConnSettings = std::map<std::string, Props>;

int64_t as_int(const sdbus::Variant& v) {  // players disagree on the integer type
    if (v.containsValueOfType<int64_t>()) return v.get<int64_t>();
    if (v.containsValueOfType<uint64_t>()) return v.get<uint64_t>();
    if (v.containsValueOfType<int32_t>()) return v.get<int32_t>();
    if (v.containsValueOfType<uint32_t>()) return v.get<uint32_t>();
    if (v.containsValueOfType<uint16_t>()) return v.get<uint16_t>();
    if (v.containsValueOfType<uint8_t>()) return v.get<uint8_t>();
    return 0;
}

void read_pos() {
    try {
        sdbus::Variant p = mpris->getProperty("Position").onInterface(PLAYER);
        Music m = mus;
        m.pos = as_int(p);
        pos_at = mono_ms();
        set(mus, m);
    } catch (const sdbus::Error&) {}
}

// ── album art: cached on disk, fetched once on a worker thread ───────────────
cairo_surface_t* art;
cairo_surface_t *art_small, *art_old, *art_old_small;  // ambient's few-pixel copy; the cover before a track change
uint32_t art_tint;                                     // the cover's strongest colour (theme music.colours = art)
std::string art_for, art_pending, art_failed, art_big_tried;
int art_efd = -1;

std::string art_path(const std::string& url) {
    return cache_home() + "/" + cfg.art_cache + "/" + std::to_string(std::hash<std::string>{}(url));
}

void download(const std::string& url, const std::string& path) {  // runs on a worker thread
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::string part = path + ".part";
    FILE* f = fopen(part.c_str(), "wb");
    if (!f) return;
    CURL* c = curl_easy_init();
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, long(cfg.art_timeout_s));
    curl_easy_setopt(c, CURLOPT_MAXFILESIZE_LARGE, curl_off_t(cfg.art_max_bytes));
    bool ok = curl_easy_perform(c) == CURLE_OK;
    curl_easy_cleanup(c);
    fclose(f);
    if (ok) rename(part.c_str(), path.c_str());
    else remove(part.c_str());
}

// A cover just loaded: its colour and ambient's few-pixel copy; `fade`: it came late, so it fades in.
void art_ready(bool fade) {
    if (art_small) { cairo_surface_destroy(art_small); art_small = nullptr; }
    art_tint = 0;
    if (!art) return;
    art_tint = vivid_accent(art, theme.mode == "light");
    int n = cfg.ambient_px;
    art_small = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, n, n);
    cairo_t* c = cairo_create(art_small);
    cairo_scale(c, double(n) / cairo_image_surface_get_width(art), double(n) / cairo_image_surface_get_height(art));
    cairo_set_source_surface(c, art, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(c), CAIRO_FILTER_GOOD);
    cairo_paint(c);
    cairo_destroy(c);
    if (fade) art_t0 = mono_ms();
}

// `late`: the same track's cover again (downloaded, or bigger): swapped in place, not cross-faded as a new track's.
void ensure_art(bool late = false) {
    const std::string& u = mus.art_url;
    if (u == art_for) return;
    bool had = art;
    if (art && late) cairo_surface_destroy(art);
    else if (art) {  // kept to cross-fade from while the track change animates
        if (art_old) cairo_surface_destroy(art_old);
        if (art_old_small) cairo_surface_destroy(art_old_small);
        art_old = art;
        art_old_small = art_small;
        art_small = nullptr;
    }
    art = nullptr;
    art_for = u;
    pdirty = true;
    if (u.starts_with("file://")) {
        if (char* fn = g_filename_from_uri(u.c_str(), nullptr, nullptr)) { art = load_image(fn); g_free(fn); }
        art_ready(late && !had);
        return;
    }
    if (!u.starts_with("http") || u == art_failed) { art_ready(false); return; }
    std::string path = art_path(u), fetch = u;
    bool big = theme.music_style == "cover";
    if (auto i = fetch.find(cfg.spotify_art_big); i != std::string::npos)
        fetch.replace(i, cfg.spotify_art_big.size(), big ? cfg.spotify_art_mid : cfg.spotify_art_small);
    art = load_image(path);
    art_ready(late && !had && art);
    if (art && (!big || fetch == u || art_big_tried == u || cairo_image_surface_get_width(art) >= cfg.cover_art_min)) return;
    if (art_pending == u || !art_pending.empty()) return;
    if (art) art_big_tried = u;  // once: the bigger cover goes over the small one (the lock screen reads the same file)
    art_pending = u;
    // shortcut: cache never shrinks (~3 KB per Spotify song), add pruning if it ever matters
    std::thread([fetch, path] {
        download(fetch, path);
        uint64_t one = 1;
        (void)!write(art_efd, &one, sizeof one);
    }).detach();
}

void art_done_cb(pa_mainloop_api*, pa_io_event*, int fd, pa_io_event_flags_t, void*) {
    uint64_t v;
    (void)!read(fd, &v, sizeof v);
    if (!fs::exists(art_path(art_pending))) art_failed = art_pending;  // don't retry a broken URL
    art_pending.clear();
    art_for.clear();  // force ensure_art to look again
    ensure_art(true);
}

// ── seeking ──────────────────────────────────────────────────────────────────
bool seeking;
int64_t seek_pos;
double seek_x0, seek_w;

void seek_update(double x) {
    seek_pos = int64_t(std::clamp((x - seek_x0) / seek_w, 0.0, 1.0) * mus.len);
    pdirty = true;
}

void seek_commit() {
    seeking = false;
    try {
        mpris->callMethod("SetPosition").onInterface(PLAYER).withArguments(sdbus::ObjectPath{mus.trackid}, seek_pos);
    } catch (const sdbus::Error&) {  // player without a valid trackid: relative seek instead
        try { mpris->callMethod("Seek").onInterface(PLAYER).withArguments(int64_t(seek_pos - mus.pos)); }
        catch (const sdbus::Error& e) { fprintf(stderr, "nbar: seek: %s\n", e.what()); }
    }
    Music m = mus;
    m.pos = seek_pos;
    pos_at = mono_ms();
    set(mus, m);
}

constexpr const char* PLAYERCTLD = "com.github.altdesktop.playerctld";

// The popup's extras: shuffle, repeat and playerctld's player list. Read only while it is open.
void read_music_more() {
    MusicMore m;
    try {
        sdbus::Variant v = mpris->getProperty("Shuffle").onInterface(PLAYER);
        if (v.containsValueOfType<bool>()) m.shuffle = v.get<bool>();
    } catch (const sdbus::Error&) {}
    try {
        sdbus::Variant v = mpris->getProperty("LoopStatus").onInterface(PLAYER);
        if (v.containsValueOfType<std::string>()) { auto l = v.get<std::string>(); m.loop = l == "Track" ? 2 : l == "Playlist" ? 1 : 0; }
    } catch (const sdbus::Error&) {}
    try {
        sdbus::Variant v = mpris->getProperty("PlayerNames").onInterface(PLAYERCTLD);
        if (v.containsValueOfType<std::vector<std::string>>()) m.players = v.get<std::vector<std::string>>();
    } catch (const sdbus::Error&) {}
    bool top = music_top(), vol = music_app() >= 0;
    set(mmore, m);
    if (music_top() != top || (music_app() >= 0) != vol) popup_resize();  // a row came or went
}

// playerctld makes whatever started playing last its active player, so a browser tab's notification sound (WhatsApp
// Web) takes over, then stops: the bar hides and media keys go to that tab while the music plays on. A tab can also
// take the front without being seen playing (a sound too short to catch, or its title's unread count changing).
// How many Shifts bring back a player still playing when the front one isn't: the one last seen playing in front
// (`cur`), or the one before it (`prev`) when the front one is `cur` itself and stopped; with no history (or one of
// players gone), the first one playing. 0: leave it.
int shifts_to_playing(const std::vector<std::string>& names, const std::vector<bool>& playing, const std::string& cur, const std::string& prev) {
    if (names.empty() || playing[0]) return 0;
    std::string want = names[0] != cur ? cur : prev;
    if (std::find(names.begin(), names.end(), want) == names.end()) want.clear();
    for (size_t i = 1; i < names.size(); i++)
        if (playing[i] && (want.empty() || names[i] == want)) return int(i);
    return 0;
}

std::string player_status(const std::string& bus) {
    try {
        auto p = sdbus::createProxy(*sbus, sdbus::ServiceName{bus}, sdbus::ObjectPath{"/org/mpris/MediaPlayer2"});
        sdbus::Variant v = p->getProperty("PlaybackStatus").onInterface(PLAYER);
        return v.containsValueOfType<std::string>() ? v.get<std::string>() : "";
    } catch (const sdbus::Error&) { return ""; }
}

std::string play_cur, play_prev;  // the player that was in front while playing, and the one before it

// True when it moved a playing player to the front (playerctld then signals, and read_music runs again for it).
bool keep_playing_player(bool front_playing) {
    std::vector<std::string> names;
    try {
        sdbus::Variant v = mpris->getProperty("PlayerNames").onInterface(PLAYERCTLD);
        if (v.containsValueOfType<std::vector<std::string>>()) names = v.get<std::vector<std::string>>();
    } catch (const sdbus::Error&) { return false; }
    if (names.empty()) return false;
    if (front_playing) {
        if (names[0] != play_cur) { play_prev = play_cur; play_cur = names[0]; }
        return false;
    }
    std::vector<bool> playing(names.size());
    for (size_t i = 1; i < names.size(); i++) playing[i] = player_status(names[i]) == "Playing";
    int n = shifts_to_playing(names, playing, play_cur, play_prev);
    try { for (int i = 0; i < n; i++) mpris->callMethod("Shift").onInterface(PLAYERCTLD); }
    catch (const sdbus::Error& e) { fprintf(stderr, "nbar: player back to front: %s\n", e.what()); return false; }
    return n > 0;
}

void read_music() {
    Music m;
    try {
        sdbus::Variant st = mpris->getProperty("PlaybackStatus").onInterface(PLAYER);
        m.status = st.get<std::string>();
        if (m.status == "Stopped") m.status.clear();
        if (!m.status.empty()) {
            sdbus::Variant md = mpris->getProperty("Metadata").onInterface(PLAYER);
            auto meta = md.get<Props>();
            if (auto it = meta.find("xesam:title"); it != meta.end() && it->second.containsValueOfType<std::string>())
                m.title = it->second.get<std::string>();
            if (auto it = meta.find("xesam:artist"); it != meta.end()) {
                if (it->second.containsValueOfType<std::vector<std::string>>()) {
                    auto a = it->second.get<std::vector<std::string>>();
                    if (!a.empty()) m.artist = a[0];
                } else if (it->second.containsValueOfType<std::string>()) m.artist = it->second.get<std::string>();
            }
            if (auto it = meta.find("xesam:album"); it != meta.end() && it->second.containsValueOfType<std::string>())
                m.album = it->second.get<std::string>();
            if (auto it = meta.find("mpris:length"); it != meta.end()) m.len = as_int(it->second);
            if (auto it = meta.find("mpris:trackid"); it != meta.end()) {
                if (it->second.containsValueOfType<sdbus::ObjectPath>()) m.trackid = it->second.get<sdbus::ObjectPath>();
                else if (it->second.containsValueOfType<std::string>()) m.trackid = it->second.get<std::string>();
            }
            if (auto it = meta.find("mpris:artUrl"); it != meta.end() && it->second.containsValueOfType<std::string>())
                m.art_url = it->second.get<std::string>();
            m.pos = mus.pos;
        }
    } catch (const sdbus::Error&) {}  // no player: hide the module
    if (keep_playing_player(m.status == "Playing")) return;  // don't show the stopped tab for a moment
    if (pop == P_MUSIC && !m.status.empty() && !mus.status.empty()) {  // the open popup animates what changed
        if (m.trackid != mus.trackid || m.title != mus.title) { track_t0 = mono_ms(); track_anim_dir = track_dir; track_dir = 1; }
        if (m.status != mus.status) pp_t0 = mono_ms();
    }
    set(mus, m);
    if (m.status.empty() && pop == P_MUSIC) close_popup();
    if (pop == P_MUSIC) { read_pos(); ensure_art(); read_music_more(); }
}

void read_power() {
    std::string p;
    try {
        sdbus::Variant v = ppd->getProperty("ActiveProfile").onInterface(PPD);
        p = v.get<std::string>();
    } catch (const sdbus::Error&) {}
    set(power, p);
}

void read_net() {
    std::string type = "none", name;
    try {
        sdbus::Variant we = nm->getProperty("WirelessEnabled").onInterface(NM);
        set(wifi_on, we.get<bool>());
        sdbus::Variant pc = nm->getProperty("PrimaryConnection").onInterface(NM);
        auto path = pc.get<sdbus::ObjectPath>();
        if (path != "/") {
            auto ac = sdbus::createProxy(*ybus, sdbus::ServiceName{NM}, path);
            sdbus::Variant id = ac->getProperty("Id").onInterface("org.freedesktop.NetworkManager.Connection.Active");
            sdbus::Variant ty = ac->getProperty("Type").onInterface("org.freedesktop.NetworkManager.Connection.Active");
            name = id.get<std::string>();
            std::string t = ty.get<std::string>();
            type = t == "802-11-wireless" ? "wifi" : t == "802-3-ethernet" ? "ethernet" : "other";
        }
    } catch (const sdbus::Error&) {}
    set(net_type, type);
    set(net_name, name);
}

std::unique_ptr<sdbus::IProxy> nmset;
std::map<std::string, std::string> saved;  // ssid -> settings connection path

void read_saved() {
    std::map<std::string, std::string> m;
    try {
        std::vector<sdbus::ObjectPath> conns;
        nmset->callMethod("ListConnections").onInterface("org.freedesktop.NetworkManager.Settings").storeResultsTo(conns);
        for (auto& c : conns) {
            ConnSettings s;
            auto cp = sdbus::createProxy(*ybus, sdbus::ServiceName{NM}, c);
            try { cp->callMethod("GetSettings").onInterface("org.freedesktop.NetworkManager.Settings.Connection").storeResultsTo(s); }
            catch (const sdbus::Error&) { continue; }  // profiles of other users are not readable
            auto w = s.find("802-11-wireless");
            if (w == s.end() || !w->second.count("ssid")) continue;
            auto b = w->second["ssid"].get<std::vector<uint8_t>>();
            m[std::string(b.begin(), b.end())] = c;
        }
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: saved networks: %s\n", e.what()); }
    saved = m;
}

void read_aps() {
    if (!wdev) return;
    std::vector<Ap> v;
    try {
        std::vector<sdbus::ObjectPath> paths;
        wdev->callMethod("GetAllAccessPoints").onInterface(WIFI).storeResultsTo(paths);
        sdbus::Variant act = wdev->getProperty("ActiveAccessPoint").onInterface(WIFI);
        auto active = act.get<sdbus::ObjectPath>();
        for (auto& p : paths) {
            Props pr;
            auto ap = sdbus::createProxy(*ybus, sdbus::ServiceName{NM}, p);
            ap->callMethod("GetAll").onInterface("org.freedesktop.DBus.Properties")
                .withArguments(std::string("org.freedesktop.NetworkManager.AccessPoint")).storeResultsTo(pr);
            auto ssid = pr["Ssid"].get<std::vector<uint8_t>>();
            if (ssid.empty()) continue;  // hidden network
            Ap a{p, std::string(ssid.begin(), ssid.end()), pr["Strength"].get<uint8_t>(),
                 pr["Flags"].get<uint32_t>() || pr["WpaFlags"].get<uint32_t>() || pr["RsnFlags"].get<uint32_t>(), p == active};
            if (auto it = saved.find(a.ssid); it != saved.end()) { a.saved = true; a.conn = it->second; }
            auto same = std::find_if(v.begin(), v.end(), [&](auto& o) { return o.ssid == a.ssid; });
            if (same == v.end()) v.push_back(a);
            else if (a.active || (!same->active && a.strength > same->strength)) *same = a;
        }
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: wifi list: %s\n", e.what()); }
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.active != b.active ? a.active : a.strength > b.strength; });
    if (v.size() > size_t(cfg.wifi_rows)) v.resize(cfg.wifi_rows);
    set(aps, v);
}

void wifi_scan() {
    if (!wdev) return;
    try {
        wdev->callMethodAsync("RequestScan").onInterface(WIFI).withArguments(Props{})
            .uponReplyInvoke([](std::optional<sdbus::Error>) {});  // "scan too frequent" is fine to ignore
    } catch (const sdbus::Error&) {}
}

void wifi_toggle() {
    try { nm->setProperty("WirelessEnabled").onInterface(NM).toValue(!wifi_on); }
    catch (const sdbus::Error& e) { fprintf(stderr, "nbar: wifi toggle: %s\n", e.what()); }
}

void wifi_connect(const Ap& ap) {
    auto log = [](std::optional<sdbus::Error> e) { if (e) fprintf(stderr, "nbar: wifi connect: %s\n", e->what()); };
    try {
        if (ap.saved)
            nm->callMethodAsync("ActivateConnection").onInterface(NM)
                .withArguments(sdbus::ObjectPath{ap.conn}, sdbus::ObjectPath{wifi_dev}, sdbus::ObjectPath{ap.path})
                .uponReplyInvoke([log](std::optional<sdbus::Error> e, sdbus::ObjectPath) { log(e); });
        else  // unknown network: NM builds the profile, nm-applet's secret agent asks for the password
            nm->callMethodAsync("AddAndActivateConnection").onInterface(NM)
                .withArguments(ConnSettings{}, sdbus::ObjectPath{wifi_dev}, sdbus::ObjectPath{ap.path})
                .uponReplyInvoke([log](std::optional<sdbus::Error> e, sdbus::ObjectPath, sdbus::ObjectPath) { log(e); });
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: wifi connect: %s\n", e.what()); }
}

void wifi_forget(const Ap& ap) {
    if (!ap.saved) return;
    try {
        auto cp = sdbus::createProxy(*ybus, sdbus::ServiceName{NM}, sdbus::ObjectPath{ap.conn});
        cp->callMethod("Delete").onInterface("org.freedesktop.NetworkManager.Settings.Connection");
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: wifi forget: %s\n", e.what()); }
}

void brightness_step(int dir) {
    if (!login || bl_max <= 0) return;
    int cur = atoi(read_line(bl_dir + "/brightness").c_str());
    int v = std::clamp(cur + dir * bl_max * cfg.bri_step / 100, std::max(1, bl_max * cfg.bri_min / 100), bl_max);
    try {
        login->callMethod("SetBrightness").onInterface("org.freedesktop.login1.Session")
            .withArguments(std::string("backlight"), bl_name, uint32_t(v));
        set(bri, int(v * 100.0 / bl_max + 0.5));
        show_osd(OSD_BRI);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: brightness: %s\n", e.what()); }
}

void power_cycle() {
    if (!ppd || power.empty()) return;
    std::string next = power == "power-saver" ? "balanced" : power == "balanced" ? "performance" : "power-saver";
    try { ppd->setProperty("ActiveProfile").onInterface(PPD).toValue(next); }
    catch (const sdbus::Error& e) { fprintf(stderr, "nbar: power profile: %s\n", e.what()); }
}

void mpris_call(const char* m) {
    try { mpris->callMethod(m).onInterface(PLAYER); }
    catch (const sdbus::Error&) {}
}

// nnotify (notify/) owns the history and DND state; the bar only mirrors it.
std::unique_ptr<sdbus::IProxy> notifd;
constexpr const char* NOTIF_OWN = "org.niridots.Notifications";

// ── Bluetooth (BlueZ) ────────────────────────────────────────────────────────
struct BtDev {
    std::string path, name, icon;
    bool paired = false, connected = false, trusted = false;
    bool audio = false, audio_on = false;  // plays audio (A2DP sink); an audio stream is set up now
    int rssi = -1000, battery = -1;
    bool operator==(const BtDev&) const = default;
};
std::vector<BtDev> bt_devs;
std::string bt_adapter;  // object path, empty = no adapter
bool bt_powered = false, bt_scanning = false, bt_stale = false;
std::set<std::string> bt_busy;  // devices with a connect / pair in flight
std::string bt_pairing;         // device the user asked to pair, accepted by our agent for a short while
time_t bt_pairing_at;
std::map<std::string, std::unique_ptr<sdbus::IProxy>> bt_proxies;  // kept alive for async calls
std::unique_ptr<sdbus::IProxy> bluez_root;
std::unique_ptr<sdbus::IObject> bt_agent;
int64_t bt_last_read;
constexpr const char* BLUEZ = "org.bluez";
using Managed = std::map<sdbus::ObjectPath, std::map<std::string, std::map<std::string, sdbus::Variant>>>;

int64_t mono_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

sdbus::IProxy& bt_proxy(const std::string& path) {
    auto& p = bt_proxies[path];
    if (!p) p = sdbus::createProxy(*ybus, sdbus::ServiceName{BLUEZ}, sdbus::ObjectPath{path});
    return *p;
}

template <class T> T prop(const std::map<std::string, sdbus::Variant>& m, const char* k, T def) {
    auto it = m.find(k);
    return it != m.end() && it->second.containsValueOfType<T>() ? it->second.get<T>() : def;
}

void bt_autoconnect_later(const std::string& path);

void read_bt() {
    bt_last_read = mono_ms();
    bt_stale = false;
    std::vector<BtDev> v;
    std::string adapter;
    bool powered = false;
    std::vector<std::string> transports;  // audio streams: /org/bluez/hci0/dev_XX/sep1/fd0
    try {
        Managed objs;
        bluez_root->callMethod("GetManagedObjects").onInterface("org.freedesktop.DBus.ObjectManager").storeResultsTo(objs);
        for (auto& [path, ifs] : objs) {
            if (ifs.count("org.bluez.MediaTransport1")) transports.push_back(path);
            if (auto a = ifs.find("org.bluez.Adapter1"); a != ifs.end() && adapter.empty()) {
                adapter = path;
                powered = prop(a->second, "Powered", false);
            }
            auto d = ifs.find("org.bluez.Device1");
            if (d == ifs.end()) continue;
            BtDev b{path, prop<std::string>(d->second, "Alias", ""), prop<std::string>(d->second, "Icon", "")};
            b.paired = prop(d->second, "Paired", false);
            b.connected = prop(d->second, "Connected", false);
            b.trusted = prop(d->second, "Trusted", false);
            auto uuids = prop<std::vector<std::string>>(d->second, "UUIDs", {});
            b.audio = std::find(uuids.begin(), uuids.end(), "0000110b-0000-1000-8000-00805f9b34fb") != uuids.end();
            b.rssi = prop<int16_t>(d->second, "RSSI", -1000);
            if (auto bat = ifs.find("org.bluez.Battery1"); bat != ifs.end()) b.battery = prop<uint8_t>(bat->second, "Percentage", 255);
            if (b.battery == 255) b.battery = -1;
            bool named = !b.name.empty() && b.name != path.substr(path.rfind("dev_") + 4);  // unnamed ones show their address
            if (b.paired || (named && b.rssi > -1000)) v.push_back(b);
        }
    } catch (const sdbus::Error&) {}  // bluetoothd not running: no module
    for (auto& b : v)  // a device's stream objects come after it in the list
        for (auto& t : transports) b.audio_on = b.audio_on || t.rfind(b.path + "/", 0) == 0;
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) {
        if (a.connected != b.connected) return a.connected;
        if (a.paired != b.paired) return a.paired;
        return a.rssi > b.rssi;
    });
    if (v.size() > size_t(cfg.bt_rows)) v.resize(cfg.bt_rows);
    for (auto& b : v) {  // just connected without audio (or already so when the bar started)
        if (!b.connected || !b.paired || !b.audio || b.audio_on || bt_busy.count(b.path)) continue;
        bool was = false;
        for (auto& o : bt_devs) if (o.path == b.path) was = o.connected;
        if (!was) bt_autoconnect_later(b.path);
    }
    set(bt_adapter, adapter);
    set(bt_powered, powered);
    set(bt_devs, v);
}

void bt_changed() {  // any BlueZ signal; scanning sends many, so re-read at most every bt_reread_ms (the tick catches up)
    if (mono_ms() - bt_last_read >= cfg.bt_reread_ms) read_bt();
    else bt_stale = true;
}

void bt_scan(bool on) {
    if (bt_adapter.empty() || on == bt_scanning || (on && !bt_powered)) return;
    bt_scanning = on;
    try {
        bt_proxy(bt_adapter).callMethodAsync(on ? "StartDiscovery" : "StopDiscovery").onInterface("org.bluez.Adapter1")
            .uponReplyInvoke([](std::optional<sdbus::Error>) {});  // "already discovering" etc. don't matter
    } catch (const sdbus::Error&) {}
}

void bt_power(bool on) {
    try { bt_proxy(bt_adapter).setProperty("Powered").onInterface("org.bluez.Adapter1").toValue(on); }
    catch (const sdbus::Error& e) { fprintf(stderr, "nbar: bluetooth power: %s\n", e.what()); }
}

void bt_call(const std::string& path, const char* method, std::function<void()> then = nullptr) {
    bt_busy.insert(path);
    dirty = true;
    try {
        bt_proxy(path).callMethodAsync(method).onInterface("org.bluez.Device1").withTimeout(std::chrono::seconds(30))
            .uponReplyInvoke([path, method, then](std::optional<sdbus::Error> e) {
                bt_busy.erase(path);
                if (e) fprintf(stderr, "nbar: bluetooth %s: %s\n", method, e->what());
                else if (then) then();
                read_bt();
                dirty = true;
            });
    } catch (const sdbus::Error& e) { bt_busy.erase(path); fprintf(stderr, "nbar: bluetooth %s: %s\n", method, e.what()); }
}

// Some speakers reconnect by themselves but ask for their call channel before the link is
// encrypted; the kernel refuses it ("security block") and they never retry: "Connected", but no sound. Connecting
// from this side works, as a phone does. The device gets bt_autoconnect_ms to manage on its own first.
pa_time_event* bt_auto_timer;
std::string bt_auto_path;
void bt_autoconnect_later(const std::string& path) {
    bt_auto_path = path;
    timeval tv;
    gettimeofday(&tv, nullptr);
    tv.tv_usec += cfg.bt_autoconnect_ms * 1000L;
    tv.tv_sec += tv.tv_usec / 1000000;
    tv.tv_usec %= 1000000;
    if (bt_auto_timer) { api->time_restart(bt_auto_timer, &tv); return; }
    bt_auto_timer = api->time_new(api, &tv, [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
        a->time_free(e);
        bt_auto_timer = nullptr;
        read_bt();
        for (auto& b : bt_devs)
            if (b.path == bt_auto_path && b.connected && !b.audio_on && !bt_busy.count(b.path)) bt_call(b.path, "Connect");
    }, nullptr);
}

void bt_trust(const std::string& path) {  // a trusted device reconnects on its own: BlueZ no longer asks the agent
    try { bt_proxy(path).setProperty("Trusted").onInterface("org.bluez.Device1").toValue(true); }
    catch (const sdbus::Error&) {}
}

void bt_click(const BtDev& d) {
    if (bt_busy.count(d.path)) return;
    if (d.connected) { bt_call(d.path, "Disconnect"); return; }
    if (d.paired) {  // paired by another tool without trust (bluetoothctl, an older setup): trust it now
        if (!d.trusted) bt_trust(d.path);
        bt_call(d.path, "Connect");
        return;
    }
    bt_pairing = d.path;  // our agent accepts this one pairing for bt_pair_window_s
    bt_pairing_at = time(nullptr);
    std::string path = d.path;
    bt_call(path, "Pair", [path] { bt_trust(path); bt_call(path, "Connect"); });
}

// Pairing agent: BlueZ asks it to confirm pairings. Only a pairing the user just started from the popup is
// accepted, so nobody nearby can pair with this machine behind your back.
void bt_register_agent() {
    auto allowed = [](const sdbus::ObjectPath& dev) {
        return dev == bt_pairing && time(nullptr) - bt_pairing_at <= cfg.bt_pair_window_s;
    };
    auto reject = [] { throw sdbus::Error(sdbus::Error::Name{"org.bluez.Error.Rejected"}, "not started from niri-dots"); };
    sdbus::ObjectPath path{"/org/niridots/bluetooth_agent"};
    bt_agent = sdbus::createObject(*ybus, path);
    bt_agent->addVTable(
        sdbus::registerMethod("Release").implementedAs([] {}),
        sdbus::registerMethod("RequestPinCode").implementedAs([reject](const sdbus::ObjectPath&) -> std::string { reject(); return ""; }),
        sdbus::registerMethod("DisplayPinCode").implementedAs([](const sdbus::ObjectPath&, const std::string&) {}),
        sdbus::registerMethod("RequestPasskey").implementedAs([reject](const sdbus::ObjectPath&) -> uint32_t { reject(); return 0; }),
        sdbus::registerMethod("DisplayPasskey").implementedAs([](const sdbus::ObjectPath&, uint32_t, uint16_t) {}),
        sdbus::registerMethod("RequestConfirmation").implementedAs([allowed, reject](const sdbus::ObjectPath& d, uint32_t) { if (!allowed(d)) reject(); }),
        sdbus::registerMethod("RequestAuthorization").implementedAs([allowed, reject](const sdbus::ObjectPath& d) { if (!allowed(d)) reject(); }),
        // A device reconnecting by itself (a speaker switched on) asks here for each profile. Bonded ones were
        // accepted by you once: refusing them left the link up with no audio ("connected" but silent).
        sdbus::registerMethod("AuthorizeService").implementedAs([allowed, reject](const sdbus::ObjectPath& d, const std::string&) {
            bool known = false;
            for (auto& b : bt_devs) if (b.path == d) known = b.trusted || b.paired;
            if (!known && !allowed(d)) reject();
        }),
        sdbus::registerMethod("Cancel").implementedAs([] {}))
        .forInterface("org.bluez.Agent1");
    auto mgr = sdbus::createProxy(*ybus, sdbus::ServiceName{BLUEZ}, sdbus::ObjectPath{"/org/bluez"});
    mgr->callMethod("RegisterAgent").onInterface("org.bluez.AgentManager1").withArguments(path, std::string("NoInputNoOutput"));
    mgr->callMethod("RequestDefaultAgent").onInterface("org.bluez.AgentManager1").withArguments(path);
}

// Bluetooth and the power profile come back as you left them: BlueZ powers the adapter on at every boot and asusd
// picks a profile for the charger, so nbar remembers your last state and puts it back after login.
int64_t session_save_after;  // ms; give the restore time to land before the current state counts as yours
void set_profile(const std::string& p);

struct SaverSnap;
extern SaverSnap snap;
bool saver_on();

void session_restore() {
    session_save_after = mono_ms() + cfg.session_settle_ms;
    if (saver_on()) return;  // the saver holds them; turning it off gives yours back
    std::string b = session_get("bluetooth"), p = session_get("power_profile");
    if (!bt_adapter.empty() && !b.empty() && (b == "on") != bt_powered) bt_power(b == "on");
    if (!p.empty() && !power.empty() && p != power) set_profile(p);
}

void session_track() {  // every second: remember what you changed (not what game mode set)
    if (game || saver_on() || session_save_after == 0 || mono_ms() < session_save_after) return;
    if (!bt_adapter.empty()) session_set("bluetooth", bt_powered ? "on" : "off");
    if (!power.empty()) session_set("power_profile", power);
}

// Keyboard light follows the accent (Settings > Keyboard): asusd's Aura object, found through its object manager.
void kbd_follow_accent() {
    if (!theme.kbd_accent || !ybus) return;
    using Rgb = sdbus::Struct<uint8_t, uint8_t, uint8_t>;
    using ModeData = sdbus::Struct<uint32_t, uint32_t, Rgb, Rgb, std::string, std::string>;
    static std::unique_ptr<sdbus::IProxy> aura;
    static bool looked;
    try {
        if (!looked) {
            looked = true;
            auto root = sdbus::createProxy(*ybus, sdbus::ServiceName{"xyz.ljones.Asusd"}, sdbus::ObjectPath{"/"});
            std::map<sdbus::ObjectPath, std::map<std::string, std::map<std::string, sdbus::Variant>>> objs;
            root->callMethod("GetManagedObjects").onInterface("org.freedesktop.DBus.ObjectManager").storeResultsTo(objs);
            for (auto& [path, ifs] : objs)
                if (ifs.count("xyz.ljones.Aura")) { aura = sdbus::createProxy(*ybus, sdbus::ServiceName{"xyz.ljones.Asusd"}, path); break; }
        }
        if (!aura) return;
        ModeData d = aura->getProperty("LedModeData").onInterface("xyz.ljones.Aura").get<ModeData>();
        Rgb want{uint8_t(pal.accent >> 16), uint8_t(pal.accent >> 8 & 255), uint8_t(pal.accent & 255)};
        if (d.get<2>() == want) return;  // asusd saves its config on every change: write only when it differs
        d.get<2>() = want;
        aura->setProperty("LedModeData").onInterface("xyz.ljones.Aura").toValue(d);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: keyboard accent: %s\n", e.what()); }
}

void read_notif_history() {
    std::vector<Past> v;
    try {
        std::vector<sdbus::Struct<uint32_t, std::string, std::string, std::string, int64_t>> h;
        notifd->callMethod("History").onInterface(NOTIF_OWN).storeResultsTo(h);
        for (auto& [id, app, summary, body, t] : h) {
            if (v.size() == size_t(cfg.notif_rows)) break;
            v.push_back({id, app, summary, body, t});
        }
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: notifications: %s\n", e.what()); }
    notif_hist = v;
    dirty = true;
}

void notif_call(const char* method, bool arg = false) {  // starts nnotify via D-Bus activation if needed
    try {
        if (std::string(method) == "SetDnd") notifd->callMethod(method).onInterface(NOTIF_OWN).withArguments(arg);
        else notifd->callMethod(method).onInterface(NOTIF_OWN);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: notifications: %s\n", e.what()); }
}

// ── background apps: the StatusNotifierItem tray ─────────────────────────────
// nbar is the tray's watcher and host: apps that keep running when closed (Telegram, Discord, Steam…) register an
// item here, and the popup lists them with Open, Quit and the app's own menu (com.canonical.dbusmenu).
// shortcut: if another tray already owns the watcher name the module stays empty; add a host-only mode if needed.
constexpr const char *SNW = "org.kde.StatusNotifierWatcher", *SNI = "org.kde.StatusNotifierItem", *DBUSMENU = "com.canonical.dbusmenu";
using Pixmaps = std::vector<sdbus::Struct<int32_t, int32_t, std::vector<uint8_t>>>;
using MenuNode = sdbus::Struct<int32_t, std::map<std::string, sdbus::Variant>, std::vector<sdbus::Variant>>;
struct TrayEntry { int32_t id; std::string label; bool enabled, checked; };
struct TrayApp {
    std::string key, service, path, menu, name, id;  // key = service + path
    pid_t pid = 0;
    cairo_surface_t* icon = nullptr;  // tray_icon * S pixels; nullptr = the glyph
    std::vector<TrayEntry> entries;   // the app's own menu, read when expanded
    std::unique_ptr<sdbus::IProxy> proxy, menu_proxy;
    ~TrayApp() { if (icon) cairo_surface_destroy(icon); }
    bool has_menu() const { return !menu.empty() && menu != "/" && menu != "/NO_DBUSMENU"; }
};
std::vector<std::unique_ptr<TrayApp>> tray;
std::unique_ptr<sdbus::IObject> tray_watcher;
std::unique_ptr<sdbus::IProxy> tray_bus;  // org.freedesktop.DBus: owners going away
std::string tray_expanded;                // key of the app whose menu shows in the popup

std::string no_mnemonic(const std::string& s) {  // "_Quit" -> "Quit", "a__b" -> "a_b"
    std::string r;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '_') { r += s[i]; continue; }
        if (i + 1 < s.size() && s[i + 1] == '_') { r += '_'; i++; }
    }
    return r;
}

bool starts_with_word(const std::string& label, const std::vector<std::string>& words) {
    std::string l = label;
    for (auto& c : l) c = char(tolower((unsigned char)c));
    for (auto& w : words) if (l.rfind(w, 0) == 0) return true;
    return false;
}

// The item's ARGB pixmap closest to (not below) `px`, as a px×px surface. Pixels come in network byte order.
cairo_surface_t* pixmap_icon(const Pixmaps& pm, int px) {
    const Pixmaps::value_type* best = nullptr;
    for (auto& p : pm) {
        int w = p.get<0>(), h = p.get<1>();
        if (w <= 0 || h <= 0 || p.get<2>().size() < size_t(w) * h * 4) continue;
        if (!best || (best->get<0>() < px ? w > best->get<0>() : w >= px && w < best->get<0>())) best = &p;
    }
    if (!best) return nullptr;
    int w = best->get<0>(), h = best->get<1>();
    const auto& d = best->get<2>();
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_surface_flush(s);
    unsigned char* out = cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t* q = &d[(size_t(y) * w + x) * 4];
            uint32_t a = q[0], pm_ = a * 257;  // premultiply: c * a / 255
            uint32_t r = (q[1] * pm_) >> 16, g = (q[2] * pm_) >> 16, b = (q[3] * pm_) >> 16;
            uint32_t v = a << 24 | r << 16 | g << 8 | b;
            memcpy(out + size_t(y) * stride + size_t(x) * 4, &v, 4);
        }
    cairo_surface_mark_dirty(s);
    return to_square(s, px, false);
}

void tray_read(TrayApp& a) {
    std::map<std::string, sdbus::Variant> p;
    try {
        a.proxy->callMethod("GetAll").onInterface("org.freedesktop.DBus.Properties").withTimeout(std::chrono::milliseconds(cfg.tray_call_ms))
            .withArguments(std::string(SNI)).storeResultsTo(p);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: tray item %s: %s\n", a.key.c_str(), e.what()); return; }
    std::string title = prop<std::string>(p, "Title", ""), comm = a.pid > 0 ? read_line("/proc/" + std::to_string(a.pid) + "/comm") : "";
    a.id = prop<std::string>(p, "Id", "");
    a.name = !title.empty() ? title : !comm.empty() ? comm : !a.id.empty() ? a.id : a.service;
    a.menu = prop<sdbus::ObjectPath>(p, "Menu", sdbus::ObjectPath{"/"});
    int px = int(cfg.tray_icon * S + 0.5);
    cairo_surface_t* icon = pixmap_icon(prop<Pixmaps>(p, "IconPixmap", {}), px);
    std::string name = prop<std::string>(p, "IconName", ""), dir = prop<std::string>(p, "IconThemePath", "");
    // shortcut: an icon found only as svg shows the glyph (the bar does not link librsvg); tray apps send a pixmap or png
    if (!icon && !name.empty()) {
        std::string f = !dir.empty() && access((dir + "/" + name + ".png").c_str(), R_OK) == 0 ? dir + "/" + name + ".png"
                                                                                           : IconTheme(default_icon_theme(), px).find(name, true);
        if (f.ends_with(".png")) icon = to_square(load_image(f), px, false);
    }
    if (a.icon) cairo_surface_destroy(a.icon);
    a.icon = icon;
}

void saver_apps();
std::string app_scope(int pid);
void systemctl_user(const std::vector<std::string>& args);
void saver_save();
extern std::set<std::string> saver_paused;
std::set<std::string> saver_woken;  // paused apps opened from the list: awake until the saver turns off

struct TraySkip { std::string service, path, id; };
std::vector<TraySkip> tray_skipped;             // hidden in Settings > Bar; never in the list, never paused by the saver
std::vector<std::string> tray_hidden_applied;   // the hidden list the bar went by last
bool tray_hides(const std::string& id) { return std::find(theme.tray_hidden.begin(), theme.tray_hidden.end(), id) != theme.tray_hidden.end(); }

void tray_add(const std::string& service, const std::string& path);
void tray_changed();
void tray_apply_hidden() {  // Settings changed the hidden list: shown ones come back, newly hidden ones leave
    tray_hidden_applied = theme.tray_hidden;
    auto skipped = std::move(tray_skipped);
    tray_skipped.clear();
    for (auto& s : skipped) tray_add(s.service, s.path);  // back in the list, or skipped again
    size_t n = tray.size();
    std::erase_if(tray, [](auto& a) {
        if (!tray_hides(a->id)) return false;
        tray_skipped.push_back({a->service, a->path, a->id});
        if (a->key == tray_expanded) tray_expanded.clear();
        return true;
    });
    if (tray.size() != n) tray_changed();
}

void tray_changed() {  // the list or an item changed: redraw the bar, and the popup at its new height
    dirty = true;
    if (theme.saver > 0) saver_apps();
    if (pop == P_TRAY) { if (tray.empty()) close_popup(); else popup_resize(); }
}

void tray_add(const std::string& service, const std::string& path) {
    std::string key = service + path;
    for (auto& a : tray) if (a->key == key) return;
    auto a = std::make_unique<TrayApp>();
    a->key = key;
    a->service = service;
    a->path = path;
    try {
        uint32_t pid = 0;
        tray_bus->callMethod("GetConnectionUnixProcessID").onInterface("org.freedesktop.DBus").withArguments(service).storeResultsTo(pid);
        a->pid = pid_t(pid);
        a->proxy = sdbus::createProxy(*sbus, sdbus::ServiceName{service}, sdbus::ObjectPath{path});
        TrayApp* raw = a.get();
        for (auto sig : {"NewIcon", "NewTitle", "NewStatus", "NewToolTip", "NewAttentionIcon"})
            a->proxy->uponSignal(sig).onInterface(SNI).call([raw] { tray_read(*raw); tray_changed(); });
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: tray item %s: %s\n", key.c_str(), e.what()); return; }
    tray_read(*a);
    if (tray_hides(a->id)) {  // hidden, not touched; kept so showing it again needs no app restart
        if (std::none_of(tray_skipped.begin(), tray_skipped.end(), [&](auto& s) { return s.service + s.path == key; }))
            tray_skipped.push_back({service, path, a->id});
        return;
    }
    tray.push_back(std::move(a));
    tray_watcher->emitSignal("StatusNotifierItemRegistered").onInterface(SNW).withArguments(key);
    tray_changed();
}

void tray_remove_service(const std::string& service) {
    std::erase_if(tray_skipped, [&](auto& s) { return s.service == service; });
    size_t n = tray.size();
    std::erase_if(tray, [&](auto& a) {
        if (a->service != service) return false;
        if (a->key == tray_expanded) tray_expanded.clear();
        tray_watcher->emitSignal("StatusNotifierItemUnregistered").onInterface(SNW).withArguments(a->key);
        return true;
    });
    if (tray.size() != n) tray_changed();
}

void tray_read_menu(TrayApp& a) {
    a.entries.clear();
    if (!a.has_menu()) return;
    try {
        if (!a.menu_proxy) a.menu_proxy = sdbus::createProxy(*sbus, sdbus::ServiceName{a.service}, sdbus::ObjectPath{a.menu});
        auto timeout = std::chrono::milliseconds(cfg.tray_call_ms);
        try { a.menu_proxy->callMethod("AboutToShow").onInterface(DBUSMENU).withTimeout(timeout).withArguments(int32_t(0)); }
        catch (const sdbus::Error&) {}  // optional: some apps fill their menu only now
        uint32_t revision;
        MenuNode root;
        a.menu_proxy->callMethod("GetLayout").onInterface(DBUSMENU).withTimeout(timeout)
            .withArguments(int32_t(0), int32_t(1), std::vector<std::string>{}).storeResultsTo(revision, root);
        // shortcut: top level only, submenus are left out; no tray app here nests its menu
        for (auto& v : root.get<2>()) {
            if (!v.containsValueOfType<MenuNode>()) continue;
            MenuNode n = v.get<MenuNode>();
            auto& pr = n.get<1>();
            std::string label = no_mnemonic(prop<std::string>(pr, "label", ""));
            if (label.empty() || !prop(pr, "visible", true) || prop<std::string>(pr, "type", "") == "separator" ||
                prop<std::string>(pr, "children-display", "") == "submenu") continue;
            a.entries.push_back({n.get<0>(), label, prop(pr, "enabled", true), prop<int32_t>(pr, "toggle-state", 0) == 1});
        }
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: tray menu of %s: %s\n", a.name.c_str(), e.what()); }
}

void tray_menu_click(TrayApp& a, int32_t id) {
    if (!a.menu_proxy) return;
    try {
        a.menu_proxy->callMethodAsync("Event").onInterface(DBUSMENU).withTimeout(std::chrono::milliseconds(cfg.tray_call_ms))
            .withArguments(id, std::string("clicked"), sdbus::Variant(int32_t(0)), uint32_t(time(nullptr)))
            .uponReplyInvoke([](std::optional<sdbus::Error>) {});  // a quitting app may never answer
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: tray menu: %s\n", e.what()); }
}

const TrayEntry* tray_find(TrayApp& a, const std::vector<std::string>& words) {
    if (a.entries.empty()) tray_read_menu(a);
    for (auto& e : a.entries) if (e.enabled && starts_with_word(e.label, words)) return &e;
    return nullptr;
}

// Battery saver paused it: wake it before talking to it (a frozen app answers nothing and can't even quit).
// It stays awake until the saver turns off.
void saver_wake(const TrayApp& a) {
    std::string sc = a.pid > 0 ? app_scope(a.pid) : "";
    if (!saver_paused.count(sc)) return;
    systemctl_user({"thaw", sc});
    saver_paused.erase(sc);
    saver_woken.insert(sc);
    saver_save();
}

void tray_open(TrayApp& a) {  // the app's main window; apps that ignore Activate get their menu's "Open" / "Show"
    saver_wake(a);
    std::string key = a.key;
    try {
        a.proxy->callMethodAsync("Activate").onInterface(SNI).withTimeout(std::chrono::milliseconds(cfg.tray_call_ms))
            .withArguments(int32_t(0), int32_t(0))
            .uponReplyInvoke([key](std::optional<sdbus::Error> e) {
                if (!e) return;
                for (auto& t : tray)
                    if (t->key == key) if (const TrayEntry* o = tray_find(*t, txt.tray_open_words)) tray_menu_click(*t, o->id);
            });
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: tray open: %s\n", e.what()); }
}

void tray_quit(TrayApp& a) {  // the app's own Quit (it saves and exits cleanly), else SIGTERM
    saver_wake(a);
    if (const TrayEntry* q = tray_find(a, txt.tray_quit_words)) tray_menu_click(a, q->id);
    else if (a.pid > 0) kill(a.pid, SIGTERM);
}

void tray_init() {
    try {
        tray_bus = sdbus::createProxy(*sbus, sdbus::ServiceName{"org.freedesktop.DBus"}, sdbus::ObjectPath{"/org/freedesktop/DBus"});
        tray_bus->uponSignal("NameOwnerChanged").onInterface("org.freedesktop.DBus")
            .call([](const std::string& name, const std::string&, const std::string& now) { if (now.empty()) tray_remove_service(name); });
        tray_watcher = sdbus::createObject(*sbus, sdbus::ObjectPath{"/StatusNotifierWatcher"});
        tray_watcher->addVTable(
            sdbus::registerMethod("RegisterStatusNotifierItem").implementedAs([](const std::string& s) {
                std::string sender = tray_watcher->getCurrentlyProcessedMessage().getSender();
                if (!s.empty() && s[0] == '/') tray_add(sender, s);  // libappindicator sends its object path
                else tray_add(s.empty() ? sender : s, "/StatusNotifierItem");
            }),
            sdbus::registerMethod("RegisterStatusNotifierHost").implementedAs([](const std::string&) {}),
            sdbus::registerProperty("RegisteredStatusNotifierItems").withGetter([] {
                std::vector<std::string> v;
                for (auto& a : tray) v.push_back(a->key);
                return v;
            }),
            sdbus::registerProperty("IsStatusNotifierHostRegistered").withGetter([] { return true; }),
            sdbus::registerProperty("ProtocolVersion").withGetter([] { return int32_t(0); }),
            sdbus::registerSignal("StatusNotifierItemRegistered").withParameters<std::string>(),
            sdbus::registerSignal("StatusNotifierItemUnregistered").withParameters<std::string>(),
            sdbus::registerSignal("StatusNotifierHostRegistered"))
            .forInterface(SNW);
        sbus->requestName(sdbus::ServiceName{SNW});
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: tray: %s\n", e.what()); }
}

void bus_pump() {
    try {
        if (sbus) while (sbus->processPendingEvent()) {}
        if (ybus) while (ybus->processPendingEvent()) {}
    } catch (const sdbus::Error& e) {
        fprintf(stderr, "nbar: dbus: %s\n", e.what());
    }
}

void bus_watch(sdbus::IConnection& c) {
    auto pd = c.getEventLoopPollData();
    auto cb = [](pa_mainloop_api*, pa_io_event*, int fd, pa_io_event_flags_t, void* efd) {
        if (efd) { uint64_t v; (void)!read(fd, &v, sizeof v); }  // drain the wakeup eventfd
        bus_pump();
    };
    api->io_new(api, pd.fd, PA_IO_EVENT_INPUT, cb, nullptr);
    if (pd.eventFd >= 0) {
        fcntl(pd.eventFd, F_SETFL, fcntl(pd.eventFd, F_GETFL) | O_NONBLOCK);
        api->io_new(api, pd.eventFd, PA_IO_EVENT_INPUT, cb, (void*)1);
    }
}

template <class F> void on_props(sdbus::IProxy& p, F f) {
    p.uponSignal("PropertiesChanged").onInterface("org.freedesktop.DBus.Properties")
        .call([f](const std::string&, const Props&, const std::vector<std::string>&) { f(); });
}

void bat_notify(int pct) {
    if (!notifd) return;
    char body[96];
    snprintf(body, sizeof body, txt.bat_body.c_str(), pct);
    int32_t timeout = pct <= cfg.bat_sticky_from ? 0 : -1;  // 0 = until dismissed
    try {
        notifd->callMethodAsync("Notify").onInterface("org.freedesktop.Notifications")
            .withArguments(std::string("nbar"), uint32_t(0), txt.bat_icon, txt.bat_title, std::string(body),
                           std::vector<std::string>{}, std::map<std::string, sdbus::Variant>{{"urgency", sdbus::Variant(uint8_t(2))}}, timeout)
            .uponReplyInvoke([](std::optional<sdbus::Error>, uint32_t) {});
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: battery notify: %s\n", e.what()); }
}

void notify(const std::string& icon, const std::string& title, const std::string& body) {  // a plain one, through nnotify
    if (!notifd) return;
    try {
        notifd->callMethodAsync("Notify").onInterface("org.freedesktop.Notifications")
            .withArguments(std::string("nbar"), uint32_t(0), icon, title, body, std::vector<std::string>{}, std::map<std::string, sdbus::Variant>{}, int32_t(-1))
            .uponReplyInvoke([](std::optional<sdbus::Error>, uint32_t) {});
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: notify: %s\n", e.what()); }
}

// Once a week (first bar start of an ISO week): last 7 days as a notification (theme wellbeing.weekly_report).
void wb_weekly_report() {
    std::string week = wb_date(0, "%G-W%V");
    if (!theme.wb_report || !notifd || session_get("wellbeing_report") == week) return;
    session_set("wellbeing_report", week);
    std::vector<std::map<std::string, int64_t>> days;
    for (int d = 1; d <= 7; d++) days.push_back(wb_load(wb_date(d)));
    WbWeek w = wb_week(days);
    if (w.total < 60000) return;  // nothing worth reporting
    std::string top;
    for (auto& [a, ms] : wb_top(w.apps, cfg.st_top_week)) top += (top.empty() ? "" : ", ") + a;
    char body[256];
    snprintf(body, sizeof body, txt.st_report_fmt.c_str(), fmt_dur(w.total).c_str(), fmt_dur(w.avg).c_str(), top.c_str());
    try {
        notifd->callMethodAsync("Notify").onInterface("org.freedesktop.Notifications")
            .withArguments(std::string("nbar"), uint32_t(0), std::string("preferences-desktop"), txt.st_report_title, std::string(body),
                           std::vector<std::string>{}, std::map<std::string, sdbus::Variant>{}, int32_t(0))
            .uponReplyInvoke([](std::optional<sdbus::Error>, uint32_t) {});
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: weekly report: %s\n", e.what()); }
}

void bat_suspend_now() {  // nidle locks the screen before the sleep goes through
    try {
        auto mgr = sdbus::createProxy(*ybus, sdbus::ServiceName{"org.freedesktop.login1"}, sdbus::ObjectPath{"/org/freedesktop/login1"});
        mgr->callMethod("Suspend").onInterface("org.freedesktop.login1.Manager").withArguments(false);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: battery suspend: %s\n", e.what()); }
}

struct PendingDev {
    bool is_mmc = false;
    uint32_t usb_id = 0;
    std::string name, detail, cat, mmc_dev;
};
std::list<PendingDev> dev_queue;
std::set<uint32_t> dev_pending_usb;
std::set<std::string> dev_pending_mmc, notified_usb_sys, known_ext_displays, known_tb_sys;
PendingDev dev_prompt_cur;

bool nlock_screen_active() {
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/proc", ec)) {
        std::string pid = e.path().filename();
        if (pid.empty() || !std::isdigit(static_cast<unsigned char>(pid[0]))) continue;
        if (read_line(e.path() / "comm") != "nlock") continue;
        std::ifstream cf(e.path() / "cmdline", std::ios::binary);
        std::string cmd((std::istreambuf_iterator<char>(cf)), {});
        if (cmd.find("--unlock") == std::string::npos) return true;
    }
    return false;
}

void dev_finish_one(char res) {
    restore_after_unlock_prompt();
    if (dev_prompt_cur.is_mmc) dev_pending_mmc.erase(dev_prompt_cur.mmc_dev);
    else dev_pending_usb.erase(dev_prompt_cur.usb_id);
    std::string err;
    if (res == 'A' || res == 'T') {
        bool perm = res == 'T';
        bool ok = dev_prompt_cur.is_mmc ? true : usbguard_apply_device(dev_prompt_cur.usb_id, 0, perm, &err, ybus.get());
        if (ok) {
            log_gate_event({0, dev_prompt_cur.name, dev_prompt_cur.detail, perm ? "trust" : "allow"});
            notify("drive-removable-media", txt.dev_allow_title, dev_prompt_cur.name);
        } else {
            notify("dialog-warning", txt.dev_err_title, err.empty() ? txt.dev_reject_title : err);
        }
    } else {
        bool ok = true;
        if (!dev_prompt_cur.is_mmc) ok = usbguard_apply_device(dev_prompt_cur.usb_id, 2, false, &err, ybus.get());
        else {
            auto drives = read_external_drives();
            enrich_drives_udisks(drives, ybus.get());
            for (auto& dr : drives) if (dr.dev_name == dev_prompt_cur.mmc_dev) ok = udisks_eject_drive(dr, &err, ybus.get());
        }
        if (ok) {
            log_gate_event({0, dev_prompt_cur.name, dev_prompt_cur.detail, "reject"});
            char body[192];
            snprintf(body, sizeof body, txt.dev_reject_body.c_str(), dev_prompt_cur.name.c_str());
            notify("dialog-warning", txt.dev_reject_title, body);
        } else {
            notify("dialog-warning", txt.dev_err_title, err.empty() ? txt.dev_reject_title : err);
        }
    }
    if (app_lock.active) {
        if (uint64_t snap = find_pinned_win(app_lock, win_app)) niri_focus_window(snap);
        else { app_lock.win_id = 0; lock_shield_show(); }
    }
    dev_prompt_cur = {};
    dev_gate_pump();
}

extern wl_surface* bsurf;

void dev_gate_pump() {
    if (dev_prompt_pid > 0 || unlock_pid > 0 || dev_queue.empty() || nlock_screen_active() || bsurf) return;
    dev_prompt_cur = dev_queue.front();
    dev_queue.pop_front();
    prepare_for_unlock_prompt();
    int pfd[2];
    if (pipe2(pfd, O_NONBLOCK) != 0) { dev_finish_one('R'); return; }
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    std::string fds = std::to_string(pfd[1]), tout = std::to_string(theme.device_gate_timeout);
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    sigset_t none, def;
    sigemptyset(&none);
    sigemptyset(&def);
    sigaddset(&def, SIGCHLD);
    posix_spawnattr_setsigmask(&a, &none);
    posix_spawnattr_setsigdefault(&a, &def);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSID);
    char* argv[] = {const_cast<char*>(cfg.locker.c_str()), const_cast<char*>("--unlock-device"), const_cast<char*>(dev_prompt_cur.name.c_str()),
                    const_cast<char*>("--detail"), const_cast<char*>(dev_prompt_cur.detail.c_str()),
                    const_cast<char*>("--timeout"), const_cast<char*>(tout.c_str()),
                    const_cast<char*>("--fd"), const_cast<char*>(fds.c_str()), nullptr};
    pid_t pid = 0;
    int rc = posix_spawnp(&pid, cfg.locker.c_str(), nullptr, &a, argv, environ);
    posix_spawnattr_destroy(&a);
    close(pfd[1]);
    if (rc != 0) {
        close(pfd[0]);
        fprintf(stderr, "nbar: cannot run %s: %s\n", cfg.locker.c_str(), strerror(rc));
        notify("dialog-warning", txt.dev_reject_title, txt.dev_no_auth);
        dev_finish_one('R');
        return;
    }
    dev_prompt_pid = pid;
    dev_prompt_fd = pfd[0];
    dev_prompt_io = api->io_new(api, dev_prompt_fd, pa_io_event_flags_t(PA_IO_EVENT_INPUT | PA_IO_EVENT_HANGUP),
        [](pa_mainloop_api* m, pa_io_event* e, int fd, pa_io_event_flags_t, void*) {
            char buf[16];
            ssize_t n = read(fd, buf, sizeof buf);
            char res = 'R';
            bool done = n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR);
            if (n > 0) {
                for (ssize_t i = 0; i < n; i++)
                    if (buf[i] == 'A' || buf[i] == 'T' || buf[i] == 'R') { res = buf[i]; done = true; break; }
            }
            if (done) {
                m->io_free(e);
                close(fd);
                dev_prompt_io = nullptr;
                dev_prompt_fd = -1;
                dev_prompt_pid = 0;
                dev_finish_one(res);
            }
        }, nullptr);
}

std::string fmt_dev_msg(const std::string& fmt, const std::string& a, const std::string& b) {
    char buf[224];
    snprintf(buf, sizeof buf, fmt.c_str(), a.c_str(), b.c_str());
    return buf;
}

void usbguard_handle_spec(uint32_t id, uint32_t ev, const std::string& target, const UsbRuleSpec& sp) {
    if (ev == 3) {  // Remove
        dev_pending_usb.erase(id);
        dev_queue.remove_if([&](const PendingDev& d) { return !d.is_mmc && d.usb_id == id; });
        if (dev_prompt_pid > 0 && !dev_prompt_cur.is_mmc && dev_prompt_cur.usb_id == id) kill(dev_prompt_pid, SIGTERM);
        return;
    }
    if ((ev != 0 && ev != 1) || !sp.valid) return;
    std::string cat;
    bool has_st = false;
    UsbClass cls = classify_usb("", sp.ifaces, &cat, &has_st);
    bool internal_fixed = false;
    std::string full_name = sp.name;
    for (auto& u : read_usb_devices("/sys/bus/usb/devices", true)) {
        if ((u.vid + ":" + u.pid) == sp.vid_pid && (sp.via_port.empty() || u.sysname == sp.via_port)) {
            internal_fixed = u.removable == "fixed";
            if (full_name.empty()) full_name = dev_trim(u.vendor + " " + u.product);
            break;
        }
    }
    if (internal_fixed || cls == USB_HUB) return;
    if (full_name.empty()) full_name = sp.vid_pid.empty() ? "USB Device" : sp.vid_pid;
    if (target == "block") {
        if (!theme.device_gate || !should_gate_usb(theme.device_gate_mode, theme.device_gate_strict_hid, internal_fixed, cls, has_st)) {
            std::string err;
            if (usbguard_apply_device(id, 0, false, &err, ybus.get())) {
                log_gate_event({0, full_name, cat, "auto"});
                notify("drive-removable-media", txt.dev_connected_title, fmt_dev_msg(txt.dev_auto_fmt, full_name, cat));
            } else {
                notify("dialog-warning", txt.dev_err_title, err.empty() ? full_name : err);
            }
            return;
        }
        if (dev_pending_usb.count(id)) return;
        std::string detail = cat + (sp.vid_pid.empty() ? "" : " · " + sp.vid_pid) + (sp.via_port.empty() ? "" : " · " + sp.via_port);
        dev_pending_usb.insert(id);
        dev_queue.push_back({false, id, full_name, detail, cat, ""});
        if (nlock_screen_active() || bsurf || dev_prompt_pid > 0 || unlock_pid > 0) {
            char b[192];
            snprintf(b, sizeof b, txt.dev_waiting_fmt.c_str(), full_name.c_str());
            notify("drive-removable-media", txt.dev_connected_title, b);
        }
        dev_gate_pump();
    } else if (ev == 1 && target == "allow") {
        log_gate_event({0, full_name, cat, "allow"});
        notify("drive-removable-media", txt.dev_connected_title, fmt_dev_msg(txt.dev_trusted_fmt, full_name, cat));
    } else if (ev == 1 && target == "reject") {
        log_gate_event({0, full_name, cat, "blocked"});
        notify("dialog-warning", txt.dev_connected_title, fmt_dev_msg(txt.dev_blocked_fmt, full_name, cat));
    }
}

void usbguard_sync_blocked() {
    if (!ybus) return;
    for (auto& sp : usbguard_list_devices("match", ybus.get()))
        if (sp.target == "block") usbguard_handle_spec(sp.id, 0, "block", sp);
}

void usbguard_on_signal(sdbus::Message msg) {
    try {
        uint32_t id = 0, ev = 0;
        std::string target, rule;
        msg >> id >> ev;
        if (msg.peekType().first == 'u') {
            uint32_t t = 1;
            msg >> t;
            target = t == 0 ? "allow" : t == 2 ? "reject" : "block";
        } else {
            msg >> target;
        }
        msg >> rule;
        usbguard_handle_spec(id, ev, target, parse_usbguard_rule(rule));
    } catch (const sdbus::Error&) {}
}

void udev_gate_cb(pa_mainloop_api*, pa_io_event*, int fd, pa_io_event_flags_t, void*) {
    for (auto& msg : drain_udev_monitor_all(fd)) {
        std::string act = uevent_field(msg, "ACTION");
        std::string sub = uevent_field(msg, "SUBSYSTEM");
        if (sub == "usb" && uevent_field(msg, "DEVTYPE") == "usb_device") {
            std::string dp = uevent_field(msg, "DEVPATH");
            size_t slash = dp.rfind('/');
            std::string sys = slash == std::string::npos ? dp : dp.substr(slash + 1);
            if (act == "remove") { notified_usb_sys.erase(sys); continue; }
            if (act == "add" && !sys.empty() && !notified_usb_sys.count(sys) && !usbguard_available(ybus.get())) {
                for (auto& u : read_usb_devices("/sys/bus/usb/devices", false)) {
                    if (u.sysname != sys || u.cls == USB_HUB) continue;
                    notified_usb_sys.insert(sys);
                    std::string nm = dev_trim(u.product.empty() ? (u.vendor + " " + u.vid + ":" + u.pid) : u.product);
                    log_gate_event({0, nm, u.category, "auto"});
                    notify("drive-removable-media", txt.dev_connected_title, fmt_dev_msg(txt.dev_hint_fmt, nm, u.category));
                    break;
                }
            }
        } else if (sub == "block" && act == "add") {
            for (auto& d : read_external_drives()) {
                if (!d.mmc || dev_pending_mmc.count(d.dev_name)) continue;
                std::string name = d.model.empty() ? "SD / MMC Card" : d.model;
                std::string detail = "SD/MMC · " + format_dev_bytes(d.size_bytes) + " · " + d.dev_path;
                if (theme.device_gate && theme.device_gate_mmc) {
                    dev_pending_mmc.insert(d.dev_name);
                    dev_queue.push_back({true, 0, name, detail, "SD/MMC", d.dev_name});
                    dev_gate_pump();
                } else {
                    log_gate_event({0, name, detail, "auto"});
                    notify("drive-removable-media", txt.dev_connected_title, name);
                }
            }
        } else if (sub == "thunderbolt") {
            auto cur = read_thunderbolt_devices();
            std::set<std::string> now_tb;
            for (auto& t : cur) {
                now_tb.insert(t.sysname);
                if (act == "add" && !known_tb_sys.count(t.sysname)) {
                    std::string nm = t.name.empty() ? t.sysname : t.name;
                    notify("drive-removable-media", txt.dev_tb_title, nm + (t.authorized ? "" : " (authorization required)"));
                }
            }
            known_tb_sys = std::move(now_tb);
        } else if (sub == "drm" && act == "change") {
            auto cur = read_external_displays();
            std::set<std::string> now_disp;
            for (auto& d : cur) {
                now_disp.insert(d.name);
                if (!known_ext_displays.count(d.name))
                    notify("video-display", txt.dev_display_title, d.model.empty() ? d.name : (d.name + " · " + d.model));
            }
            known_ext_displays = std::move(now_disp);
        }
    }
}

void dbus_init() {
    try {
        sbus = sdbus::createSessionBusConnection();
        mpris = sdbus::createProxy(*sbus, sdbus::ServiceName{"org.mpris.MediaPlayer2.playerctld"}, sdbus::ObjectPath{"/org/mpris/MediaPlayer2"});
        on_props(*mpris, read_music);
        notifd = sdbus::createProxy(*sbus, sdbus::ServiceName{"org.freedesktop.Notifications"}, sdbus::ObjectPath{"/org/freedesktop/Notifications"});
        notifd->uponSignal("Changed").onInterface(NOTIF_OWN).call([](bool d, uint32_t n) {
            set(dnd_on, d);
            set(notif_count, int(n));
            if (pop == P_NOTIF || panel_open) read_notif_history();
        });
        bus_watch(*sbus);
        tray_init();
        read_music();
        bool running = false;  // ask the daemon only if it is up, so the bar never starts it at login
        auto dbus = sdbus::createProxy(*sbus, sdbus::ServiceName{"org.freedesktop.DBus"}, sdbus::ObjectPath{"/org/freedesktop/DBus"});
        dbus->callMethod("NameHasOwner").onInterface("org.freedesktop.DBus").withArguments(std::string("org.freedesktop.Notifications")).storeResultsTo(running);
        if (running) {
            bool d; uint32_t n;
            notifd->callMethod("State").onInterface(NOTIF_OWN).storeResultsTo(d, n);
            set(dnd_on, d);
            set(notif_count, int(n));
        }
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: session bus: %s\n", e.what()); }
    try {
        ybus = sdbus::createSystemBusConnection();
        ppd = sdbus::createProxy(*ybus, sdbus::ServiceName{PPD}, sdbus::ObjectPath{"/net/hadess/PowerProfiles"});
        nm = sdbus::createProxy(*ybus, sdbus::ServiceName{NM}, sdbus::ObjectPath{"/org/freedesktop/NetworkManager"});
        login = sdbus::createProxy(*ybus, sdbus::ServiceName{"org.freedesktop.login1"}, sdbus::ObjectPath{"/org/freedesktop/login1/session/auto"});
        on_props(*ppd, read_power);
        on_props(*nm, read_net);
        bus_watch(*ybus);
        read_power();
        read_net();
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: system bus: %s\n", e.what()); }
    try {
        std::vector<sdbus::ObjectPath> devs;
        if (nm) nm->callMethod("GetDevices").onInterface(NM).storeResultsTo(devs);
        for (auto& d : devs) {
            auto p = sdbus::createProxy(*ybus, sdbus::ServiceName{NM}, d);
            sdbus::Variant t = p->getProperty("DeviceType").onInterface("org.freedesktop.NetworkManager.Device");
            if (t.get<uint32_t>() != 2) continue;  // NM_DEVICE_TYPE_WIFI
            wifi_dev = d;
            wdev = std::move(p);
            on_props(*wdev, [] { if (pop == P_WIFI) read_aps(); });
            break;
        }
        nmset = sdbus::createProxy(*ybus, sdbus::ServiceName{NM}, sdbus::ObjectPath{"/org/freedesktop/NetworkManager/Settings"});
        for (auto sig : {"NewConnection", "ConnectionRemoved"})
            nmset->uponSignal(sig).onInterface("org.freedesktop.NetworkManager.Settings")
                .call([](const sdbus::ObjectPath&) { if (pop == P_WIFI) { read_saved(); read_aps(); } });
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: wifi device: %s\n", e.what()); }
    try {
        bluez_root = sdbus::createProxy(*ybus, sdbus::ServiceName{BLUEZ}, sdbus::ObjectPath{"/"});
        ybus->addMatch("type='signal',sender='org.bluez'", [](sdbus::Message) { bt_changed(); });
        read_bt();
        if (!bt_adapter.empty()) bt_register_agent();
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: bluetooth: %s\n", e.what()); }
    for (auto& d : read_external_displays()) known_ext_displays.insert(d.name);
    for (auto& t : read_thunderbolt_devices()) known_tb_sys.insert(t.sysname);
    try {
        if (ybus) {
            ybus->addMatch("type='signal',interface='org.usbguard.Devices1',member='DevicePresenceChanged'", usbguard_on_signal);
            ybus->addMatch("type='signal',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.usbguard1'",
                [](sdbus::Message m) {
                    std::string n, o, nw;
                    try { m >> n >> o >> nw; if (!nw.empty()) usbguard_sync_blocked(); } catch (const sdbus::Error&) {}
                });
            usbguard_sync_blocked();
        }
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: usbguard: %s\n", e.what()); }
}

// ── drawing ──────────────────────────────────────────────────────────────────
enum Act { NONE, WS, MUSIC, VOL, BRI, NET, NOTIF, POWER, REC, BT, CLOCK, SYS, GAME, TIME, COPY, TRAY, TIMER, LOCK };
struct Seg { std::string text; Act act = NONE; uint64_t arg = 0; bool dot = false, on = false; uint32_t c = 0; int maxw = 0, w = 0;
            int drop = 0;          // > 0: may be hidden when the bar is too narrow, highest first
            std::string compact;   // shorter text used before anything is hidden
};
using Group = std::vector<Seg>;

enum PAct { PA_PREV, PA_PLAY, PA_NEXT, PA_SEEK, PA_WIFI_TOGGLE, PA_CONNECT, PA_FORGET, PA_SETTINGS, PA_DND, PA_CLEAR, PA_BT_POWER, PA_BT_DEV, PA_BT_SETTINGS, PA_SINK, PA_SOURCE, PA_MUTE, PA_VOL, PA_CAL_PREV, PA_CAL_NEXT, PA_CAL_TODAY, PA_ST_DAY,
            PA_TRAY_EXPAND, PA_TRAY_OPEN, PA_TRAY_QUIT, PA_TRAY_ITEM,
            PA_TM_TAB, PA_SW_TOGGLE, PA_SW_LAP, PA_SW_RESET, PA_CD_PRESET, PA_CD_TOGGLE, PA_CD_MINUS, PA_CD_PLUS, PA_CD_RESET,
            PA_SHUFFLE, PA_LOOP, PA_PLAYER_PREV, PA_PLAYER_NEXT };
struct PHit { double x0, y0, x1, y1; PAct act; int idx; };
std::vector<PHit> phits;

// Lays out markup; maxw <= 0 means no width limit. Returns the pixel size.
std::pair<int, int> layout(PangoLayout* L, const std::string& markup, int maxw = 0) {
    pango_layout_set_width(L, maxw > 0 ? maxw * PANGO_SCALE : -1);
    pango_layout_set_markup(L, markup.c_str(), -1);
    int w, h;
    pango_layout_get_pixel_size(L, &w, &h);
    return {w, h};
}

void show(cairo_t* cr, PangoLayout* L, double x, double y, uint32_t c) {
    rgb(cr, c);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, L);
}

int gap(const Seg& a, const Seg& b) { return a.dot && b.dot ? cfg.ws_gap : cfg.seg_gap; }

bool music_visible() { return mus.status == "Playing" || (pop == P_MUSIC && !mus.status.empty()); }

bool saver_hides(const std::string& module);
bool shows(const std::string& module) { return bar_shows(module) && !saver_hides(module); }  // Settings, then the saver

// One bar's items; its workspaces are its screen's ("" = every screen's).
void build(std::vector<Group>& left, std::vector<Group>& center, std::vector<Group>& right, const std::string& out = "") {
    Group ws;
    for (auto& w : workspaces)
        if (out.empty() || w.output == out) ws.push_back({.act = WS, .arg = w.id, .dot = true, .on = w.active,
                      .c = w.active ? pal.accent : w.occupied ? pal.text : pal.muted});
    if (!ws.empty() && shows("workspaces")) left.push_back(ws);
    if (music_visible() && shows("music")) {
        std::string m = mus.title.empty() ? mus.status : mus.title;
        if (!mus.artist.empty()) m += " — " + mus.artist;
        left.push_back({{.text = col(pal.accent, txt.music) + "  " + esc(m), .act = MUSIC, .maxw = cfg.music_max_w}});
    }

    if (!rec_text.empty()) center.push_back({{.text = txt.rec + " " + rec_text, .act = REC, .c = pal.warn}});  // click stops
    if (!copy_text.empty()) center.push_back({{.text = txt.copy + " " + copy_text, .act = COPY, .c = pal.accent}});  // click shows it
    if (app_lock.active) center.push_back({{.text = txt.lock + " " + esc(app_label(app_lock.app_id)), .act = LOCK, .c = pal.accent, .maxw = cfg.app_lock_pill_max_w, .compact = txt.lock}});  // click unlocks
    if (shows("clock")) center.push_back({{.text = "<b>" + clock_text + "</b>", .act = CLOCK}});

    Group net;
    if (!speed.empty() && shows("speed"))
        net.push_back({.text = speed, .drop = 1, .compact = col(pal.muted, txt.down) + fmt_short(rate_rx) + " " + col(pal.muted, txt.up) + fmt_short(rate_tx)});
    if (shows("data"))
        net.push_back({.text = col(pal.muted, txt.today) + " " + data_day + "  " + col(pal.muted, txt.month) + " " + data_month, .drop = 2,
                       .compact = fmt_short(usage.day) + col(pal.muted, txt.short_sep) + fmt_short(usage.mon)});
    if (!net.empty()) right.push_back(net);
    if (cpu_pct >= 0 && shows("sysmon")) {
        auto pct = [](int v) { std::string t = std::to_string(v) + "%"; return v >= cfg.sys_hot * 100 ? col(pal.warn, t) : t; };
        right.push_back({{.text = col(pal.muted, txt.cpu) + " " + pct(cpu_pct) + "  " + col(pal.muted, txt.mem) + " " + pct(mem_pct),
                          .act = SYS, .drop = 1, .compact = pct(cpu_pct) + " " + pct(mem_pct)}});
    }

    Group av;
    if (vol >= 0 && shows("volume"))
        av.push_back({.text = muted ? col(pal.muted, txt.vol_muted) : txt.vol + " " + std::to_string(vol) + "%", .act = VOL});
    if (bri >= 0 && shows("brightness")) av.push_back({.text = txt.bri + " " + std::to_string(bri) + "%", .act = BRI});
    if (!shows("network")) {}
    else if (net_type == "none") av.push_back({.text = col(pal.muted, txt.offline), .act = NET});
    else {
        const std::string& icon = net_type == "wifi" ? txt.wifi : net_type == "ethernet" ? txt.ethernet : txt.other_net;
        av.push_back({.text = icon + " " + esc(net_name), .act = NET, .compact = icon});
    }
    if (!bt_adapter.empty() && shows("bluetooth")) {
        std::string name;
        for (auto& d : bt_devs) if (d.connected) { name = d.name; break; }
        std::string t = !bt_powered ? col(pal.muted, txt.bt_off) : name.empty() ? txt.bt_on : txt.bt_connected_icon + " " + esc(name);
        av.push_back({.text = t, .act = BT, .compact = !bt_powered ? col(pal.muted, txt.bt_off) : name.empty() ? txt.bt_on : txt.bt_connected_icon});
    }
    if (!av.empty()) right.push_back(av);

    Group sys;
    if (shows("timer") && timer_active(tmr)) {  // countdown first, else the stopwatch; paused: muted
        int64_t now = wall_ms();
        bool run = cd_active(tmr) ? tmr.cd_end != 0 : tmr.sw_start != 0;
        std::string t = cd_active(tmr) ? fmt_clock(cd_remaining(tmr, now) + 999, false) : fmt_clock(sw_elapsed(tmr, now), false);
        sys.push_back({.text = col(run ? pal.accent : pal.muted, txt.timer_icon) + " " + t, .act = TIMER});
    }
    if (!tray.empty() && shows("tray")) sys.push_back({.text = txt.tray + " " + std::to_string(tray.size()), .act = TRAY});
    if (shows("notifications")) {
        std::string b = dnd_on ? txt.bell_dnd : txt.bell;
        if (notif_count > 0) b += " " + std::to_string(notif_count);
        sys.push_back({.text = dnd_on ? col(pal.muted, b) : b, .act = NOTIF});
    }
    if (shows("screentime") && !st_total_text.empty())
        sys.push_back({.text = col(pal.muted, txt.st_icon) + " " + st_total_text, .act = TIME, .drop = 1, .compact = col(pal.muted, txt.st_icon)});
    if (shows("game")) sys.push_back({.text = col(game ? pal.accent : pal.muted, txt.game), .act = GAME});
    if (!power.empty() && shows("power")) {
        std::string p = power == "power-saver" ? txt.saver : power == "performance" ? col(pal.accent, txt.turbo) : txt.balanced;
        std::string icon = power == "power-saver" ? first_word(txt.saver) : power == "performance" ? col(pal.accent, first_word(txt.turbo)) : first_word(txt.balanced);
        sys.push_back({.text = p, .act = POWER, .compact = icon});
    }
    if (bat >= 0 && shows("battery")) {
        int n = txt.battery.size();
        std::string icon = charging ? txt.charging : ac ? txt.plugged : txt.battery[std::clamp(bat * n / 100, 0, n - 1)];
        std::string t = icon + " " + std::to_string(bat) + "%";
        if (theme.saver > 0) t = col(pal.accent, txt.saver_icon) + " " + t;  // battery saver on
        sys.push_back({.text = charging || ac ? col(pal.accent, t) : bat <= cfg.bat_low ? col(pal.warn, t) : t});
    }
    if (!sys.empty()) right.push_back(sys);
}

void paint_bar(cairo_t* cr, Bar& bar) {
    int W = bar.W, H = bar.H;
    auto& hits = bar.hits;
    bool pills = style == MINIMAL;
    int inner = pills ? cfg.pill_pad : 0, ggap = pills ? cfg.pill_gap : cfg.group_gap;
    cairo_scale(cr, S, S);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    rgb(cr, pal.surface);
    if (style == FIXED) cairo_paint(cr);
    else if (style == FLOATING) { round_rect(cr, 0, 0, W, H, cfg.bar_radius); cairo_fill(cr); }

    PangoLayout* L = pango_cairo_create_layout(cr);
    set_font(L, cfg.text_pt);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);

    std::vector<Group> sec[3];
    build(sec[0], sec[1], sec[2], bar.info.name);
    auto width = [&](Group& gr) {
        int w = 2 * inner;
        for (size_t i = 0; i < gr.size(); i++) {
            Seg& s = gr[i];
            s.w = s.dot ? (s.on ? cfg.ws_active_w : cfg.ws_dot) : layout(L, s.text, s.maxw).first;
            w += s.w + (i ? gap(gr[i - 1], s) : 0);
        }
        return w;
    };
    int total[3], centre_l = 0;
    int pad = cfg.bar_pad[style];
    bool compacted = false;
    for (;;) {  // too wide: slide the clock into free space, then shorten items, then hide the least important
        for (int k = 0; k < 3; k++) {
            total[k] = 0;
            for (size_t i = 0; i < sec[k].size(); i++) total[k] += width(sec[k][i]) + (i ? ggap : 0);
        }
        int left_end = pad + total[0] + ggap, right_start = W - pad - total[2] - ggap;
        centre_l = std::min((W - total[1]) / 2, right_start - total[1]);
        if (centre_l >= left_end) break;
        if (!compacted) {
            compacted = true;
            for (auto& sec_k : sec)
                for (auto& gr : sec_k)
                    for (auto& sg : gr) if (!sg.compact.empty()) sg.text = sg.compact;
            continue;
        }
        Seg* worst = nullptr;
        Group* owner = nullptr;
        for (auto& sec_k : sec)
            for (auto& gr : sec_k)
                for (auto& sg : gr)
                    if (sg.drop > 0 && (!worst || sg.drop > worst->drop)) { worst = &sg; owner = &gr; }
        if (!worst) break;  // nothing left to hide
        owner->erase(owner->begin() + (worst - owner->data()));
        for (auto& sec_k : sec) sec_k.erase(std::remove_if(sec_k.begin(), sec_k.end(), [](auto& g) { return g.empty(); }), sec_k.end());
    }

    hits.clear();
    int start[3] = {pad, centre_l, W - pad - total[2]};
    for (int k = 0; k < 3; k++) {
        int x = start[k];
        for (auto& gr : sec[k]) {
            int gw = 2 * inner;
            for (size_t i = 0; i < gr.size(); i++) gw += gr[i].w + (i ? gap(gr[i - 1], gr[i]) : 0);
            if (pills) { rgb(cr, pal.surface); round_rect(cr, x, 0, gw, H, H / 2.0); cairo_fill(cr); }
            int sx = x + inner;
            for (size_t i = 0; i < gr.size(); i++) {
                Seg& s = gr[i];
                if (i) sx += gap(gr[i - 1], s);
                if (s.dot) {
                    rgb(cr, s.c);
                    round_rect(cr, sx, (H - cfg.ws_dot) / 2.0, s.w, cfg.ws_dot, cfg.ws_dot / 2.0);
                    cairo_fill(cr);
                } else {
                    auto [w, h] = layout(L, s.text, s.maxw);
                    show(cr, L, sx, (H - h) / 2.0, s.c ? s.c : pal.text);
                }
                if (s.act != NONE) hits.push_back({sx - cfg.hit_slop, sx + s.w + cfg.hit_slop, int(s.act), s.arg});
                sx += s.w;
            }
            x += gw + ggap;
        }
    }
    g_object_unref(L);
}

void draw() {
    dirty = false;
    if (hidden) return;
    for (auto& bar : bars) {
        if (!bar.configured || bar.W <= 0) continue;
        Buf* b = get_buf(shm, bar.bufs, bar.BW, bar.BH);
        if (!b) { pending_draw = true; continue; }
        cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, bar.BW, bar.BH, bar.BW * 4);
        cairo_t* cr = cairo_create(cs);
        cairo_scale(cr, double(bar.BW) / bar.SW, double(bar.BH) / bar.SH);  // the screen's scale; paint_bar adds S
        paint_bar(cr, bar);
        cairo_destroy(cr);
        cairo_surface_destroy(cs);
        wl_surface_attach(bar.surf, b->b, 0, 0);
        wl_surface_damage_buffer(bar.surf, 0, 0, bar.BW, bar.BH);
        scale_show(bar.scale, bar.SW, bar.SH);
        wl_surface_commit(bar.surf);
        b->busy = true;
    }
}

// ── popups ───────────────────────────────────────────────────────────────────
// ── now-playing popup (theme music.*): compact, cover or ambient; motion full, subtle or off ──
double ease_out(double t);
double ease_in(double t);
const Config::Motion& motion() { return cfg.motions[theme.music_motion == "off" ? 2 : theme.music_motion == "subtle" ? 1 : 0]; }
uint32_t music_accent() { return theme.music_colours == "art" && art_tint ? art_tint : pal.accent; }

// Shown position (µs): counts on from the last read while playing, so the player isn't asked every frame.
int64_t music_pos() {
    if (seeking) return seek_pos;
    int64_t pos = mus.pos;
    if (mus.status == "Playing" && pos_at) pos += (mono_ms() - pos_at) * 1000;
    return mus.len > 0 ? std::min(pos, mus.len) : pos;
}

std::string player_label(const std::string& bus) {  // org.mpris.MediaPlayer2.firefox.instance_1_23 -> Firefox
    static const std::string pre = "org.mpris.MediaPlayer2.";
    std::string n = bus.rfind(pre, 0) == 0 ? bus.substr(pre.size()) : bus;
    n = n.substr(0, n.find('.'));
    if (!n.empty()) n[0] = char(toupper((unsigned char)n[0]));
    return n;
}

int music_app() {  // the shown player's own audio stream in `apps`, found by name; -1 = none
    auto lower = [](std::string t) { for (auto& ch : t) ch = char(tolower((unsigned char)ch)); return t; };
    std::string n = mmore.players.empty() ? "" : lower(player_label(mmore.players[0]));
    if (n.empty()) return -1;
    for (size_t i = 0; i < apps.size(); i++) if (lower(apps[i].label).find(n) != std::string::npos) return int(i);
    return -1;
}

bool music_top() { return music_shows("bars") || (music_shows("player") && !mmore.players.empty()); }
int music_text_h() { return line_h(cfg.title_pt) + line_h(cfg.popup_pt) + (music_shows("album") ? line_h(cfg.small_pt) : 0); }

int music_height() {
    int p = cfg.popup_pad, h = 2 * p, text = music_text_h();
    if (music_top()) h += cfg.music_top_h + cfg.music_top_gap;
    if (theme.music_style == "cover") h += cfg.music_w - 2 * p + cfg.cover_gap + text;
    else h += std::max(cfg.art_size, text);
    h += cfg.gap_artist + cfg.progress_h + cfg.gap_progress + line_h(cfg.small_pt) + cfg.gap_times + cfg.play_btn;
    if (music_shows("volume") && music_app() >= 0) h += cfg.music_vol_gap + cfg.music_vol_row;
    return h;
}

bool music_moving() {  // something in the popup changes by itself: draw it again next frame
    const auto& mo = motion();
    int64_t now = mono_ms();
    auto on = [now](int64_t t0, int ms) { return t0 && now - t0 < ms; };
    return on(track_t0, mo.track_ms) || on(art_t0, mo.track_ms) || on(pp_t0, mo.icon_ms) || on(hover_t0, cfg.hover_ms) ||
           on(press_t0, cfg.press_ms) || (mus.status == "Playing" && (theme.music_smooth || (music_shows("bars") && mo.track_ms > 0)));
}

void music_hover(double x, double y) {  // over the progress bar: its handle shows
    bool h = x >= seek_x0 && x <= seek_x0 + seek_w && y >= seek_band_y0 && y <= seek_band_y1;
    if (h == seek_hover) return;
    seek_hover = h;
    hover_t0 = motion().track_ms ? mono_ms() : 0;
    pdirty = true;
}

int popup_height(Pop p) {
    if (p == P_MUSIC) return music_height();
    if (p == P_NOTIF) return cfg.popup_pad + 2 * cfg.row_h + cfg.notif_rows * cfg.notif_row_h + 2 * cfg.line_w;
    if (p == P_BT) return cfg.popup_pad + (cfg.bt_rows + 2) * cfg.row_h + 2 * cfg.line_w;  // header + devices + footer
    if (p == P_TRAY) {  // title, one row per app, the expanded app's menu
        int menu = 0;
        for (auto& a : tray) if (a->key == tray_expanded) menu = std::min<int>(a->entries.size(), cfg.tray_menu_rows);
        return cfg.popup_pad + (1 + std::max<int>(1, tray.size()) + menu) * cfg.row_h + cfg.line_w;
    }
    if (p == P_TIMER) return cfg.popup_pad + cfg.timer_big_h + cfg.row_h * (2 + (timer_tab ? 1 : int(tmr.laps.size())));  // tabs, time, (presets | laps), buttons
    if (p == P_DISK) return cfg.popup_pad + (5 + int(mounts.size())) * cfg.row_h + 2 * cfg.line_w + int(mounts.size()) * cfg.mount_bar_h +
                            int(ssds.size()) * (cfg.ssd_rows * cfg.row_h + cfg.line_w + cfg.mount_bar_h);  // title, 4 figures, partitions, health
    if (p == P_TIME) return 2 * cfg.popup_pad + (cfg.st_rows + 2 + 1 + cfg.st_top_week) * cfg.row_h + 2 * cfg.line_w + cfg.st_chart_h;  // title, apps, chart, weekdays, week
    if (p == P_SYS) return cfg.popup_pad + (5 + cfg.sys_procs) * cfg.row_h + cfg.line_w;  // title, cpu, ram, temps, header, processes
    if (p == P_CAL) return 2 * cfg.popup_pad + 2 * cfg.row_h + 6 * cfg.cal_cell;  // title, weekdays, 6 weeks
    if (p == P_AUDIO) {  // follows the lists: sections are header + devices + volume row
        int devs = std::min<int>(sinks.size(), cfg.audio_max_devices) + std::min<int>(sources.size(), cfg.audio_max_devices);
        int a = std::min<int>(apps.size(), cfg.audio_max_apps);
        return cfg.popup_pad + (2 + (a ? 1 : 0)) * cfg.audio_header_h + (devs + 2 + a) * cfg.row_h;
    }
    return cfg.popup_pad + (cfg.wifi_rows + 2) * cfg.row_h + 2 * cfg.line_w;  // header + rows + footer + 2 separators
}

void rgba(cairo_t* cr, uint32_t c, double a) { cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, a); }

// A cover cropped to fill the s x s square at (x, y), moved dx, at alpha a.
void paint_cover(cairo_t* cr, cairo_surface_t* img, double x, double y, double s, double dx, double a) {
    if (!img || a <= 0) return;
    int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img);
    double k = s / std::min(w, h);
    cairo_save(cr);
    cairo_translate(cr, x + dx + (s - w * k) / 2, y + (s - h * k) / 2);
    cairo_scale(cr, k, k);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_paint_with_alpha(cr, a);
    cairo_restore(cr);
}

// Ambient: a cover's few-pixel copy stretched over the whole popup (the stretch is the blur), moved dx, at alpha a.
void paint_backdrop(cairo_t* cr, cairo_surface_t* small, double dx, double a) {
    if (!small || a <= 0) return;
    int n = cairo_image_surface_get_width(small);
    double k = std::max(PW, PH) * cfg.ambient_zoom / n;
    cairo_save(cr);
    cairo_translate(cr, PW / 2.0 + dx, PH / 2.0);
    cairo_scale(cr, k, k);
    cairo_set_source_surface(cr, small, -n / 2.0, -n / 2.0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_paint_with_alpha(cr, a * cfg.ambient_alpha);
    cairo_restore(cr);
}

void draw_music(cairo_t* cr, PangoLayout* L) {
    const auto& mo = motion();
    int64_t now = mono_ms();
    auto prog = [now](int64_t t0, int ms) { return t0 && ms > 0 ? std::clamp((now - t0) / double(ms), 0.0, 1.0) : 1.0; };
    int p = cfg.popup_pad, cw = PW - 2 * p;
    bool cover = theme.music_style == "cover", playing = mus.status == "Playing";
    uint32_t acc = music_accent();
    // a track change: the old cover leaves, the new one and the titles come in from the skip's side
    double te = prog(track_t0, mo.track_ms), tin = ease_out(te), tout = ease_in(te), slide = mo.slide_px * track_anim_dir;
    double art_a = tin * ease_out(prog(art_t0, mo.track_ms));
    bool old = te < 1;
    if (!old && art_old) {
        cairo_surface_destroy(art_old);
        art_old = nullptr;
        if (art_old_small) cairo_surface_destroy(art_old_small);
        art_old_small = nullptr;
    }

    if (theme.music_style == "ambient") {
        cairo_save(cr);
        round_rect(cr, cfg.line_w, cfg.line_w, PW - 2 * cfg.line_w, PH - 2 * cfg.line_w, cfg.popup_radius - cfg.line_w);
        cairo_clip(cr);
        if (old) paint_backdrop(cr, art_old_small, -slide * tout, 1 - tout);
        paint_backdrop(cr, art_small, slide * (1 - tin), art_a);
        rgba(cr, pal.surface, cfg.ambient_veil);
        cairo_paint(cr);
        cairo_restore(cr);
    }

    double y = p;
    if (music_top()) {  // playing bars, the player's name, the switcher
        double x = p, cy = y + cfg.music_top_h / 2.0, right = PW - p;
        if (music_shows("bars")) {
            rgb(cr, acc);
            for (int i = 0; i < cfg.eq_bars; i++) {
                double lvl = playing && mo.track_ms > 0 ? 0.5 + 0.5 * std::sin(2 * M_PI * now / cfg.eq_period_ms[i % 3] + i) : 0;
                double h = cfg.eq_bar_h * (cfg.eq_low + (1 - cfg.eq_low) * lvl);
                cairo_rectangle(cr, x + i * (cfg.eq_bar_w + cfg.eq_bar_gap), cy + cfg.eq_bar_h / 2.0 - h, cfg.eq_bar_w, h);
            }
            cairo_fill(cr);
            x += cfg.eq_bars * (cfg.eq_bar_w + cfg.eq_bar_gap) + cfg.icon_gap;
        }
        if (music_shows("player") && !mmore.players.empty()) {
            if (mmore.players.size() > 1) {  // playerctld's previous / next player
                set_font(L, cfg.popup_pt);
                for (int i = 1; i >= 0; i--) {
                    auto [w, h] = layout(L, i ? txt.player_next : txt.player_prev);
                    double bx = right - cfg.music_top_h;
                    show(cr, L, bx + (cfg.music_top_h - w) / 2.0, cy - h / 2.0, pal.muted);
                    phits.push_back({bx, y, right, y + cfg.music_top_h, i ? PA_PLAYER_NEXT : PA_PLAYER_PREV, 0});
                    right = bx;
                }
            }
            std::string name = player_label(mmore.players[0]);
            for (auto& ch : name) ch = char(toupper((unsigned char)ch));
            set_font(L, cfg.small_pt);
            auto [w, h] = layout(L, "<span letter_spacing=\"" + std::to_string(int(cfg.music_caps_spacing * 1024)) + "\">" + esc(name) + "</span>",
                                 int(right - x - cfg.icon_gap));
            show(cr, L, x, cy - h / 2.0, pal.muted);
        }
        y += cfg.music_top_h + cfg.music_top_gap;
    }

    auto art_box = [&](double x, double ay, double s, double r) {
        cairo_save(cr);
        round_rect(cr, x, ay, s, s, r);
        cairo_clip(cr);
        rgb(cr, pal.border);
        cairo_paint(cr);
        if (!art) {
            set_font(L, cfg.title_pt);
            auto [w, h] = layout(L, txt.music);
            show(cr, L, x + (s - w) / 2.0, ay + (s - h) / 2.0, pal.muted);
        }
        if (old) paint_cover(cr, art_old, x, ay, s, -slide * tout, 1 - tout);
        paint_cover(cr, art, x, ay, s, slide * (1 - tin), art_a);
        cairo_restore(cr);
    };
    auto titles = [&](double x, double ty, int w, bool centre) {  // title, artist, album
        auto line = [&](const std::string& t, double pt, bool bold, uint32_t c) {
            set_font(L, pt, bold);
            auto [lw, lh] = layout(L, esc(t), w);
            rgba(cr, c, tin);
            cairo_move_to(cr, x + (centre ? (w - lw) / 2.0 : 0) + slide * (1 - tin), ty);
            pango_cairo_show_layout(cr, L);
            ty += line_h(pt);
        };
        line(mus.title.empty() ? txt.unknown_title : mus.title, cfg.title_pt, true, pal.text);
        line(mus.artist, cfg.popup_pt, false, pal.muted);
        if (music_shows("album")) line(mus.album, cfg.small_pt, false, pal.muted);
    };
    if (cover) {
        art_box(p, y, cw, cfg.cover_radius);
        y += cw + cfg.cover_gap;
        titles(p, y, cw, true);
        y += music_text_h();
    } else {
        int as = cfg.art_size, th = music_text_h(), row = std::max(as, th);
        art_box(p, y + (row - as) / 2.0, as, cfg.art_radius);
        titles(p + as + cfg.art_gap, y + (row - th) / 2.0, cw - as - cfg.art_gap, false);
        y += row;
    }
    y += cfg.gap_artist;

    // progress: thickens and shows a handle while the pointer is over it
    int64_t pos = music_pos();
    double frac = mus.len > 0 ? std::clamp(double(pos) / mus.len, 0.0, 1.0) : 0;
    double he = ease_out(prog(hover_t0, cfg.hover_ms));
    if (seeking) he = 1;
    else if (!seek_hover) he = 1 - he;
    double th = cfg.progress_h + cfg.seek_grow * he, sy = y + (cfg.progress_h - th) / 2;
    rgb(cr, pal.border);
    round_rect(cr, p, sy, cw, th, th / 2);
    cairo_fill(cr);
    rgb(cr, acc);
    if (frac > 0) {
        round_rect(cr, p, sy, std::max(th, cw * frac), th, th / 2);
        cairo_fill(cr);
    }
    if (he > 0) {
        cairo_new_sub_path(cr);
        cairo_arc(cr, p + cw * frac, y + cfg.progress_h / 2.0, cfg.seek_thumb / 2.0 * he, 0, 2 * M_PI);
        cairo_fill(cr);
    }
    seek_x0 = p; seek_w = cw;
    seek_band_y0 = y - cfg.seek_slop;
    seek_band_y1 = y + cfg.progress_h + cfg.seek_slop;
    if (mus.len > 0) phits.push_back({double(p), seek_band_y0, double(p + cw), seek_band_y1, PA_SEEK, 0});
    y += cfg.progress_h + cfg.gap_progress;
    set_font(L, cfg.small_pt);
    layout(L, fmt_time(pos));
    show(cr, L, p, y, pal.muted);
    int lw = layout(L, mus.len > 0 ? fmt_time(mus.len) : "--:--").first;
    show(cr, L, PW - p - lw, y, pal.muted);
    y += line_h(cfg.small_pt) + cfg.gap_times;

    // shuffle, previous, play / pause (the accent), next, repeat
    struct Btn { PAct act; int w; };
    std::vector<Btn> row;
    bool toggles = music_shows("shuffle");
    if (toggles && mmore.shuffle >= 0) row.push_back({PA_SHUFFLE, cfg.toggle_w});
    row.insert(row.end(), {{PA_PREV, cfg.btn}, {PA_PLAY, cfg.play_btn}, {PA_NEXT, cfg.btn}});
    if (toggles && mmore.loop >= 0) row.push_back({PA_LOOP, cfg.toggle_w});
    double total = (row.size() - 1) * cfg.btn_gap;
    for (auto& b : row) total += b.w;
    double bx = (PW - total) / 2.0, cy = y + cfg.play_btn / 2.0, pe = prog(pp_t0, mo.icon_ms), pr = prog(press_t0, cfg.press_ms);
    auto glyph = [&](const std::string& g, double pt, uint32_t c, double a, double k, double turn) {  // centred on the origin
        if (a <= 0) return;
        set_font(L, pt);
        auto [w, h] = layout(L, g);
        cairo_save(cr);
        cairo_rotate(cr, turn);
        cairo_scale(cr, k, k);
        rgba(cr, c, a);
        cairo_move_to(cr, -w / 2.0, -h / 2.0);
        pango_cairo_show_layout(cr, L);
        cairo_restore(cr);
    };
    for (auto& b : row) {
        cairo_save(cr);
        cairo_translate(cr, bx + b.w / 2.0, cy);
        if (b.act == press_act && pr < 1) cairo_scale(cr, cfg.press_scale + (1 - cfg.press_scale) * pr, cfg.press_scale + (1 - cfg.press_scale) * pr);
        if (b.act == PA_PLAY) {  // the old icon turns away as the new one turns in
            rgb(cr, acc);
            cairo_new_sub_path(cr);
            cairo_arc(cr, 0, 0, cfg.play_btn / 2.0, 0, 2 * M_PI);
            cairo_fill(cr);
            glyph(playing ? txt.play : txt.pause, cfg.title_pt, pal.surface, 1 - pe, 1 - 0.5 * pe, mo.icon_turn * pe);
            glyph(playing ? txt.pause : txt.play, cfg.title_pt, pal.surface, pe, 0.5 + 0.5 * pe, -mo.icon_turn * (1 - pe));
        } else if (b.act == PA_SHUFFLE || b.act == PA_LOOP) {  // secondary: muted, text colour with a dot when on
            bool on = b.act == PA_SHUFFLE ? mmore.shuffle > 0 : mmore.loop > 0;
            glyph(b.act == PA_SHUFFLE ? txt.shuffle : mmore.loop == 2 ? txt.repeat_one : txt.repeat, cfg.popup_pt, on ? pal.text : pal.muted, 1, 1, 0);
            if (on) {
                rgb(cr, pal.text);
                cairo_new_sub_path(cr);
                cairo_arc(cr, 0, cfg.play_btn / 2.0 - cfg.toggle_dot, cfg.toggle_dot / 2.0, 0, 2 * M_PI);
                cairo_fill(cr);
            }
        } else glyph(b.act == PA_PREV ? txt.prev : txt.next, cfg.title_pt, pal.text, 1, 1, 0);
        cairo_restore(cr);
        phits.push_back({bx, y, bx + b.w, y + cfg.play_btn, b.act, 0});
        bx += b.w + cfg.btn_gap;
    }
    y += cfg.play_btn;

    if (int a = music_shows("volume") ? music_app() : -1; a >= 0) {  // the player's own volume
        y += cfg.music_vol_gap;
        double vy = y + cfg.music_vol_row / 2.0;
        set_font(L, cfg.popup_pt);
        auto [iw, ih] = layout(L, txt.music_vol);
        show(cr, L, p, vy - ih / 2.0, pal.muted);
        set_font(L, cfg.small_pt);
        int widest = layout(L, "100%").first;
        auto [pw, ph] = layout(L, std::to_string(apps[a].vol) + "%");
        show(cr, L, PW - p - pw, vy - ph / 2.0, pal.muted);
        double x0 = p + iw + cfg.icon_gap, x1 = PW - p - widest - cfg.icon_gap, f = std::clamp(apps[a].vol / 100.0, 0.0, 1.0);
        rgb(cr, pal.border);
        round_rect(cr, x0, vy - cfg.music_vol_h / 2.0, x1 - x0, cfg.music_vol_h, cfg.music_vol_h / 2.0);
        cairo_fill(cr);
        rgb(cr, pal.text);
        round_rect(cr, x0, vy - cfg.music_vol_h / 2.0, std::max<double>(cfg.music_vol_h, (x1 - x0) * f), cfg.music_vol_h, cfg.music_vol_h / 2.0);
        cairo_fill(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, x0 + (x1 - x0) * f, vy, cfg.music_vol_knob, 0, 2 * M_PI);
        cairo_fill(cr);
        phits.push_back({x0 - cfg.vol_knob, y, x1 + cfg.vol_knob, y + cfg.music_vol_row, PA_VOL, 2000 + a});
    }
}

void draw_switch(cairo_t* cr, double x, double y, bool on) {
    double r = cfg.switch_h / 2.0;
    rgb(cr, on ? pal.accent : pal.border);
    round_rect(cr, x, y, cfg.switch_w, cfg.switch_h, r);
    cairo_fill(cr);
    rgb(cr, pal.text);
    cairo_arc(cr, on ? x + cfg.switch_w - r : x + r, y + r, r - cfg.switch_inset, 0, 2 * M_PI);
    cairo_fill(cr);
}

std::string fmt_ago(int64_t t) {
    int64_t d = std::max<int64_t>(0, time(nullptr) - t);
    if (d < 60) return txt.now;
    return std::to_string(d < 3600 ? d / 60 : d < 86400 ? d / 3600 : d / 86400) + (d < 3600 ? txt.minutes : d < 86400 ? txt.hours : txt.days);
}

void draw_notifs(cairo_t* cr, PangoLayout* L) {
    int p = cfg.popup_pad, rh = cfg.row_h, nh = cfg.notif_row_h;
    double y = p / 2.0;
    auto separator = [&] { rgb(cr, pal.border); cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w); cairo_fill(cr); y += cfg.line_w; };

    set_font(L, cfg.popup_pt, true);
    auto [tw, th] = layout(L, txt.notif_title);
    show(cr, L, p, y + (rh - th) / 2.0, pal.text);
    double sx = PW - p - cfg.switch_w;
    draw_switch(cr, sx, y + (rh - cfg.switch_h) / 2.0, dnd_on);
    set_font(L, cfg.small_pt);
    auto [dw, dh] = layout(L, txt.dnd_label);
    show(cr, L, sx - cfg.icon_gap - dw, y + (rh - dh) / 2.0, pal.muted);
    phits.push_back({sx - cfg.icon_gap - dw, y, double(PW), y + rh, PA_DND, 0});
    y += rh;
    separator();

    double list_y = y;
    if (notif_hist.empty()) {
        set_font(L, cfg.popup_pt);
        auto [w, h] = layout(L, txt.no_notifs);
        show(cr, L, p, y + (rh - h) / 2.0, pal.muted);
    }
    int lh = line_h(cfg.popup_pt), sh = line_h(cfg.small_pt);
    for (auto& n : notif_hist) {
        double ty = y + (nh - lh - sh) / 2.0;
        set_font(L, cfg.small_pt);
        auto [aw, ah] = layout(L, fmt_ago(n.time));
        show(cr, L, PW - p - aw, ty, pal.muted);
        set_font(L, cfg.popup_pt, true);
        layout(L, esc(n.summary.empty() ? n.app : n.summary), PW - 2 * p - aw - cfg.icon_gap);
        show(cr, L, p, ty, pal.text);
        set_font(L, cfg.small_pt);
        layout(L, esc(n.body.empty() ? n.app : n.body), PW - 2 * p);
        show(cr, L, p, ty + lh, pal.muted);
        y += nh;
    }
    y = list_y + cfg.notif_rows * nh;
    separator();
    set_font(L, cfg.popup_pt);
    auto [fw, fh] = layout(L, txt.clear_all);
    show(cr, L, p, y + (rh - fh) / 2.0, pal.muted);
    phits.push_back({0, y, double(PW), y + rh, PA_CLEAR, 0});
}

// popup volume drag: which slider is held and its track
struct VolDrag { bool on = false; int which = 0, idx = 0; double x0 = 0, x1 = 1; } vdrag;

void draw_audio(cairo_t* cr, PangoLayout* L) {
    int p = cfg.popup_pad, rh = cfg.row_h, hh = cfg.audio_header_h;
    double y = p / 2.0;
    auto header = [&](const std::string& t) {
        set_font(L, cfg.small_pt, true);
        auto [w, h] = layout(L, t);
        show(cr, L, p, y + (hh - h) / 2.0, pal.muted);
        y += hh;
    };
    // one volume row: mute icon, slider, percent; which 0/1/2 = output / input / app idx
    auto slider = [&](int which, int idx, const std::string& icon, const std::string& name, int v, bool mute) {
        set_font(L, cfg.popup_pt);
        auto [iw, ih] = layout(L, icon);
        show(cr, L, p, y + (rh - ih) / 2.0, mute ? pal.muted : pal.text);
        phits.push_back({0, y, double(p + iw + cfg.icon_gap / 2), y + rh, PA_MUTE, which * 1000 + idx});
        double x0 = p + iw + cfg.icon_gap;
        if (!name.empty()) {
            layout(L, esc(name), cfg.app_name_w);
            show(cr, L, x0, y + (rh - ih) / 2.0, mute ? pal.muted : pal.text);
            x0 += cfg.app_name_w + cfg.icon_gap;
        }
        double x1 = PW - p - cfg.vol_pct_w, cy = y + rh / 2.0, t = std::clamp(v / 100.0, 0.0, 1.0);
        round_rect(cr, x0, cy - cfg.vol_track_h / 2.0, x1 - x0, cfg.vol_track_h, cfg.vol_track_h / 2.0);
        rgb(cr, pal.border);
        cairo_fill(cr);
        round_rect(cr, x0, cy - cfg.vol_track_h / 2.0, std::max<double>(cfg.vol_track_h, (x1 - x0) * t), cfg.vol_track_h, cfg.vol_track_h / 2.0);
        rgb(cr, mute ? pal.muted : pal.accent);
        cairo_fill(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, x0 + (x1 - x0) * t, cy, cfg.vol_knob / 2.0, 0, 2 * M_PI);
        rgb(cr, pal.text);
        cairo_fill(cr);
        auto [pw, ph] = layout(L, std::to_string(v) + "%");
        show(cr, L, PW - p - pw, y + (rh - ph) / 2.0, pal.muted);
        phits.push_back({x0 - cfg.vol_knob, y, x1 + cfg.vol_knob, y + rh, PA_VOL, which * 1000 + idx});
        y += rh;
    };
    auto devices = [&](const std::vector<AudioItem>& list, const std::string& def, PAct act) {
        set_font(L, cfg.popup_pt);
        for (int i = 0; i < std::min<int>(list.size(), cfg.audio_max_devices); i++) {
            bool on = list[i].name == def;
            double cx = p + cfg.radio / 2.0, cy = y + rh / 2.0;
            cairo_new_sub_path(cr);  // no line from the last text position
            cairo_arc(cr, cx, cy, cfg.radio / 2.0, 0, 2 * M_PI);
            rgb(cr, on ? pal.accent : pal.muted);
            if (on) cairo_fill(cr);
            else { cairo_set_line_width(cr, cfg.line_w * 1.5); cairo_stroke(cr); }
            auto [w, h] = layout(L, esc(list[i].label), PW - 2 * p - cfg.radio - cfg.icon_gap);
            show(cr, L, p + cfg.radio + cfg.icon_gap, y + (rh - h) / 2.0, on ? pal.text : pal.muted);
            phits.push_back({0, y, double(PW), y + rh, act, i});
            y += rh;
        }
    };
    auto current = [](const std::vector<AudioItem>& list, const std::string& def) {
        for (auto& d : list) if (d.name == def) return d;
        return AudioItem{0, "", "", 0, false, 2};
    };

    header(txt.audio_output);
    devices(sinks, default_sink, PA_SINK);
    AudioItem out = current(sinks, default_sink);
    slider(0, 0, out.mute ? txt.vol_muted.substr(0, txt.vol_muted.find(' ')) : txt.vol, "", out.vol, out.mute);
    header(txt.audio_input);
    devices(sources, default_source, PA_SOURCE);
    AudioItem in = current(sources, default_source);
    slider(1, 0, in.mute ? txt.mic_muted : txt.mic, "", in.vol, in.mute);
    if (!apps.empty()) {
        header(txt.audio_apps);
        for (int i = 0; i < std::min<int>(apps.size(), cfg.audio_max_apps); i++)
            slider(2, i, apps[i].mute ? txt.app_muted : txt.app, apps[i].label, apps[i].vol, apps[i].mute);
    }
}

void vol_drag(double x) {
    if (!vdrag.on) return;
    int v = int(std::round(std::clamp((x - vdrag.x0) / (vdrag.x1 - vdrag.x0), 0.0, 1.0) * 100));
    audio_set_volume(vdrag.which, vdrag.idx, v);
}

// ── calendar ──
int cal_offset;  // months from the current one

// Grid cell of the 1st (0 = first column) for a month, with weeks starting on week_start (0 Sun … 6 Sat).
int first_cell(int year, unsigned month, int week_start) {
    using namespace std::chrono;
    unsigned wd = weekday{sys_days{year_month_day{std::chrono::year{year}, std::chrono::month{month}, day{1}}}}.c_encoding();
    return (int(wd) - week_start + 7) % 7;
}

int month_days(int year, unsigned month) {
    using namespace std::chrono;
    return int(unsigned(year_month_day_last{std::chrono::year{year}, month_day_last{std::chrono::month{month}}}.day()));
}

void draw_cal(cairo_t* cr, PangoLayout* L) {
    time_t now = time(nullptr);
    tm today = *localtime(&now);
    int mon0 = today.tm_mon + cal_offset;  // shown month, 0-based; may run past either end of the year
    int year = today.tm_year + 1900 + (mon0 >= 0 ? mon0 / 12 : (mon0 - 11) / 12), month = ((mon0 % 12) + 12) % 12 + 1;
    int p = cfg.popup_pad, rh = cfg.row_h, c = cfg.cal_cell;
    double gx = (PW - 7 * c) / 2.0, y = p;

    tm first{};
    first.tm_year = year - 1900;
    first.tm_mon = month - 1;
    first.tm_mday = 1;
    char title[64];
    strftime(title, sizeof title, txt.cal_title_fmt.c_str(), &first);
    set_font(L, cfg.popup_pt, true);
    auto [tw, th] = layout(L, title);
    show(cr, L, gx, y + (rh - th) / 2.0, cal_offset ? pal.accent : pal.text);
    phits.push_back({gx, y, gx + tw, y + rh, PA_CAL_TODAY, 0});  // click the title: back to today
    set_font(L, cfg.title_pt);
    auto [nw, nh] = layout(L, txt.cal_next);
    double nx = gx + 7 * c - nw;
    show(cr, L, nx, y + (rh - nh) / 2.0, pal.text);
    phits.push_back({nx - cfg.hit_slop * 2.0, y, nx + nw + cfg.hit_slop * 2.0, y + rh, PA_CAL_NEXT, 0});
    auto [pw, ph] = layout(L, txt.cal_prev);
    double px0 = nx - cfg.icon_gap * 2 - pw;
    show(cr, L, px0, y + (rh - ph) / 2.0, pal.text);
    phits.push_back({px0 - cfg.hit_slop * 2.0, y, px0 + pw + cfg.hit_slop * 2.0, y + rh, PA_CAL_PREV, 0});
    y += rh;

    set_font(L, cfg.small_pt, true);
    for (int i = 0; i < 7; i++) {
        auto [w, h] = layout(L, txt.weekdays[(theme.week_start + 6 + i) % 7]);  // weekdays[] starts on Monday
        show(cr, L, gx + i * c + (c - w) / 2.0, y + (rh - h) / 2.0, pal.muted);
    }
    y += rh;

    int start = first_cell(year, month, theme.week_start), days = month_days(year, month);
    int prev_days = month_days(month == 1 ? year - 1 : year, month == 1 ? 12 : month - 1);
    bool this_month = year == today.tm_year + 1900 && month == today.tm_mon + 1;
    set_font(L, cfg.popup_pt);
    for (int cell = 0; cell < 42; cell++) {
        int d = cell - start + 1;
        bool inside = d >= 1 && d <= days;
        int shown = inside ? d : d < 1 ? prev_days + d : d - days;
        double cx = gx + (cell % 7) * c, cy = y + (cell / 7) * c;
        bool is_today = inside && this_month && d == today.tm_mday;
        if (is_today) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, cx + c / 2.0, cy + c / 2.0, cfg.cal_today_r, 0, 2 * M_PI);
            rgb(cr, pal.accent);
            cairo_fill(cr);
        }
        auto [w, h] = layout(L, std::to_string(shown));
        show(cr, L, cx + (c - w) / 2.0, cy + (c - h) / 2.0, is_today ? pal.surface : inside ? pal.text : pal.muted);
    }
}

void draw_disk(cairo_t* cr, PangoLayout* L) {
    int p = cfg.popup_pad, rh = cfg.row_h;
    double y = p / 2.0;
    set_font(L, cfg.popup_pt, true);
    auto [tw, th] = layout(L, txt.d_title);
    show(cr, L, p, y + (rh - th) / 2.0, pal.text);
    y += rh;
    std::pair<std::string, std::string> rows[] = {{txt.d_read_now, disk_rd_now.empty() ? "…" : disk_rd_now},
                                                  {txt.d_write_now, disk_wr_now.empty() ? "…" : disk_wr_now},
                                                  {txt.d_read_total, disk_rd_total}, {txt.d_write_total, disk_wr_total}};
    set_font(L, cfg.popup_pt);
    for (int i = 0; i < 4; i++, y += rh) {
        if (i == 2) {  // separator between "now" and "since login"
            rgb(cr, pal.border);
            cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w);
            cairo_fill(cr);
            y += cfg.line_w;
        }
        auto [lw, lh] = layout(L, rows[i].first);
        show(cr, L, p, y + (rh - lh) / 2.0, pal.muted);
        auto [vw, vh] = layout(L, esc(rows[i].second));
        show(cr, L, PW - p - vw, y + (rh - vh) / 2.0, pal.text);
    }
    rgb(cr, pal.border);
    cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w);
    cairo_fill(cr);
    y += cfg.line_w;
    for (auto& m : mounts) {  // one partition: mount point, used of total, a bar
        auto [lw, lh] = layout(L, esc(m.where));
        show(cr, L, p, y + (rh - lh) / 2.0, pal.muted);
        auto [vw, vh] = layout(L, esc(m.text));
        show(cr, L, PW - p - vw, y + (rh - vh) / 2.0, pal.text);
        double by = y + rh - 2, r = cfg.mount_bar_h / 2.0;
        round_rect(cr, p, by, PW - 2 * p, cfg.mount_bar_h, r);
        rgb(cr, pal.border);
        cairo_fill(cr);
        round_rect(cr, p, by, std::max(2 * r, (PW - 2 * p) * m.used), cfg.mount_bar_h, r);
        rgb(cr, m.used >= cfg.sys_hot ? pal.warn : pal.accent);
        cairo_fill(cr);
        y += rh + cfg.mount_bar_h;
    }
    for (auto& s : ssds) {  // drive health: name and verdict, wear with a bar, lifetime figures
        rgb(cr, pal.border);
        cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w);
        cairo_fill(cr);
        y += cfg.line_w;
        bool bad = !ssd_problems(s).empty();
        auto row = [&](const std::string& k, const std::string& v, uint32_t c, bool bold = false) {
            set_font(L, cfg.popup_pt, bold);
            auto [vw, vh] = layout(L, esc(v));
            show(cr, L, PW - p - vw, y + (rh - vh) / 2.0, c);
            set_font(L, cfg.popup_pt, bold);
            auto [kw, kh] = layout(L, esc(k), int(PW - 3 * p - vw));
            show(cr, L, p, y + (rh - kh) / 2.0, bold ? pal.text : pal.muted);
            y += rh;
        };
        char b[64];
        row(s.model, bad ? txt.d_bad : txt.d_ok, bad ? pal.warn : pal.accent, true);
        snprintf(b, sizeof b, txt.d_wear_fmt.c_str(), s.used);
        row(txt.d_wear, b, s.used >= cfg.ssd_wear_warn ? pal.warn : pal.text);
        double by = y - 2, r = cfg.mount_bar_h / 2.0;
        round_rect(cr, p, by, PW - 2 * p, cfg.mount_bar_h, r);
        rgb(cr, pal.border);
        cairo_fill(cr);
        round_rect(cr, p, by, std::max(2 * r, (PW - 2 * p) * std::clamp(s.used / 100.0, 0.0, 1.0)), cfg.mount_bar_h, r);
        rgb(cr, s.used >= cfg.ssd_wear_warn ? pal.warn : pal.accent);
        cairo_fill(cr);
        y += cfg.mount_bar_h;
        row(txt.d_written, fmt_bytes(s.written), pal.text);
        row(txt.d_read, fmt_bytes(s.read), pal.text);
        snprintf(b, sizeof b, txt.d_temp_fmt.c_str(), s.temp);
        row(txt.d_temp, s.temp ? b : "…", s.temp_warn && s.temp >= s.temp_warn - cfg.ssd_temp_margin ? pal.warn : pal.text);
        snprintf(b, sizeof b, txt.d_hours_fmt.c_str(), (unsigned long long)s.hours);
        row(txt.d_hours, b, pal.text);
        row(txt.d_unsafe, std::to_string(s.unsafe), pal.text);
        row(txt.d_errors, std::to_string(s.media_errors), s.media_errors ? pal.warn : pal.text);
    }
}

void draw_time(cairo_t* cr, PangoLayout* L) {
    int p = cfg.popup_pad, rh = cfg.row_h;
    double y = p / 2.0;
    set_font(L, cfg.popup_pt, true);
    char dayb[64];
    tm sel_tm = wb_tm(6 - st_sel);
    strftime(dayb, sizeof dayb, txt.st_day_fmt.c_str(), &sel_tm);
    std::string title = st_sel == 6 ? txt.st_title : st_sel == 5 ? txt.st_yesterday : std::string(dayb);
    auto [tw, th] = layout(L, esc(title));
    show(cr, L, p, y + (rh - th) / 2.0, pal.text);
    set_font(L, cfg.popup_pt);
    auto [vw, vh] = layout(L, esc(st_sel == 6 ? st_total_text : fmt_dur(st_week[st_sel])));
    show(cr, L, PW - p - vw, y + (rh - vh) / 2.0, pal.accent);
    y += rh;
    if (st_top.empty()) {
        auto [ew, eh] = layout(L, txt.st_empty);
        show(cr, L, p, y + (rh - eh) / 2.0, pal.muted);
    }
    int64_t most = st_top.empty() ? 1 : std::max<int64_t>(1, st_top[0].second);
    std::vector<std::string> vals;  // today: "used / limit" for apps with one; the bars end before the widest
    double val_w = cfg.st_dur_w;
    for (size_t i = 0; i < st_top.size() && i < size_t(cfg.st_rows); i++) {
        auto& [app, ms] = st_top[i];
        auto lim = st_sel == 6 ? theme.app_limits.find(app) : theme.app_limits.end();
        std::string v = fmt_dur(ms);
        if (lim != theme.app_limits.end()) {
            char b[64];
            snprintf(b, sizeof b, txt.limit_of.c_str(), v.c_str(), fmt_dur(lim->second * 60000LL).c_str());
            v = b;
        }
        val_w = std::max<double>(val_w, layout(L, esc(v)).first + cfg.icon_gap);
        vals.push_back(v);
    }
    for (size_t i = 0; i < size_t(cfg.st_rows); i++, y += rh) {
        if (i >= st_top.size()) continue;
        auto& [app, ms] = st_top[i];
        auto lim = st_sel == 6 ? theme.app_limits.find(app) : theme.app_limits.end();
        const std::string& v = vals[i];
        auto [dw, dh] = layout(L, esc(v));
        show(cr, L, PW - p - dw, y + (rh - dh) / 2.0, lim != theme.app_limits.end() && ms >= lim->second * 60000LL ? pal.warn : pal.muted);
        double name_w = std::min<double>(cfg.st_name_w, PW - 2 * p - val_w - cfg.icon_gap);  // the name gives way
        auto [nw, nh] = layout(L, esc(app), int(name_w));
        show(cr, L, p, y + (rh - nh) / 2.0, pal.text);
        double x0 = p + name_w + cfg.icon_gap, x1 = std::max(x0, PW - p - val_w), r = cfg.vol_track_h / 2.0, cy = y + rh / 2.0;
        round_rect(cr, x0, cy - r, std::max(2 * r, (x1 - x0) * double(ms) / most), cfg.vol_track_h, r);
        rgb(cr, pal.accent);
        cairo_fill(cr);
    }
    rgb(cr, pal.border);
    cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w);
    cairo_fill(cr);
    y += cfg.line_w + p / 2.0;
    int64_t peak = 1;
    for (auto d : st_week) peak = std::max(peak, d);
    double cw = (PW - 2.0 * p) / 7, bw = cw * cfg.st_col_fill;
    set_font(L, cfg.small_pt);
    for (int d = 0; d < 7; d++) {  // oldest left, today right
        double h = std::max(double(cfg.vol_track_h), cfg.st_chart_h * double(st_week[d]) / peak), x = p + d * cw + (cw - bw) / 2;
        round_rect(cr, x, y + cfg.st_chart_h - h, bw, h, std::min(bw, h) / 4);
        rgb(cr, d == st_sel ? pal.accent : pal.border);
        cairo_fill(cr);
        tm day = wb_tm(6 - d);
        auto [lw, lh] = layout(L, txt.weekdays[(day.tm_wday + 6) % 7]);  // weekdays[] starts on Monday
        show(cr, L, p + d * cw + (cw - lw) / 2, y + cfg.st_chart_h + (rh - lh) / 2.0, d == st_sel ? pal.text : pal.muted);
        phits.push_back({p + d * cw, y, p + (d + 1) * cw, y + cfg.st_chart_h + rh, PA_ST_DAY, d});  // click a day to see it
    }
    y += cfg.st_chart_h + rh;
    // the 7 days added up: total, a day on average, most used apps
    rgb(cr, pal.border);
    cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w);
    cairo_fill(cr);
    y += cfg.line_w;
    set_font(L, cfg.popup_pt, true);
    auto [ww, wh] = layout(L, txt.st_week_t);
    show(cr, L, p, y + (rh - wh) / 2.0, pal.text);
    set_font(L, cfg.popup_pt);
    char avg[96];
    snprintf(avg, sizeof avg, txt.st_avg_fmt.c_str(), fmt_dur(st_wk.total).c_str(), fmt_dur(st_wk.avg).c_str());
    auto [aw, ah] = layout(L, esc(avg));
    show(cr, L, PW - p - aw, y + (rh - ah) / 2.0, pal.muted);
    y += rh;
    for (auto& [app, ms] : wb_top(st_wk.apps, cfg.st_top_week)) {
        auto [nw, nh] = layout(L, esc(app), int(PW - 2 * p - cfg.st_dur_w));
        show(cr, L, p, y + (rh - nh) / 2.0, pal.text);
        auto [dw, dh] = layout(L, fmt_dur(ms));
        show(cr, L, PW - p - dw, y + (rh - dh) / 2.0, pal.muted);
        y += rh;
    }
}

void draw_sys(cairo_t* cr, PangoLayout* L) {
    int p = cfg.popup_pad, rh = cfg.row_h;
    double y = p / 2.0;
    set_font(L, cfg.popup_pt, true);
    auto [tw, th] = layout(L, txt.sys_title);
    show(cr, L, p, y + (rh - th) / 2.0, pal.text);
    y += rh;
    auto meter = [&](const std::string& icon, double frac, const std::string& value) {
        set_font(L, cfg.popup_pt);
        auto [iw, ih] = layout(L, icon);
        show(cr, L, p, y + (rh - ih) / 2.0, pal.muted);
        auto [vw, vh] = layout(L, value);
        show(cr, L, PW - p - vw, y + (rh - vh) / 2.0, pal.text);
        double x0 = p + cfg.sys_label_w, x1 = PW - p - vw - cfg.icon_gap, cy = y + rh / 2.0, r = cfg.vol_track_h / 2.0;
        frac = std::clamp(frac, 0.0, 1.0);
        round_rect(cr, x0, cy - r, x1 - x0, cfg.vol_track_h, r);
        rgb(cr, pal.border);
        cairo_fill(cr);
        round_rect(cr, x0, cy - r, std::max(2 * r, (x1 - x0) * frac), cfg.vol_track_h, r);
        rgb(cr, frac >= cfg.sys_hot ? pal.warn : pal.accent);
        cairo_fill(cr);
        y += rh;
    };
    meter(txt.cpu, std::max(cpu_pct, 0) / 100.0, std::to_string(std::max(cpu_pct, 0)) + "%");
    char m[48];
    snprintf(m, sizeof m, txt.mem_fmt.c_str(), mem_used_kb / 1048576.0, mem_total_kb / 1048576.0);
    meter(txt.mem, mem_total_kb ? double(mem_used_kb) / mem_total_kb : 0, m);
    std::string t;
    for (auto& [label, c] : temps) {
        char b[48];
        snprintf(b, sizeof b, txt.temp_fmt.c_str(), label.c_str(), c);
        t += (t.empty() ? "" : txt.temp_sep) + b;
    }
    set_font(L, cfg.popup_pt);
    auto [iw, ih] = layout(L, txt.temp);
    show(cr, L, p, y + (rh - ih) / 2.0, pal.muted);
    auto [ttw, tth] = layout(L, esc(t));
    show(cr, L, p + cfg.sys_label_w, y + (rh - tth) / 2.0, pal.text);
    y += rh;
    rgb(cr, pal.border);
    cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w);
    cairo_fill(cr);
    y += cfg.line_w;
    set_font(L, cfg.small_pt, true);
    auto [hw, hh] = layout(L, txt.procs_title);
    show(cr, L, p, y + (rh - hh) / 2.0, pal.muted);
    y += rh;
    set_font(L, cfg.popup_pt);
    int mem_col = layout(L, cfg.mem_col_sample).first + cfg.icon_gap;
    for (auto& pr : procs) {
        auto [mw, mh] = layout(L, fmt_short(pr.rss_kb * 1024));
        show(cr, L, PW - p - mw, y + (rh - mh) / 2.0, pal.muted);
        char c[16];
        snprintf(c, sizeof c, txt.proc_cpu_fmt.c_str(), pr.cpu);
        auto [cw, ch] = layout(L, c);
        double cx = PW - p - mem_col - cw;
        show(cr, L, cx, y + (rh - ch) / 2.0, pal.text);
        auto [nw, nh] = layout(L, esc(pr.name), int(cx - p - cfg.icon_gap));
        show(cr, L, p, y + (rh - nh) / 2.0, pal.text);
        y += rh;
    }
}

void draw_bt(cairo_t* cr, PangoLayout* L) {
    int p = cfg.popup_pad, rh = cfg.row_h;
    double y = p / 2.0;
    auto separator = [&] { rgb(cr, pal.border); cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w); cairo_fill(cr); y += cfg.line_w; };
    set_font(L, cfg.popup_pt, true);
    auto [tw, th] = layout(L, txt.bt_title);
    show(cr, L, p, y + (rh - th) / 2.0, pal.text);
    double sx = PW - p - cfg.switch_w;
    draw_switch(cr, sx, y + (rh - cfg.switch_h) / 2.0, bt_powered);
    phits.push_back({sx - cfg.hit_slop, y, double(PW), y + rh, PA_BT_POWER, 0});
    y += rh;
    separator();

    set_font(L, cfg.popup_pt);
    double list_y = y;
    if (!bt_powered || bt_devs.empty()) {
        auto [w, h] = layout(L, bt_powered ? txt.bt_searching : txt.bt_disabled);
        show(cr, L, p, y + (rh - h) / 2.0, pal.muted);
    }
    for (size_t i = 0; bt_powered && i < bt_devs.size(); i++, y += rh) {
        const BtDev& d = bt_devs[i];
        auto it = txt.bt_icons.find(d.icon);
        auto [iw, ih] = layout(L, it != txt.bt_icons.end() ? it->second : txt.bt_on);
        show(cr, L, p, y + (rh - ih) / 2.0, d.connected ? pal.accent : pal.text);
        char bat[32] = "";
        if (d.battery >= 0) snprintf(bat, sizeof bat, txt.bt_battery.c_str(), d.battery);
        std::string right = bt_busy.count(d.path) ? txt.bt_busy : d.connected ? (bat[0] ? std::string(bat) : txt.bt_connected) : d.paired ? txt.bt_paired : "";
        int rw = right.empty() ? 0 : layout(L, esc(right)).first;
        if (rw) show(cr, L, PW - p - rw, y + (rh - ih) / 2.0, pal.muted);
        int nx = p + iw + cfg.icon_gap;
        auto [nw, nh] = layout(L, esc(d.name), PW - p - nx - rw - cfg.icon_gap);
        show(cr, L, nx, y + (rh - nh) / 2.0, d.connected ? pal.accent : pal.text);
        phits.push_back({0, y, double(PW), y + rh, PA_BT_DEV, int(i)});
    }
    y = list_y + cfg.bt_rows * rh;
    separator();
    auto [fw, fh] = layout(L, txt.bt_settings);
    show(cr, L, p, y + (rh - fh) / 2.0, pal.muted);
    phits.push_back({0, y, double(PW), y + rh, PA_BT_SETTINGS, 0});
}

void draw_tray(cairo_t* cr, PangoLayout* L) {
    int p = cfg.popup_pad, rh = cfg.row_h;
    double y = p / 2.0;
    set_font(L, cfg.popup_pt, true);
    auto [tw, th] = layout(L, txt.tray_title);
    show(cr, L, p, y + (rh - th) / 2.0, pal.text);
    y += rh;
    rgb(cr, pal.border);
    cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w);
    cairo_fill(cr);
    y += cfg.line_w;
    set_font(L, cfg.popup_pt);
    if (tray.empty()) { auto [w, h] = layout(L, txt.tray_none); show(cr, L, p, y + (rh - h) / 2.0, pal.muted); }
    for (size_t i = 0; i < tray.size(); i++, y += rh) {
        TrayApp& a = *tray[i];
        bool open = a.key == tray_expanded;
        double iy = y + (rh - cfg.tray_icon) / 2.0;
        if (a.icon) {  // icons are made in device pixels: draw them unscaled
            cairo_save(cr);
            cairo_translate(cr, p, iy);
            cairo_scale(cr, 1 / S, 1 / S);
            cairo_set_source_surface(cr, a.icon, 0, 0);
            cairo_paint(cr);
            cairo_restore(cr);
        } else { auto [w, h] = layout(L, txt.tray); show(cr, L, p + (cfg.tray_icon - w) / 2.0, y + (rh - h) / 2.0, pal.muted); }
        auto [qw, qh] = layout(L, esc(txt.tray_quit));
        double qx = PW - p - qw;
        show(cr, L, qx, y + (rh - qh) / 2.0, pal.muted);
        auto [ow, oh] = layout(L, esc(txt.tray_open));
        double ox = qx - cfg.tray_btn_gap - ow;
        show(cr, L, ox, y + (rh - oh) / 2.0, pal.text);
        double nx = p + cfg.tray_icon + cfg.icon_gap;
        std::string chev = a.has_menu() ? col(pal.muted, open ? txt.tray_less : txt.tray_more) + " " : "";
        auto [nw, nh] = layout(L, chev + esc(a.name), int(ox - cfg.tray_btn_gap - nx));
        show(cr, L, nx, y + (rh - nh) / 2.0, pal.text);
        phits.push_back({0, y, ox - cfg.tray_btn_gap / 2.0, y + rh, PA_TRAY_EXPAND, int(i)});
        phits.push_back({ox - cfg.tray_btn_gap / 2.0, y, qx - cfg.tray_btn_gap / 2.0, y + rh, PA_TRAY_OPEN, int(i)});
        phits.push_back({qx - cfg.tray_btn_gap / 2.0, y, double(PW), y + rh, PA_TRAY_QUIT, int(i)});
        if (!open) continue;
        for (size_t k = 0; k < a.entries.size() && int(k) < cfg.tray_menu_rows; k++) {  // the app's own menu, under it
            y += rh;
            const TrayEntry& e = a.entries[k];
            std::string t = (e.checked ? txt.tray_check + " " : "") + esc(e.label);
            auto [ew, eh] = layout(L, t, int(PW - p - nx));
            show(cr, L, nx, y + (rh - eh) / 2.0, e.enabled ? pal.text : pal.muted);
            if (e.enabled) phits.push_back({0, y, double(PW), y + rh, PA_TRAY_ITEM, int(i * 1000 + k)});
        }
    }
}

void draw_wifi(cairo_t* cr, PangoLayout* L) {
    int p = cfg.popup_pad, rh = cfg.row_h;
    double y = p / 2.0;
    auto separator = [&] { rgb(cr, pal.border); cairo_rectangle(cr, p, y, PW - 2 * p, cfg.line_w); cairo_fill(cr); y += cfg.line_w; };

    set_font(L, cfg.popup_pt, true);
    auto [tw, th] = layout(L, txt.wifi_title);
    show(cr, L, p, y + (rh - th) / 2.0, pal.text);
    double sx = PW - p - cfg.switch_w;
    draw_switch(cr, sx, y + (rh - cfg.switch_h) / 2.0, wifi_on);
    phits.push_back({sx - cfg.hit_slop, y, double(PW), y + rh, PA_WIFI_TOGGLE, 0});
    y += rh;
    separator();

    set_font(L, cfg.popup_pt);
    double list_y = y;
    if (!wifi_on || aps.empty()) {
        auto [w, h] = layout(L, wifi_on ? txt.scanning : txt.wifi_off);
        show(cr, L, p, y + (rh - h) / 2.0, pal.muted);
    }
    for (size_t i = 0; wifi_on && i < aps.size(); i++, y += rh) {
        const Ap& a = aps[i];
        int n = txt.signal.size();
        auto [iw, ih] = layout(L, txt.signal[std::clamp(a.strength * n / 100, 0, n - 1)]);
        show(cr, L, p, y + (rh - ih) / 2.0, a.active ? pal.accent : pal.text);
        int fx = PW - p;  // right edge, moving left
        if (a.saved) {
            auto [fw, fh] = layout(L, txt.forget);
            fx -= fw;
            show(cr, L, fx, y + (rh - fh) / 2.0, pal.muted);
            phits.push_back({fx - cfg.hit_slop * 2.0, y, double(PW), y + rh, PA_FORGET, int(i)});  // before the row hit so it wins
            fx -= cfg.icon_gap;
        }
        std::string right = a.active ? col(pal.muted, txt.connected) : a.secure ? col(pal.muted, txt.lock) : "";
        int rw = right.empty() ? 0 : layout(L, right).first;
        if (rw) { fx -= rw; show(cr, L, fx, y + (rh - ih) / 2.0, pal.text); }
        int nx = p + iw + cfg.icon_gap;
        auto [nw, nh] = layout(L, esc(a.ssid), fx - nx - cfg.icon_gap);
        show(cr, L, nx, y + (rh - nh) / 2.0, a.active ? pal.accent : pal.text);
        if (!a.active) phits.push_back({0, y, double(PW), y + rh, PA_CONNECT, int(i)});
    }
    y = list_y + cfg.wifi_rows * rh;
    separator();
    auto [fw, fh] = layout(L, txt.settings);
    show(cr, L, p, y + (rh - fh) / 2.0, pal.muted);
    phits.push_back({0, y, double(PW), y + rh, PA_SETTINGS, 0});
}

void paint_popup(cairo_t* cr) {
    cairo_scale(cr, PS, PS);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    round_rect(cr, cfg.line_w / 2.0, cfg.line_w / 2.0, PW - cfg.line_w, PH - cfg.line_w, cfg.popup_radius);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);

    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    phits.clear();
    if (pop == P_MUSIC) draw_music(cr, L);
    else if (pop == P_NOTIF) draw_notifs(cr, L);
    else if (pop == P_BT) draw_bt(cr, L);
    else if (pop == P_AUDIO) draw_audio(cr, L);
    else if (pop == P_CAL) draw_cal(cr, L);
    else if (pop == P_SYS) draw_sys(cr, L);
    else if (pop == P_TIME) draw_time(cr, L);
    else if (pop == P_DISK) draw_disk(cr, L);
    else if (pop == P_TIMER) draw_timer(cr, L);
    else if (pop == P_TRAY) draw_tray(cr, L);
    else draw_wifi(cr, L);
    g_object_unref(L);
}

// ── motion: a quick start and a soft landing (quint), short distances, a fade with it ──
double ease_out(double t) { return 1 - std::pow(1 - t, 5); }
double ease_in(double t) { return t * t * t; }  // leaving: stays crisp, then goes (no faint ghost drifting away)
double anim_v(int64_t t0, int ms) { return t0 ? ease_out(std::clamp((mono_ms() - t0) / double(ms), 0.0, 1.0)) : 1; }  // 0 .. 1
double anim_out(int64_t t0, int ms) { return t0 ? 1 - ease_in(std::clamp((mono_ms() - t0) / double(ms), 0.0, 1.0)) : 0; }  // 1 .. 0
bool anim_on(int64_t t0, int ms) { return t0 && mono_ms() - t0 < ms; }

void no_input(wl_surface* s, bool none) {  // a panel gliding out: clicks pass through it (applies at the next commit)
    if (!none) { wl_surface_set_input_region(s, nullptr); return; }  // nullptr: the whole surface again
    wl_region* r = wl_compositor_create_region(comp);
    wl_surface_set_input_region(s, r);
    wl_region_destroy(r);
}

void frame_sets(wl_surface* s, bool* flag) {  // redraw at the compositor's next frame (only while something moves)
    static const wl_callback_listener lis = {.done = [](void* d, wl_callback* cb, uint32_t) { wl_callback_destroy(cb); *static_cast<bool*>(d) = true; }};
    wl_callback_add_listener(wl_surface_frame(s), &lis, flag);
}

// The frame at opacity v, moved (px), grown to k around x = kx.
template <class F> void paint_faded(cairo_t* cr, double v, double dx, double dy, F paint, double k = 1, double kx = 0) {
    if (v >= 1) { paint(cr); return; }
    cairo_push_group(cr);
    cairo_translate(cr, std::round(dx), std::round(dy));  // whole pixels: text stays sharp while it moves
    if (k != 1) { cairo_translate(cr, kx, 0); cairo_scale(cr, k, k); cairo_translate(cr, -kx, 0); }
    paint(cr);
    cairo_pop_group_to_source(cr);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);  // never resampled
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);  // the reused buffer still holds an older frame: SOURCE with alpha
    cairo_paint(cr);                               // would blend it in, and a moving panel would smear into copies
    cairo_restore(cr);
    cairo_paint_with_alpha(cr, v);
}

int64_t popup_t0;  // opened at

void draw_popup() {
    pdirty = false;
    if (!pconfigured || !psurf) return;
    Buf* b = get_buf(shm, pbufs, PBW, PBH);
    if (!b) { pending_draw = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, PBW, PBH, PBW * 4);
    cairo_t* cr = cairo_create(cs);
    cairo_scale(cr, double(PBW) / PSW, double(PBH) / PSH);  // the screen's scale
    bool music = pop == P_MUSIC;  // its own motion setting; it also grows in from a little smaller
    int open_ms = music ? motion().open_ms : cfg.pop_anim_ms;
    double v = open_ms ? anim_v(popup_t0, open_ms) : 1, rise = music ? motion().rise_px : cfg.pop_rise_px;
    double k = music ? motion().scale + (1 - motion().scale) * v : 1;
    paint_faded(cr, v, 0, -(1 - v) * rise * PS, [](cairo_t* c) { paint_popup(c); }, k, PSW / 2.0);  // drops into place from just above
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    if (anim_on(popup_t0, open_ms) || (music && music_moving())) frame_sets(psurf, &pdirty);

    wl_surface_attach(psurf, b->b, 0, 0);
    wl_surface_damage_buffer(psurf, 0, 0, PBW, PBH);
    scale_show(psc, PSW, PSH);
    wl_surface_commit(psurf);
    b->busy = true;
}

const xdg_surface_listener pxs_lis = {
    .configure = [](void*, xdg_surface* s, uint32_t serial) {
        xdg_surface_ack_configure(s, serial);
        pconfigured = true;
        pdirty = true;
    },
};

const xdg_popup_listener ppop_lis = {
    .configure = [](void*, xdg_popup*, int32_t, int32_t, int32_t w, int32_t h) {
        if (w > 0) { PSW = w; PBW = psc.px(w); PW = int(w / PS); }
        if (h > 0) { PSH = h; PBH = psc.px(h); PH = int(h / PS); }
    },
    .popup_done = [](void*, xdg_popup*) { close_popup(); },
    .repositioned = [](void*, xdg_popup*, uint32_t) {},
};

Hit popup_anchor;
uint32_t reposition_token;

xdg_positioner* popup_positioner() {
    xdg_positioner* p = xdg_wm_base_create_positioner(wm);
    xdg_positioner_set_size(p, PSW, PSH);  // positioner works in surface pixels
    if (popup_from_panel) {  // left of the panel, level with the tile that opened it
        xdg_positioner_set_anchor_rect(p, 0, int(panel_anchor_y0 * S), 1, std::max(1, int((panel_anchor_y1 - panel_anchor_y0) * S)));
        xdg_positioner_set_anchor(p, XDG_POSITIONER_ANCHOR_TOP_LEFT);
        xdg_positioner_set_gravity(p, XDG_POSITIONER_GRAVITY_BOTTOM_LEFT);
        xdg_positioner_set_constraint_adjustment(p, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y);
        xdg_positioner_set_offset(p, -int(cfg.popup_offset * S), 0);
        return p;
    }
    xdg_positioner_set_anchor_rect(p, int(popup_anchor.x0 * S), 0, std::max(1, int((popup_anchor.x1 - popup_anchor.x0) * S)), popup_bar ? popup_bar->SH : 1);
    xdg_positioner_set_anchor(p, XDG_POSITIONER_ANCHOR_BOTTOM);
    xdg_positioner_set_gravity(p, XDG_POSITIONER_GRAVITY_BOTTOM);
    xdg_positioner_set_constraint_adjustment(p, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X);
    xdg_positioner_set_offset(p, 0, int(cfg.popup_offset * S));
    return p;
}

// The audio popup grows / shrinks with its lists (xdg_popup.reposition, xdg-shell v3).
// The popup's scale and buffer for its PW x PH: S, or less so it fits its screen (below the bar, or beside the panel).
void popup_fit() {
    Bar* b = popup_from_panel ? panel_bar : popup_bar;
    PS = S;
    if (b && b->info.h > 0) {
        double room = double(b->info.h) / b->info.scale - 2 * cfg.screen_margin * S;
        if (!popup_from_panel) room -= (cfg.bar_top[style] + cfg.bar_h[style] + cfg.popup_offset) * S;
        PS = std::max(0.1, std::min(S, room / PH));
    }
    PSW = int(PW * PS);
    PSH = int(PH * PS);
    PBW = psc.px(PSW);
    PBH = psc.px(PSH);
}

void popup_resize() {
    if ((pop != P_AUDIO && pop != P_DISK && pop != P_TRAY && pop != P_TIMER && pop != P_MUSIC) || !ppop || xdg_popup_get_version(ppop) < XDG_POPUP_REPOSITION_SINCE_VERSION) { dirty = true; return; }
    int h = popup_height(pop);
    if (h == PH) { dirty = true; return; }
    PH = h;
    popup_fit();
    xdg_positioner* p = popup_positioner();
    xdg_popup_reposition(ppop, p, ++reposition_token);
    xdg_positioner_destroy(p);
}

int popup_width(Pop kind) {
    return kind == P_MUSIC ? cfg.music_w : kind == P_NOTIF ? cfg.notif_w : kind == P_BT ? cfg.bt_w : kind == P_AUDIO ? cfg.audio_w : kind == P_CAL ? 2 * cfg.popup_pad + 7 * cfg.cal_cell : kind == P_SYS ? cfg.sys_w : kind == P_TIME ? cfg.st_w : kind == P_DISK ? cfg.sys_w : kind == P_TRAY ? cfg.tray_w : kind == P_TIMER ? cfg.timer_w : cfg.wifi_w;
}

// From the bar (b: the one clicked) or from the side panel.
void open_popup(Pop kind, const Hit& h, uint32_t serial, bool from_panel = false, Bar* b = nullptr) {
    bool same = pop == kind;
    close_popup();
    popup_bar = from_panel ? nullptr : b;
    zwlr_layer_surface_v1* parent = from_panel ? nlsurf : b ? b->lsurf : nullptr;
    if (same || !wm || !parent) return;  // tapping the same module again closes it
    popup_from_panel = from_panel;
    pop = kind;
    PW = popup_width(kind);
    popup_anchor = h;
    if (kind == P_DISK) { disk_prev_ms = 0; tick_disk(); ssd_read(); }  // partitions and drives decide the height; speeds come a second later
    if (kind == P_TRAY) tray_expanded.clear();
    if (kind == P_TIMER && timer_active(tmr)) timer_tab = cd_active(tmr) ? 1 : 0;  // opens on what is running
    if (kind == P_MUSIC) {  // its rows decide the height; no animation left over from last time
        track_t0 = art_t0 = pp_t0 = hover_t0 = press_t0 = 0;
        seek_hover = false;
        read_music_more();
        if (music_shows("volume")) refresh_audio();
    }
    PH = popup_height(kind);
    popup_t0 = mono_ms();
    popup_fit();
    psurf = wl_compositor_create_surface(comp);
    pxs = xdg_wm_base_get_xdg_surface(wm, psurf);
    xdg_surface_add_listener(pxs, &pxs_lis, nullptr);
    scale_attach(psc, psurf, [](Scale&) { PBW = psc.px(PSW); PBH = psc.px(PSH); pdirty = true; });
    xdg_positioner* p = popup_positioner();
    ppop = xdg_surface_get_popup(pxs, nullptr, p);
    xdg_positioner_destroy(p);
    xdg_popup_add_listener(ppop, &ppop_lis, nullptr);
    zwlr_layer_surface_v1_get_popup(parent, ppop);
    if (seat) xdg_popup_grab(ppop, seat, serial);  // grab: a click anywhere else closes it
    wl_surface_commit(psurf);
    if (kind == P_WIFI) { wifi_scan(); read_saved(); read_aps(); }
    else if (kind == P_NOTIF) read_notif_history();
    else if (kind == P_BT) { read_bt(); bt_scan(true); }
    else if (kind == P_AUDIO) refresh_audio();
    else if (kind == P_CAL) cal_offset = 0;
    else if (kind == P_TRAY) {}
    else if (kind == P_TIMER) timer_redraw_start();
    else if (kind == P_TIME) {
        for (int d = 0; d < 6; d++) st_days[d] = wb_load(wb_date(6 - d));  // past days from their files once; today is live
        st_sel = 6;
        st_popup_data();
    }
    else if (kind == P_SYS) { proc_prev.clear(); tick_sys(); read_procs(); read_temps(); }
    else { read_pos(); ensure_art(); }
    dirty = true;
}

// The screen with the focused workspace (where keyboard-opened things go): its bar, else the first.
Bar* focused_bar() {
    for (auto& w : workspaces)
        if (w.focused)
            for (auto& b : bars) if (b.info.name == w.output) return &b;
    return bars.empty() ? nullptr : &bars.front();
}

Bar* bar_on(wl_output* o) {
    for (auto& b : bars) if (b.info.out == o) return &b;
    return focused_bar();
}

// ── side panel ───────────────────────────────────────────────────────────────
enum NAct { NA_WIFI, NA_WIFI_MORE, NA_BT, NA_BT_MORE, NA_DND, NA_AWAKE, NA_GAME, NA_POWER, NA_SAVER, NA_BREAKS, NA_TIMER, NA_CAM, NA_MIC, NA_VOL, NA_BRI, NA_PREV, NA_PLAY, NA_NEXT,
            NA_CLEAR, NA_SETTINGS, NA_POWERMENU, NA_SOUND, NA_CAL, NA_SYS, NA_TIME, NA_KBD, NA_DISK };
struct NHit { double x0, y0, x1, y1; NAct act; };
std::vector<NHit> nhits;
enum Slider { SL_BRI, SL_KBD, SL_VOL };
struct { bool on = false; Slider kind = SL_VOL; double x0 = 0, x1 = 1; } ndrag;  // slider being dragged

bool awake;                     // "Stay awake": nidle's idle lock / screen-off paused
int64_t panel_t0;               // open time, for the slide-in
double panel_scroll, panel_max_scroll;  // how far the part above the footer is scrolled, and can be
pa_time_event* panel_timer;     // close after the pointer left
void idle_pause_sync();
void toggles_save();
void signal_named(const std::string& name, int sig);

std::string break_sub() {  // the tile: minutes to the next break, "Now" during one, "Off"
    if (!theme.break_on) return txt.s_off;
    if (breaks.end || breaks.prompt) return txt.break_now;
    char b[32];
    int64_t left = std::max<int64_t>(theme.break_every * 60000LL - breaks.active, breaks.snooze_until - wall_ms());  // snoozed: its end
    snprintf(b, sizeof b, txt.break_soon.c_str(), int(std::max<int64_t>(1, (left + 59999) / 60000)));
    return b;
}

int panel_width(int bar_px) {  // % of the screen (the bar spans it, bar_px wide), in logical units
    return int(std::clamp(bar_px * theme.panel_width / 100.0 / S, cfg.panel_min_w, cfg.panel_max_w));
}

void vol_set(int pct) {
    if (!pctx || sink_name.empty()) return;
    pa_cvolume cv;
    pa_cvolume_set(&cv, sink_cv.channels ? sink_cv.channels : 2, pa_volume_t(std::clamp(pct, 0, 100) * double(PA_VOLUME_NORM) / 100));
    pa_operation_unref(pa_context_set_sink_volume_by_name(pctx, sink_name.c_str(), &cv, nullptr, nullptr));
}

void kbd_set(int lv) {
    if (!login || kbd_max <= 0) return;
    try { login->callMethod("SetBrightness").onInterface("org.freedesktop.login1.Session").withArguments(std::string("leds"), kbd_name, uint32_t(lv)); set(kbd_level, lv); }
    catch (const sdbus::Error& e) { fprintf(stderr, "nbar: keyboard light: %s\n", e.what()); }
}

void bri_set(int pct) {
    if (!login || bl_max <= 0) return;
    int v = std::clamp(bl_max * pct / 100, std::max(1, bl_max * cfg.bri_min / 100), bl_max);
    try {
        login->callMethod("SetBrightness").onInterface("org.freedesktop.login1.Session").withArguments(std::string("backlight"), bl_name, uint32_t(v));
        set(bri, int(v * 100.0 / bl_max + 0.5));
    } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: brightness: %s\n", e.what()); }
}

bool panel_closing;
int64_t panel_close_t0;
double panel_v() { return panel_closing ? anim_out(panel_close_t0, cfg.panel_close_ms) : anim_v(panel_t0, cfg.panel_anim_ms); }  // 0 gone .. 1 in place

void panel_destroy();
void panel_close() {  // glides out, then goes
    if (!panel_open || panel_closing) return;
    if (popup_from_panel) close_popup();
    if (panel_timer) { api->time_free(panel_timer); panel_timer = nullptr; }
    if (!nconfigured) { panel_destroy(); return; }
    panel_closing = true;
    panel_close_t0 = mono_ms();
    ndrag.on = false;
    no_input(nsurf, true);
    ndirty = true;
}

void panel_destroy() {
    panel_closing = false;
    if (nlsurf) zwlr_layer_surface_v1_destroy(nlsurf);
    scale_detach(nsc);
    if (nsurf) wl_surface_destroy(nsurf);
    nlsurf = nullptr; nsurf = nullptr;
    for (auto& b : nbufs) buf_free(b);
    panel_open = nconfigured = ndrag.on = false;
}

const zwlr_layer_surface_v1_listener nlsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        NSW = w; NSH = h; NBW = nsc.px(w); NBH = nsc.px(h); NW = int(w / S); NH = int(h / S); nconfigured = ndirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { panel_destroy(); },
};

void panel_open_now(wl_output* where) {  // where: the screen it opens on
    if (app_lock.active) { app_lock_remind(); return; }
    if (panel_closing) {  // back in from where it was
        panel_closing = false;
        panel_t0 = mono_ms() - int64_t(cfg.panel_anim_ms * 0.4);
        no_input(nsurf, false);
        ndirty = true;
        return;
    }
    if (panel_open || !lsh || !comp) return;
    panel_open = true;
    panel_t0 = mono_ms();
    panel_scroll = 0;
    nsurf = wl_compositor_create_surface(comp);
    Bar* on = panel_bar = bar_on(where);
    nlsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, nsurf, on ? on->info.out : nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nbar-panel");
    zwlr_layer_surface_v1_set_anchor(nlsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
    zwlr_layer_surface_v1_set_size(nlsurf, int(panel_width(on ? on->SW : 0) * S), 0);
    int g = int(cfg.panel_gap * S);
    zwlr_layer_surface_v1_set_margin(nlsurf, g, g, g, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(nlsurf, 0);  // 0: placed below the bar
    if (zwlr_layer_surface_v1_get_version(nlsurf) >= ZWLR_LAYER_SURFACE_V1_SET_KEYBOARD_INTERACTIVITY_SINCE_VERSION)
        zwlr_layer_surface_v1_set_keyboard_interactivity(nlsurf, 2);  // on demand: Esc after a click closes it
    zwlr_layer_surface_v1_add_listener(nlsurf, &nlsurf_lis, nullptr);
    scale_attach(nsc, nsurf, [](Scale&) { NBW = nsc.px(NSW); NBH = nsc.px(NSH); ndirty = true; });
    wl_surface_commit(nsurf);
    read_bt();
    read_notif_history();
    ensure_art();
    tick_sys();
}

void panel_toggle() {  // the shortcut: on the focused screen
    Bar* f = focused_bar();
    if (panel_open && !panel_closing) panel_close(); else panel_open_now(f ? f->info.out : nullptr);
}

void panel_close_later() {  // the pointer left: close unless it comes back (or is in a list the panel opened)
    if (!panel_open) return;
    timeval tv;
    gettimeofday(&tv, nullptr);
    tv.tv_usec += cfg.panel_leave_ms * 1000L;
    tv.tv_sec += tv.tv_usec / 1000000;
    tv.tv_usec %= 1000000;
    auto cb = [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
        a->time_free(e);
        panel_timer = nullptr;
        extern wl_surface* ptr_surf;
        if (ptr_surf != nsurf && !(popup_from_panel && pop != P_NONE)) panel_close();
    };
    if (panel_timer) api->time_restart(panel_timer, &tv);
    else panel_timer = api->time_new(api, &tv, cb, nullptr);
}

void panel_stay() { if (panel_timer) { api->time_free(panel_timer); panel_timer = nullptr; } }

// Hot corner: a tiny transparent overlay surface in the top-right corner; entering it opens the panel.
// Hot corner and left edge: tiny empty overlay surfaces; entering one opens the panel there.
void clear_surface(wl_surface* s, Buf* set, uint32_t w, uint32_t h) {  // attach a fully transparent buffer
    Buf* b = get_buf(shm, set, std::max(1u, w), std::max(1u, h));
    if (!b) return;
    memset(b->data, 0, b->size);
    wl_surface_attach(s, b->b, 0, 0);
    wl_surface_damage_buffer(s, 0, 0, b->w, b->h);
    wl_surface_commit(s);
    b->busy = true;
}

void corner_drop(Bar& b) {
    if (!b.csurf) return;
    zwlr_layer_surface_v1_destroy(b.clsurf);
    wl_surface_destroy(b.csurf);
    b.clsurf = nullptr; b.csurf = nullptr;
    for (auto& f : b.cbufs) buf_free(f);
}

const zwlr_layer_surface_v1_listener clsurf_lis = {
    .configure = [](void* d, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        auto* b = static_cast<Bar*>(d);
        clear_surface(b->csurf, b->cbufs, w, h);
    },
    .closed = [](void* d, zwlr_layer_surface_v1*) { corner_drop(*static_cast<Bar*>(d)); },
};

void corner_update() {  // follow theme panel.hot_corner, on every screen whose top right is a real corner
    for (auto& b : bars) {
        bool want = theme.panel_corner && lsh && comp && desk_edge(b.info, 1);
        if (want && !b.csurf) {
            b.csurf = wl_compositor_create_surface(comp);
            b.clsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, b.csurf, b.info.out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nbar-corner");
            zwlr_layer_surface_v1_set_anchor(b.clsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
            zwlr_layer_surface_v1_set_size(b.clsurf, cfg.corner_px, cfg.corner_px);
            zwlr_layer_surface_v1_set_exclusive_zone(b.clsurf, -1);
            zwlr_layer_surface_v1_add_listener(b.clsurf, &clsurf_lis, &b);
            wl_surface_commit(b.csurf);
        } else if (!want) corner_drop(b);
    }
}

void paint_panel(cairo_t* cr) {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, S, S);
    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    nhits.clear();
    auto card = [&](double x, double y, double w, double h, double r, uint32_t c, double a) { round_rect(cr, x, y, w, h, r); cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, a); cairo_fill(cr); };
    auto text = [&](const std::string& m, double pt, bool bold, double x, double cy, uint32_t c, int align = 0, int maxw = -1) {
        set_font(L, pt, bold);
        auto [w, h] = layout(L, m, maxw);
        show(cr, L, align == 1 ? x - w / 2.0 : align == 2 ? x - w : x, cy - h / 2.0, c);
        return w;
    };
    auto circle = [&](double cx, double cy, double r, uint32_t c, double a) { cairo_new_sub_path(cr); cairo_arc(cr, cx, cy, r, 0, 2 * M_PI); cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, a); cairo_fill(cr); };

    round_rect(cr, cfg.line_w / 2.0, cfg.line_w / 2.0, NW - cfg.line_w, NH - cfg.line_w, cfg.panel_radius);
    cairo_set_source_rgba(cr, (pal.surface >> 16 & 255) / 255.0, (pal.surface >> 8 & 255) / 255.0, (pal.surface & 255) / 255.0, cfg.panel_bg_alpha);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);

    double p = cfg.panel_pad, w = NW - 2 * p, y = p;
    bool stats = panel_shows("stats");
    double footer_y = stats ? NH - p - cfg.footer_h : NH - p, view_h = footer_y - cfg.tile_gap / 2.0;
    cairo_save(cr);  // everything above the footer scrolls inside this clip
    cairo_rectangle(cr, 0, 0, NW, view_h);
    cairo_clip(cr);
    cairo_translate(cr, 0, -panel_scroll);
    // header: clock, date, settings + power
    time_t now = time(nullptr);
    char tb[32], db[64];
    strftime(tb, sizeof tb, time_format(false).c_str(), localtime(&now));
    strftime(db, sizeof db, txt.panel_date_fmt.c_str(), localtime(&now));
    text(tb, cfg.panel_time_pt, true, p, y + 16 * FK, pal.text);
    text(esc(db), cfg.small_pt, false, p, y + 40 * FK, pal.muted);
    for (int i = 0; i < 2; i++) {
        double cx = NW - p - cfg.panel_btn_r - i * cfg.panel_btn_gap, cy = y + 24;
        circle(cx, cy, cfg.panel_btn_r, pal.background, cfg.panel_card_alpha);
        text(i ? txt.panel_settings : txt.panel_power, cfg.title_pt, false, cx, cy, i ? pal.text : pal.warn, 1);
        nhits.push_back({cx - cfg.panel_btn_r, cy - cfg.panel_btn_r, cx + cfg.panel_btn_r, cy + cfg.panel_btn_r, i ? NA_SETTINGS : NA_POWERMENU});
    }
    y += cfg.panel_header_h;

    // tiles
    std::string bt_name;
    for (auto& d : bt_devs) if (d.connected) { bt_name = d.name; break; }
    int pi = power == "power-saver" ? 0 : power == "performance" ? 2 : 1;
    char calb[32], sysb[48];
    strftime(calb, sizeof calb, txt.cal_fmt.c_str(), localtime(&now));
    snprintf(sysb, sizeof sysb, txt.sys_fmt.c_str(), std::max(cpu_pct, 0), std::max(mem_pct, 0));
    struct Tile { std::string icon, title, sub; bool on; NAct act, more; bool has_more;
                  bool split = false; std::string icon2 = {}, title2 = {}, sub2 = {}; bool on2 = false; NAct act2 = NA_WIFI; };  // split: a full row, two halves
    std::vector<Tile> all = {  // same order as the first PANEL_TILES of panel_items
        {wifi_on ? txt.wifi : txt.i_wifi_off, txt.t_wifi, !wifi_on ? txt.s_off : net_type == "wifi" ? net_name : txt.s_none, wifi_on, NA_WIFI, NA_WIFI_MORE, true},
        {bt_powered ? txt.bt_on : txt.bt_off, txt.t_bt, bt_adapter.empty() ? txt.s_unavail : !bt_powered ? txt.s_off : bt_name.empty() ? txt.s_on : bt_name, bt_powered, NA_BT, NA_BT_MORE, !bt_adapter.empty()},
        {txt.vol, txt.t_sound, txt.s_sound, false, NA_SOUND, NA_SOUND, true},
        {dnd_on ? txt.i_dnd : txt.i_bell_on, txt.t_dnd, dnd_on ? txt.s_on : txt.s_off, dnd_on, NA_DND, NA_DND, false},
        {cam_block ? txt.i_cam_off : txt.i_cam, txt.t_cam, cam_block ? txt.s_off : cam_settable() ? txt.s_on : txt.s_setup, !cam_block, NA_CAM, NA_CAM, false,
         true, mic_block || mic_all_muted ? txt.i_mic_off : txt.i_mic, txt.t_mic, mic_block || mic_all_muted ? txt.s_off : txt.s_on,
         !(mic_block || mic_all_muted), NA_MIC},
        {txt.i_power, txt.t_power, power.empty() ? txt.s_unavail : txt.profile_names[pi], pi == 2, NA_POWER, NA_POWER, false},
        {txt.saver_icon, txt.t_saver, txt.saver_levels[std::clamp(theme.saver, 0, 2)], theme.saver > 0, NA_SAVER, NA_SAVER, false},
        {awake ? txt.i_awake : txt.i_awake_off, txt.t_awake, awake ? txt.s_awake : txt.s_off, awake, NA_AWAKE, NA_AWAKE, false},
        {txt.break_icon, txt.t_breaks, break_sub(), theme.break_on, NA_BREAKS, NA_BREAKS, false},
        {txt.timer_icon, txt.t_timer, timer_active(tmr) ? timer_text() : txt.timer_sub, timer_active(tmr), NA_TIMER, NA_TIMER, true},
        {txt.game, txt.t_game, game ? txt.s_on : txt.s_off, game, NA_GAME, NA_GAME, false},
        {txt.st_icon, txt.t_time, st_total_text.empty() ? "0m" : st_total_text, false, NA_TIME, NA_TIME, true},
        {txt.cpu, txt.t_sys, sysb, false, NA_SYS, NA_SYS, true},
        {txt.i_disk, txt.t_disk, disk_sub(), false, NA_DISK, NA_DISK, true},
        {txt.i_cal, txt.t_cal, calb, false, NA_CAL, NA_CAL, true},
    };
    std::vector<Tile> tiles;  // the ones switched on in Settings > Side panel
    for (size_t i = 0; i < all.size(); i++) if (panel_shows(panel_items[i])) tiles.push_back(all[i]);
    double tw = (w - cfg.tile_gap) / 2, th = cfg.tile_h;
    size_t slot = 0;  // grid cells used
    auto half = [&](double tx, double ty, double hw, const std::string& icon, const std::string& title, const std::string& sub, bool on, NAct act) {
        // half a tile: the icon, its name under it (or "Set up" / "Off" when that says more)
        double cx = tx + hw / 2;
        uint32_t fg = on ? pal.surface : pal.text;
        text(icon, cfg.title_pt, false, cx, ty + th * 0.38, fg, 1);
        text("<b>" + esc(sub == txt.s_setup ? sub : title) + "</b>", cfg.small_pt, true, cx, ty + th * 0.76, on ? pal.surface : pal.muted, 1, int(hw - 8));
        nhits.push_back({tx, ty, tx + hw, ty + th, act});
    };
    for (size_t i = 0; i < tiles.size(); i++) {
        Tile& tl = tiles[i];
        if (tl.split) {  // camera | microphone: one tile, each half its own switch
            double tx = p + (slot % 2) * (tw + cfg.tile_gap), ty = y + (slot / 2) * (th + cfg.tile_gap), hw = tw / 2;
            slot++;
            cairo_save(cr);
            round_rect(cr, tx, ty, tw, th, cfg.tile_radius);
            cairo_clip(cr);
            card(tx, ty, hw, th, 0, tl.on ? pal.accent : pal.background, tl.on ? 1 : cfg.panel_card_alpha);
            card(tx + hw, ty, hw, th, 0, tl.on2 ? pal.accent : pal.background, tl.on2 ? 1 : cfg.panel_card_alpha);
            cairo_restore(cr);
            card(tx + hw - cfg.line_w / 2.0, ty + th * 0.22, cfg.line_w, th * 0.56, 0, pal.border, 1);  // the divide
            half(tx, ty, hw, tl.icon, tl.title, tl.sub, tl.on, tl.act);
            half(tx + hw, ty, hw, tl.icon2, tl.title2, tl.sub2, tl.on2, tl.act2);
            continue;
        }
        double tx = p + (slot % 2) * (tw + cfg.tile_gap), ty = y + (slot / 2) * (th + cfg.tile_gap), cy = ty + th / 2;
        slot++;
        card(tx, ty, tw, th, cfg.tile_radius, tl.on ? pal.accent : pal.background, tl.on ? 1 : cfg.panel_card_alpha);
        uint32_t fg = tl.on ? pal.surface : pal.text, sub = tl.on ? pal.surface : pal.muted;
        circle(tx + 26 * FK, cy, cfg.tile_icon_r, tl.on ? pal.surface : pal.border, tl.on ? 0.18 : 1);
        text(tl.icon, cfg.title_pt, false, tx + 26 * FK, cy, fg, 1);
        int tmax = int(tw - 50 * FK - (tl.has_more ? cfg.tile_more_w : 10));
        text("<b>" + esc(tl.title) + "</b>", cfg.popup_pt, true, tx + 50 * FK, cy - 8 * FK, fg, 0, tmax);
        text(esc(tl.sub), cfg.small_pt, false, tx + 50 * FK, cy + 9 * FK, sub, 0, tmax);
        double split = tl.has_more ? tx + tw - cfg.tile_more_w : tx + tw;
        nhits.push_back({tx, ty, split, ty + th, tl.act});
        if (tl.has_more) {
            text(txt.more, cfg.popup_pt, false, tx + tw - cfg.tile_more_w / 2.0, cy, sub, 1);
            nhits.push_back({split, ty, tx + tw, ty + th, tl.more});
        }
    }
    if (slot) y += (slot + 1) / 2 * (th + cfg.tile_gap) + cfg.tile_gap / 2.0;

    // network: speed now, data today / this month
    if (panel_shows("network") && !speed.empty()) {
        double nh = 2 * cfg.slider_row_h * 0.7;
        card(p, y, w, nh, cfg.card_radius, pal.background, cfg.panel_card_alpha);
        text("<b>" + txt.p_net + "</b>", cfg.small_pt, true, p + 16, y + nh * 0.3, pal.muted);
        text(speed, cfg.popup_pt, false, p + w - 16, y + nh * 0.3, pal.text, 2);
        text(col(pal.muted, txt.today) + " " + data_day + "   " + col(pal.muted, txt.month) + " " + data_month, cfg.popup_pt, false,
             p + w - 16, y + nh * 0.72, pal.text, 2);
        y += nh + cfg.tile_gap + 2;
    }

    // sliders
    std::vector<Slider> sl;  // screen, keyboard (when the laptop has one), sound
    if (panel_shows("sliders")) {
        if (bl_max > 0) sl.push_back(SL_BRI);
        if (kbd_max > 0) sl.push_back(SL_KBD);
        sl.push_back(SL_VOL);
    }
    int rows = sl.size();
    if (rows) {
    card(p, y, w, rows * cfg.slider_row_h + 8, cfg.card_radius, pal.background, cfg.panel_card_alpha);
    for (int i = 0; i < rows; i++) {
        bool is_vol = sl[i] == SL_VOL;
        int v = std::max(0, is_vol ? vol : sl[i] == SL_BRI ? bri : kbd_level * 100 / std::max(1, kbd_max));
        bool off = is_vol && muted;
        double cy = y + 4 + cfg.slider_row_h / 2.0 + i * cfg.slider_row_h, x0 = p + 44, x1 = p + w - cfg.slider_value_w, r = cfg.vol_track_h / 2.0;
        text(is_vol ? (muted ? txt.osd_muted : txt.vol) : sl[i] == SL_BRI ? txt.bri : txt.kbd, cfg.title_pt, false, p + 22 * FK, cy, off ? pal.muted : pal.text, 1);
        round_rect(cr, x0, cy - r, x1 - x0, cfg.vol_track_h, r);
        rgb(cr, pal.border);
        cairo_fill(cr);
        round_rect(cr, x0, cy - r, std::max(2 * r, (x1 - x0) * std::min(v, 100) / 100.0), cfg.vol_track_h, r);
        rgb(cr, off ? pal.muted : pal.accent);
        cairo_fill(cr);
        circle(x0 + (x1 - x0) * std::min(v, 100) / 100.0, cy, cfg.slider_knob, pal.text, 1);
        text(std::to_string(v) + "%", cfg.small_pt, false, p + w - 14, cy, pal.muted, 2);
        nhits.push_back({x0 - cfg.slider_knob, cy - cfg.slider_row_h / 2.0, x1 + cfg.slider_knob, cy + cfg.slider_row_h / 2.0, is_vol ? NA_VOL : sl[i] == SL_BRI ? NA_BRI : NA_KBD});
    }
    y += rows * cfg.slider_row_h + 8 + cfg.tile_gap + 2;
    }

    // now playing
    if (!mus.status.empty() && panel_shows("media")) {
        card(p, y, w, cfg.media_h, cfg.card_radius, pal.background, cfg.panel_card_alpha);
        double ax = p + 12, ay = y + (cfg.media_h - cfg.panel_art) / 2.0;
        cairo_save(cr);
        round_rect(cr, ax, ay, cfg.panel_art, cfg.panel_art, cfg.card_radius / 1.6);
        cairo_clip(cr);
        if (art) {
            double aw = cairo_image_surface_get_width(art), ah = cairo_image_surface_get_height(art), k = cfg.panel_art / std::min(aw, ah);
            cairo_translate(cr, ax, ay);
            cairo_scale(cr, k, k);
            cairo_set_source_surface(cr, art, 0, 0);
            cairo_paint(cr);
        } else {
            rgb(cr, pal.border);
            cairo_paint(cr);
        }
        cairo_restore(cr);
        if (!art) text(txt.i_music, cfg.title_pt, false, ax + cfg.panel_art / 2.0, ay + cfg.panel_art / 2.0, pal.muted, 1);
        int tmax = int(w - 76 - 116);
        text("<b>" + esc(mus.title) + "</b>", cfg.popup_pt, true, p + 76 * FK, y + cfg.media_h / 2.0 - 10 * FK, pal.text, 0, tmax);
        text(esc(mus.artist), cfg.small_pt, false, p + 76 * FK, y + cfg.media_h / 2.0 + 9 * FK, pal.muted, 0, tmax);
        std::string icons[3] = {txt.prev, mus.status == "Playing" ? txt.pause : txt.play, txt.next};
        NAct acts[3] = {NA_PREV, NA_PLAY, NA_NEXT};
        for (int i = 0; i < 3; i++) {
            double cx = p + w - 92 + i * 38, cy = y + cfg.media_h / 2.0;
            if (i == 1) circle(cx, cy, cfg.panel_btn_r, pal.accent, 1);
            text(icons[i], cfg.title_pt, false, cx, cy, i == 1 ? pal.surface : pal.text, 1);
            nhits.push_back({cx - 18, cy - 18, cx + 18, cy + 18, acts[i]});
        }
        y += cfg.media_h + cfg.tile_gap + 8;
    }

    // notifications
    if (panel_shows("notifications")) {
    text("<b>" + txt.p_notifs + "</b>", cfg.popup_pt, true, p + 4, y, pal.text);
    if (!notif_hist.empty()) {
        int cw = text(txt.p_clear, cfg.small_pt, false, p + w - 4, y, pal.accent, 2);
        nhits.push_back({p + w - 4 - cw - 6, y - 10, p + w, y + 10, NA_CLEAR});
    }
    y += 16;
    if (notif_hist.empty()) text(txt.p_no_notifs, cfg.small_pt, false, p + 4, y + 14, pal.muted);
    int shown = 0;
    for (auto& n : notif_hist) {
        if (shown == theme.panel_notifs) break;
        card(p, y, w, cfg.notif_card_h, cfg.card_radius - 2, pal.background, cfg.panel_card_alpha);
        double cy = y + cfg.notif_card_h / 2.0;
        circle(p + 24 * FK, cy, cfg.notif_icon_r, pal.border, 1);
        std::string initial = n.app.empty() ? "?" : std::string(1, char(toupper(n.app[0])));
        text(esc(initial), cfg.small_pt, true, p + 24 * FK, cy, pal.text, 1);
        int aw = text(fmt_ago(n.time), cfg.small_pt, false, p + w - 12, cy - 9 * FK, pal.muted, 2);
        text("<b>" + esc(n.summary) + "</b>", cfg.popup_pt, true, p + 46 * FK, cy - 9 * FK, pal.text, 0, int(w - 46 * FK - aw - 20));
        text(esc(n.body), cfg.small_pt, false, p + 46 * FK, cy + 10 * FK, pal.muted, 0, int(w - 46 * FK - 16));
        y += cfg.notif_card_h + 8;
        shown++;
    }
    }

    cairo_restore(cr);
    double max_scroll = std::max(0.0, y + p - view_h);
    panel_max_scroll = max_scroll;
    if (panel_scroll > max_scroll) { panel_scroll = max_scroll; ndirty = true; }
    if (max_scroll > 0) {  // thin scrollbar on the right edge
        double bar_h = view_h * view_h / (view_h + max_scroll), bar_y = (view_h - bar_h) * panel_scroll / max_scroll;
        round_rect(cr, NW - cfg.scrollbar_w - 4, bar_y + 4, cfg.scrollbar_w, bar_h - 8, cfg.scrollbar_w / 2.0);
        rgb(cr, pal.border);
        cairo_fill(cr);
    }

    // footer, fixed: CPU, GPU, RAM, uptime
    if (stats) {
    card(p, footer_y, w, cfg.footer_h, cfg.card_radius, pal.background, cfg.panel_card_alpha);
    std::string fv[4] = {std::to_string(std::max(cpu_pct, 0)) + "%", gpu_pct >= 0 ? std::to_string(gpu_pct) + "%" : "–",
                         std::to_string(std::max(mem_pct, 0)) + "%", uptime_text};
    std::string fi[4] = {txt.cpu, txt.gpu, txt.mem, txt.uptime};
    std::string fl[4] = {txt.f_cpu, txt.f_gpu, txt.f_ram, txt.f_up};
    for (int i = 0; i < 4; i++) {
        double cx = p + w / 8 + i * w / 4;
        text(fi[i] + " <b>" + esc(fv[i]) + "</b>", cfg.popup_pt, true, cx, footer_y + cfg.footer_h / 2.0 - 6 * FK, pal.text, 1);
        text(fl[i], cfg.small_pt * 0.9, false, cx, footer_y + cfg.footer_h / 2.0 + 11 * FK, pal.muted, 1);
    }
    }

    g_object_unref(L);
}

void draw_panel() {
    ndirty = false;
    if (!nconfigured || !nsurf) return;
    bool moving = panel_closing ? anim_on(panel_close_t0, cfg.panel_close_ms) : anim_on(panel_t0, cfg.panel_anim_ms);
    if (panel_closing && !moving) { panel_destroy(); return; }  // glided out
    Buf* b = get_buf(shm, nbufs, NBW, NBH);
    if (!b) { pending_draw = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, NBW, NBH, NBW * 4);
    cairo_t* cr = cairo_create(cs);
    cairo_scale(cr, double(NBW) / NSW, double(NBH) / NSH);  // the screen's scale
    double v = panel_v();
    paint_faded(cr, v, (1 - v) * cfg.panel_slide_px * S, 0, [](cairo_t* c) { paint_panel(c); });
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    if (moving) frame_sets(nsurf, &ndirty);
    wl_surface_attach(nsurf, b->b, 0, 0);
    wl_surface_damage_buffer(nsurf, 0, 0, NBW, NBH);
    scale_show(nsc, NSW, NSH);
    wl_surface_commit(nsurf);
    b->busy = true;
}

void panel_drag(double x) {
    if (!ndrag.on) return;
    int v = int(std::lround(std::clamp((x - ndrag.x0) / (ndrag.x1 - ndrag.x0), 0.0, 1.0) * 100));
    if (ndrag.kind == SL_BRI) bri_set(v);
    else if (ndrag.kind == SL_VOL) vol_set(v);
    else if (kbd_max > 0) kbd_set(int(std::lround(v * kbd_max / 100.0)));  // keyboard: snap to its levels
}

void panel_click(double x, double y, uint32_t serial) {
    for (auto& h : nhits) {
        if (x < h.x0 || x > h.x1 || y < h.y0 || y > h.y1) continue;
        Hit anchor{0, 1, NONE, 0};
        switch (h.act) {
        case NA_WIFI: wifi_toggle(); break;
        case NA_BT: bt_power(!bt_powered); break;
        case NA_WIFI_MORE:
        case NA_BT_MORE:
            panel_anchor_y0 = h.y0 - panel_scroll;
            panel_anchor_y1 = h.y1 - panel_scroll;
            open_popup(h.act == NA_WIFI_MORE ? P_WIFI : P_BT, anchor, serial, true);
            break;
        case NA_DND: notif_call("SetDnd", !dnd_on); break;
        case NA_AWAKE: awake = !awake; idle_pause_sync(); toggles_save(); dirty = true; break;
        case NA_GAME: game_toggle(); break;
        case NA_POWER: power_cycle(); break;
        case NA_SAVER: theme.saver = (theme.saver + 1) % 3; save_theme(); ndirty = true; break;  // Off, Medium, Max; theme_cb applies it
        case NA_CAM: cam_toggle(); break;
        case NA_MIC:  // from what it is now: all muted turns them on, anything else turns them off
            mic_block = !(mic_block || mic_all_muted);
            session_set("mic", mic_block ? "off" : "on");
            mic_apply();
            ndirty = true;
            break;
        case NA_BREAKS: theme.break_on = !theme.break_on; break_rest(breaks); breaks.last = 0; save_theme(); break_tick(); ndirty = true; break;
        case NA_SOUND:
        case NA_CAL:
        case NA_SYS:
        case NA_TIME:
        case NA_DISK:
        case NA_TIMER:
            panel_anchor_y0 = h.y0 - panel_scroll;
            panel_anchor_y1 = h.y1 - panel_scroll;
            open_popup(h.act == NA_SOUND ? P_AUDIO : h.act == NA_CAL ? P_CAL : h.act == NA_SYS ? P_SYS : h.act == NA_TIME ? P_TIME :
                       h.act == NA_TIMER ? P_TIMER : P_DISK, anchor, serial, true);
            break;
        case NA_VOL:
        case NA_BRI:
        case NA_KBD:
            ndrag = {true, h.act == NA_BRI ? SL_BRI : h.act == NA_KBD ? SL_KBD : SL_VOL, h.x0 + cfg.slider_knob, h.x1 - cfg.slider_knob};
            panel_drag(x);
            break;
        case NA_PREV: mpris_call("Previous"); break;
        case NA_PLAY: mpris_call("PlayPause"); break;
        case NA_NEXT: mpris_call("Next"); break;
        case NA_CLEAR: notif_call("Clear"); break;
        case NA_SETTINGS: if (app_lock.active) { app_lock_remind(); break; } spawn(cfg.panel_settings_cmd.c_str()); panel_close(); break;
        case NA_POWERMENU: if (app_lock.active) { app_lock_remind(); break; } spawn(cfg.panel_power_cmd.c_str()); panel_close(); break;
        }
        return;
    }
}

// ── game overlay (Mod+O): click-through, redrawn only when a number changes ──
// NVIDIA through NVML, loaded at run time and used only while the GPU is already awake; dropped after it idles so the
// card can suspend again (an open NVML handle keeps it awake).
struct NvUtil { unsigned gpu, memory; };
struct {
    void* lib = nullptr;
    void* dev = nullptr;
    bool on = false, tried = false;
    int awake_ticks = 0;
    int64_t idle_since = 0, off_at = -1000000;
    int (*init)() = nullptr;
    int (*shutdown)() = nullptr;
    int (*handle)(unsigned, void**) = nullptr;
    int (*util)(void*, NvUtil*) = nullptr;
    int (*temp)(void*, int, unsigned*) = nullptr;
} nv;
std::string nv_dir;  // /sys/class/drm/cardN/device of the NVIDIA GPU, "-" = none

void nv_close() {
    if (nv.on && nv.shutdown) nv.shutdown();
    if (nv.on) nv.off_at = mono_ms();
    nv.on = false;
}

bool nv_poll(int& u, int& t) {  // false: asleep / none / not now
    if (nv_dir.empty()) {
        std::error_code ec;
        for (auto& e : fs::directory_iterator("/sys/class/drm", ec))
            if (read_line(e.path() / "device/vendor") == "0x10de") { nv_dir = e.path() / "device"; break; }
        if (nv_dir.empty()) nv_dir = "-";
    }
    if (nv_dir == "-" || read_line(nv_dir + "/power/runtime_status") != "active") { nv.awake_ticks = 0; nv_close(); return false; }
    if (!nv.on) {
        if (++nv.awake_ticks < cfg.nv_awake_ticks || mono_ms() - nv.off_at < cfg.nv_cooldown_ms) return false;
        if (!nv.tried) {
            nv.tried = true;
            if ((nv.lib = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL))) {
                nv.init = (int (*)())dlsym(nv.lib, "nvmlInit_v2");
                nv.shutdown = (int (*)())dlsym(nv.lib, "nvmlShutdown");
                nv.handle = (int (*)(unsigned, void**))dlsym(nv.lib, "nvmlDeviceGetHandleByIndex_v2");
                nv.util = (int (*)(void*, NvUtil*))dlsym(nv.lib, "nvmlDeviceGetUtilizationRates");
                nv.temp = (int (*)(void*, int, unsigned*))dlsym(nv.lib, "nvmlDeviceGetTemperature");
            }
        }
        if (!nv.init || !nv.handle || !nv.util || !nv.temp || nv.init() != 0) return false;
        if (nv.handle(0, &nv.dev) != 0) { nv.shutdown(); return false; }
        nv.on = true;
        nv.idle_since = 0;
    }
    NvUtil ut{};
    unsigned tc = 0;
    if (nv.util(nv.dev, &ut) != 0 || nv.temp(nv.dev, 0, &tc) != 0) { nv_close(); return false; }
    if (ut.gpu == 0) {
        if (!nv.idle_since) nv.idle_since = mono_ms();
        else if (mono_ms() - nv.idle_since > cfg.nv_idle_ms) { nv_close(); return false; }
    } else nv.idle_since = 0;
    u = int(ut.gpu);
    t = int(tc);
    return true;
}

int hwmon_temp(std::initializer_list<const char*> chips) {  // °C of the first chip found, -1 = none
    std::error_code ec;
    for (auto c : chips)
        for (auto& e : fs::directory_iterator("/sys/class/hwmon", ec))
            if (read_line(e.path() / "name") == c) return atoi(read_line(e.path() / "temp1_input").c_str()) / 1000;
    return -1;
}

// One overlay item: label, value, the widest value it can show (so the box keeps its size), a 0..1 fill for Bars.
// ── FPS: count the frames that reach the screen ──
// A 1x1 screencopy of the screen's centre with copy_with_damage: the compositor answers once per presented frame
// that changed that pixel, so frames per second = the game's frame rate (capped at the refresh rate). One tiny copy
// per frame, only while the overlay shows FPS.
zwlr_screencopy_frame_v1* fps_frame;
wl_buffer* fps_buffer;
uint32_t fps_fmt, fps_w, fps_h, fps_stride;
int fps_frames, fps_value = -1;
int64_t fps_since;
uint64_t fps_game;  // libnfps's frame counter at the last tick
bool fps_on;

void fps_request();
const zwlr_screencopy_frame_v1_listener fps_lis = {
    .buffer = [](void*, zwlr_screencopy_frame_v1*, uint32_t fmt, uint32_t w, uint32_t h, uint32_t stride) { fps_fmt = fmt; fps_w = w; fps_h = h; fps_stride = stride; },
    .flags = [](void*, zwlr_screencopy_frame_v1*, uint32_t) {},
    .ready = [](void*, zwlr_screencopy_frame_v1* f, uint32_t, uint32_t, uint32_t) {
        zwlr_screencopy_frame_v1_destroy(f);
        fps_frame = nullptr;
        fps_frames++;
        fps_request();  // wait for the next changed frame
    },
    .failed = [](void*, zwlr_screencopy_frame_v1* f) { zwlr_screencopy_frame_v1_destroy(f); fps_frame = nullptr; },  // the tick retries
    .damage = [](void*, zwlr_screencopy_frame_v1*, uint32_t, uint32_t, uint32_t, uint32_t) {},
    .linux_dmabuf = [](void*, zwlr_screencopy_frame_v1*, uint32_t, uint32_t, uint32_t) {},
    .buffer_done = [](void*, zwlr_screencopy_frame_v1* f) {
        if (!fps_buffer) {  // one tiny shm buffer, reused for every copy
            size_t size = size_t(fps_stride) * fps_h;
            int fd = memfd_create("nbar-fps", MFD_CLOEXEC);
            if (fd < 0 || ftruncate(fd, size) < 0) { if (fd >= 0) close(fd); return; }
            wl_shm_pool* pool = wl_shm_create_pool(shm, fd, size);
            fps_buffer = wl_shm_pool_create_buffer(pool, 0, fps_w, fps_h, fps_stride, fps_fmt);
            wl_shm_pool_destroy(pool);
            close(fd);
        }
        zwlr_screencopy_frame_v1_copy_with_damage(f, fps_buffer);
    },
};

std::string ov_screen;  // the overlay's screen (the focused one when it opened): its frames are counted

const OutputInfo* ov_output() {
    for (auto& b : bars) if (b.info.name == ov_screen) return &b.info;
    return nullptr;
}

void fps_request() {
    const OutputInfo* o = ov_output();
    if (!fps_on || !scm || !o || fps_frame || o->w <= 0) return;
    fps_frame = zwlr_screencopy_manager_v1_capture_output_region(scm, 0, o->out, o->w / o->scale / 2, o->h / o->scale / 2, 1, 1);
    zwlr_screencopy_frame_v1_add_listener(fps_frame, &fps_lis, nullptr);
}

void fps_set(bool on) {  // start / stop counting
    if (on == fps_on) { if (on) fps_request(); return; }
    fps_on = on;
    fps_frames = 0;
    fps_value = -1;
    fps_since = mono_ms();
    if (on) fps_request();
    else if (fps_frame) { zwlr_screencopy_frame_v1_destroy(fps_frame); fps_frame = nullptr; }
}

struct OvLine {
    std::string label, value, sample;
    double frac = -1;
    bool operator==(const OvLine&) const = default;
};
std::vector<OvLine> ov_lines;

void ov_tick() {
    std::vector<OvLine> v;
    char b[64];
    auto pct_temp = [&](int pct, int temp) {
        if (temp >= 0) snprintf(b, sizeof b, txt.ov_pct_temp.c_str(), std::max(pct, 0), temp);
        else snprintf(b, sizeof b, txt.ov_pct.c_str(), std::max(pct, 0));
        return std::string(b);
    };
    auto pct = [&](int p) { snprintf(b, sizeof b, txt.ov_pct.c_str(), std::max(p, 0)); return std::string(b); };
    int cpu_t = hwmon_temp({"k10temp", "coretemp", "zenpower"}), gpu_t = hwmon_temp({"amdgpu"});
    if (overlay_shows("cpu")) v.push_back({txt.ov_cpu, pct_temp(cpu_pct, cpu_t), cpu_t >= 0 ? cfg.ov_sample_pt : cfg.ov_sample_p, cpu_pct / 100.0});
    if (overlay_shows("gpu") && gpu_pct >= 0) v.push_back({txt.ov_igpu, pct_temp(gpu_pct, gpu_t), gpu_t >= 0 ? cfg.ov_sample_pt : cfg.ov_sample_p, gpu_pct / 100.0});
    if (overlay_shows("dgpu")) {
        int u, t;
        bool awake = nv_poll(u, t);
        if (nv_dir != "-") v.push_back({txt.ov_dgpu, awake ? pct_temp(u, t) : txt.ov_asleep, awake ? cfg.ov_sample_pt : txt.ov_asleep, awake ? u / 100.0 : -1});
    } else nv_close();
    if (overlay_shows("fans")) {  // CPU and GPU fan, thousands of rpm (hwmon fan labels, else the first two fans)
        int f[2] = {-1, -1};
        std::error_code ec;
        for (auto& e : fs::directory_iterator("/sys/class/hwmon", ec))
            for (int i = 1; i <= 4; i++) {
                std::string in = read_line(e.path() / ("fan" + std::to_string(i) + "_input")), lab = read_line(e.path() / ("fan" + std::to_string(i) + "_label"));
                if (in.empty()) continue;
                int k = lab == "cpu_fan" ? 0 : lab == "gpu_fan" ? 1 : f[0] < 0 ? 0 : 1;
                if (f[k] < 0 || !lab.empty()) f[k] = atoi(in.c_str());
            }
        if (f[0] >= 0) { snprintf(b, sizeof b, txt.ov_rpm_fmt.c_str(), f[0] / 1000.0, std::max(f[1], 0) / 1000.0); v.push_back({txt.ov_fans, b, cfg.ov_sample_fans}); }
    }
    if (overlay_shows("ram")) v.push_back({txt.ov_ram, pct(mem_pct), cfg.ov_sample_p, mem_pct / 100.0});
    if (overlay_shows("battery") && bat >= 0) v.push_back({txt.ov_bat, pct(bat), cfg.ov_sample_p, bat / 100.0});
    if (overlay_shows("clock")) {
        time_t t = time(nullptr);
        strftime(b, sizeof b, txt.ov_time_fmt.c_str(), localtime(&t));
        v.push_back({txt.ov_time, b, cfg.ov_sample_time});
    }
    if (overlay_shows("net")) v.push_back({txt.ov_net, txt.down + fmt_short(rate_rx) + " " + txt.up + fmt_short(rate_tx), cfg.ov_sample_net});
    // A game started with nfps counts its own frames (above the refresh rate too); otherwise count the screen's.
    bool want_fps = overlay_shows("fps");
    uint64_t game = want_fps ? fps_counter_read() : 0;
    bool in_game = fps_game && game > fps_game;
    int64_t now = mono_ms();
    if (in_game && now > fps_since) fps_value = int(std::lround((game - fps_game) * 1000.0 / (now - fps_since)));
    fps_game = game;
    fps_set(want_fps && !in_game);
    if (want_fps) {
        if (fps_on && now > fps_since) fps_value = int(std::lround(fps_frames * 1000.0 / (now - fps_since)));
        fps_frames = 0;
        fps_since = now;
        snprintf(b, sizeof b, txt.ov_fps_fmt.c_str(), std::max(fps_value, 0));
        v.insert(v.begin(), {txt.ov_fps, b, cfg.ov_sample_fps});  // first, it is what games care about
    }
    if (v != ov_lines) { ov_lines = v; vdirty = true; }
}

// Geometry, measured with the real font: per item the label and widest-value widths; the whole box in logical px.
struct OvGeo { std::vector<double> lw, vw; double label_col = 0, value_col = 0, w = 0, h = 0, k = 1; };
OvGeo ov_geo() {
    OvGeo g;
    g.k = theme.ov_size / 100.0;
    static cairo_surface_t* ms = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t* cr = cairo_create(ms);
    PangoLayout* L = pango_cairo_create_layout(cr);
    for (auto& l : ov_lines) {
        set_font(L, cfg.ov_pt * g.k, true);
        g.lw.push_back(layout(L, esc(l.label)).first);
        set_font(L, cfg.ov_pt * g.k);
        g.vw.push_back(layout(L, esc(l.sample)).first);
        g.label_col = std::max(g.label_col, g.lw.back());
        g.value_col = std::max(g.value_col, g.vw.back());
    }
    g_object_unref(L);
    cairo_destroy(cr);
    double pad = cfg.ov_pad * g.k, gap = cfg.ov_gap * g.k, sp = cfg.ov_label_gap * g.k, lh = cfg.ov_line_h * g.k;
    bool pills = theme.ov_style == "pills", bars = theme.ov_style == "bars";
    double row_h = lh + (bars ? cfg.ov_bar_gap * g.k + cfg.ov_bar_h * g.k : 0);
    size_t n = std::max<size_t>(1, ov_lines.size());
    if (theme.ov_row) {
        g.w = pills ? 0 : 2 * pad;
        for (size_t i = 0; i < ov_lines.size(); i++) g.w += g.lw[i] + sp + g.vw[i] + (pills ? 2 * pad : 0) + (i ? gap : 0);
        g.h = row_h + 2 * pad;
    } else {
        g.w = 2 * pad + g.label_col + sp + g.value_col;
        g.h = pills ? n * (row_h + 2 * pad * 0.6) + (n - 1) * gap * 0.4 : 2 * pad + n * row_h;
    }
    g.w = std::max(g.w, 2 * pad);
    return g;
}

void ov_size(int& w, int& h) {
    OvGeo g = ov_geo();
    w = int(std::ceil(g.w));
    h = int(std::ceil(g.h));
}

void ov_hide() {
    if (vlsurf) zwlr_layer_surface_v1_destroy(vlsurf);
    scale_detach(vsc);
    if (vsurf) wl_surface_destroy(vsurf);
    vlsurf = nullptr; vsurf = nullptr; vconfigured = false;
    for (auto& b : vbufs) buf_free(b);
    nv_close();
    fps_set(false);
}

const zwlr_layer_surface_v1_listener vlsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        VSW = w; VSH = h; VBW = vsc.px(w); VBH = vsc.px(h); vconfigured = vdirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { ov_hide(); },
};

void ov_show() {  // (re)create where theme.conf says
    ov_hide();
    if (!lsh || !comp) return;
    ov_tick();
    int w, h;
    ov_size(w, h);
    int pw = int(w * S), ph = int(h * S), m = int(cfg.ov_margin * S);
    Bar* f = focused_bar();  // where the game is
    ov_screen = f ? f->info.name : "";
    const OutputInfo* o = ov_output();
    vsurf = wl_compositor_create_surface(comp);
    vlsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, vsurf, o ? o->out : nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nbar-overlay");
    const std::string& at = theme.ov_pos;
    uint32_t T = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP, B = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM, Lf = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, R = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    if (at == "custom" && o && o->w > 0) {
        zwlr_layer_surface_v1_set_anchor(vlsurf, T | Lf);
        zwlr_layer_surface_v1_set_margin(vlsurf, (o->h - ph) * theme.ov_y / 100, 0, 0, (o->w - pw) * theme.ov_x / 100);
    } else {
        uint32_t a = at == "top-right" ? T | R : at == "bottom-left" ? B | Lf : at == "bottom-right" ? B | R : at == "top" ? T : T | Lf;
        zwlr_layer_surface_v1_set_anchor(vlsurf, a);
        zwlr_layer_surface_v1_set_margin(vlsurf, m, m, m, m);
    }
    zwlr_layer_surface_v1_set_size(vlsurf, pw, ph);
    zwlr_layer_surface_v1_set_exclusive_zone(vlsurf, -1);
    zwlr_layer_surface_v1_add_listener(vlsurf, &vlsurf_lis, nullptr);
    scale_attach(vsc, vsurf, [](Scale&) { VBW = vsc.px(VSW); VBH = vsc.px(VSH); vdirty = true; });
    wl_region* r = wl_compositor_create_region(comp);  // empty input region: clicks go to the game
    wl_surface_set_input_region(vsurf, r);
    wl_region_destroy(r);
    wl_surface_commit(vsurf);
}

void ov_toggle() {
    ov_on = !ov_on;
    if (ov_on) ov_show(); else ov_hide();
    toggles_save();
}

void paint_overlay(cairo_t* cr) {
    OvGeo g = ov_geo();
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, S, S);
    cairo_push_group(cr);  // drawn whole, then painted at the overall opacity
    const std::string& st = theme.ov_style;
    double k = g.k, pad = cfg.ov_pad * k, gap = cfg.ov_gap * k, sp = cfg.ov_label_gap * k, lh = cfg.ov_line_h * k, rad = theme.ov_corner * k;
    double bar_h = cfg.ov_bar_h * k, bar_gap = cfg.ov_bar_gap * k, row_h = lh + (st == "bars" ? bar_gap + bar_h : 0);
    double bg_a = theme.ov_opacity / 100.0;
    auto bg = [&](double x, double y, double w, double h, double r) {  // the style's backdrop for a box
        if (st == "shadow") return;  // no box at all
        double bw = theme.ov_border == "none" && st != "outline" ? 0 : theme.ov_border_w * k;
        round_rect(cr, x + bw / 2, y + bw / 2, w - bw, h - bw, std::max(0.0, r - bw / 2));
        cairo_set_source_rgba(cr, (pal.surface >> 16 & 255) / 255.0, (pal.surface >> 8 & 255) / 255.0, (pal.surface & 255) / 255.0,
                              st == "outline" ? bg_a * 0.35 : bg_a);
        if (bw <= 0) { cairo_fill(cr); return; }
        cairo_fill_preserve(cr);
        rgb(cr, theme.ov_border == "subtle" ? pal.border : pal.accent);  // Outline without a border choice uses the accent
        cairo_set_line_width(cr, bw);
        cairo_stroke(cr);
    };
    PangoLayout* L = pango_cairo_create_layout(cr);
    auto put = [&](const std::string& t, double x, double cy, bool bold, uint32_t c) {  // text, vertically centred
        set_font(L, cfg.ov_pt * k, bold);
        auto [w, h] = layout(L, esc(t));
        if (st == "shadow") {  // dark offset copy keeps it readable on any game
            cairo_set_source_rgba(cr, 0, 0, 0, 0.75);
            cairo_move_to(cr, x + 1.2 * k, cy - h / 2.0 + 1.2 * k);
            pango_cairo_show_layout(cr, L);
        }
        rgb(cr, c);
        cairo_move_to(cr, x, cy - h / 2.0);
        pango_cairo_show_layout(cr, L);
    };
    auto bar = [&](double x, double y, double w, double frac) {
        if (st != "bars" || frac < 0) return;
        round_rect(cr, x, y, w, bar_h, bar_h / 2);
        rgb(cr, pal.border);
        cairo_fill(cr);
        round_rect(cr, x, y, std::max(bar_h, w * std::clamp(frac, 0.0, 1.0)), bar_h, bar_h / 2);
        rgb(cr, frac >= cfg.sys_hot ? pal.warn : pal.accent);
        cairo_fill(cr);
    };
    bool pills = st == "pills";
    if (!pills) bg(0, 0, g.w, g.h, rad);
    if (theme.ov_row) {
        double x = pills ? 0 : pad;
        for (size_t i = 0; i < ov_lines.size(); i++) {
            double iw = g.lw[i] + sp + g.vw[i];
            if (pills) { bg(x, 0, iw + 2 * pad, g.h, g.h / 2); x += pad; }
            put(ov_lines[i].label, x, pad + lh / 2, true, pal.accent);
            put(ov_lines[i].value, x + g.lw[i] + sp, pad + lh / 2, false, pal.text);
            bar(x, pad + lh + bar_gap, iw, ov_lines[i].frac);
            x += iw + (pills ? pad : 0) + gap;
        }
    } else {
        double y = pills ? 0 : pad, pill_h = row_h + 2 * pad * 0.6;
        for (size_t i = 0; i < ov_lines.size(); i++) {
            double cy = pills ? y + pill_h / 2 - (row_h - lh) / 2 : y + lh / 2;
            if (pills) bg(0, y, g.w, pill_h, pill_h / 2);
            put(ov_lines[i].label, pad, cy, true, pal.accent);
            put(ov_lines[i].value, pad + g.label_col + sp, cy, false, pal.text);
            bar(pad, cy + lh / 2 + bar_gap, g.label_col + sp + g.value_col, ov_lines[i].frac);
            y += pills ? pill_h + gap * 0.4 : row_h;
        }
    }
    g_object_unref(L);
    cairo_pop_group_to_source(cr);
    cairo_paint_with_alpha(cr, theme.ov_alpha / 100.0);
}

void draw_overlay() {
    vdirty = false;
    if (!vconfigured || !vsurf) return;
    OvGeo g = ov_geo();
    if (int(std::ceil(g.w) * S) != VSW || int(std::ceil(g.h) * S) != VSH) { ov_show(); return; }  // items / size changed
    Buf* b = get_buf(shm, vbufs, VBW, VBH);
    if (!b) { pending_draw = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, VBW, VBH, VBW * 4);
    cairo_t* cr = cairo_create(cs);
    cairo_scale(cr, double(VBW) / VSW, double(VBH) / VSH);  // the screen's scale
    paint_overlay(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    wl_surface_attach(vsurf, b->b, 0, 0);
    wl_surface_damage_buffer(vsurf, 0, 0, VBW, VBH);
    scale_show(vsc, VSW, VSH);
    wl_surface_commit(vsurf);
    b->busy = true;
}

// ── input ────────────────────────────────────────────────────────────────────
wl_surface* ptr_surf;
double px, py;
Wheel wheel;

const Hit* hit_at(const Bar& b, double x) {
    for (auto& h : b.hits) if (x >= h.x0 && x <= h.x1) return &h;
    return nullptr;
}

void popup_click() {
    for (auto& h : phits) {
        if (px < h.x0 || px > h.x1 || py < h.y0 || py > h.y1) continue;
        switch (h.act) {
        case PA_PREV: case PA_PLAY: case PA_NEXT:
            press_act = h.act;
            press_t0 = mono_ms();
            if (h.act != PA_PLAY) track_dir = h.act == PA_NEXT ? 1 : -1;  // the new track comes from that side
            mpris_call(h.act == PA_PREV ? "Previous" : h.act == PA_NEXT ? "Next" : "PlayPause");
            pdirty = true;
            break;
        case PA_SHUFFLE: case PA_LOOP:
            try {
                if (h.act == PA_SHUFFLE) mpris->setProperty("Shuffle").onInterface(PLAYER).toValue(mmore.shuffle <= 0);
                else mpris->setProperty("LoopStatus").onInterface(PLAYER).toValue(std::string(mmore.loop == 0 ? "Playlist" : mmore.loop == 1 ? "Track" : "None"));
            } catch (const sdbus::Error& e) { fprintf(stderr, "nbar: shuffle / repeat: %s\n", e.what()); }
            read_music_more();  // not every player says it changed
            break;
        case PA_PLAYER_PREV: case PA_PLAYER_NEXT:  // playerctld's previous / next player becomes the one shown
            track_dir = h.act == PA_PLAYER_NEXT ? 1 : -1;
            try { mpris->callMethod(h.act == PA_PLAYER_NEXT ? "Shift" : "Unshift").onInterface(PLAYERCTLD); }
            catch (const sdbus::Error& e) { fprintf(stderr, "nbar: switch player: %s\n", e.what()); }
            break;
        case PA_SEEK: seeking = true; seek_update(px); break;
        case PA_WIFI_TOGGLE: wifi_toggle(); break;
        case PA_CONNECT: if (size_t(h.idx) < aps.size()) wifi_connect(aps[h.idx]); close_popup(); break;
        case PA_FORGET: if (size_t(h.idx) < aps.size()) wifi_forget(aps[h.idx]); break;
        case PA_SETTINGS: if (app_lock.active) { app_lock_remind(); close_popup(); break; } spawn(cfg.settings_cmd.c_str()); close_popup(); break;
        case PA_TM_TAB: case PA_SW_TOGGLE: case PA_SW_LAP: case PA_SW_RESET: case PA_CD_PRESET: case PA_CD_TOGGLE:
        case PA_CD_MINUS: case PA_CD_PLUS: case PA_CD_RESET: timer_action(h.act, h.idx); break;
        case PA_DND: notif_call("SetDnd", !dnd_on); break;
        case PA_CLEAR: notif_call("Clear"); break;
        case PA_BT_POWER: bt_power(!bt_powered); break;
        case PA_BT_DEV: if (size_t(h.idx) < bt_devs.size()) bt_click(bt_devs[h.idx]); break;
        case PA_BT_SETTINGS: if (app_lock.active) { app_lock_remind(); close_popup(); break; } spawn(cfg.bt_settings_cmd.c_str()); close_popup(); break;
        case PA_SINK: audio_set_default(0, h.idx); break;
        case PA_SOURCE: audio_set_default(1, h.idx); break;
        case PA_CAL_PREV: cal_offset--; pdirty = true; break;
        case PA_CAL_NEXT: cal_offset++; pdirty = true; break;
        case PA_CAL_TODAY: cal_offset = 0; pdirty = true; break;
        case PA_ST_DAY: st_sel = h.idx; st_popup_data(); pdirty = true; break;
        case PA_TRAY_EXPAND:
            if (size_t(h.idx) < tray.size()) {
                TrayApp& a = *tray[h.idx];
                if (a.key == tray_expanded) tray_expanded.clear();
                else { saver_wake(a); tray_read_menu(a); tray_expanded = a.key; }
                popup_resize();
            }
            break;
        case PA_TRAY_OPEN: if (app_lock.active) { app_lock_remind(); close_popup(); break; } if (size_t(h.idx) < tray.size()) tray_open(*tray[h.idx]); close_popup(); break;
        case PA_TRAY_QUIT: if (app_lock.active) { app_lock_remind(); close_popup(); break; } if (size_t(h.idx) < tray.size()) tray_quit(*tray[h.idx]); break;  // the row goes when the app does
        case PA_TRAY_ITEM:
            if (size_t(h.idx / 1000) < tray.size() && size_t(h.idx % 1000) < tray[h.idx / 1000]->entries.size())
                tray_menu_click(*tray[h.idx / 1000], tray[h.idx / 1000]->entries[h.idx % 1000].id);
            close_popup();
            break;
        case PA_MUTE: audio_toggle_mute(h.idx / 1000, h.idx % 1000); break;
        case PA_VOL:
            vdrag = {true, h.idx / 1000, h.idx % 1000, h.x0 + cfg.vol_knob, h.x1 - cfg.vol_knob};
            vol_drag(px);
            break;
        }
        return;
    }
}

void bar_click(Bar& b, uint32_t button, uint32_t serial) {
    panel_close();
    const Hit* h = hit_at(b, px);
    if (!h) return;
    auto pop_up = [&](Pop p) { open_popup(p, *h, serial, false, &b); };
    switch (h->act) {
    case WS: if (app_lock.active) app_lock_remind(); else niri_focus(h->arg); break;
    case MUSIC: if (button == BTN_RIGHT) mpris_call("Next"); else pop_up(P_MUSIC); break;
    case NET: pop_up(P_WIFI); break;
    case NOTIF: pop_up(P_NOTIF); break;
    case BT: pop_up(P_BT); break;
    case CLOCK: pop_up(P_CAL); break;
    case SYS: pop_up(P_SYS); break;
    case GAME: game_toggle(); break;
    case TIME: pop_up(P_TIME); break;
    case TIMER: pop_up(P_TIMER); break;
    case VOL: if (button == BTN_RIGHT) volume_mute(); else pop_up(P_AUDIO); break;
    case POWER: power_cycle(); break;
    case REC: if (rec_pid > 0) kill(rec_pid, SIGUSR1); break;  // nshot stops the recorder (and kills it if it hangs)
    case COPY: if (app_lock.active) app_lock_remind(); else spawn(cfg.tools_cmd[5]); break;
    case LOCK: app_lock_toggle(); break;
    case TRAY: if (app_lock.active) app_lock_remind(); else pop_up(P_TRAY); break;
    default: break;
    }
}

// ── tools panel: left edge pushed into edge_hits times within edge_window_ms ──
wl_surface* tsurf;
zwlr_layer_surface_v1* tlsurf;
Buf tbufs[2];
int TW, TH, TBW, TBH;
double TS = 1;  // the tools panel's scale: S, less when its rows would not fit the screen's height
bool tconfigured, tdirty, tools_open;
int64_t tools_t0;
pa_time_event* tools_timer;
struct THit { double y0, y1; int tool; };
std::vector<THit> thits;
int tools_pending = -1;  // tool to start once the panel has left the screen

bool edge_hit(int64_t now) {  // one push into the strip; true when it is the edge_hits-th in time
    static int64_t first;
    static int n;
    if (n == 0 || now - first > theme.edge_window) { first = now; n = 0; }
    if (++n < cfg.edge_hits) return false;
    n = 0;
    return true;
}

bool tools_closing;
int64_t tools_close_t0;
double tools_v() { return tools_closing ? anim_out(tools_close_t0, cfg.panel_close_ms) : anim_v(tools_t0, cfg.panel_anim_ms); }

void tools_destroy();
void tools_close() {  // glides out, then goes
    if (!tools_open || tools_closing) return;
    if (!tconfigured) { tools_destroy(); return; }
    tools_closing = true;
    tools_close_t0 = mono_ms();
    no_input(tsurf, true);
    tdirty = true;
}

void tools_destroy() {
    tools_closing = false;
    if (tlsurf) zwlr_layer_surface_v1_destroy(tlsurf);
    scale_detach(tsc);
    if (tsurf) wl_surface_destroy(tsurf);
    tlsurf = nullptr; tsurf = nullptr;
    for (auto& b : tbufs) buf_free(b);
    tools_open = tconfigured = false;
}

void tools_later(int ms, pa_time_event_cb_t cb) {
    timeval tv;
    gettimeofday(&tv, nullptr);
    tv.tv_usec += ms * 1000L;
    tv.tv_sec += tv.tv_usec / 1000000;
    tv.tv_usec %= 1000000;
    if (tools_timer) api->time_free(tools_timer);
    tools_timer = api->time_new(api, &tv, cb, nullptr);
}

void tools_run(int tool) {
    if (app_lock.active) { app_lock_remind(); tools_close(); return; }
    if ((tool == 3 || tool == 4) && rec_pid > 0) { kill(rec_pid, SIGUSR1); tools_close(); return; }  // stop, like the bar's REC item
    tools_pending = tool;
    tools_close();
    tools_later(cfg.tools_spawn_ms, [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
        a->time_free(e);
        tools_timer = nullptr;
        spawn(cfg.tools_cmd[tools_pending], cfg.tools_args[tools_pending][0], cfg.tools_args[tools_pending][1]);
        tools_pending = -1;
    });
}

void tools_close_later() {
    tools_later(cfg.panel_leave_ms, [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
        a->time_free(e);
        tools_timer = nullptr;
        if (ptr_surf != tsurf) tools_close();
    });
}

double draw_tools(cairo_t* cr, double W, double H);
const zwlr_layer_surface_v1_listener tlsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        static cairo_surface_t* m = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);  // measure the rows
        cairo_t* mc = cairo_create(m);
        double need = draw_tools(mc, cfg.tools_w, 1e5);
        cairo_destroy(mc);
        TS = std::max(0.1, std::min(S, h / need));
        TSW = w; TSH = h; TBW = tsc.px(w); TBH = tsc.px(h); TW = int(w / TS); TH = int(h / TS); tconfigured = tdirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { tools_destroy(); },
};

void tools_open_now(wl_output* where) {  // where: the screen it opens on
    if (app_lock.active) { app_lock_remind(); return; }
    if (tools_closing) {
        tools_closing = false;
        tools_t0 = mono_ms() - int64_t(cfg.panel_anim_ms * 0.4);
        no_input(tsurf, false);
        tdirty = true;
        return;
    }
    if (tools_open || !lsh || !comp) return;
    tools_open = true;
    tools_t0 = mono_ms();
    tsurf = wl_compositor_create_surface(comp);
    tlsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, tsurf, where, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nbar-tools");
    zwlr_layer_surface_v1_set_anchor(tlsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
    zwlr_layer_surface_v1_set_size(tlsurf, int(cfg.tools_w * S), 0);
    int g = int(cfg.panel_gap * S);
    zwlr_layer_surface_v1_set_margin(tlsurf, g, 0, g, g);
    zwlr_layer_surface_v1_set_exclusive_zone(tlsurf, 0);  // 0: placed below the bar
    if (zwlr_layer_surface_v1_get_version(tlsurf) >= ZWLR_LAYER_SURFACE_V1_SET_KEYBOARD_INTERACTIVITY_SINCE_VERSION)
        zwlr_layer_surface_v1_set_keyboard_interactivity(tlsurf, 2);  // on demand: Esc after a click closes it
    zwlr_layer_surface_v1_add_listener(tlsurf, &tlsurf_lis, nullptr);
    scale_attach(tsc, tsurf, [](Scale&) { TBW = tsc.px(TSW); TBH = tsc.px(TSH); tdirty = true; });
    wl_surface_commit(tsurf);
}

// The panel's content in logical units; also used by --preview-tools.
double draw_tools(cairo_t* cr, double W, double H) {  // returns where the content ends
    PangoLayout* L = pango_cairo_create_layout(cr);
    auto text = [&](const std::string& m, double pt, bool bold, double x, double cy, uint32_t c, int align = 0) {
        set_font(L, pt, bold);
        auto [w, h] = layout(L, m);
        show(cr, L, align == 2 ? x - w : x, cy - h / 2.0, c);
    };
    auto fill = [&](uint32_t c, double a) { cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, a); };
    round_rect(cr, cfg.line_w / 2.0, cfg.line_w / 2.0, W - cfg.line_w, H - cfg.line_w, cfg.panel_radius);
    fill(pal.surface, cfg.panel_bg_alpha);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);

    double p = cfg.panel_pad, w = W - 2 * p, y = p;
    text(txt.tools_title, cfg.panel_time_pt, true, p, y + 16 * FK, pal.text);
    y += cfg.panel_header_h - p;
    thits.clear();
    auto section = [&](const std::string& title, std::vector<int> rows) {  // rows switched off in Settings are left out
        std::erase_if(rows, [](int i) { return !tools_shows(tools_items[i]); });
        if (rows.empty()) return;
        text(title, cfg.small_pt, true, p, y + cfg.tools_section_h / 2.0, pal.muted);
        y += cfg.tools_section_h;
        round_rect(cr, p, y, w, rows.size() * cfg.tools_row_h, cfg.card_radius);
        fill(pal.background, cfg.panel_card_alpha);
        cairo_fill(cr);
        for (int i : rows) {
            double cy = y + cfg.tools_row_h / 2.0;
            bool rec = (i == 3 || i == 4) && !rec_text.empty();  // recording: one row with the time and Stop
            text(rec ? txt.tools_rec_dot : txt.tools_icons[i], cfg.title_pt, false, p + 16 * FK, cy, rec ? pal.warn : pal.accent);
            text(rec ? rec_text : txt.tools_names[i], cfg.popup_pt, true, p + 48 * FK, cy, rec ? pal.warn : pal.text);
            if (rec) text(txt.tools_stop, cfg.popup_pt, true, p + w - 16, cy, pal.warn, 2);
            thits.push_back({y, y + cfg.tools_row_h, i});
            y += cfg.tools_row_h;
        }
        y += cfg.tile_gap;
    };
    section(txt.tools_shot, {0, 1, 2});
    if (rec_text.empty()) section(txt.tools_rec, {3, 4});
    else section(txt.tools_rec, {tools_shows(tools_items[3]) ? 3 : 4});  // the stop row, while either is shown
    section(txt.tools_files, {5, 6});
    g_object_unref(L);
    return y - cfg.tile_gap + p;
}

void draw_tools_surface() {
    tdirty = false;
    if (!tconfigured || !tsurf) return;
    if (tools_closing && !anim_on(tools_close_t0, cfg.panel_close_ms)) { tools_destroy(); return; }  // glided out: gone
    Buf* b = get_buf(shm, tbufs, TBW, TBH);
    if (!b) { pending_draw = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, TBW, TBH, TBW * 4);
    cairo_t* cr = cairo_create(cs);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, double(TBW) / TSW * TS, double(TBH) / TSH * TS);  // the screen's scale, then the panel's
    double v = tools_v();
    paint_faded(cr, v, -(1 - v) * cfg.panel_slide_px, 0, [](cairo_t* c) { draw_tools(c, TW, TH); });  // glides in from the left
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    if (tools_closing ? anim_on(tools_close_t0, cfg.panel_close_ms) : anim_on(tools_t0, cfg.panel_anim_ms)) frame_sets(tsurf, &tdirty);
    wl_surface_attach(tsurf, b->b, 0, 0);
    wl_surface_damage_buffer(tsurf, 0, 0, TBW, TBH);
    scale_show(tsc, TSW, TSH);
    wl_surface_commit(tsurf);
    b->busy = true;
}

void edge_drop(Bar& b) {
    if (!b.esurf) return;
    zwlr_layer_surface_v1_destroy(b.elsurf);
    wl_surface_destroy(b.esurf);
    b.elsurf = nullptr; b.esurf = nullptr;
    for (auto& f : b.ebufs) buf_free(f);
}

const zwlr_layer_surface_v1_listener elsurf_lis = {  // the strip: an empty, fully transparent buffer
    .configure = [](void* d, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        auto* b = static_cast<Bar*>(d);
        clear_surface(b->esurf, b->ebufs, w, h);
    },
    .closed = [](void* d, zwlr_layer_surface_v1*) { edge_drop(*static_cast<Bar*>(d)); },
};

void edge_update() {  // follow theme tools.left_edge, on every screen whose left side is the desktop's end
    for (auto& b : bars) {
        bool want = theme.tools_edge && lsh && comp && desk_edge(b.info, -1);
        if (want && !b.esurf) {
            b.esurf = wl_compositor_create_surface(comp);
            b.elsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, b.esurf, b.info.out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nbar-edge");
            zwlr_layer_surface_v1_set_anchor(b.elsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
            zwlr_layer_surface_v1_set_size(b.elsurf, cfg.edge_px, 0);
            zwlr_layer_surface_v1_set_margin(b.elsurf, cfg.edge_margin, 0, cfg.edge_margin, 0);
            zwlr_layer_surface_v1_set_exclusive_zone(b.elsurf, -1);
            zwlr_layer_surface_v1_add_listener(b.elsurf, &elsurf_lis, &b);
            wl_surface_commit(b.esurf);
        } else if (!want) edge_drop(b);
    }
}

bool break_mirror_click(wl_surface* s);
bool lock_shield_click(wl_surface* s);
bool lock_shield_shown();
double scale_of(wl_surface* s) { return s && s == psurf ? PS : s && s == tsurf ? TS : S; }  // a surface's drawing scale

int64_t zone_opened;              // when a hot corner / edge last opened a panel (its clicks wait zone_click_guard_ms)
pa_time_event* corner_timer;      // the pointer is resting in a hot corner
wl_output* corner_out;

void corner_cancel() { if (corner_timer) { api->time_free(corner_timer); corner_timer = nullptr; } }

void corner_wait(wl_output* out) {  // open the panel there if the pointer is still in the corner after theme panel.corner_delay ms
    corner_cancel();
    corner_out = out;
    timeval tv;
    gettimeofday(&tv, nullptr);
    tv.tv_usec += theme.corner_delay * 1000L;
    tv.tv_sec += tv.tv_usec / 1000000;
    tv.tv_usec %= 1000000;
    corner_timer = api->time_new(api, &tv, [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
        a->time_free(e);
        corner_timer = nullptr;
        for (auto& b : bars)
            if (ptr_surf && ptr_surf == b.csurf && b.info.out == corner_out && !game) { zone_opened = mono_ms(); panel_open_now(corner_out); }
    }, nullptr);
}

const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface* s, wl_fixed_t x, wl_fixed_t y) {
        ptr_surf = s; px = wl_fixed_to_double(x) / scale_of(s); py = wl_fixed_to_double(y) / scale_of(s);
        for (auto& b : bars) {  // a screen's hot corner / left edge opens the panel on that screen
            if (s && s == b.csurf && !game) corner_wait(b.info.out);
            if (s && s == b.esurf && !game && edge_hit(mono_ms())) { zone_opened = mono_ms(); tools_open_now(b.info.out); }
        }
        if (s && s == nsurf) panel_stay();
        if (s && s == tsurf && tools_timer && tools_pending < 0) { api->time_free(tools_timer); tools_timer = nullptr; }
    },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface* s) {
        if (seeking) seek_commit();
        if (s && s == psurf && seek_hover) music_hover(-1, -1);
        ptr_surf = nullptr;
        corner_cancel();  // left the corner (or anything) before the dwell: no panel
        if (s && s == nsurf && !ndrag.on) panel_close_later();
        if (s && s == tsurf && tools_pending < 0) tools_close_later();
    },
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        px = wl_fixed_to_double(x) / scale_of(ptr_surf); py = wl_fixed_to_double(y) / scale_of(ptr_surf);
        if (seeking) seek_update(px);  // drag the progress bar
        if (ptr_surf && ptr_surf == psurf && pop == P_MUSIC) music_hover(px, py);
        vol_drag(px);                  // or a volume slider
        if (ptr_surf && ptr_surf == nsurf) panel_drag(px);
    },
    .button = [](void*, wl_pointer*, uint32_t serial, uint32_t, uint32_t button, uint32_t st) {
        if (st == WL_POINTER_BUTTON_STATE_RELEASED) {
            if (seeking) seek_commit();
            vdrag.on = false;
            if (ndrag.on) { ndrag.on = false; if (ptr_surf != nsurf) panel_close_later(); }
            return;
        }
        if (!ptr_surf) return;
        if ((ptr_surf == nsurf || ptr_surf == tsurf) && mono_ms() - zone_opened < cfg.zone_click_guard_ms) return;  // just slid in under the pointer
        if (ptr_surf == nsurf) panel_click(px, py + panel_scroll, serial);  // hits are in scrolled coordinates
        else if (ptr_surf == tsurf) { for (auto& h : thits) if (py >= h.y0 && py < h.y1) { tools_run(h.tool); break; } }
        else if (ptr_surf == psurf) popup_click();
        else if (ptr_surf == bsurf) break_click();
        else if (Bar* b = bar_of(ptr_surf)) bar_click(*b, button, serial);
        else if (!lock_shield_click(ptr_surf)) break_mirror_click(ptr_surf);  // the break page on another screen
    },
    .axis = [](void*, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t v) {
        if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
        if (ptr_surf && ptr_surf == nsurf) {  // the side panel scrolls (drawing clamps it)
            panel_scroll = std::clamp(panel_scroll + wheel.pixels(wl_fixed_to_double(v), cfg.panel_scroll_step), 0.0, panel_max_scroll);
            ndirty = true;
            return;
        }
        if (ptr_surf && ptr_surf == psurf && pop == P_CAL) {  // wheel over the calendar: months
            if (int n = wheel.steps(wl_fixed_to_double(v), cfg.scroll_step)) { cal_offset += n; pdirty = true; }
            return;
        }
        Bar* b = bar_of(ptr_surf);
        if (!b) return;
        const Hit* h = hit_at(*b, px);
        if (!h || (h->act != VOL && h->act != BRI)) return;
        auto step = h->act == VOL ? volume_step : brightness_step;
        for (int n = wheel.steps(wl_fixed_to_double(v), cfg.scroll_step); n; n -= n > 0 ? 1 : -1) step(n > 0 ? -1 : 1);
    },
    .frame = [](void*, wl_pointer*) {},
    .axis_source = [](void*, wl_pointer*, uint32_t s) { wheel.source(s); },
    .axis_stop = [](void*, wl_pointer*, uint32_t, uint32_t) {},
    .axis_discrete = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_value120 = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_relative_direction = [](void*, wl_pointer*, uint32_t, uint32_t) {},
    .warp = [](void*, wl_pointer*, wl_fixed_t, wl_fixed_t) {},
};

wl_keyboard* kbd;
const wl_keyboard_listener kbd_lis = {
    .keymap = [](void*, wl_keyboard*, uint32_t, int32_t fd, uint32_t) { close(fd); },
    .enter = [](void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {},
    .leave = [](void*, wl_keyboard*, uint32_t, wl_surface*) {},
    .key = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t state) {
        if (state != WL_KEYBOARD_KEY_STATE_PRESSED || break_key(key)) return;
        if (lock_shield_shown() && (key == KEY_ENTER || key == KEY_KPENTER || key == KEY_SPACE)) { app_lock_toggle(); return; }
        if (key == KEY_ESC) { break_escape(); panel_close(); tools_close(); }
    },
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {},
    .repeat_info = [](void*, wl_keyboard*, int32_t, int32_t) {},
};

const wl_seat_listener seat_lis = {
    .capabilities = [](void*, wl_seat* s, uint32_t caps) {
        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kbd) { kbd = wl_seat_get_keyboard(s); wl_keyboard_add_listener(kbd, &kbd_lis, nullptr); }
        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) { ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(ptr, &ptr_lis, nullptr); }
        else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && ptr) { wl_pointer_destroy(ptr); ptr = nullptr; }
    },
    .name = [](void*, wl_seat*, const char*) {},
};

const xdg_wm_base_listener wm_lis = {
    .ping = [](void*, xdg_wm_base* w, uint32_t serial) { xdg_wm_base_pong(w, serial); },
};

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
        std::string i = iface;
        if (hidpi_global(r, name, iface)) return;
        if (i == wl_compositor_interface.name) comp = (wl_compositor*)wl_registry_bind(r, name, &wl_compositor_interface, 4);
        else if (i == wl_shm_interface.name) shm = (wl_shm*)wl_registry_bind(r, name, &wl_shm_interface, 1);
        else if (i == ext_idle_notifier_v1_interface.name) idle_notifier = (ext_idle_notifier_v1*)wl_registry_bind(r, name, &ext_idle_notifier_v1_interface, 1);
        else if (i == zwlr_layer_shell_v1_interface.name) lsh = (zwlr_layer_shell_v1*)wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u));
        else if (i == xdg_wm_base_interface.name) {
            wm = (xdg_wm_base*)wl_registry_bind(r, name, &xdg_wm_base_interface, std::min(ver, 3u));
            xdg_wm_base_add_listener(wm, &wm_lis, nullptr);
        } else if (i == wl_output_interface.name) {  // a screen: its bar (+ corner / edge) once it is known
            Bar& b = bars.emplace_back();
            b.info.changed = [](OutputInfo&) {  // known, moved or plugged in later: bars, corners and edges follow
                if (!api) return;  // still starting: main makes them
                if (!hidden) create_surface();
                corner_update();
                edge_update();
                sync_niri_theme();  // another monitor on a port: its place from its size, not the old one's mode
            };
            bind_output(b.info, r, name, ver);
        } else if (i == zwlr_screencopy_manager_v1_interface.name) {
            scm = (zwlr_screencopy_manager_v1*)wl_registry_bind(r, name, &zwlr_screencopy_manager_v1_interface, std::min(ver, 3u));
        } else if (i == wl_seat_interface.name && !seat) {
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, std::min(ver, 5u));
            wl_seat_add_listener(seat, &seat_lis, nullptr);
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t name) {  // a screen went: its bar, corner and edge go with it
        for (auto it = bars.begin(); it != bars.end(); ++it) {
            if (it->info.id != name) continue;
            if (panel_bar == &*it) panel_bar = nullptr;
            bar_destroy(*it);
            corner_drop(*it);
            edge_drop(*it);
            release_output(it->info);
            bars.erase(it);
            corner_update();  // a side it shared is the desktop's end again
            edge_update();
            return;
        }
    },
};

// ── style (kept in theme.conf, shared with nsettings) + signals ──────────────
bool parse_style(const std::string& s);
void hide_osd();

void save_style() {
    theme.bar_style = style_names[style];
    save_theme();
}

// theme.conf changed (nsettings or a hand edit): new colours/font redraw, new size/style rebuild the surfaces.
void saver_apply();
std::string saver_applied_sig;  // the saver settings last applied
std::string saver_sig() {       // everything in theme.conf the saver acts on
    std::ostringstream o;
    o << theme.saver << " " << theme.saver_dim << " " << theme.saver_cap << " " << theme.saver_idle_medium << " " << theme.saver_idle_max;
    for (auto& [k, v] : theme.saver_on) o << " " << k << v;
    for (auto& k : theme.saver_keep) o << " " << k;
    return o.str();
}

void theme_cb(pa_mainloop_api*, pa_io_event*, int fd, pa_io_event_flags_t, void*) {
    if (!theme_changed(fd)) return;
    double old_s = S, old_text = theme.font_scale;
    Style old_style = style;
    std::string old_music = theme.music_style;
    load_theme();
    fit_sizes();
    S = ui_scale("bar");
    parse_style(theme.bar_style);
    sync_niri_theme();
    if (!app_lock.active) sync_niri_lock(false);  // niri can't read theme.conf: keep its include in step, hand edits included
    if (!theme.break_on && bsurf && alert_app.empty() && !alert_timer) break_hide();
    if (theme.tray_hidden != tray_hidden_applied) tray_apply_hidden();  // Settings > Bar > Background apps
    if (!alert_app.empty() && !theme.app_limits.count(alert_app)) break_hide();  // that limit was removed
    if (saver_sig() != saver_applied_sig) saver_apply();  // level, its switches or kept apps changed (nothing else: your
                                                           // brightness etc. changed meanwhile stays)
    bool resized = S != old_s || theme.font_scale != old_text;  // the bar's height follows both
    if ((resized || style != old_style) && !hidden) { destroy_surface(); create_surface(); }
    if (resized) { panel_close(); tools_close(); }
    corner_update();
    edge_update();
    kbd_follow_accent();
    if (ov_on) ov_show();  // position / opacity / items may have changed
    if (pop == P_MUSIC) {  // Settings > Now playing while it is open
        if (theme.music_style != old_music) { art_for.clear(); ensure_art(true); }  // the cover style wants a bigger cover
        popup_resize();
    }
    hide_osd();
    dirty = true;
}

bool parse_style(const std::string& s) {
    for (int i = 0; i < STYLE_COUNT; i++)
        if (s == style_names[i]) { style = Style(i); return true; }
    return false;
}

// ── OSD: own overlay surface, destroyed when hidden ──────────────────────────
wl_surface* osurf;
zwlr_layer_surface_v1* olsurf;
int OW, OH;    // OSD, logical
int OBW, OBH;  // OSD buffer in pixels
bool oconfigured, odirty;
Osd osd_kind;
pa_time_event* osd_timer;

void hide_osd() {
    if (olsurf) zwlr_layer_surface_v1_destroy(olsurf);
    scale_detach(osc);
    if (osurf) wl_surface_destroy(osurf);
    olsurf = nullptr; osurf = nullptr; oconfigured = false;
    for (auto& b : obufs) buf_free(b);
}

const zwlr_layer_surface_v1_listener olsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        OSW = w; OSH = h; OBW = osc.px(w); OBH = osc.px(h); OW = int(w / S); OH = int(h / S); oconfigured = true; odirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { hide_osd(); },
};

// ── sheets: one plain full-screen colour per screen (the flash; the other screens during a full-screen break) ──
struct BHit { double x0, y0, x1, y1; bool snooze; };  // a break button; snooze: the accent one (Start, 15 more min, +5 min)
struct Sheets {
    struct One {  // w x h: logical size; bw x bh: its buffer at the screen's scale
        wl_surface* surf; zwlr_layer_surface_v1* ls; Buf bufs[2]; uint32_t w = 0, h = 0, bw = 0, bh = 0; Sheets* set; std::vector<BHit> hits; Scale scale;
    };
    std::list<One> all;
    uint32_t c = 0;
    double a = 0;
    void (*painter)(cairo_t*, One&) = nullptr;  // draws the sheet instead of the plain colour (fills o.hits)

    One* find(wl_surface* s) {
        for (auto& o : all) if (s && o.surf == s) return &o;
        return nullptr;
    }

    void paint(One& o) {
        if (!o.w) return;
        Buf* b = get_buf(shm, o.bufs, o.bw, o.bh);
        if (!b) return;
        cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, o.bw, o.bh, o.bw * 4);
        cairo_t* cr = cairo_create(cs);
        cairo_scale(cr, double(o.bw) / o.w, double(o.bh) / o.h);  // the screen's scale
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, painter ? 0 : a);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        if (painter) painter(cr, o);
        cairo_destroy(cr);
        cairo_surface_destroy(cs);
        wl_surface_attach(o.surf, b->b, 0, 0);
        wl_surface_damage_buffer(o.surf, 0, 0, o.bw, o.bh);
        scale_show(o.scale, o.w, o.h);
        wl_surface_commit(o.surf);
        b->busy = true;
    }
    void paint_all() { for (auto& o : all) paint(o); }

    static void drop(One& o) {
        zwlr_layer_surface_v1_destroy(o.ls);
        scale_detach(o.scale);
        wl_surface_destroy(o.surf);
        for (auto& b : o.bufs) buf_free(b);
        o.set->all.remove_if([&](const One& x) { return &x == &o; });
    }
    void hide() { while (!all.empty()) drop(all.front()); }

    // On every screen but `skip`; input: takes the clicks (else they go through).
    void show(const char* ns, bool input, const std::string& skip = "", bool take_keys = false) {
        static const zwlr_layer_surface_v1_listener lis = {
            .configure = [](void* d, zwlr_layer_surface_v1* l, uint32_t serial, uint32_t w, uint32_t h) {
                zwlr_layer_surface_v1_ack_configure(l, serial);
                auto* o = static_cast<One*>(d);
                o->w = w; o->h = h; o->bw = o->scale.px(w); o->bh = o->scale.px(h);
                o->set->paint(*o);
            },
            .closed = [](void* d, zwlr_layer_surface_v1*) { drop(*static_cast<One*>(d)); },
        };
        for (auto& b : bars) {
            if (!lsh || b.info.name == skip) continue;
            One& o = all.emplace_back();
            o.set = this;
            o.surf = wl_compositor_create_surface(comp);
            o.ls = zwlr_layer_shell_v1_get_layer_surface(lsh, o.surf, b.info.out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, ns);
            zwlr_layer_surface_v1_set_anchor(o.ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                       ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
            zwlr_layer_surface_v1_set_exclusive_zone(o.ls, -1);
            if (take_keys) zwlr_layer_surface_v1_set_keyboard_interactivity(o.ls, 1);
            zwlr_layer_surface_v1_add_listener(o.ls, &lis, &o);
            scale_attach(o.scale, o.surf, [](Scale& x) {
                auto* o = static_cast<One*>(x.data);
                o->bw = x.px(o->w); o->bh = x.px(o->h);
                o->set->paint(*o);
            }, &o);
            if (!input) {
                wl_region* rg = wl_compositor_create_region(comp);
                wl_surface_set_input_region(o.surf, rg);
                wl_region_destroy(rg);
            }
            wl_surface_commit(o.surf);
        }
    }
} flash, break_dim, lock_shield;

void paint_lock_shield(cairo_t* cr, Sheets::One& o) {
    double lw = o.w / S, lh = o.h / S;
    cairo_scale(cr, S, S);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    uint32_t bg = pal.background;
    cairo_set_source_rgba(cr, (bg >> 16 & 255) / 255.0, (bg >> 8 & 255) / 255.0, (bg & 255) / 255.0, cfg.app_lock_shield_alpha);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    char tb[160];
    snprintf(tb, sizeof tb, txt.app_lock_closed.c_str(), app_label(app_lock.app_id).c_str());

    double cw = std::min<double>(cfg.app_lock_shield_w, lw - 2 * cfg.app_lock_shield_pad);
    double p = cfg.app_lock_shield_pad, g = cfg.app_lock_shield_gap;
    double text_w = std::max(60.0, cw - 2 * p - cfg.app_lock_shield_chip - g);
    set_font(L, cfg.app_lock_shield_title_pt, true);
    auto [tw_unused, th] = layout(L, esc(tb), int(text_w));
    set_font(L, cfg.app_lock_shield_sub_pt);
    auto [sw_unused, sh] = layout(L, esc(txt.app_lock_shield_sub), int(text_w));
    (void)tw_unused; (void)sw_unused;
    double head_h = std::max<double>(cfg.app_lock_shield_chip, th + sh);
    double ch = p + head_h + g + cfg.app_lock_shield_btn_h + p;
    double cx = (lw - cw) / 2.0, cy = (lh - ch) / 2.0;

    round_rect(cr, cx, cy, cw, ch, cfg.app_lock_shield_radius);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);

    double ix = cx + p, iy = cy + p + (head_h - cfg.app_lock_shield_chip) / 2.0;
    uint32_t ac = pal.accent;
    cairo_set_source_rgba(cr, (ac >> 16 & 255) / 255.0, (ac >> 8 & 255) / 255.0, (ac & 255) / 255.0, cfg.app_lock_chip_alpha);
    cairo_arc(cr, ix + cfg.app_lock_shield_chip / 2.0, iy + cfg.app_lock_shield_chip / 2.0, cfg.app_lock_shield_chip / 2.0, 0, 2 * M_PI);
    cairo_fill(cr);
    set_font(L, cfg.osd_icon_pt);
    auto [iw, ih] = layout(L, txt.lock);
    show(cr, L, ix + (cfg.app_lock_shield_chip - iw) / 2.0, iy + (cfg.app_lock_shield_chip - ih) / 2.0, pal.accent);

    double tx = ix + cfg.app_lock_shield_chip + g, ty = cy + p + (head_h - th - sh) / 2.0;
    set_font(L, cfg.app_lock_shield_title_pt, true);
    layout(L, esc(tb), int(text_w));
    show(cr, L, tx, ty, pal.text);
    set_font(L, cfg.app_lock_shield_sub_pt);
    layout(L, esc(txt.app_lock_shield_sub), int(text_w));
    show(cr, L, tx, ty + th, pal.muted);

    o.hits.clear();
    double by = cy + ch - p - cfg.app_lock_shield_btn_h;
    set_font(L, cfg.popup_pt, true);
    auto [bw, bh] = layout(L, esc(txt.app_lock_unlock_btn));
    double bbw = bw + 2 * cfg.app_lock_shield_btn_pad, bx = cx + cw - p - bbw;
    round_rect(cr, bx, by, bbw, cfg.app_lock_shield_btn_h, cfg.app_lock_shield_btn_h / 2.0);
    rgb(cr, pal.accent);
    cairo_fill(cr);
    show(cr, L, bx + cfg.app_lock_shield_btn_pad, by + (cfg.app_lock_shield_btn_h - bh) / 2.0, pal.surface);
    o.hits.push_back({bx, by, bx + bbw, by + cfg.app_lock_shield_btn_h, true});
    g_object_unref(L);
}

void lock_shield_show() {
    if (!lsh || !lock_shield.all.empty()) return;
    lock_shield.painter = paint_lock_shield;
    lock_shield.show("nbar-lock-shield", true, "", true);
}

void lock_shield_hide() { lock_shield.hide(); }
bool lock_shield_shown() { return !lock_shield.all.empty(); }
bool lock_shield_click(wl_surface* s) {
    Sheets::One* o = lock_shield.find(s);
    if (!o) return false;
    for (auto& h : o->hits) if (px >= h.x0 && px <= h.x1 && py >= h.y0 && py <= h.y1) { app_lock_toggle(); break; }
    return true;
}

// ── break alert: overlay layer, so it shows over fullscreen apps and games; the card takes the keyboard only over a
// fullscreen app or in game mode (where the pointer is often locked), the full-screen break always ──
wl_surface* bsurf;
zwlr_layer_surface_v1* blsurf;
Buf bbufs[2];
int BKW, BKH, BKBW, BKBH;  // logical / pixels
bool bconfigured, bdirty;
pa_time_event* break_timer;
std::string alert_app;  // the card shows this app's daily limit instead of a break
bool alert_timer;       // the card says the countdown ran out
BreakView break_view;  // what the surface shows for breaks
bool break_keys;       // the card took the keyboard (a fullscreen app in front): Enter / Space and Esc answer it
std::vector<BHit> bhits;

void paint_break(cairo_t* cr) {
    cairo_scale(cr, S, S);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    int64_t now = wall_ms();
    bool other = !alert_app.empty() || alert_timer;
    BreakView v = other ? BV_PROMPT : break_view;  // a limit / timer card looks like the prompt
    double k = v == BV_PROMPT ? 1 : cfg.break_dim_k, p = cfg.break_pad;
    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);  // one line each; a long one ends in "…"
    bhits.clear();
    auto set_rgba = [&](uint32_t c, double a) { cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, a); };
    // a pill (primary) or bare text (secondary); returns its left edge
    auto button = [&](const std::string& t, double x_right, double y, bool primary) {
        set_font(L, cfg.popup_pt * k, primary);
        auto [w, h] = layout(L, esc(t));
        double bw = w + 2 * cfg.break_btn_pad * k, bh = cfg.break_btn_h * k, x = x_right - bw;
        if (primary) {
            round_rect(cr, x, y, bw, bh, bh / 2);
            rgb(cr, pal.accent);
            cairo_fill(cr);
        }
        show(cr, L, x + cfg.break_btn_pad * k, y + (bh - h) / 2.0, primary ? pal.surface : pal.muted);
        bhits.push_back({x, y, x + bw, y + bh, primary});
        return x;
    };
    if (v == BV_PROMPT) {  // one row at the top: icon chip, title over subtitle, the secondary then the primary action
        std::string icon = txt.break_icon, title = txt.break_title, body, plain, primary;
        char b[160];
        if (alert_timer) {
            snprintf(b, sizeof b, txt.timer_body.c_str(), fmt_dur(tmr.cd_total).c_str());
            body = b;
            snprintf(b, sizeof b, txt.timer_more.c_str(), cfg.timer_more_min);
            icon = txt.timer_icon, title = txt.timer_done, plain = txt.timer_dismiss, primary = b;
        } else if (!alert_app.empty()) {
            auto lim = theme.app_limits.find(alert_app);
            auto used = st_today.find(alert_app);
            snprintf(b, sizeof b, txt.limit_body.c_str(), alert_app.c_str(), fmt_dur(used == st_today.end() ? 0 : used->second).c_str(),
                     fmt_dur(lim == theme.app_limits.end() ? 0 : lim->second * 60000LL).c_str());
            body = b;
            snprintf(b, sizeof b, txt.limit_more.c_str(), cfg.limit_more_min);
            icon = txt.limit_icon, title = txt.limit_title, plain = txt.limit_ignore, primary = b;
        } else {
            std::string len = theme.break_len < 60 ? std::to_string(theme.break_len) + " s" : fmt_dur(theme.break_len * 1000LL);
            snprintf(b, sizeof b, txt.break_prompt_fmt.c_str(), fmt_dur(std::max<int64_t>(breaks.active, theme.break_every * 60000LL)).c_str(), len.c_str());
            body = b;
            primary = txt.break_start;
            if (theme.break_waits - breaks.waits > 0) {
                snprintf(b, sizeof b, txt.break_wait_fmt.c_str(), theme.break_wait);
                plain = b;
            }
        }
        double lw = cfg.line_w;
        round_rect(cr, lw / 2, lw / 2, BKW - lw, BKH - lw, cfg.break_radius);
        rgb(cr, pal.surface);
        cairo_fill_preserve(cr);
        rgb(cr, pal.border);
        cairo_set_line_width(cr, lw);
        cairo_stroke(cr);
        double chip = BKH - 2 * p, cy = BKH / 2.0;
        cairo_new_path(cr);
        cairo_arc(cr, p + chip / 2, cy, chip / 2, 0, 2 * M_PI);
        set_rgba(pal.accent, cfg.break_chip_alpha);
        cairo_fill(cr);
        set_font(L, cfg.title_pt);
        auto [iw, ih] = layout(L, icon);
        show(cr, L, p + (chip - iw) / 2.0, cy - ih / 2.0, pal.accent);
        double bh = cfg.break_btn_h, x = button(primary, BKW - p, cy - bh / 2, true);
        if (!plain.empty()) x = button(plain, x - cfg.icon_gap / 2.0, cy - bh / 2, false);
        double tx = p + chip + cfg.icon_gap, tw = x - cfg.icon_gap - tx;
        set_font(L, cfg.popup_pt, true);
        auto [ttw, th] = layout(L, esc(title), int(tw));
        set_font(L, cfg.small_pt);
        auto [sw, sh] = layout(L, esc(body), int(tw));
        double ty = cy - (th + sh + 2) / 2.0;
        set_font(L, cfg.popup_pt, true);
        layout(L, esc(title), int(tw));
        show(cr, L, tx, ty, pal.text);
        set_font(L, cfg.small_pt);
        layout(L, esc(body), int(tw));
        show(cr, L, tx, ty + th + 2, pal.muted);
        g_object_unref(L);
        return;
    }
    // full screen: one calm column centred on the screen and sized to it, so every display shows the same page;
    // "Break done" fades out the same way
    double alpha = cfg.break_full_alpha;
    if (v == BV_DONE) alpha *= std::clamp((breaks.done_until - now) / double(cfg.break_fade_ms), 0.0, 1.0);
    set_rgba(pal.background, alpha);
    cairo_paint(cr);
    if (v == BV_DONE) cairo_push_group(cr);
    k *= std::clamp(std::min(BKH, BKW) / cfg.break_ref_h, cfg.break_k_min, cfg.break_k_max);
    auto u = [&] { return k / cfg.break_dim_k; };  // spacing, ring and line grow with the text
    auto centred = [&](const std::string& markup, double pt, bool bold, uint32_t c, double y) {
        set_font(L, pt, bold);
        auto [w, h] = layout(L, markup);
        show(cr, L, (BKW - w) / 2.0, y, c);
        return double(h);
    };
    auto ring = [&](double cx, double cy, double r, double part) {  // track, then the part left in the accent
        cairo_set_line_width(cr, cfg.break_ring_w * u());
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
        rgb(cr, pal.border);
        cairo_stroke(cr);
        if (part <= 0) return;
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, r, -M_PI / 2, -M_PI / 2 + 2 * M_PI * std::min(part, 1.0));
        rgb(cr, pal.accent);
        cairo_stroke(cr);
    };
    auto label = [&](std::string t) {  // small, spaced capitals
        for (auto& ch : t) ch = char(toupper((unsigned char)ch));
        return "<span letter_spacing=\"" + std::to_string(int(cfg.break_label_spacing * 1024)) + "\">" + esc(t) + "</span>";
    };
    double cx = BKW / 2.0;
    if (v == BV_DONE) {
        bhits.push_back({0, 0, double(BKW), double(BKH), false});  // a click anywhere closes it
        double g = cfg.break_gap * u(), r = cfg.break_ring_r * 0.5 * u();
        set_font(L, cfg.popup_pt * k, true);
        double th = layout(L, esc(txt.break_done)).second;
        set_font(L, cfg.small_pt * k);
        double sh = layout(L, esc(txt.break_done_sub)).second;
        double cy = (BKH - (2 * r + 2 * g + th + g / 2 + sh)) / 2 - BKH * cfg.break_lift + r;
        ring(cx, cy, r, 1);
        set_font(L, cfg.title_pt * k);
        auto [iw, ih] = layout(L, txt.break_done_icon);
        show(cr, L, cx - iw / 2.0, cy - ih / 2.0, pal.accent);
        double y = cy + r + 2 * g;
        y += centred(esc(txt.break_done), cfg.popup_pt * k, true, pal.text, y) + g / 2;
        centred(esc(txt.break_done_sub), cfg.small_pt * k, false, pal.muted, y);
        cairo_pop_group_to_source(cr);
        cairo_paint_with_alpha(cr, alpha / cfg.break_full_alpha);
        g_object_unref(L);
        return;
    }
    int64_t len = std::max<int64_t>(1000, theme.break_len * 1000LL), left = std::clamp<int64_t>(breaks.end - now, 0, len);
    std::string digits = "<span weight=\"light\">" + fmt_clock(left + 999, false) + "</span>";
    int n = breaks.taken + breaks.skipped;  // a tip that fits the length, a different one each break
    const std::string& tip = theme.break_len >= cfg.break_move_s ? txt.break_tips_body[n % 4] : txt.break_tips_eyes[n % 3];
    char sb[96];  // today's count under End early
    snprintf(sb, sizeof sb, txt.break_stats_fmt.c_str(), breaks.taken, breaks.skipped);
    // the tip: one line, or centred lines no wider than the screen allows (a portrait screen)
    double tip_w = BKW - 2.0 * cfg.break_pad, tip_box = tip_w;  // the most room; the width it was laid out in
    auto tip_layout = [&] {
        set_font(L, cfg.popup_pt * k);
        pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_NONE);
        pango_layout_set_wrap(L, PANGO_WRAP_WORD);
        pango_layout_set_alignment(L, PANGO_ALIGN_CENTER);
        int one = layout(L, esc(tip)).first, lines = int(std::ceil(one / tip_w));  // even lines, no word left alone
        tip_box = lines > 1 ? std::min(tip_w, one / double(lines) * cfg.break_tip_slack) : tip_w;
        return layout(L, esc(tip), int(tip_box));
    };
    auto tip_done = [&] {  // back to single lines that end in "…"
        pango_layout_set_alignment(L, PANGO_ALIGN_LEFT);
        pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    };
    // top to bottom: label, ring with the countdown, tip, End early, today's count; shrunk if a small screen would
    // not fit it
    double g = 0, r = 0, lh = 0, th = 0, sh = 0, col_h = 0;
    std::pair<int, int> num, end;
    for (int pass = 0; pass < 3; pass++) {
        g = cfg.break_gap * u();
        set_font(L, cfg.break_count_pt * k * 1.4);
        num = layout(L, digits);
        r = std::max(cfg.break_ring_r * u(), std::hypot(num.first / 2.0, num.second / 2.0) + 4 * cfg.break_ring_w * u());
        set_font(L, cfg.small_pt * k);
        lh = layout(L, label(txt.break_full_title)).second;
        sh = layout(L, esc(sb)).second;
        th = tip_layout().second;
        tip_done();
        set_font(L, cfg.popup_pt * k);
        end = layout(L, esc(txt.break_end_early));
        col_h = lh + 2 * g + 2 * r + 2 * g + th + 2 * g + cfg.break_btn_h * k + g + sh;
        double f = std::min(BKH * cfg.break_fill / col_h, tip_w / std::max(1.0, 2 * r));  // the ring too must fit across
        if (f >= 1) break;
        k *= f;
    }
    double y = (BKH - col_h) / 2 - BKH * cfg.break_lift;
    y += centred(label(txt.break_full_title), cfg.small_pt * k, false, pal.muted, y) + 2 * g;
    double cy = y + r;
    ring(cx, cy, r, double(left) / len);
    set_font(L, cfg.break_count_pt * k * 1.4);
    layout(L, digits);
    show(cr, L, cx - num.first / 2.0, cy - num.second / 2.0, pal.text);
    y += 2 * r + 2 * g;
    tip_layout();
    show(cr, L, (BKW - tip_box) / 2.0, y, pal.text);
    tip_done();
    y += th + 2 * g;
    button(txt.break_end_early, (BKW + end.first) / 2.0 + cfg.break_btn_pad * k, y, false);
    y += cfg.break_btn_h * k + g;
    centred(esc(sb), cfg.small_pt * k, false, pal.muted, y);
    g_object_unref(L);
}

bool break_mirror_click(wl_surface* s) {  // a click on the break page of another screen
    Sheets::One* o = break_dim.find(s);
    if (!o) return false;
    bhits = o->hits;
    break_click();
    return true;
}

// The break page on another screen, at that screen's size (its clicks work like the main page's).
void break_mirror(cairo_t* cr, Sheets::One& o) {
    int w = BKW, h = BKH;
    std::vector<BHit> keep = bhits;
    BKW = int(o.w / S);
    BKH = int(o.h / S);
    double v = anim_v(break_t0, cfg.card_anim_ms);
    paint_faded(cr, v, 0, 0, [](cairo_t* c) { paint_break(c); });
    o.hits = bhits;
    BKW = w;
    BKH = h;
    bhits = keep;
}

void draw_break() {
    bdirty = false;
    if (!bconfigured || !bsurf) return;
    Buf* b = get_buf(shm, bbufs, BKBW, BKBH);
    if (!b) { pending_draw = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, BKBW, BKBH, BKBW * 4);
    cairo_t* cr = cairo_create(cs);
    cairo_scale(cr, double(BKBW) / BKSW, double(BKBH) / BKSH);  // the screen's scale
    double v = anim_v(break_t0, cfg.card_anim_ms);
    bool card = break_view == BV_PROMPT || !alert_app.empty() || alert_timer;  // the card drops in; the full screen fades in
    paint_faded(cr, v, 0, card ? -(1 - v) * cfg.card_rise_px * S : 0, [](cairo_t* c) { paint_break(c); });
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    if (anim_on(break_t0, cfg.card_anim_ms)) frame_sets(bsurf, &bdirty);
    wl_surface_attach(bsurf, b->b, 0, 0);
    wl_surface_damage_buffer(bsurf, 0, 0, BKBW, BKBH);
    scale_show(bksc, BKSW, BKSH);
    wl_surface_commit(bsurf);
    b->busy = true;
    break_dim.paint_all();  // the other screens' copies
}

void break_hide() {
    alert_app.clear();
    alert_timer = false;
    if (break_timer) { api->time_free(break_timer); break_timer = nullptr; }
    break_dim.hide();
    break_keys = false;
    if (!bsurf) return;
    if (ptr_surf == bsurf) ptr_surf = nullptr;
    zwlr_layer_surface_v1_destroy(blsurf);
    scale_detach(bksc);
    wl_surface_destroy(bsurf);
    bsurf = nullptr;
    blsurf = nullptr;
    for (auto& b : bbufs) buf_free(b);
    bconfigured = false;
    ndirty = true;  // the tile's "in …"
}

const zwlr_layer_surface_v1_listener blsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        BKSW = w; BKSH = h; BKBW = bksc.px(w); BKBH = bksc.px(h); BKW = int(w / S); BKH = int(h / S); bconfigured = bdirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { break_hide(); },
};

// Is the focused window fullscreen (it covers its whole screen)? niri's replies to FocusedWindow / FocusedOutput.
bool fullscreen_from(const std::string& win, const std::string& out) {
    try {
        json w = json::parse(win, nullptr, false), o = json::parse(out, nullptr, false);
        if (!w.is_object() || !o.is_object() || !w["Ok"].is_object() || !o["Ok"].is_object()) return false;
        auto& fw = w["Ok"]["FocusedWindow"];
        auto& lg = o["Ok"]["FocusedOutput"]["logical"];
        if (!fw.is_object() || !lg.is_object() || !fw["layout"].is_object() || !fw["layout"]["window_size"].is_array()) return false;
        auto& ws = fw["layout"]["window_size"];
        return ws[0].get<int>() >= lg.value("width", 1 << 30) && ws[1].get<int>() >= lg.value("height", 1 << 30);
    } catch (const json::exception&) { return false; }
}

// A game or video in fullscreen may hold the pointer and every key: the card then takes the keyboard (the app lets go
// of the pointer with it), so it can be clicked, or answered with Enter / Esc.
bool fullscreen_in_front() { return fullscreen_from(niri_call("\"FocusedWindow\""), niri_call("\"FocusedOutput\"")); }

void break_tick();
void break_act(bool primary);
void break_show(BreakView v) {
    if (!lsh || bsurf) return;
    break_view = v;
    bsurf = wl_compositor_create_surface(comp);
    break_t0 = mono_ms();
    Bar* f = focused_bar();  // the card / page on the screen in use; a full break dims the others too
    blsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, bsurf, f ? f->info.out : nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nbar-break");
    if (v != BV_PROMPT) {  // full screen: the same page on every other screen
        break_dim.painter = break_mirror;
        break_dim.show("nbar-break", true, f ? f->info.name : "");
    }
    if (v != BV_PROMPT) {
        zwlr_layer_surface_v1_set_anchor(blsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        if (v == BV_FULL) zwlr_layer_surface_v1_set_keyboard_interactivity(blsurf, 1);  // typing goes nowhere; Esc ends it early
    } else {
        if ((break_keys = game || fullscreen_in_front())) zwlr_layer_surface_v1_set_keyboard_interactivity(blsurf, 1);  // game mode: windowed games lock the pointer too
        zwlr_layer_surface_v1_set_anchor(blsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
        zwlr_layer_surface_v1_set_size(blsurf, int(cfg.break_w * S), int(cfg.break_h * S));
        zwlr_layer_surface_v1_set_margin(blsurf, int((cfg.bar_h[style] + cfg.break_gap) * S), 0, 0, 0);
    }
    zwlr_layer_surface_v1_set_exclusive_zone(blsurf, -1);
    zwlr_layer_surface_v1_add_listener(blsurf, &blsurf_lis, nullptr);
    scale_attach(bksc, bsurf, [](Scale&) { BKBW = bksc.px(BKSW); BKBH = bksc.px(BKSH); bdirty = true; });
    wl_surface_commit(bsurf);
    auto next = [](timeval& t) {  // the countdown once a second; "Break done" fades in 20 steps a second
        gettimeofday(&t, nullptr);
        int ms = break_view == BV_DONE && alert_app.empty() && !alert_timer ? 50 : 1000;
        t.tv_usec += ms * 1000;
        while (t.tv_usec >= 1000000) { t.tv_sec++; t.tv_usec -= 1000000; }
    };
    timeval tv;
    next(tv);
    break_timer = api->time_new(api, &tv, [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
        break_tick();
        if (break_timer != e) return;  // hidden (and maybe shown again with a new timer) meanwhile: this one is gone
        timeval t;
        gettimeofday(&t, nullptr);
        int ms = break_view == BV_DONE && alert_app.empty() && !alert_timer ? 50 : 1000;
        t.tv_usec += ms * 1000;
        while (t.tv_usec >= 1000000) { t.tv_sec++; t.tv_usec -= 1000000; }
        a->time_restart(e, &t);
    }, nullptr);
    (void)next;
    ndirty = true;
}

bool process_running(const std::string& name) {
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator("/proc", ec))
        if (atoi(e.path().filename().c_str()) > 0 && read_line(e.path() / "comm") == name) return true;
    return false;
}

std::string breaks_path() { return fs::path(session_path()).parent_path() / cfg.breaks_file; }
int64_t break_saved;  // wall ms

void break_save() {
    std::error_code ec;
    fs::create_directories(fs::path(breaks_path()).parent_path(), ec);
    std::ofstream(breaks_path()) << breaks.active << " " << breaks.end << " " << breaks.snooze_until << " " << breaks.last << " " << breaks.prompt
                                 << " " << breaks.waits << " " << breaks.taken << " " << breaks.skipped << " " << breaks.day << "\n";  // Settings reads taken / skipped
    break_saved = wall_ms();
}

void break_restore() {  // missing file: all zero, a fresh count
    std::ifstream(breaks_path()) >> breaks.active >> breaks.end >> breaks.snooze_until >> breaks.last >> breaks.prompt >> breaks.waits >> breaks.taken >>
        breaks.skipped >> breaks.day;
}

// A sound from one sound theme in particular (canberra's --id plays the desktop's theme): its file in the data dirs.
std::string theme_sound(const std::string& theme_name, const std::string& id) {
    for (auto& d : data_dirs())
        for (const char* ext : {".oga", ".ogg", ".wav"})
            if (std::string f = d + "/sounds/" + theme_name + "/stereo/" + id + ext; fs::exists(f)) return f;
    return "";
}

// Sound on: the attention sound (and a flash when nothing can be heard); off: the screen flashes twice.
void flash_screen();
void break_alert() {
    if (std::string f = theme_sound(txt.break_sound_theme, txt.break_sound_id); theme.break_sound && !f.empty())
        spawn(txt.break_sound_cmd.c_str(), "-f", f.c_str());
    else if (theme.break_sound) spawn(txt.break_sound_cmd.c_str(), "--id", txt.break_sound_id.c_str());
    if (!theme.break_sound || muted || vol == 0) flash_screen();
}

// Called every bar tick and, while the card / screen shows, every second. The surface follows the state:
// prompt card, full-screen break, "Break done", or nothing (an app limit / timer card has it first).
void break_tick() {
    bool other = !alert_app.empty() || alert_timer;
    int64_t now = wall_ms();
    if (std::string d = wb_date(0); d != breaks.day) { breaks.day = d; breaks.taken = breaks.skipped = 0; }
    if (!theme.break_on) {
        if (bsurf && !other) break_hide();
        break_rest(breaks);
        breaks.last = breaks.done_until = 0;
        return;
    }
    BreakEvent e = break_step(breaks, now, st_idle, theme.break_every * 60000LL, theme.break_len * 1000LL, cfg.break_nag_ms, theme.break_waits);
    if ((breaks.prompt || breaks.end) && process_running(cfg.locker)) {  // locked: you're away, and nothing over the lock screen
        break_rest(breaks);
        breaks.taken++;
        e = BREAK_TAKEN;
    }
    if ((e == BREAK_DUE || e == BREAK_NAG || e == BREAK_AUTO) && !other) break_alert();
    if (e == BREAK_OVER) {
        breaks.done_until = now + cfg.break_done_ms;
        if (theme.break_sound) spawn(txt.break_sound_cmd.c_str(), "--id", txt.break_done_sound.c_str());
    }
    BreakView want = breaks.end ? BV_FULL : breaks.prompt ? BV_PROMPT : breaks.done_until > now ? BV_DONE : BV_NONE;
    if (!other) {
        if (want == BV_NONE) { if (bsurf) break_hide(); }
        else if (!bsurf || break_view != want) { break_hide(); break_show(want); }
        else bdirty = true;  // the countdown / the fade
    }
    if (e != BREAK_NONE || now - break_saved >= cfg.break_save_ms) break_save();
    if (panel_open) ndirty = true;   // the tile's "in …"
}

void break_escape() {  // Esc during the full-screen break: ended early
    if (!bsurf || break_view != BV_FULL || !alert_app.empty() || alert_timer) return;
    break_end_early(breaks);
    break_save();
    break_tick();
}

// ── screen flash (break prompt with the sound off): every screen ──
int flash_step;
pa_time_event* flash_ev;

void flash_paint(bool on) {
    flash.c = pal.accent;
    flash.a = on ? cfg.flash_alpha : 0;
    flash.paint_all();
}

void flash_end() {
    if (flash_ev) { api->time_free(flash_ev); flash_ev = nullptr; }
    flash.hide();
}

void flash_screen() {  // on, off, on, off: twice, then gone; clicks go through
    if (!lsh || !flash.all.empty()) return;
    flash.c = pal.accent;
    flash.a = cfg.flash_alpha;
    flash.show("nbar-flash", false);
    flash_step = 0;
    timeval tv;
    gettimeofday(&tv, nullptr);
    tv.tv_usec += cfg.flash_ms * 1000;
    while (tv.tv_usec >= 1000000) { tv.tv_sec++; tv.tv_usec -= 1000000; }
    flash_ev = api->time_new(api, &tv, [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
        if (++flash_step >= 4) { flash_end(); return; }
        flash_paint(flash_step % 2 == 0);
        timeval t;
        gettimeofday(&t, nullptr);
        t.tv_usec += cfg.flash_ms * 1000;
        while (t.tv_usec >= 1000000) { t.tv_sec++; t.tv_usec -= 1000000; }
        a->time_restart(e, &t);
    }, nullptr);
}

// ── daily app limits (theme limit.<app>, Settings > Digital wellbeing) ──────
// The app in use reaching its time today brings the card: "15 more min" or "Ignore today". Both are kept for the day
// (next to the session file), so a bar restart doesn't ask again.
std::map<std::string, int64_t> limit_snooze;  // app -> wall ms: quiet until then
std::set<std::string> limit_ignored;          // apps left alone for the rest of today
std::string limit_day;                        // the day those are for

bool limit_due(int64_t used_ms, int limit_min, bool ignored, int64_t snooze_until, int64_t now) {
    return limit_min > 0 && used_ms >= limit_min * 60000LL && !ignored && now >= snooze_until;
}

std::string limits_path() { return fs::path(session_path()).parent_path() / cfg.limits_file; }

void limits_save() {
    std::ofstream o(limits_path());
    o << limit_day << "\n";
    for (auto& a : limit_ignored) o << "0 " << a << "\n";
    for (auto& [a, t] : limit_snooze) o << t << " " << a << "\n";
}

void limits_restore() {  // another day's file: nothing to restore
    std::ifstream f(limits_path());
    if (!std::getline(f, limit_day) || limit_day != wb_date(0)) { limit_day.clear(); return; }
    std::string a;
    for (int64_t t; f >> t && std::getline(f >> std::ws, a);) {
        if (t) limit_snooze[a] = t;
        else limit_ignored.insert(a);
    }
}

std::string timer_text() {  // the bar item and the panel tile: countdown first
    int64_t now = wall_ms();
    return cd_active(tmr) ? fmt_clock(cd_remaining(tmr, now) + 999, false) : fmt_clock(sw_elapsed(tmr, now), false);
}

std::string timer_path() { return fs::path(session_path()).parent_path() / cfg.timer_file; }

void timer_save() {
    std::error_code ec;
    fs::create_directories(fs::path(timer_path()).parent_path(), ec);
    std::ofstream o(timer_path());
    o << tmr.sw_start << " " << tmr.sw_acc << " " << tmr.cd_total << " " << tmr.cd_end << " " << tmr.cd_left << " " << tmr.lap_n;
    for (auto l : tmr.laps) o << " " << l;
    o << "\n";
}

pa_time_event *cd_ev, *tm_redraw_ev;  // the countdown's end; the open card's redraw
void timer_ring();
void timer_tick() {
    if (cd_done(tmr, wall_ms())) { timer_save(); timer_ring(); }
    if (tmr.sw_start || tmr.cd_end) { dirty = true; if (panel_open) ndirty = true; }  // the bar item / panel tile, each second
}

void timer_arm() {  // a one-shot at the countdown's end, so it rings on time even when the bar ticks once a minute
    if (cd_ev) { api->time_free(cd_ev); cd_ev = nullptr; }
    if (!tmr.cd_end) return;
    timeval tv{time_t(tmr.cd_end / 1000), suseconds_t(tmr.cd_end % 1000 * 1000)};  // wall clock, as gettimeofday
    cd_ev = api->time_new(api, &tv, [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
        a->time_free(e);
        cd_ev = nullptr;
        timer_tick();
    }, nullptr);
}

void timer_redraw_start() {  // the open card redraws (tenths) while something runs
    if (tm_redraw_ev || pop != P_TIMER || !(tmr.sw_start || tmr.cd_end)) return;
    timeval tv;
    gettimeofday(&tv, nullptr);
    tm_redraw_ev = api->time_new(api, &tv, [](pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
        if (pop != P_TIMER || !(tmr.sw_start || tmr.cd_end)) { a->time_free(e); tm_redraw_ev = nullptr; return; }
        pdirty = true;
        timeval t;
        gettimeofday(&t, nullptr);
        t.tv_usec += cfg.timer_redraw_ms * 1000;
        if (t.tv_usec >= 1000000) { t.tv_sec++; t.tv_usec -= 1000000; }
        a->time_restart(e, &t);
    }, nullptr);
}

void timer_restore() {
    std::ifstream f(timer_path());
    f >> tmr.sw_start >> tmr.sw_acc >> tmr.cd_total >> tmr.cd_end >> tmr.cd_left >> tmr.lap_n;
    for (int64_t l; f >> l && tmr.laps.size() < size_t(cfg.timer_laps);) tmr.laps.push_back(l);
    timer_arm();
}

void timer_changed() {
    timer_save();
    timer_arm();
    dirty = pdirty = true;
    if (panel_open) ndirty = true;
    if (pop == P_TIMER) { popup_resize(); timer_redraw_start(); }
}

std::string preset_label(int min) {  // 25, 1h, 1h30
    char b[24];
    if (min < 60) snprintf(b, sizeof b, "%d", min);
    else if (min % 60) snprintf(b, sizeof b, txt.timer_hours_min.c_str(), min / 60, min % 60);
    else snprintf(b, sizeof b, txt.timer_hours.c_str(), min / 60);
    return b;
}

void timer_action(int a, int idx) {
    int64_t now = wall_ms(), max = cfg.timer_max_min * 60000LL;
    switch (a) {
    case PA_TM_TAB: timer_tab = idx; break;
    case PA_SW_TOGGLE: sw_toggle(tmr, now); break;
    case PA_SW_LAP: sw_lap(tmr, now, cfg.timer_laps); break;
    case PA_SW_RESET: sw_reset(tmr); break;
    case PA_CD_PRESET: cd_start(tmr, idx * 60000LL, now); break;
    case PA_CD_TOGGLE: if (!tmr.cd_total) tmr.cd_total = theme.timer_default * 60000LL; cd_toggle(tmr, now); break;
    case PA_CD_MINUS: cd_add(tmr, -theme.timer_step * 60000LL, now, max); break;
    case PA_CD_PLUS: cd_add(tmr, theme.timer_step * 60000LL, now, max); break;
    case PA_CD_RESET: cd_reset(tmr); break;
    }
    timer_changed();
}

void timer_ring() {  // ahead of a break or limit card (those come back by themselves)
    if (bsurf) break_hide();
    alert_timer = true;
    break_show(BV_PROMPT);
    if (theme.timer_sound) spawn(txt.break_sound_cmd.c_str(), "--id", txt.timer_sound_id.c_str());
    dirty = pdirty = true;
}

void draw_timer(cairo_t* cr, PangoLayout* L) {
    int p = cfg.popup_pad, rh = cfg.row_h;
    double y = p / 2.0, w = PW - 2 * p;
    int64_t now = wall_ms();
    auto pill = [&](double x, double pw, const std::string& t, bool on, PAct act, int idx) {  // on: accent pill; off: plain text
        double ph = rh - 8;
        if (on) {
            round_rect(cr, x + 2, y + 4, pw - 4, ph, ph / 2);
            rgb(cr, pal.accent);
            cairo_fill(cr);
        }
        set_font(L, cfg.popup_pt, on);
        auto [tw, th] = layout(L, esc(t), int(pw - 8));
        show(cr, L, x + (pw - tw) / 2.0, y + (rh - th) / 2.0, on ? pal.surface : pal.muted);
        phits.push_back({x, y, x + pw, y + rh, act, idx});
    };
    for (int i = 0; i < 2; i++) pill(p + i * w / 2, w / 2, txt.timer_tabs[i], timer_tab == i, PA_TM_TAB, i);
    y += rh;
    bool sw = timer_tab == 0;
    std::string big = sw ? fmt_clock(sw_elapsed(tmr, now), true) : fmt_clock(cd_remaining(tmr, now) + (tmr.cd_end ? 999 : 0), false);
    if (!sw && !cd_active(tmr) && !tmr.cd_total) big = fmt_clock(theme.timer_default * 60000LL, false);
    big = "<span weight=\"light\">" + big + "</span>";
    set_font(L, cfg.timer_pt);
    auto [bw, bh] = layout(L, big);
    bool running = sw ? tmr.sw_start != 0 : tmr.cd_end != 0;
    show(cr, L, (PW - bw) / 2.0, y + (cfg.timer_big_h - bh) / 2.0, running ? pal.text : pal.muted);
    y += cfg.timer_big_h;
    if (!sw) {  // presets start at once
        double pw = w / 6;
        for (int i = 0; i < 6; i++) pill(p + i * pw, pw, preset_label(theme.timer_presets[i]), false, PA_CD_PRESET, theme.timer_presets[i]);
        y += rh;
    }
    const std::string& go = running ? txt.timer_pause : (sw ? tmr.sw_acc : tmr.cd_left) ? txt.timer_resume : txt.timer_start;
    if (sw) {
        double bw3 = w / 3;
        pill(p, bw3, txt.timer_lap, false, PA_SW_LAP, 0);
        pill(p + bw3, bw3, go, true, PA_SW_TOGGLE, 0);
        pill(p + 2 * bw3, bw3, txt.timer_reset, false, PA_SW_RESET, 0);
    } else {
        double bw4 = w / 4;
        char minus[16], plus[16];
        snprintf(minus, sizeof minus, txt.timer_minus.c_str(), theme.timer_step);
        snprintf(plus, sizeof plus, txt.timer_plus.c_str(), theme.timer_step);
        pill(p, bw4, minus, false, PA_CD_MINUS, 0);
        pill(p + bw4, bw4, go, true, PA_CD_TOGGLE, 0);
        pill(p + 2 * bw4, bw4, plus, false, PA_CD_PLUS, 0);
        pill(p + 3 * bw4, bw4, txt.timer_reset, false, PA_CD_RESET, 0);
    }
    y += rh;
    if (!sw) return;
    set_font(L, cfg.popup_pt);
    for (size_t i = 0; i < tmr.laps.size(); i++, y += rh) {  // newest first
        char b[32];
        snprintf(b, sizeof b, txt.timer_lap_fmt.c_str(), tmr.lap_n - int(i));
        auto [lw, lh] = layout(L, b);
        show(cr, L, p, y + (rh - lh) / 2.0, pal.muted);
        auto [tw, th] = layout(L, fmt_clock(tmr.laps[i], true));
        show(cr, L, PW - p - tw, y + (rh - th) / 2.0, pal.text);
    }
}

void limit_tick() {
    if (std::string d = wb_date(0); d != limit_day) { limit_day = d; limit_ignored.clear(); limit_snooze.clear(); }
    if (st_app.empty() || st_idle || bsurf) return;  // only the app in use, one card at a time
    auto lim = theme.app_limits.find(st_app);
    auto used = st_today.find(st_app);
    if (lim == theme.app_limits.end() || used == st_today.end()) return;
    auto sn = limit_snooze.find(st_app);
    if (!limit_due(used->second, lim->second, limit_ignored.count(st_app), sn == limit_snooze.end() ? 0 : sn->second, wall_ms())) return;
    if (process_running(cfg.locker)) return;
    alert_app = st_app;
    break_show(BV_PROMPT);
    if (theme.break_sound) spawn(txt.break_sound_cmd.c_str(), "--id", txt.break_sound_id.c_str());
}

// A card's button: primary = the accent one (Start, 15 more min, +5 min), else the plain one.
void break_act(bool primary) {
    if (alert_timer) {
        if (primary) { cd_start(tmr, cfg.timer_more_min * 60000LL, wall_ms()); timer_changed(); }
        break_hide();
        return;
    }
    if (!alert_app.empty()) {
        if (primary) limit_snooze[alert_app] = wall_ms() + cfg.limit_more_min * 60000LL;
        else limit_ignored.insert(alert_app);
        break_hide();
        limits_save();
        return;
    }
    int64_t now = wall_ms();
    if (break_view == BV_PROMPT) {
        if (primary) break_start(breaks, now, theme.break_len * 1000LL);
        else break_wait(breaks, now, theme.break_wait * 60000LL, theme.break_waits);
    } else if (break_view == BV_FULL) break_end_early(breaks);
    else breaks.done_until = 0;
    break_save();
    break_tick();
}

void break_click() {
    for (auto& h : bhits)
        if (px >= h.x0 && px <= h.x1 && py >= h.y0 && py <= h.y1) { break_act(h.snooze); return; }
}

bool break_key(uint32_t key) {  // Enter / Space: the accent button, Esc: the other one, if the card shows it
    if (!break_keys || !bsurf || mono_ms() - break_t0 < cfg.break_key_ms) return false;
    bool primary = key == KEY_ENTER || key == KEY_KPENTER || key == KEY_SPACE;
    if (!primary && key != KEY_ESC) return false;
    for (auto& h : bhits) if (h.snooze == primary) { break_act(primary); return true; }
    return false;
}

int osd_width(Osd kind) {
    return kind == OSD_MEM ? cfg.mem_osd_w : kind == OSD_LOCK ? cfg.app_lock_osd_w : cfg.osd_w;
}

void show_osd(Osd kind) {
    if (!lsh || (kind == OSD_VOL ? vol : kind == OSD_BRI ? bri : kind == OSD_BAT ? bat : 0) < 0) return;
    osd_kind = kind;
    odirty = true;
    if (!osurf) {  // overlay layer: visible over fullscreen apps too
        osurf = wl_compositor_create_surface(comp);
        osd_t0 = mono_ms();
        olsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, osurf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nbar-osd");
        zwlr_layer_surface_v1_set_anchor(olsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
        zwlr_layer_surface_v1_set_size(olsurf, int(osd_width(kind) * S), int(cfg.osd_h * S));
        zwlr_layer_surface_v1_set_margin(olsurf, 0, 0, int(cfg.osd_bottom * S), 0);
        zwlr_layer_surface_v1_set_exclusive_zone(olsurf, -1);
        zwlr_layer_surface_v1_add_listener(olsurf, &olsurf_lis, nullptr);
        scale_attach(osc, osurf, [](Scale&) { OBW = osc.px(OSW); OBH = osc.px(OSH); odirty = true; });
        wl_region* r = wl_compositor_create_region(comp);  // empty input region: clicks pass through
        wl_surface_set_input_region(osurf, r);
        wl_region_destroy(r);
        wl_surface_commit(osurf);
    } else if (int w = int(osd_width(kind) * S); w != OSW) {  // the memory and lock lines are wider
        zwlr_layer_surface_v1_set_size(olsurf, w, int(cfg.osd_h * S));
        wl_surface_commit(osurf);
    }
    if (kind == OSD_BAT) return;  // stays until plugged in
    int ms = kind == OSD_MEM ? cfg.mem_arm_ms : cfg.osd_ms;
    timeval tv;
    gettimeofday(&tv, nullptr);
    tv.tv_sec += ms / 1000;
    tv.tv_usec += (ms % 1000) * 1000;
    if (tv.tv_usec >= 1000000) { tv.tv_sec++; tv.tv_usec -= 1000000; }
    if (osd_timer) api->time_restart(osd_timer, &tv);
    else osd_timer = api->time_new(api, &tv, [](pa_mainloop_api*, pa_time_event*, const timeval*, void*) {
        if (bat_alarm) { osd_kind = OSD_BAT; odirty = true; }  // a volume change covered the battery warning: back to it
        else hide_osd();
    }, nullptr);
}

void paint_osd(cairo_t* cr) {
    cairo_scale(cr, S, S);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    double lw = cfg.line_w;
    round_rect(cr, lw / 2, lw / 2, OW - lw, OH - lw, (OH - lw) / 2);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, lw);
    cairo_stroke(cr);

    if (osd_kind == OSD_MEM || osd_kind == OSD_LOCK) {  // icon and one line, cut with "…" if long
        extern std::string mem_text;
        extern bool mem_asking;
        bool is_mem = osd_kind == OSD_MEM;
        const std::string& ic = is_mem ? txt.mem_icon : txt.lock;
        const std::string& msg = is_mem ? mem_text : app_lock_text;
        uint32_t ic_col = is_mem ? (mem_asking ? pal.warn : pal.muted) : (app_lock_osd_on ? pal.accent : pal.muted);
        PangoLayout* M = pango_cairo_create_layout(cr);
        set_font(M, cfg.osd_icon_pt);
        auto [iw, ih] = layout(M, ic);
        show(cr, M, cfg.osd_pad, (OH - ih) / 2.0, ic_col);
        set_font(M, cfg.osd_text_pt);
        pango_layout_set_ellipsize(M, PANGO_ELLIPSIZE_END);
        auto [tw, th] = layout(M, esc(msg), int(OW - 2 * cfg.osd_pad - iw - cfg.osd_gap));
        show(cr, M, cfg.osd_pad + iw + cfg.osd_gap, (OH - th) / 2.0, pal.text);
        g_object_unref(M);
        return;
    }
    if (osd_kind == OSD_GAME) {
        PangoLayout* G = pango_cairo_create_layout(cr);
        set_font(G, cfg.osd_text_pt);
        auto [tw, th] = layout(G, game ? txt.game_on : txt.game_off);
        set_font(G, cfg.osd_icon_pt);
        auto [iw, ih] = layout(G, txt.game);
        double x = (OW - iw - cfg.osd_gap - tw) / 2.0;
        show(cr, G, x, (OH - ih) / 2.0, game ? pal.accent : pal.muted);
        set_font(G, cfg.osd_text_pt);
        layout(G, game ? txt.game_on : txt.game_off);
        show(cr, G, x + iw + cfg.osd_gap, (OH - th) / 2.0, pal.text);
        g_object_unref(G);
        return;
    }
    bool is_vol = osd_kind == OSD_VOL, is_bat = osd_kind == OSD_BAT, off = is_vol && muted;
    int value = is_vol ? vol : is_bat ? bat : bri;
    PangoLayout* L = pango_cairo_create_layout(cr);
    set_font(L, cfg.osd_icon_pt);
    auto [iw, ih] = layout(L, is_vol ? (muted ? txt.osd_muted : txt.vol) : is_bat ? txt.battery[0] : txt.bri);
    show(cr, L, cfg.osd_pad, (OH - ih) / 2.0, off ? pal.muted : is_bat ? pal.warn : pal.text);
    set_font(L, cfg.osd_text_pt);
    auto [tw, th] = layout(L, std::to_string(value) + "%");
    show(cr, L, OW - cfg.osd_pad - tw, (OH - th) / 2.0, off ? pal.muted : pal.text);
    double bx = cfg.osd_pad + iw + cfg.osd_gap, bw = OW - bx - cfg.osd_gap - tw - cfg.osd_pad, by = (OH - cfg.osd_bar_h) / 2.0;
    double r = cfg.osd_bar_h / 2.0;
    rgb(cr, pal.border);
    round_rect(cr, bx, by, bw, cfg.osd_bar_h, r);
    cairo_fill(cr);
    if (value > 0) {
        rgb(cr, off ? pal.muted : is_bat ? pal.warn : pal.accent);
        round_rect(cr, bx, by, std::max(2 * r, bw * std::min(value, 100) / 100.0), cfg.osd_bar_h, r);
        cairo_fill(cr);
    }
    g_object_unref(L);
}

void draw_osd() {
    odirty = false;
    if (!oconfigured) return;
    Buf* b = get_buf(shm, obufs, OBW, OBH);
    if (!b) { pending_draw = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, OBW, OBH, OBW * 4);
    cairo_t* cr = cairo_create(cs);
    cairo_scale(cr, double(OBW) / OSW, double(OBH) / OSH);  // the screen's scale
    double v = anim_v(osd_t0, cfg.pop_anim_ms);
    paint_faded(cr, v, 0, (1 - v) * cfg.card_rise_px * S, [](cairo_t* c) { paint_osd(c); });
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    if (anim_on(osd_t0, cfg.pop_anim_ms)) frame_sets(osurf, &odirty);
    wl_surface_attach(osurf, b->b, 0, 0);
    wl_surface_damage_buffer(osurf, 0, 0, OBW, OBH);
    scale_show(osc, OSW, OSH);
    wl_surface_commit(osurf);
    b->busy = true;
}

// Signals every process named `name` (we only know our daemons by name).
void signal_named(const std::string& name, int sig) {
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator("/proc", ec)) {
        int pid = atoi(e.path().filename().c_str());
        if (pid > 0 && read_line(e.path() / "comm") == name) kill(pid, sig);
    }
}

// Game mode, as chosen in Settings > Game & battery (theme game.*): Do Not Disturb, a power profile, no idle lock /
// screen-off, bar hidden. Off undoes exactly what on changed.
bool did_dnd, did_hide, did_pause, did_profile;
std::string game_prev_power;

// nidle is paused while "Stay awake" is on or game mode paused it (one switch, two reasons)
bool nidle_paused;
void idle_pause_sync() {
    bool want = awake || (game && did_pause);
    if (want == nidle_paused) return;
    nidle_paused = want;
    if (want) std::ofstream{idle_pause_path()};  // a restarted nidle reads it
    else unlink(idle_pause_path().c_str());
    signal_named(cfg.idle_daemon, want ? SIGUSR1 : SIGUSR2);
}

std::string toggles_path() { return fs::path(session_path()).parent_path() / cfg.toggles_file; }
void toggles_save() { std::ofstream(toggles_path()) << awake << " " << ov_on << " " << hidden << "\n"; }

void toggles_restore() {  // a restarted bar (or a new boot) picks up Stay awake, the overlay and a hidden bar
    bool a = false, o = false, h = false;
    if (!(std::ifstream(toggles_path()) >> a >> o >> h)) return;
    awake = a;
    idle_pause_sync();
    if (o != ov_on) ov_toggle();
    if (h && !hidden) { hidden = true; destroy_surface(); }
}

void set_profile(const std::string& p) {
    if (!ppd || p.empty() || p == power) return;
    try { ppd->setProperty("ActiveProfile").onInterface(PPD).toValue(p); }
    catch (const sdbus::Error& e) { fprintf(stderr, "nbar: power profile: %s\n", e.what()); }
}

void game_toggle() {
    game = !game;
    std::string file = fs::path(session_path()).parent_path() / cfg.game_file;
    if (game) {
        did_dnd = theme.game_dnd && !dnd_on;
        did_profile = !power.empty() && !theme.game_profile.empty() && theme.game_profile != power;
        did_pause = theme.game_pause_idle;
        did_hide = theme.game_hide_bar && !hidden;
        game_prev_power = power;
        std::ofstream(file) << did_dnd << " " << did_hide << " " << did_pause << " " << did_profile << " " << game_prev_power << "\n";
        if (did_dnd) notif_call("SetDnd", true);
        if (did_profile) set_profile(theme.game_profile);
        idle_pause_sync();
        if (did_hide) { hidden = true; destroy_surface(); toggles_save(); }
    } else {
        if (did_dnd && dnd_on) notif_call("SetDnd", false);
        if (did_profile) set_profile(game_prev_power);
        if (did_hide && hidden) { hidden = false; create_surface(); toggles_save(); }
        did_dnd = did_hide = did_pause = did_profile = false;
        idle_pause_sync();
        unlink(file.c_str());
    }
    show_osd(OSD_GAME);
    dirty = true;
}

// A bar that died in game mode left things as game mode set them: undo them now.
void game_recover() {  // a restarted bar carries on in game mode (DND, profile, hidden bar stay as they are)
    std::ifstream f(fs::path(session_path()).parent_path() / cfg.game_file);
    if (!(f >> did_dnd >> did_hide >> did_pause >> did_profile >> game_prev_power)) return;
    game = true;
    idle_pause_sync();
    dirty = true;
}

// ── battery saver (theme saver.*, Settings > Battery, side panel tile) ────────
// Turning it on keeps what it is about to change: power profile, brightness, keyboard light, Wi-Fi, Bluetooth, the
// game overlay. Each level is applied from that snapshot (an action switched off gets the snapshot's value), and off
// puts all of it back. The snapshot lives next to the session file, so a restart or reboot meanwhile still undoes it.
// Refresh rate and animations (niri include), wallpaper (nwall) and idle (nidle) follow theme.conf themselves.
struct SaverSnap {
    bool on = false;
    std::string power;
    int bri = -1, kbd = -1;
    bool wifi = false, bt = false, overlay = false;
};
SaverSnap snap;
bool saver_on() { return snap.on; }
std::set<std::string> saver_slowed, saver_paused;  // app scopes given idle CPU weight / frozen by us
void ov_toggle();

void saver_save() {
    std::string file = fs::path(session_path()).parent_path() / cfg.saver_file;  // kept over a reboot
    if (!snap.on) { unlink(file.c_str()); return; }
    std::error_code ec;
    fs::create_directories(fs::path(file).parent_path(), ec);
    json j = {{"power", snap.power}, {"bri", snap.bri}, {"kbd", snap.kbd}, {"wifi", snap.wifi}, {"bt", snap.bt},
              {"overlay", snap.overlay}, {"slowed", saver_slowed}, {"paused", saver_paused}};
    std::ofstream(file) << j.dump();
}

void systemctl_user(const std::vector<std::string>& args) {  // fire and forget; SIGCHLD is ignored, so no zombies
    std::vector<std::string> a = {"systemctl", "--user"};
    a.insert(a.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& x : a) argv.push_back(x.data());
    argv.push_back(nullptr);
    pid_t pid;
    if (posix_spawnp(&pid, "systemctl", nullptr, nullptr, argv.data(), environ) != 0) perror("nbar: systemctl");
}

std::string app_scope(int pid) {  // "app-niri-discord-1234.scope": the unit niri started the app in, "" = none
    std::string cg = read_line("/proc/" + std::to_string(pid) + "/cgroup"), name = cg.substr(cg.rfind('/') + 1);
    return name.ends_with(".scope") && name.starts_with("app-") ? name : "";
}

// Background apps (the tray's): medium gives them the lowest CPU weight, max freezes them, except apps with an open
// window and the ones Settings keeps. Called whenever the tray or the level changes; only differences reach systemd.
void saver_apps() {
    std::set<std::string> slow, pause, windowed;
    for (auto& [id, pid] : win_pid) windowed.insert(app_scope(pid));
    for (auto& a : tray) {
        std::string sc = a->pid > 0 ? app_scope(a->pid) : "";
        if (sc.empty()) continue;
        bool keep = std::find(theme.saver_keep.begin(), theme.saver_keep.end(), a->name) != theme.saver_keep.end();
        if (windowed.count(sc)) continue;  // in use, or a terminal's group the app was started from: left alone
        if (saver_does("pause") && !keep && !saver_woken.count(sc)) pause.insert(sc);
        else if (saver_does("apps")) slow.insert(sc);
    }
    for (auto& sc : saver_paused) if (!pause.count(sc)) systemctl_user({"thaw", sc});
    for (auto& sc : saver_slowed) if (!slow.count(sc)) systemctl_user({"set-property", "--runtime", sc, "CPUWeight="});
    for (auto& sc : slow) if (!saver_slowed.count(sc)) systemctl_user({"set-property", "--runtime", sc, "CPUWeight=idle"});
    for (auto& sc : pause) if (!saver_paused.count(sc)) systemctl_user({"freeze", sc});
    if (slow != saver_slowed || pause != saver_paused) { saver_slowed = slow; saver_paused = pause; saver_save(); }
}

void wifi_set(bool on) {
    if (on == wifi_on || !nm) return;
    try { nm->setProperty("WirelessEnabled").onInterface(NM).toValue(on); }
    catch (const sdbus::Error& e) { fprintf(stderr, "nbar: wifi: %s\n", e.what()); }
}

// What each kept thing should be at the current level: the saver's value while its action is on, the snapshot's
// otherwise (so off gives the snapshot back). Wi-Fi / Bluetooth go off only while nothing uses them.
struct SaverWant { std::string power; int bri, kbd; bool wifi, bt, overlay; };
SaverWant saver_want(const SaverSnap& s, bool wifi_used, bool bt_used) {
    SaverWant w{s.power, s.bri, s.kbd, s.wifi, s.bt, s.overlay};
    if (saver_does("profile") && !s.power.empty()) w.power = "power-saver";
    if (s.bri >= 0 && saver_does("dim")) w.bri = s.bri * (100 - theme.saver_dim) / 100;
    if (s.bri >= 0 && saver_does("cap")) w.bri = std::min(w.bri, theme.saver_cap);
    if (s.kbd >= 0 && saver_does("keyboard")) w.kbd = 0;
    if (saver_does("overlay")) w.overlay = false;
    if (saver_does("wifi") && !wifi_used) w.wifi = false;
    if (saver_does("bluetooth") && !bt_used) w.bt = false;
    return w;
}

pa_time_event* tick_ev;  // the bar's clock tick; the saver changes its pace

void saver_apply() {
    saver_applied_sig = saver_sig();
    if (tick_ev) {  // re-time the tick now: max's minimal bar ticks once a minute, everything else every second
        timeval tv;
        gettimeofday(&tv, nullptr);
        api->time_restart(tick_ev, &tv);
    }
    if (theme.saver > 0 && !snap.on) {  // turning on: the way things are now
        snap = {true, power, bri, kbd_level, wifi_on, bt_powered, ov_on};
        saver_save();
    }
    if (!snap.on) return;  // off, nothing to undo
    bool bt_used = false;
    for (auto& d : bt_devs) bt_used = bt_used || d.connected;
    SaverWant w = saver_want(snap, net_type == "wifi", bt_used);
    set_profile(w.power);
    if (w.bri >= 0 && w.bri != bri) bri_set(w.bri);
    if (w.kbd >= 0 && w.kbd != kbd_level) kbd_set(w.kbd);
    if (w.overlay != ov_on) ov_toggle();
    wifi_set(w.wifi);
    if (w.bt != bt_powered && !bt_adapter.empty()) bt_power(w.bt);
    saver_apps();
    signal_named(cfg.wall_daemon, SIGUSR2);  // nwall: the still, no wallpaper, or back to yours
    if (theme.saver == 0) { snap = {}; saver_slowed.clear(); saver_paused.clear(); saver_woken.clear(); saver_save(); }
    dirty = true;
}

// A bar that died with the saver on left its snapshot: take it back, then apply the level theme.conf has now.
void saver_recover() {
    std::ifstream f(fs::path(session_path()).parent_path() / cfg.saver_file);
    json j = json::parse(f, nullptr, false);
    if (j.is_object()) {
        snap = {true, j.value("power", ""), j.value("bri", -1), j.value("kbd", -1), j.value("wifi", false), j.value("bt", false), j.value("overlay", false)};
        if (j.contains("slowed")) saver_slowed = j["slowed"].get<std::set<std::string>>();
        if (j.contains("paused")) saver_paused = j["paused"].get<std::set<std::string>>();
    }
    saver_apply();
}

bool saver_hides(const std::string& module) {  // medium: no per-second extras; max: clock and battery only
    if (saver_does("minibar")) return module != "clock" && module != "battery";
    return saver_does("bar") && (module == "speed" || module == "data" || module == "sysmon");
}

// ── close the app using the most memory (Ctrl+Alt+Escape twice): out of a runaway app without logging out ──
struct MemApp { std::string unit, name; uint64_t bytes = 0; };
MemApp mem_target;     // named by the first press
int64_t mem_armed_at;
std::string mem_text;  // the OSD's line
bool mem_asking;

// The biggest app; niri-dots' own (their unit app-niri-<program>-<pid>.scope) are never picked.
MemApp biggest_app(const std::vector<MemApp>& apps) {
    MemApp best;
    for (auto& a : apps) {
        bool spared = false;
        for (auto& p : cfg.mem_spared) spared |= a.unit.rfind("app-niri-" + p + "-", 0) == 0;
        if (!spared && a.bytes > best.bytes) best = a;
    }
    return best;
}

// Every app systemd runs for you (niri starts each in its own scope): its memory and its main program's name.
std::vector<MemApp> app_memory() {
    std::vector<MemApp> out;
    std::string uid = std::to_string(getuid());
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/sys/fs/cgroup/user.slice/user-" + uid + ".slice/user@" + uid + ".service/app.slice", ec)) {
        std::string unit = e.path().filename();
        if (!unit.ends_with(".scope")) continue;
        MemApp a{unit, "", strtoull(read_line(e.path() / "memory.current").c_str(), nullptr, 10)};
        std::set<int> pids;
        std::ifstream procs(e.path() / "cgroup.procs");
        for (int pid; procs >> pid;) pids.insert(pid);
        for (int pid : pids) {  // the main program: the one whose parent is outside the app
            std::string st = read_line("/proc/" + std::to_string(pid) + "/stat");
            size_t r = st.rfind(')');
            if (r == std::string::npos) continue;
            int ppid = atoi(st.c_str() + st.find(' ', r + 2) + 1);
            if (!pids.count(ppid)) { a.name = read_line("/proc/" + std::to_string(pid) + "/comm"); break; }
        }
        if (a.name.empty()) a.name = unit;
        else a.name[0] = char(toupper((unsigned char)a.name[0]));  // firefox -> Firefox
        out.push_back(a);
    }
    return out;
}

void mem_key() {
    if (app_lock.active) { app_lock_remind(); return; }
    char b[160];
    int64_t now = mono_ms();
    if (!mem_target.unit.empty() && now - mem_armed_at <= cfg.mem_arm_ms) {  // the second press: close it, all of it
        systemctl_user({"kill", "--signal=SIGKILL", mem_target.unit});
        snprintf(b, sizeof b, txt.mem_closed.c_str(), mem_target.name.c_str(), mem_target.bytes / 1073741824.0);
        mem_target = {};
        mem_asking = false;
    } else {
        mem_target = biggest_app(app_memory());
        mem_armed_at = now;
        mem_asking = !mem_target.unit.empty();
        if (mem_asking) snprintf(b, sizeof b, txt.mem_ask.c_str(), mem_target.name.c_str(), mem_target.bytes / 1073741824.0);
        else snprintf(b, sizeof b, "%s", txt.mem_none.c_str());
    }
    mem_text = b;
    show_osd(OSD_MEM);
}

void signal_cb(pa_mainloop_api*, pa_io_event*, int fd, pa_io_event_flags_t, void*) {
    signalfd_siginfo si;
    if (read(fd, &si, sizeof si) != sizeof si) return;
    switch (si.ssi_signo) {
    case SIGUSR1:
        hidden = !hidden;
        if (hidden) destroy_surface(); else create_surface();
        toggles_save();
        break;
    case SIGUSR2:
        style = Style((style + 1) % STYLE_COUNT);
        save_style();
        if (!hidden) { destroy_surface(); create_surface(); }
        break;
    default:
        if (int(si.ssi_signo) == SIGRTMIN + 1) {  // brightness keys: re-read now and show the OSD
            if (bl_max > 0) set(bri, int(atoi(read_line(bl_dir + "/brightness").c_str()) * 100.0 / bl_max + 0.5));
            show_osd(OSD_BRI);
        } else if (int(si.ssi_signo) == SIGRTMIN + 2) game_toggle();
        else if (int(si.ssi_signo) == SIGRTMIN + 3) panel_toggle();
        else if (int(si.ssi_signo) == SIGRTMIN + 4) ov_toggle();
        else if (int(si.ssi_signo) == SIGRTMIN + 5) mem_key();
        else if (int(si.ssi_signo) == SIGRTMIN + 6) app_lock_toggle();
        else if (int(si.ssi_signo) == SIGRTMIN + 7) app_lock_remind();
        else pa_mainloop_quit(ml, 0);
    }
}

void break_tick();

void tick_cb(pa_mainloop_api* a, pa_time_event* e, const timeval*, void*) {
    // a glide-out that never got its last frame (no frame callbacks came) still ends: nothing invisible stays on screen
    if (panel_closing && mono_ms() - panel_close_t0 > cfg.panel_close_ms + cfg.close_grace_ms) panel_destroy();
    if (tools_closing && mono_ms() - tools_close_t0 > cfg.panel_close_ms + cfg.close_grace_ms) tools_destroy();
    tick_misc();
    break_tick();
    limit_tick();
    timer_tick();
    burst_tick();
    if (wall_ms() - ssd_read_at >= cfg.ssd_check_ms) { ssd_read(); ssd_alert(); }
    if (!saver_hides("speed") || pop != P_NONE || panel_open) tick_net();
    if (shows("sysmon") || pop == P_SYS || panel_open || ov_on) tick_sys();
    if (ov_on) ov_tick();
    if (pop == P_DISK) tick_disk();  // only while its popup is open
    if (bt_stale) read_bt();  // signals arrived faster than bt_reread_ms
    if (pop == P_MUSIC) read_pos();  // MPRIS never signals Position, so poll it only while visible
    timeval tv;
    gettimeofday(&tv, nullptr);
    tv.tv_sec += 1; tv.tv_usec = 0;  // align to the next full second so the clock flips on time
    if (saver_does("minibar") && pop == P_NONE && !panel_open) tv.tv_sec += cfg.saver_tick_s - 1 - tv.tv_sec % cfg.saver_tick_s;  // next full minute
    a->time_restart(e, &tv);
}

// Runs before every poll: the single place that flushes D-Bus, redraws and sends to Wayland.
int poll_func(pollfd* fds, unsigned long n, int timeout, void*) {
    bus_pump();
    if (dirty) { draw(); if (pop != P_NONE) pdirty = true; if (panel_open) ndirty = true; if (tools_open) tdirty = true; }
    if (pdirty) draw_popup();
    if (ndirty) draw_panel();
    if (tdirty) draw_tools_surface();
    if (vdirty) draw_overlay();
    if (odirty) draw_osd();
    if (bdirty) draw_break();
    wl_display_dispatch_pending(dpy);
    wl_display_flush(dpy);
    return poll(fds, n, timeout);
}

void selftest() {
    {  // the biggest app is closed, never niri-dots' own
        std::vector<MemApp> apps = {{"app-niri-nbar-12.scope", "nbar", 9u << 30}, {"app-niri-sh-40.scope", "firefox", 3u << 30},
                                    {"app-niri-kitty-7.scope", "kitty", 1u << 30}};
        assert(biggest_app(apps).name == "firefox" && biggest_app({}).unit.empty());
    }
    {  // a notification sound took the front and stopped: the player still playing comes back; otherwise nothing moves
        std::vector<std::string> n = {"tab", "spotify", "video"};
        assert(shifts_to_playing(n, {false, true, false}, "spotify", "") == 1);   // the tab took the front unseen
        assert(shifts_to_playing(n, {false, true, false}, "tab", "spotify") == 1);  // the tab was seen playing, then stopped
        assert(shifts_to_playing(n, {false, true, true}, "tab", "video") == 2);   // the one that played before, not just any
        assert(shifts_to_playing(n, {false, true, false}, "", "") == 1);          // no history yet: the first one playing
        assert(shifts_to_playing(n, {false, true, false}, "gone", "") == 1);      // that player is gone: the first one playing
        assert(shifts_to_playing({"spotify", "tab"}, {false, false}, "spotify", "tab") == 0);  // you paused it: stays
        assert(shifts_to_playing(n, {true, true, false}, "spotify", "") == 0);    // the front one plays
        assert(shifts_to_playing(n, {false, false, true}, "spotify", "") == 0);   // it stopped too: don't jump to another
        assert(shifts_to_playing({}, {}, "", "") == 0);
    }
    {  // now-playing popup: player names, heights per style and row, the progress counting on between reads
        assert(player_label("org.mpris.MediaPlayer2.firefox.instance_1_23") == "Firefox" && player_label("org.mpris.MediaPlayer2.spotify") == "Spotify");
        mmore = {1, 0, {"org.mpris.MediaPlayer2.spotify"}};
        apps = {{4, "a1", "Spotify", 70, false, 2}};
        int compact = music_height();
        theme.music_style = "cover";
        int cover = music_height();
        theme.music_style = "compact";
        theme.music_show["volume"] = true;
        assert(music_app() == 0 && music_height() == compact + cfg.music_vol_gap + cfg.music_vol_row && cover > compact + 150);
        apps.clear();
        assert(music_app() == -1 && music_height() == compact);  // no stream of its own: no volume row
        theme.music_show.clear();
        mus.status = "Playing"; mus.len = 200'000'000; mus.pos = 10'000'000; pos_at = mono_ms() - 500;
        int64_t at = music_pos();
        assert(at >= 10'500'000 && at < 10'700'000);
        mus.status = "Paused";
        assert(music_pos() == 10'000'000);
        theme.music_motion = "off";
        assert(motion().open_ms == 0 && motion().track_ms == 0);
        theme.music_motion = "full";
        mus = {}; mmore = {}; pos_at = 0;
    }
    {  // timer presets read as minutes, then hours
        assert(preset_label(25) == "25" && preset_label(60) == "1h" && preset_label(90) == "1h30" && preset_label(120) == "2h");
    }
    {  // closing panels stay solid at first and are gone at the end (no faint ghost lingering)
        assert(1 - ease_in(0.25) >= 0.9 && 1 - ease_in(1.0) == 0 && 1 - ease_out(0.25) < 0.3);
        // a faded, moved frame over a buffer holding an older one: nothing of the old frame shows through
        cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 1);
        cairo_t* c = cairo_create(s);
        cairo_set_source_rgb(c, 1, 1, 1);
        cairo_paint(c);  // the stale frame: all white
        paint_faded(c, 0.3, 2, 0, [](cairo_t* g) { cairo_set_source_rgb(g, 0, 0, 1); cairo_rectangle(g, 0, 0, 2, 1); cairo_fill(g); });
        cairo_surface_flush(s);
        auto* px = (uint32_t*)cairo_image_surface_get_data(s);
        assert(px[0] == 0 && px[1] == 0 && std::abs(int(px[2] >> 24) - 77) <= 1 && (px[2] & 0xffff00) == 0);  // left: cleared; moved frame: blue at 30 %
        cairo_destroy(c);
        cairo_surface_destroy(s);
    }
    {  // a fullscreen window covers its screen; a maximized one leaves the bar
        std::string out = R"({"Ok":{"FocusedOutput":{"name":"eDP-1","logical":{"x":0,"y":0,"width":1920,"height":1080,"scale":1.0}}}})";
        assert(fullscreen_from(R"({"Ok":{"FocusedWindow":{"id":1,"layout":{"window_size":[1920,1080]}}}})", out));
        assert(!fullscreen_from(R"({"Ok":{"FocusedWindow":{"id":1,"layout":{"window_size":[1920,1036]}}}})", out));
        assert(!fullscreen_from(R"({"Ok":{"FocusedWindow":null}})", out) && !fullscreen_from("", out) && !fullscreen_from(out, "{}"));
    }
    {  // each screen's bar: its own workspaces, one active
        workspaces = {{1, 1, true, true, false, "eDP-1"}, {2, 2, false, false, true, "eDP-1"}, {3, 1, true, false, false, "HDMI-A-1"}};
        auto dots = [](const std::string& out) {
            std::vector<Group> l, c, r;
            build(l, c, r, out);
            int n = 0, on = 0;
            for (auto& g : l) for (auto& sg : g) if (sg.act == WS) { n++; on += sg.on; }
            return std::pair{n, on};
        };
        assert(dots("HDMI-A-1") == std::pair(1, 1) && dots("eDP-1") == std::pair(2, 1) && dots("") == std::pair(3, 2));
        workspaces.clear();
    }
    {  // external screen left of the laptop: corner and edge only on the desktop's outer sides
        Bar& ext = bars.emplace_back();
        ext.info = {.x = -1920, .w = 1920, .h = 1080};
        Bar& lap = bars.emplace_back();
        lap.info = {.w = 1920, .h = 1080};
        assert(!desk_edge(lap.info, -1) && desk_edge(lap.info, 1) && desk_edge(ext.info, -1) && !desk_edge(ext.info, 1));
        lap.info.y = 1080;  // below it instead: nothing shared sideways
        assert(desk_edge(lap.info, -1) && desk_edge(ext.info, 1));
        S = 1.26;  // a 700 px popup under the bar: full size on 1080p, shrunk to fit on 720p
        PW = 367; PH = 555;
        popup_bar = &lap;
        popup_fit();
        assert(PS == S);
        lap.info.h = 720;
        popup_fit();
        double room = 720 - 2 * cfg.screen_margin * S - (cfg.bar_top[style] + cfg.bar_h[style] + cfg.popup_offset) * S;
        assert(PS < S && PSH <= room + 1 && PSW == int(PW * PS));
        popup_bar = nullptr;
        S = 1;
        bars.clear();
    }
    Usage u;
    std::map<std::string, uint64_t> t = {{"wlan0", 1000}};
    assert(apply_usage(u, t, "b1", "2026-11-27", "2026-11") == 0);  // first sight: baseline only
    t["wlan0"] = 1500;
    assert(apply_usage(u, t, "b1", "2026-11-27", "2026-11") == 500);
    t["wlan0"] = 200;  // counter reset (reconnect)
    assert(apply_usage(u, t, "b1", "2026-11-27", "2026-11") == 200);
    t["wlan0"] = 300;  // reboot: whole counter since boot counts
    assert(apply_usage(u, t, "b2", "2026-11-28", "2026-11") == 300 && u.day == 300 && u.mon == 1000);
    t["wlan0"] = 400;
    assert(apply_usage(u, t, "b2", "2026-12-01", "2026-12") == 100 && u.day == 100 && u.mon == 100);
    assert(fmt_bytes(512) == "512 B" && fmt_bytes(2048) == "2 KB" && fmt_bytes(3u << 20) == "3.0 MB");
    assert(fmt_bytes(1610612736) == "1.500 GB" && fmt_speed(1536) == "2 KB/s");
    assert(fmt_short(512) == "512B" && fmt_short(2048) == "2K" && fmt_short(3u << 20) == "3.0M" && fmt_short(1610612736) == "1.50G");
    assert(first_word("󰌪 saver") == "󰌪" && first_word("x") == "x");
    assert(fmt_dur(59999) == "0m" && fmt_dur(45 * 60000) == "45m" && fmt_dur(125 * 60000) == "2h 05m");
    assert(app_label("com.mojang.minecraft") == "Minecraft" && app_label("firefox") == "Firefox" && app_label("") == txt.st_unknown);
    std::string pn;
    uint64_t pt, pr;
    assert(parse_stat("42 (Web (x) Content) S 1 2 3 4 5 6 7 8 9 10 100 50 0 0 20 0 1 0 99 123456 777 18446744073709551615", pn, pt, pr));
    assert(pn == "Web (x) Content" && pt == 150 && pr == 777 && !parse_stat("garbage", pn, pt, pr));
    assert(bat_level(80) == -1 && bat_level(20) == 0 && bat_level(11) == 0 && bat_level(10) == 1 && bat_level(5) == 2 && bat_level(1) == 2);
    assert(first_cell(2026, 11, 1) == 6 && first_cell(2026, 11, 0) == 0);  // 1 Nov 2026 is a Sunday
    assert(first_cell(2026, 12, 1) == 1 && month_days(2026, 2) == 28 && month_days(2028, 2) == 29 && month_days(2026, 12) == 31);
    {  // breaks: asks at the interval, again each minute, Wait twice then no more, the full-screen break, end early, away
        BreakState b;
        int64_t m = 60000, sec = 1000, t = 1'000'000, nag = m;
        assert(break_step(b, t, false, 30 * m, m, nag, 2) == BREAK_NONE);
        for (int i = 1; i <= 29; i++) assert(break_step(b, t + i * m, false, 30 * m, m, nag, 2) == BREAK_NONE);
        assert(break_step(b, t + 29 * m + 30 * sec, true, 30 * m, m, nag, 2) == BREAK_NONE && b.active == 29 * m);  // away: not counted
        assert(break_step(b, t + 31 * m, false, 30 * m, m, nag, 2) == BREAK_DUE && b.prompt);  // 90 s more use: asks
        assert(break_step(b, t + 31 * m + 30 * sec, false, 30 * m, m, nag, 2) == BREAK_NONE);
        assert(break_step(b, t + 32 * m, false, 30 * m, m, nag, 2) == BREAK_NAG);  // unanswered a minute: asks again
        assert(break_wait(b, t + 32 * m, 2 * m, 2) && !b.prompt);
        assert(break_step(b, t + 33 * m, false, 30 * m, m, nag, 2) == BREAK_NONE);
        assert(break_step(b, t + 34 * m, false, 30 * m, m, nag, 2) == BREAK_DUE);  // the wait is over
        assert(break_wait(b, t + 34 * m, 2 * m, 2) && b.waits == 2);
        assert(break_step(b, t + 36 * m, false, 30 * m, m, nag, 2) == BREAK_AUTO && !b.prompt && b.end == t + 37 * m);  // waits used: starts
        assert(break_step(b, t + 36 * m + 30 * sec, true, 30 * m, m, nag, 2) == BREAK_NONE);  // away during it: it runs on
        assert(break_step(b, t + 37 * m, false, 30 * m, m, nag, 2) == BREAK_OVER && b.active == 0 && b.taken == 1 && b.waits == 0);
        b.active = 30 * m;  // asked, started, ended early
        assert(break_step(b, t + 37 * m + 30 * sec, false, 30 * m, m, nag, 0) == BREAK_DUE && break_wait(b, t, m, 0) == false);  // no waits allowed: asks, no auto
        b.prompt = 0;
        assert(break_step(b, t + 38 * m, false, 30 * m, m, nag, 2) == BREAK_DUE);
        break_start(b, t + 38 * m, m);
        break_end_early(b);
        assert(b.skipped == 1 && !b.end && b.active == 0);
        b.active = 30 * m;  // asked, then a suspend longer than the break: taken
        assert(break_step(b, t + 39 * m, false, 30 * m, m, nag, 2) == BREAK_DUE);
        assert(break_step(b, t + 49 * m, false, 30 * m, m, nag, 2) == BREAK_TAKEN && b.taken == 2 && !b.prompt);
        b.last = t;  // a gap shorter than the break: neither use nor a break
        b.active = 20 * m;
        assert(break_step(b, t + 3 * m, false, 30 * m, 5 * m, nag, 2) == BREAK_NONE && b.active == 20 * m);
        b.last = t;  // a quick bar restart: the count carries on
        assert(break_step(b, t + 2000, false, 30 * m, m, nag, 2) == BREAK_NONE && b.active == 20 * m + 2000);
    }
    {  // timer: stopwatch with laps, countdown pause / resume / +-, running out
        TimerState t;
        int64_t s = 1000, now = 1'000'000'000;
        sw_toggle(t, now);
        assert(sw_elapsed(t, now + 5 * s) == 5 * s && timer_active(t));
        sw_lap(t, now + 5 * s, 2);
        sw_toggle(t, now + 7 * s);  // pause at 7 s
        assert(sw_elapsed(t, now + 60 * s) == 7 * s && t.laps == std::vector<int64_t>{5 * s} && t.lap_n == 1);
        sw_lap(t, now + 60 * s, 2);
        sw_lap(t, now + 60 * s, 2);
        assert(t.laps.size() == 2 && t.lap_n == 3);
        sw_reset(t);
        assert(!timer_active(t));
        cd_start(t, 60 * s, now);
        assert(cd_remaining(t, now + 20 * s) == 40 * s);
        cd_toggle(t, now + 20 * s);  // pause: 40 s left
        assert(t.cd_left == 40 * s && cd_remaining(t, now + 99 * s) == 40 * s && !cd_done(t, now + 99 * s));
        cd_add(t, 60 * s, now, 600 * 60 * s);
        cd_toggle(t, now + 100 * s);  // resume: 100 s left
        assert(cd_remaining(t, now + 150 * s) == 50 * s && !cd_done(t, now + 150 * s));
        assert(cd_done(t, now + 200 * s) && !cd_active(t) && cd_remaining(t, now + 200 * s) == 60 * s);  // back to its length
        assert(fmt_clock(754300, true) == "12:34.3" && fmt_clock(3725000, false) == "1:02:05");
    }
    {  // app limits: reached, under, ignored today, snoozed, no limit
        int64_t m = 60000, now = 1'000'000'000;
        assert(limit_due(120 * m, 120, false, 0, now));
        assert(!limit_due(119 * m, 120, false, 0, now));
        assert(!limit_due(200 * m, 120, true, 0, now));
        assert(!limit_due(200 * m, 120, false, now + m, now) && limit_due(200 * m, 120, false, now, now));
        assert(!limit_due(200 * m, 0, false, 0, now));
    }
    {  // drive health: healthy, worn, spare low, media errors, the drive's own warning
        Ssd s;
        s.used = 1, s.spare = 100, s.spare_min = 5;
        assert(ssd_problems(s).empty());
        s.used = 85;
        assert(ssd_problems(s).size() == 1);
        s.used = 1, s.spare = 5;
        assert(ssd_problems(s).size() == 1);
        s.spare = 100, s.media_errors = 3;
        assert(ssd_problems(s).size() == 1);
        s.media_errors = 0, s.critical = {"temperature"};
        assert(ssd_problems(s) == std::vector<std::string>{"temperature"});
    }
    {  // app lock: pin strictly to locked window (sibling window on same workspace blocked; closing primary raises shield, never shifts to sibling)
        std::map<uint64_t, std::string> w = {{10, "kitty"}, {11, "kitty"}, {12, "kitty"}, {20, "firefox"}};
        AppLock st{true, "kitty", 10, 1, {10}};
        uint64_t snap = 0;
        assert(app_lock_on_focus(st, true, 11, 1, w, snap) == LOCK_SNAP && snap == 10);  // sibling kitty on same workspace blocked
        assert(app_lock_on_focus(st, true, 12, 2, w, snap) == LOCK_SNAP && snap == 10);  // other workspace blocked
        assert(app_lock_on_focus(st, true, 20, 1, w, snap) == LOCK_SNAP && snap == 10);
        assert(app_lock_on_focus(st, false, 0, 0, w, snap) == LOCK_SNAP && snap == 10);
        st.allowed_wins.insert(99);  // child dialog opened while locked
        std::map<uint64_t, std::string> wd = {{10, "kitty"}, {11, "kitty"}, {99, "kitty"}};
        assert(app_lock_on_focus(st, true, 99, 1, wd, snap) == LOCK_ALLOW);
        assert(!app_lock_on_close(st, 99) && st.active && st.win_id == 10);  // dialog closed: primary stays locked
        assert(app_lock_on_close(st, 10) && st.active && st.win_id == 0);   // primary closed: shield, never shifts to sibling 11
        assert(app_lock_on_focus(st, true, 11, 1, {{11, "kitty"}}, snap) == LOCK_SHIELD && st.active);
        std::string lk = build_niri_lock_kdl("binds {\n    Mod+K { spawn \"pkill\"; }\n    Mod+Shift+E { quit; }\n    Mod+Escape { toggle-keyboard-shortcuts-inhibit; }\n    Alt+F4 { close-window; }\n    Mod+Space { spawn \"nlaunch\"; }\n    XF86AudioMute { spawn \"wpctl\"; }\n    Mod+Tab { toggle-overview; }\n}\n");
        assert(lk.find("recent-windows {\n    off\n}") != std::string::npos);
        assert(lk.find("Alt+F4 hotkey-overlay-title=null") != std::string::npos);
        assert(lk.find("Mod+Space hotkey-overlay-title=null") != std::string::npos && lk.find("Mod+Tab ") != std::string::npos);
        assert(lk.find("Mod+K ") == std::string::npos && lk.find("XF86AudioMute") == std::string::npos);
        assert(lk.find("Mod+Shift+E") == std::string::npos && lk.find("Mod+Escape") == std::string::npos);
        assert(should_gate_usb("suspicious", false, false, USB_STORAGE, true));
        assert(should_gate_usb("suspicious", false, false, USB_SUSPICIOUS, false));
        assert(!should_gate_usb("suspicious", false, false, USB_HID, false));
        assert(!should_gate_usb("all", true, true, USB_STORAGE, true));
    }
    {  // battery saver: medium, max, a switched-off action, and off giving the snapshot back
        SaverSnap s{true, "balanced", 80, 2, true, true, true};
        theme.saver = 1;
        SaverWant w = saver_want(s, false, false);
        assert(w.power == "power-saver" && w.bri == 56 && w.kbd == 0 && !w.overlay && w.wifi && w.bt);  // medium keeps radios
        theme.saver = 2;
        w = saver_want(s, false, true);
        assert(w.bri == 30 && !w.wifi && w.bt);  // capped; Wi-Fi unused goes, a connected speaker keeps Bluetooth
        theme.saver_on["wifi"] = false;
        assert(saver_want(s, false, false).wifi && !saver_want(s, false, false).bt);
        theme.saver = 0;
        w = saver_want(s, false, false);
        assert(w.power == "balanced" && w.bri == 80 && w.kbd == 2 && w.overlay && w.wifi && w.bt);
        theme.saver_on.clear();
    }
    assert(no_mnemonic("_Quit") == "Quit" && no_mnemonic("a__b") == "a_b" && starts_with_word("Quit Discord", txt.tray_quit_words) && !starts_with_word("Mute", txt.tray_quit_words));
    Pixmaps pm = {{2, 1, {255, 255, 0, 0, 0, 0, 0, 255}}};  // 2x1: opaque red, transparent blue
    cairo_surface_t* pi = pixmap_icon(pm, 2);
    assert(pi && cairo_image_surface_get_width(pi) == 2);
    cairo_surface_destroy(pi);
    assert(fmt_time(0) == "0:00" && fmt_time(83'500'000) == "1:23" && fmt_time(-5) == "0:00");
    int64_t t0 = 1'000'000;  // edge: two pushes within the window open, a slow second push starts over
    assert(!edge_hit(t0) && edge_hit(t0 + 500));
    assert(!edge_hit(t0 + 10'000) && !edge_hit(t0 + 10'000 + theme.edge_window + 1) && edge_hit(t0 + 10'000 + theme.edge_window + 2));
    puts("selftest ok");
}

// `nbar --preview DIR`: the bar in each style, every popup, the side panel, tools panel, OSD and game overlay as PNGs,
// filled with sample data. Nothing is shown and no D-Bus or Wayland connection is made.
void preview(const std::string& dir) {
    load_theme();
    fit_sizes();
    S = PS = TS = ui_scale("bar");  // popups and tools at full size (they shrink only on a short screen)
    auto [sw, sh] = preview_screen();  // pixels: $NIRI_DOTS_PREVIEW_SCREEN, else the focused screen
    if (json o = json::parse(niri_call("\"FocusedOutput\""), nullptr, false);
        !getenv("NIRI_DOTS_PREVIEW_SCREEN") && o.is_object() && o.contains("Ok") && o["Ok"]["FocusedOutput"].is_object()) {
        auto& lg = o["Ok"]["FocusedOutput"]["logical"];
        if (lg.is_object()) { sw = lg.value("width", sw); sh = lg.value("height", sh); }
    }
    auto png = [&](const std::string& name, double w, double h, auto&& paint) {
        cairo_surface_t* cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, int(w * S), int(h * S));
        cairo_t* cr = cairo_create(cs);
        paint(cr);
        cairo_destroy(cr);
        cairo_surface_write_to_png(cs, (dir + "/" + name + ".png").c_str());
        cairo_surface_destroy(cs);
    };
    // sample state
    workspaces = {{1, 1, true, true, true, ""}, {2, 2, false, false, true, ""}, {3, 3, false, false, false, ""}};
    mus = {"Playing", "Slow Orbit (Extended Version)", "Kaia Mori", "Low Gravity", "/t/1", "", 287'000'000, 83'000'000};
    mmore = {1, 1, {"org.mpris.MediaPlayer2.spotify", "org.mpris.MediaPlayer2.firefox"}};
    art = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 300, 300);  // a made-up cover: a sunset gradient and a sun
    {
        cairo_t* c = cairo_create(art);
        cairo_pattern_t* g = cairo_pattern_create_linear(0, 0, 300, 300);
        cairo_pattern_add_color_stop_rgb(g, 0, 0.12, 0.17, 0.42);
        cairo_pattern_add_color_stop_rgb(g, 0.5, 0.24, 0.35, 0.95);
        cairo_pattern_add_color_stop_rgb(g, 1, 0.97, 0.46, 0.56);
        cairo_set_source(c, g);
        cairo_paint(c);
        cairo_pattern_destroy(g);
        cairo_set_source_rgb(c, 1, 0.82, 0.48);
        cairo_arc(c, 190, 120, 44, 0, 2 * M_PI);
        cairo_fill(c);
        cairo_destroy(c);
    }
    art_ready(false);
    clock_text = "Sat 28 Nov  10:42";
    speed = col(pal.muted, txt.down) + " 1.2 MB/s  " + col(pal.muted, txt.up) + " 86 KB/s";
    rate_rx = 1'200'000; rate_tx = 86'000;
    data_day = "1.84 GB"; data_month = "36.2 GB";
    cpu_pct = 23; mem_pct = 41; gpu_pct = 12; mem_used_kb = 6'400'000; mem_total_kb = 15'600'000;
    vol = 45; bri = 70; bat = 76; ac = true; charging = false;
    net_type = "wifi"; net_name = "Home Network 5G"; wifi_on = true;
    notif_count = 3; power = "balanced"; st_total_text = "3h 24m";
    bt_adapter = "/org/bluez/hci0"; bt_powered = true;
    bt_devs = {{"/d/1", "Bluetooth Speaker", "audio-headset", true, true, true, true, true, -50, 80},
               {"/d/2", "Wireless Mouse", "input-mouse", true, false, true, false, false, -60, -1},
               {"/d/3", "Wireless Earbuds", "audio-headphones", false, false, false, true, false, -70, -1}};
    aps = {{"/a/1", "Home Network 5G", 90, true, true, true, "c1"}, {"/a/2", "Café Guest", 60, false, false, false, ""},
           {"/a/3", "Neighbour's very long network name here", 30, true, false, false, ""}};
    notif_hist = {{1, "Telegram", "Sam", "Are we still on for tonight? I booked the table at eight.", int64_t(time(nullptr)) - 120},
                  {2, "Firefox", "Download finished", "ubuntu-24.04-desktop-amd64.iso", int64_t(time(nullptr)) - 3600},
                  {3, "niri-dots", "Battery low", "20 % left", int64_t(time(nullptr)) - 86400}};
    sinks = {{1, "s1", "Built-in speakers", 45, false, 2}, {2, "s2", "Bluetooth Speaker", 60, false, 2}};
    sources = {{3, "m1", "Internal microphone", 80, true, 2}};
    apps = {{4, "a1", "Spotify", 70, false, 2}, {5, "a2", "Firefox", 100, false, 2}};
    default_sink = "s2"; default_source = "m1";
    procs = {{"firefox", 12.5, 1'250'000}, {"kitty", 3.1, 180'000}, {"niri", 2.4, 135'000}, {"Discord", 1.2, 640'000}, {"nbar", 0.3, 44'000}};
    temps = {{"CPU", 54}, {"GPU", 41}};
    uptime_text = "3h 05m";
    mounts = {{"/", "182.4 / 476.9 GiB", 0.38}, {"/run/media/drive", "7.2 / 14.6 GiB", 0.49}};
    disk_rd_now = "12 MB/s"; disk_wr_now = "3 MB/s"; disk_rd_total = "48.2 GB"; disk_wr_total = "21.7 GB";
    ssds = {{"Sample NVMe 512GB", 1, 100, 5, 41, 86, 5807213056000ULL, 6418194432000ULL, 672, 24, 0, {}}};
    st_today = {{"Firefox", 210 * 60000LL}, {"Kitty", 40 * 60000LL}, {"Minecraft", 125 * 60000LL}};
    theme.app_limits = {{"Minecraft", 120}, {"Firefox", 240}};
    for (int d = 0; d < 7; d++) st_days[d] = {{"Firefox", (60 + 25 * d) * 60000LL}, {"Kitty", 40 * 60000LL}, {"Minecraft", d % 2 ? 90 * 60000LL : 0}};
    st_sel = 6;
    st_popup_data();
    int px = int(cfg.tray_icon * S + 0.5);
    for (auto [name, icon] : {std::pair{"Telegram", "org.telegram.desktop"}, {"Discord", "discord"}}) {
        auto t = std::make_unique<TrayApp>();
        t->key = t->name = name;
        t->menu = "/MenuBar";
        std::string f = IconTheme(default_icon_theme(), px).find(icon, true);
        if (f.ends_with(".png")) t->icon = to_square(load_image(f), px, false);
        tray.push_back(std::move(t));
    }
    tray[0]->entries = {{1, "Open Telegram", true, false}, {2, "Mute notifications", true, true}, {3, "Quit Telegram", true, false}};
    tray_expanded = tray[0]->key;

    static Bar pb;  // a bar without a screen: every workspace
    for (int st = 0; st < STYLE_COUNT; st++) {  // the bar, full width, each style
        style = Style(st);
        pb.W = int(sw / S) - 2 * cfg.bar_side[style];  // logical, as on screen
        pb.H = cfg.bar_h[style];
        png(std::string("bar-") + style_names[st], pb.W, pb.H, [](cairo_t* cr) { paint_bar(cr, pb); });
    }
    app_lock = {true, "firefox", 1};
    style = FLOATING;
    pb.W = int(sw / S) - 2 * cfg.bar_side[style];
    pb.H = cfg.bar_h[style];
    png("bar-app-lock", pb.W, pb.H, [](cairo_t* cr) { paint_bar(cr, pb); });
    app_lock = {};
    style = FIXED;
    tmr.sw_acc = 754300;  // 12:34.3, paused, three laps
    tmr.laps = {612000, 301500, 62300};
    tmr.lap_n = 3;
    tmr.cd_total = 25 * 60000LL;
    timer_tab = 0;
    for (Pop p : {P_MUSIC, P_WIFI, P_NOTIF, P_BT, P_AUDIO, P_CAL, P_SYS, P_TIME, P_DISK, P_TRAY, P_TIMER}) {
        pop = p;
        PW = popup_width(p);
        PH = popup_height(p);
        static const char* names[] = {"", "music", "wifi", "notifications", "bluetooth", "audio", "calendar", "system", "screentime", "disk", "tray", "timer"};
        png(std::string("popup-") + names[p], PW, PH, [](cairo_t* cr) { paint_popup(cr); });
    }
    for (const char* st : {"cover", "ambient"}) {  // the other two styles
        theme.music_style = st;
        pop = P_MUSIC;
        PW = popup_width(P_MUSIC);
        PH = popup_height(P_MUSIC);
        png(std::string("popup-music-") + st, PW, PH, [](cairo_t* cr) { paint_popup(cr); });
    }
    theme.music_style = "compact";  // with the volume row and the cover's colour
    theme.music_show["volume"] = true;
    theme.music_colours = "art";
    PH = popup_height(P_MUSIC);
    png("popup-music-volume-art", PW, PH, [](cairo_t* cr) { paint_popup(cr); });
    theme.music_show.erase("volume");
    theme.music_colours = "theme";
    timer_tab = 1;
    tmr.cd_left = 24 * 60000LL + 59000;  // paused countdown
    PH = popup_height(P_TIMER);
    png("popup-timer-countdown", PW, PH, [](cairo_t* cr) { paint_popup(cr); });
    pop = P_NONE;
    panel_t0 = 0;
    NW = panel_width(sw);
    NH = int(sh / S) - cfg.bar_h[style];
    png("panel", NW, NH, [](cairo_t* cr) { paint_panel(cr); });
    for (int rec = 0; rec < 2; rec++) {
        rec_text = rec ? "00:42" : "";
        png(rec ? "tools-recording" : "tools", cfg.tools_w, cfg.tools_w * 2.2, [](cairo_t* cr) {
            cairo_scale(cr, S, S);
            draw_tools(cr, cfg.tools_w, cfg.tools_w * 2.2);
        });
    }
    OW = cfg.osd_w;
    OH = cfg.osd_h;
    for (Osd k : {OSD_VOL, OSD_BRI, OSD_BAT, OSD_GAME, OSD_LOCK}) {
        osd_kind = k;
        if (k == OSD_LOCK) { app_lock_osd_on = true; app_lock_text = "Locked to Firefox"; }
        OW = osd_width(k);
        static const char* names[] = {"osd-volume", "osd-brightness", "osd-battery", "osd-game", "", "osd-app-lock"};
        png(names[k], OW, OH, [](cairo_t* cr) { paint_osd(cr); });
    }
    ov_lines = {{"CPU", "23% 54°", "100% 100°", 0.23}, {"GPU", "12% 41°", "100% 100°", 0.12}, {"RAM", "6.4 / 15.6 GB", "00.0 / 00.0 GB", 0.41},
                {"FPS", "144", "000", -1}};
    OvGeo g = ov_geo();
    png("overlay", std::ceil(g.w), std::ceil(g.h), [](cairo_t* cr) { paint_overlay(cr); });
    breaks.active = theme.break_every * 60000LL;  // the prompt: with Wait, then with none left
    breaks.prompt = wall_ms();
    break_view = BV_PROMPT;
    BKW = cfg.break_w;
    BKH = cfg.break_h;
    png("break-prompt", BKW, BKH, [](cairo_t* cr) { paint_break(cr); });
    breaks.waits = theme.break_waits;
    png("break-prompt-last", BKW, BKH, [](cairo_t* cr) { paint_break(cr); });
    breaks.prompt = 0;  // the full-screen break, 0:42 left, then "Break done"
    breaks.end = wall_ms() + 42000;
    breaks.taken = 3;
    breaks.skipped = 1;
    break_view = BV_FULL;
    BKW = int(sw / S);
    BKH = int(sh / S);
    png("break-full", BKW, BKH, [](cairo_t* cr) { paint_break(cr); });
    break_view = BV_DONE;
    breaks.done_until = wall_ms() + cfg.break_done_ms;
    png("break-done", BKW, BKH, [](cairo_t* cr) { paint_break(cr); });
    breaks = {};
    break_view = BV_NONE;
    alert_app = "Minecraft";
    BKW = cfg.break_w;
    BKH = cfg.break_h;
    png("limit-card", BKW, BKH, [](cairo_t* cr) { paint_break(cr); });
    alert_app.clear();
    alert_timer = true;
    png("timer-card", BKW, BKH, [](cairo_t* cr) { paint_break(cr); });
    alert_timer = false;
    app_lock = {true, "firefox", 0, 1};
    png("lock-shield", int(sw / S), int(sh / S), [&](cairo_t* cr) {
        Sheets::One o{};
        o.w = uint32_t(sw);
        o.h = uint32_t(sh);
        paint_lock_shield(cr, o);
    });
    app_lock = {};
}

int main(int argc, char** argv) {
    buf_released = [] { if (pending_draw) { pending_draw = false; dirty = pdirty = vdirty = ndirty = tdirty = odirty = bdirty = true; } };
    bool style_set = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--selftest") { selftest(); return 0; }
        if (a == "--preview" && i + 1 < argc) { preview(argv[i + 1]); return 0; }
        if (a == "--style" && i + 1 < argc && parse_style(argv[++i])) { style_set = true; continue; }
        fprintf(stderr, "usage: nbar [--style fixed|floating|minimal] [--selftest] [--preview DIR]\n");
        return 2;
    }
    load_theme();
    fit_sizes();
    S = ui_scale("bar");
    std::string old_style = state_home() + "/nbar/style";  // where the style lived before theme.conf
    if (!fs::exists(theme_path()) && fs::exists(old_style)) {
        theme.bar_style = read_line(old_style);
        save_theme();
    }
    if (!style_set) parse_style(theme.bar_style);
    sync_niri_theme();
    sync_niri_lock(false);  // clear any stale lock binds from an earlier crashed session

    signal(SIGCHLD, SIG_IGN);  // auto-reap spawned apps
    sigset_t ss;
    sigemptyset(&ss);
    for (int s : {SIGUSR1, SIGUSR2, SIGTERM, SIGINT, SIGHUP, SIGRTMIN + 1, SIGRTMIN + 2, SIGRTMIN + 3, SIGRTMIN + 4, SIGRTMIN + 5, SIGRTMIN + 6, SIGRTMIN + 7}) sigaddset(&ss, s);
    sigprocmask(SIG_BLOCK, &ss, nullptr);
    int sfd = signalfd(-1, &ss, SFD_CLOEXEC);

    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nbar: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    wl_display_roundtrip(dpy);  // the screens' names and places: where corners and edges go
    if (!comp || !shm || !lsh) { fprintf(stderr, "nbar: compositor lacks wl_shm or layer-shell\n"); return 1; }

    ml = pa_mainloop_new();
    api = pa_mainloop_get_api(ml);
    pa_mainloop_set_poll_func(ml, poll_func, nullptr);
    api->io_new(api, wl_display_get_fd(dpy), pa_io_event_flags_t(PA_IO_EVENT_INPUT | PA_IO_EVENT_HANGUP | PA_IO_EVENT_ERROR),
        [](pa_mainloop_api*, pa_io_event*, int, pa_io_event_flags_t f, void*) {
            if ((f & (PA_IO_EVENT_HANGUP | PA_IO_EVENT_ERROR)) || wl_display_dispatch(dpy) < 0) pa_mainloop_quit(ml, 1);
        }, nullptr);
    api->io_new(api, sfd, PA_IO_EVENT_INPUT, signal_cb, nullptr);
    if (int tfd = watch_theme(); tfd >= 0) api->io_new(api, tfd, PA_IO_EVENT_INPUT, theme_cb, nullptr);
    if (int ufd = open_udev_monitor_fd(); ufd >= 0) api->io_new(api, ufd, PA_IO_EVENT_INPUT, udev_gate_cb, nullptr);

    if (int nfd = niri_connect(); nfd >= 0) {
        niri_send(nfd, "\"EventStream\"");
        api->io_new(api, nfd, PA_IO_EVENT_INPUT, niri_cb, nullptr);
    } else fprintf(stderr, "nbar: no niri socket, workspaces disabled\n");

    std::error_code ec;
    for (auto& e : fs::directory_iterator("/sys/class/power_supply", ec))
        if (e.path().filename().string().starts_with("BAT")) { bat_dir = e.path(); break; }
    for (auto& e : fs::directory_iterator("/sys/class/backlight", ec)) {
        bl_dir = e.path();
        bl_name = e.path().filename();
        bl_max = atoi(read_line(bl_dir + "/max_brightness").c_str());
        break;
    }

    curl_global_init(CURL_GLOBAL_DEFAULT);
    art_efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    api->io_new(api, art_efd, PA_IO_EVENT_INPUT, art_done_cb, nullptr);
    load_usage();
    dbus_init();
    signal_named(cfg.idle_daemon, SIGUSR2);  // nothing paused until toggles_restore / game_recover say so
    unlink(idle_pause_path().c_str());
    break_restore();
    limits_restore();
    timer_restore();
    mic_block = session_get("mic") == "off";  // applied once PulseAudio is ready
    cam_block = session_get("camera") == "off";
    if (cam_block && cam_settable()) cam_apply();  // a reboot authorizes the camera again
    tray_hidden_applied = theme.tray_hidden;
    ssd_read();
    ssd_alert();
    if (idle_notifier && seat)
        ext_idle_notification_v1_add_listener(ext_idle_notifier_v1_get_idle_notification(idle_notifier, cfg.st_idle_s * 1000, seat), &st_idle_lis, nullptr);
    pulse_connect();
    tick_misc();
    tick_net();
    timeval tv;
    gettimeofday(&tv, nullptr);
    tv.tv_sec += 1; tv.tv_usec = 0;
    tick_ev = api->time_new(api, &tv, tick_cb, nullptr);

    create_surface();
    toggles_restore();
    game_recover();
    saver_recover();
    session_restore();
    kbd_follow_accent();
    if ((kbd_dir = find_kbd_led()) != "") { kbd_name = fs::path(kbd_dir).filename(); kbd_max = std::max(0, kbd_read(kbd_dir, "max_brightness")); }
    corner_update();
    edge_update();
    int ret = 0;
    pa_mainloop_run(ml, &ret);
    if (unlock_pid > 0) kill(unlock_pid, SIGTERM);
    if (dev_prompt_pid > 0) kill(dev_prompt_pid, SIGTERM);
    if (app_lock.active) sync_niri_lock(false);
    save_usage();
    break_save();
    st_flush(st_now());
    st_save();
    return ret;
}
