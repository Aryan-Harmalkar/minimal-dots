// nlock: screen locker for niri-dots (ext-session-lock-v1 + PAM).
// If nlock dies while locked, the compositor keeps the session locked: there is no bypass.
#include <cairo.h>
#include <pango/pangocairo.h>
#include <sdbus-c++/sdbus-c++.h>
#include <security/pam_appl.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "ext-session-lock-v1-client-protocol.h"
#define namespace namespace_  // the generated header uses a C++ keyword as a parameter name
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "image.hpp"
#include "xdg.hpp"
#include "shm.hpp"
#include "preview.hpp"
#include "font.hpp"
#include "theme.hpp"
#include "hidpi.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
struct Strings {
    std::string date_fmt = "%A, %d %B";  // the time: theme clock.24h
    std::string placeholder = "Enter password", checking = "Checking…", wrong = "Wrong password";
    std::string caps = "Caps Lock is on";
    std::string music = "󰝚", prev = "󰒮", play = "󰐊", pause = "󰏤", next = "󰒭";
    std::string attempts_left = "%d attempts left", attempt_left = "1 attempt left";
    std::string locked_out = "Too many attempts. Try again in %d min";
    std::string suspend = "󰤄", reboot = "󰜉", poweroff = "󰐥";
    std::string confirm_reboot = "Click again to restart", confirm_poweroff = "Click again to shut down";
    std::string charging = "󰂄";
    std::string lock_icon = "󰌾", dev_icon = "󰕓", unlock_title = "Unlock %s", unlock_sub = "Enter your password",
                unlock_btn = "Unlock", cancel_btn = "Cancel", app_fallback = "app",
                no_kb_focus = "No keyboard focus — click Cancel to close",
                dev_title = "Allow %s?", dev_allow_btn = "Allow", dev_reject_btn = "Reject",
                dev_trust_label = "Always trust", dev_trust_on = "󰄬", dev_timeout_fmt = "%d s";
    std::vector<std::string> battery = {"󰁺", "󰁻", "󰁼", "󰁽", "󰁾", "󰁿", "󰂀", "󰂁", "󰂂", "󰁹"};  // low to full
} txt;

struct Config {
    double clock_pt = 64, date_pt = 14, text_pt = 11;
    int field_w = 300, field_h = 44;
    int dot = 8, dot_gap = 8;       // password dots
    int gap = 16;                   // between clock, date, field, message
    int field_offset = 80;          // field centre below the screen centre
    int line_w = 1;
    // app-unlock modal (--unlock <app>)
    int unlock_w = 380, unlock_pad = 22, unlock_radius = 16, unlock_chip = 36;
    int unlock_btn_h = 34, unlock_btn_pad = 16, unlock_gap = 12, unlock_row_h = 26, focus_watchdog_ms = 2500;
    double unlock_dim = 0.55, unlock_chip_alpha = 0.14;
    double unlock_title_pt = 13, unlock_sub_pt = 9.5, unlock_btn_pt = 10;
    // music card (shown while a player is playing or paused)
    int music_w = 380, music_bottom = 48;  // width, gap to the screen bottom
    int art = 56, art_radius = 8, music_pad = 12, music_gap = 12;
    int progress_h = 3, btn = 30, btn_gap = 6;
    double music_pt = 10.5, artist_pt = 9, icon_pt = 13;
    std::string art_cache = "nbar/art";  // under $XDG_CACHE_HOME, filled by the bar (the locker never downloads)
    int corner = 24;           // battery and power buttons: inset from the screen corners
    int power_btn = 40, power_gap = 10;
    int confirm_s = 4;         // seconds a restart/shut-down click stays armed
    int bat_low = 15;          // % shown in warn colour
    std::string faillock_conf = "/etc/security/faillock.conf", faillock_dir = "/run/faillock";
    int blur_div = 8;               // wallpaper decoded at 1/blur_div width, blurred there, stretched back
    int blur_radius = 4, blur_passes = 3;  // box blur on the small image (3 passes ≈ gaussian)
    double dim = 0.55;              // surface-colour overlay on the wallpaper
    // first PAM service that exists in pam_dir: an own nlock file, swaylock's (auth include login), or login itself
    std::vector<std::string> pam_services = {"nlock", "swaylock", "login"};
    std::string pam_dir = "/etc/pam.d";
} cfg;

// Sizes that hold text grow with font.scale above 100 % (common/font.hpp).
void fit_sizes() {
    static const Config d = cfg;
    grow_sizes({{&cfg.field_w, d.field_w}, {&cfg.field_h, d.field_h}, {&cfg.gap, d.gap}, {&cfg.field_offset, d.field_offset}, {&cfg.music_w, d.music_w}, {&cfg.art, d.art}, {&cfg.music_pad, d.music_pad}, {&cfg.music_gap, d.music_gap}, {&cfg.btn, d.btn}, {&cfg.btn_gap, d.btn_gap}, {&cfg.power_btn, d.power_btn}, {&cfg.power_gap, d.power_gap}, {&cfg.dot, d.dot}, {&cfg.dot_gap, d.dot_gap},
                {&cfg.unlock_w, d.unlock_w}, {&cfg.unlock_pad, d.unlock_pad}, {&cfg.unlock_chip, d.unlock_chip}, {&cfg.unlock_btn_h, d.unlock_btn_h}, {&cfg.unlock_btn_pad, d.unlock_btn_pad}, {&cfg.unlock_gap, d.unlock_gap}, {&cfg.unlock_row_h, d.unlock_row_h}});
}

bool locked, running = true, failed, dirty, need_redraw, kb_focused;
bool unlock_mode, unlock_device, trust_forever;
std::string unlock_app, unlock_detail;
int reply_fd = -1, sig_efd = -1, unlock_timeout_s = 0, unlock_left_s = 0;
int64_t focus_lost_ms = 0;
double S = 1;  // ui scale from the theme

int64_t monotonic_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

bool unlock_should_abort_unfocused(bool focused, int64_t lost_at_ms, int64_t now_ms, int watchdog_ms, bool auth_checking) {
    return !focused && !auth_checking && lost_at_ms > 0 && now_ms - lost_at_ms >= watchdog_ms;
}

// ── PAM on a worker thread so the screen keeps drawing while it checks ────────
std::string password;  // mlock'ed below, wiped after every attempt
std::atomic<bool> checking;
int auth_efd = -1;
std::atomic<int> auth_ok;

int pam_conv_fn(int n, const pam_message** msg, pam_response** resp, void* data) {
    auto* r = static_cast<pam_response*>(calloc(n, sizeof(pam_response)));
    if (!r) return PAM_BUF_ERR;
    for (int i = 0; i < n; i++)
        if (msg[i]->msg_style == PAM_PROMPT_ECHO_OFF || msg[i]->msg_style == PAM_PROMPT_ECHO_ON)
            r[i].resp = strdup(static_cast<const char*>(data));
    *resp = r;
    return PAM_SUCCESS;
}

void wipe(std::string& s) {
    explicit_bzero(s.data(), s.size());
    s.clear();
}

// ── faillock: how many tries are left, so a typo never locks the account by surprise ──
struct Faillock { int deny = 3, interval = 900, unlock = 600; } fl;  // pam_faillock defaults

void read_faillock_conf() {
    std::ifstream f(cfg.faillock_conf);
    for (std::string line; std::getline(f, line);) {
        line.erase(std::remove(line.begin(), line.end(), ' '), line.end());
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        int v = atoi(line.c_str() + eq + 1);
        if (k == "deny") fl.deny = v;
        else if (k == "fail_interval") fl.interval = v;
        else if (k == "unlock_time") fl.unlock = v;
    }
}

// Valid failures inside fail_interval, read from the tally file (pam_faillock's struct tally, 64 bytes each).
std::pair<int, int64_t> recent_failures(const std::string& data, int64_t now) {
    int n = 0;
    int64_t last = 0;
    for (size_t off = 0; off + 64 <= data.size(); off += 64) {
        uint16_t status;
        uint64_t t;
        memcpy(&status, data.data() + off + 54, 2);
        memcpy(&t, data.data() + off + 56, 8);
        if (!(status & 1) || now - int64_t(t) > fl.interval) continue;  // TALLY_STATUS_VALID
        n++;
        last = std::max<int64_t>(last, t);
    }
    return {n, last};
}

std::pair<int, int64_t> my_failures() {
    passwd* me = getpwuid(getuid());
    std::ifstream f(cfg.faillock_dir + "/" + (me ? me->pw_name : ""), std::ios::binary);
    std::string d((std::istreambuf_iterator<char>(f)), {});
    return recent_failures(d, time(nullptr));
}

int lockout_minutes() {  // 0 = not locked out
    if (fl.deny <= 0) return 0;
    auto [n, last] = my_failures();
    int64_t left = last + fl.unlock - time(nullptr);
    return n >= fl.deny && left > 0 ? int((left + 59) / 60) : 0;
}

// ── battery ──────────────────────────────────────────────────────────────────
std::string bat_dir;
int bat = -1;
bool charging;

std::string read_line(const std::string& p) {
    std::ifstream f(p);
    std::string s;
    std::getline(f, s);
    return s;
}

void read_battery() {
    if (bat_dir.empty()) return;
    std::string c = read_line(bat_dir + "/capacity");
    int b = c.empty() ? -1 : atoi(c.c_str());
    bool ch = read_line(bat_dir + "/status") == "Charging";
    if (b != bat || ch != charging) { bat = b; charging = ch; dirty = true; }
}

std::string pam_service() {
    for (auto& s : cfg.pam_services)
        if (access((cfg.pam_dir + "/" + s).c_str(), R_OK) == 0) return s;
    return cfg.pam_services.back();
}

void start_auth() {
    if (lockout_minutes() > 0) { dirty = true; return; }  // PAM would refuse anyway; don't send the password
    if (checking || password.empty()) return;
    checking = true;
    char* pw = strdup(password.c_str());
    wipe(password);
    std::thread([pw] {
        passwd* me = getpwuid(getuid());
        pam_conv conv{pam_conv_fn, pw};
        pam_handle_t* h = nullptr;
        int rc = me ? pam_start(pam_service().c_str(), me->pw_name, &conv, &h) : PAM_USER_UNKNOWN;
        if (rc == PAM_SUCCESS) rc = pam_authenticate(h, 0);
        if (h) pam_end(h, rc);
        explicit_bzero(pw, strlen(pw));
        free(pw);
        auth_ok = rc == PAM_SUCCESS;
        uint64_t one = 1;
        (void)!write(auth_efd, &one, sizeof one);
    }).detach();
}

// ── wayland ──────────────────────────────────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
wl_seat* seat;
zwlr_layer_shell_v1* lsh;
ext_session_lock_manager_v1* lock_mgr;
ext_session_lock_v1* lock;

// ── music (playerctld, same source as the bar) ───────────────────────────────
struct Music { std::string status, title, artist, art_url; int64_t len = 0, pos = 0; } mus;
std::unique_ptr<sdbus::IConnection> bus;
std::unique_ptr<sdbus::IProxy> mpris;
constexpr const char* PLAYER = "org.mpris.MediaPlayer2.Player";
cairo_surface_t* art;
std::string art_for;

int64_t as_int(const sdbus::Variant& v) {  // players disagree on the integer type
    if (v.containsValueOfType<int64_t>()) return v.get<int64_t>();
    if (v.containsValueOfType<uint64_t>()) return v.get<uint64_t>();
    if (v.containsValueOfType<int32_t>()) return v.get<int32_t>();
    if (v.containsValueOfType<uint32_t>()) return v.get<uint32_t>();
    return 0;
}

void load_art() {
    if (mus.art_url == art_for) return;
    art_for = mus.art_url;
    if (art) { cairo_surface_destroy(art); art = nullptr; }
    std::string path;
    if (art_for.starts_with("file://")) {
        if (char* fn = g_filename_from_uri(art_for.c_str(), nullptr, nullptr)) { path = fn; g_free(fn); }
    } else if (!art_for.empty()) {
        path = cache_home() + "/" + cfg.art_cache + "/" + std::to_string(std::hash<std::string>{}(art_for));
    }
    if (!path.empty()) art = to_square(load_image(path, cfg.art), cfg.art, true);
}

void read_music() {
    Music m;
    try {
        sdbus::Variant st = mpris->getProperty("PlaybackStatus").onInterface(PLAYER);
        m.status = st.get<std::string>();
        if (m.status == "Playing" || m.status == "Paused") {
            sdbus::Variant md = mpris->getProperty("Metadata").onInterface(PLAYER);
            auto meta = md.get<std::map<std::string, sdbus::Variant>>();
            if (auto it = meta.find("xesam:title"); it != meta.end() && it->second.containsValueOfType<std::string>())
                m.title = it->second.get<std::string>();
            if (auto it = meta.find("xesam:artist"); it != meta.end()) {
                if (it->second.containsValueOfType<std::vector<std::string>>()) {
                    auto a = it->second.get<std::vector<std::string>>();
                    if (!a.empty()) m.artist = a[0];
                } else if (it->second.containsValueOfType<std::string>()) m.artist = it->second.get<std::string>();
            }
            if (auto it = meta.find("mpris:length"); it != meta.end()) m.len = as_int(it->second);
            if (auto it = meta.find("mpris:artUrl"); it != meta.end() && it->second.containsValueOfType<std::string>())
                m.art_url = it->second.get<std::string>();
            sdbus::Variant pos = mpris->getProperty("Position").onInterface(PLAYER);
            m.pos = as_int(pos);
        } else m.status.clear();
    } catch (const sdbus::Error&) {}  // no player: no card
    mus = m;
    load_art();
    dirty = true;
}

int armed_action = -1;  // a power button waiting for its confirming click
int64_t armed_at;

void power(const char* method) {  // logind on the system bus; polkit allows the active session
    try {
        auto sys = sdbus::createSystemBusConnection();
        auto mgr = sdbus::createProxy(*sys, sdbus::ServiceName{"org.freedesktop.login1"}, sdbus::ObjectPath{"/org/freedesktop/login1"});
        mgr->callMethod(method).onInterface("org.freedesktop.login1.Manager").withArguments(false);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nlock: %s: %s\n", method, e.what()); }
}

void mpris_call(const char* m) {
    try { mpris->callMethod(m).onInterface(PLAYER); }
    catch (const sdbus::Error&) {}
}

void bus_pump() {
    try { if (bus) while (bus->processPendingEvent()) {} }
    catch (const sdbus::Error& e) { fprintf(stderr, "nlock: dbus: %s\n", e.what()); }
}


struct Output {
    wl_output* out;
    wl_surface* surf = nullptr;
    ext_session_lock_surface_v1* ls = nullptr;
    int w = 0, h = 0;    // logical size (surface size / S)
    int sw = 0, sh = 0;  // surface size; its buffer is bw x bh (more on a scaled screen)
    int bw = 0, bh = 0;  // buffer size in pixels
    Scale sc;            // the screen's scale (hidpi.hpp)
    bool configured = false;
    cairo_surface_t* bg = nullptr;  // blurred wallpaper at output size
    Buf bufs[2];
    struct Hit { double x0, y0, x1, y1; int action; };
    std::vector<Hit> hits;  // music buttons, set while drawing
};
std::vector<std::unique_ptr<Output>> outputs;

// In-place box blur of an ARGB32 surface, horizontal then vertical.
void box_blur(cairo_surface_t* s, int r) {
    cairo_surface_flush(s);
    int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    int stride = cairo_image_surface_get_stride(s) / 4;
    auto* px = reinterpret_cast<uint32_t*>(cairo_image_surface_get_data(s));
    std::vector<uint32_t> line(std::max(w, h));
    auto pass = [&](int n, int count, int step, int next) {  // blur `count` lines of length n
        for (int l = 0; l < count; l++) {
            uint32_t* p = px + l * next;
            for (int i = 0; i < n; i++) line[i] = p[i * step];
            for (int i = 0; i < n; i++) {
                uint32_t sum[4] = {}, k = 0;
                for (int j = std::max(0, i - r); j <= std::min(n - 1, i + r); j++, k++)
                    for (int c = 0; c < 4; c++) sum[c] += line[j] >> (c * 8) & 255;
                p[i * step] = (sum[3] / k) << 24 | (sum[2] / k) << 16 | (sum[1] / k) << 8 | sum[0] / k;
            }
        }
    };
    pass(w, h, 1, stride);
    pass(h, w, stride, 1);
    cairo_surface_mark_dirty(s);
}

cairo_surface_t* blurred_wallpaper(int w, int h) {
    std::string path = lock_wallpaper_path();
    cairo_surface_t* small = path.empty() ? nullptr : to_cover(load_image(path, w / cfg.blur_div), w / cfg.blur_div, h / cfg.blur_div);
    cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t* cr = cairo_create(out);
    rgb(cr, pal.surface);
    cairo_paint(cr);
    if (small) {
        for (int i = 0; i < cfg.blur_passes; i++) box_blur(small, cfg.blur_radius);
        cairo_scale(cr, double(w) / cairo_image_surface_get_width(small), double(h) / cairo_image_surface_get_height(small));
        cairo_set_source_surface(cr, small, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);  // smooth upscale = cheap blur
        cairo_paint(cr);
        cairo_surface_destroy(small);
    }
    cairo_destroy(cr);
    return out;
}

xkb_context* xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
xkb_keymap* keymap;
xkb_state* kstate;
bool caps_on;

// Draws text centred horizontally at y; returns its height.
int centred(cairo_t* cr, PangoLayout* L, int w, double y, const std::string& s, uint32_t c) {
    int tw, th;
    pango_layout_set_text(L, s.c_str(), -1);
    pango_layout_get_pixel_size(L, &tw, &th);
    rgb(cr, c);
    cairo_move_to(cr, (w - tw) / 2.0, y);
    pango_cairo_show_layout(cr, L);
    return th;
}

void draw_password_field(cairo_t* cr, PangoLayout* L, double fx, double fy, double fw, double fh) {
    round_rect(cr, fx, fy, fw, fh, fh / 2.0);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);
    set_font(L, cfg.text_pt);
    if (password.empty()) {
        const std::string& ph = checking ? txt.checking : txt.placeholder;
        int tw, th;
        pango_layout_set_text(L, ph.c_str(), -1);
        pango_layout_get_pixel_size(L, &tw, &th);
        rgb(cr, pal.muted);
        cairo_move_to(cr, fx + (fw - tw) / 2.0, fy + (fh - th) / 2.0);
        pango_cairo_show_layout(cr, L);
    } else {
        int max = std::max(1, int(fw - fh) / (cfg.dot + cfg.dot_gap));
        int n = std::min<int>(max, password.size());  // count bytes; enough to show typing feedback
        double x = fx + (fw - (n * cfg.dot + (n - 1) * cfg.dot_gap)) / 2.0 + cfg.dot / 2.0;
        rgb(cr, pal.text);
        for (int i = 0; i < n; i++) {
            cairo_arc(cr, x + i * (cfg.dot + cfg.dot_gap), fy + fh / 2.0, cfg.dot / 2.0, 0, 2 * M_PI);
            cairo_fill(cr);
        }
    }
}

void draw_auth_msg(cairo_t* cr, PangoLayout* L, int w, double my) {
    set_font(L, cfg.text_pt);
    if (int m = lockout_minutes()) {
        char b[160];
        snprintf(b, sizeof b, txt.locked_out.c_str(), m);
        my += centred(cr, L, w, my, b, pal.warn);
    } else if (failed) {
        my += centred(cr, L, w, my, txt.wrong, pal.warn);
        int left = fl.deny - my_failures().first;
        if (fl.deny > 0 && left > 0) {
            char b[160];
            snprintf(b, sizeof b, (left == 1 ? txt.attempt_left : txt.attempts_left).c_str(), left);
            my += centred(cr, L, w, my, b, left == 1 ? pal.warn : pal.text);
        }
    }
    if (caps_on) centred(cr, L, w, my, txt.caps, pal.accent);
}

// The lock screen for one output into cr: its buffer, or a --preview PNG.
void paint(Output& o, cairo_t* cr) {
    cairo_set_source_surface(cr, o.bg, 0, 0);
    cairo_paint(cr);
    uint32_t s = pal.surface;
    cairo_set_source_rgba(cr, (s >> 16 & 255) / 255.0, (s >> 8 & 255) / 255.0, (s & 255) / 255.0, cfg.dim);
    cairo_paint(cr);
    double k = o.sw > 0 ? double(o.bw) / o.sw : 1;  // the screen's scale (1 in a preview)
    cairo_scale(cr, S * k, S * k);  // everything after this is in logical units

    PangoLayout* L = pango_cairo_create_layout(cr);
    char tb[64], db[128];
    time_t t = time(nullptr);
    strftime(tb, sizeof tb, time_format(false).c_str(), localtime(&t));
    strftime(db, sizeof db, txt.date_fmt.c_str(), localtime(&t));

    double fy = o.h / 2.0 + cfg.field_offset - cfg.field_h / 2.0;  // password field top
    set_font(L, cfg.date_pt);
    int dh;
    pango_layout_set_text(L, db, -1);
    pango_layout_get_pixel_size(L, nullptr, &dh);
    double dy = fy - cfg.gap * 2 - dh;
    set_font_light(L, cfg.clock_pt);
    int ch;
    pango_layout_set_text(L, tb, -1);
    pango_layout_get_pixel_size(L, nullptr, &ch);
    centred(cr, L, o.w, dy - ch, tb, pal.text);
    set_font(L, cfg.date_pt);
    centred(cr, L, o.w, dy, db, pal.text);

    double fx = (o.w - cfg.field_w) / 2.0;
    draw_password_field(cr, L, fx, fy, cfg.field_w, cfg.field_h);
    draw_auth_msg(cr, L, o.w, fy + cfg.field_h + cfg.gap);

    o.hits.clear();
    if (!mus.status.empty()) {
        double lw = cfg.line_w;
        int p = cfg.music_pad, a = cfg.art, ch = 2 * p + a;
        double cx = (o.w - cfg.music_w) / 2.0, cy = o.h - cfg.music_bottom - ch;
        round_rect(cr, cx, cy, cfg.music_w, ch, cfg.art_radius + p);
        rgb(cr, pal.surface);
        cairo_fill_preserve(cr);
        rgb(cr, pal.border);
        cairo_set_line_width(cr, lw);
        cairo_stroke(cr);
        double ax = cx + p, ay = cy + p;
        cairo_save(cr);
        round_rect(cr, ax, ay, a, a, cfg.art_radius);
        cairo_clip(cr);
        if (art) { cairo_set_source_surface(cr, art, ax, ay); cairo_paint(cr); }
        else { rgb(cr, pal.border); cairo_paint(cr); }
        cairo_restore(cr);
        if (!art) {
            set_font(L, cfg.icon_pt);
            int gw, gh;
            pango_layout_set_text(L, txt.music.c_str(), -1);
            pango_layout_get_pixel_size(L, &gw, &gh);
            rgb(cr, pal.muted);
            cairo_move_to(cr, ax + (a - gw) / 2.0, ay + (a - gh) / 2.0);
            pango_cairo_show_layout(cr, L);
        }
        // controls on the right
        const char* icons[] = {txt.prev.c_str(), mus.status == "Playing" ? txt.pause.c_str() : txt.play.c_str(), txt.next.c_str()};
        double bx = cx + cfg.music_w - p - 3 * cfg.btn - 2 * cfg.btn_gap, by = cy + (ch - cfg.btn) / 2.0;
        set_font(L, cfg.icon_pt);
        for (int i = 0; i < 3; i++) {
            double x = bx + i * (cfg.btn + cfg.btn_gap);
            if (i == 1) {
                rgb(cr, pal.accent);
                cairo_arc(cr, x + cfg.btn / 2.0, by + cfg.btn / 2.0, cfg.btn / 2.0, 0, 2 * M_PI);
                cairo_fill(cr);
            }
            int gw, gh;
            pango_layout_set_text(L, icons[i], -1);
            pango_layout_get_pixel_size(L, &gw, &gh);
            rgb(cr, i == 1 ? pal.surface : pal.text);
            cairo_move_to(cr, x + (cfg.btn - gw) / 2.0, by + (cfg.btn - gh) / 2.0);
            pango_cairo_show_layout(cr, L);
            o.hits.push_back({x, by, x + cfg.btn, by + cfg.btn, i});  // 0 prev, 1 play, 2 next
        }
        // title, artist, progress between art and controls
        double tx = ax + a + cfg.music_gap, tw = bx - cfg.music_gap - tx;
        pango_layout_set_width(L, int(tw * PANGO_SCALE));
        pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
        int th, ah;
        set_font(L, cfg.music_pt, true);
        pango_layout_set_text(L, mus.title.c_str(), -1);
        pango_layout_get_pixel_size(L, nullptr, &th);
        set_font(L, cfg.artist_pt);
        pango_layout_set_text(L, mus.artist.c_str(), -1);
        pango_layout_get_pixel_size(L, nullptr, &ah);
        double ty = ay + (a - th - ah - cfg.btn_gap - cfg.progress_h) / 2.0;
        set_font(L, cfg.music_pt, true);
        pango_layout_set_text(L, mus.title.c_str(), -1);
        rgb(cr, pal.text);
        cairo_move_to(cr, tx, ty);
        pango_cairo_show_layout(cr, L);
        set_font(L, cfg.artist_pt);
        pango_layout_set_text(L, mus.artist.c_str(), -1);
        rgb(cr, pal.muted);
        cairo_move_to(cr, tx, ty + th);
        pango_cairo_show_layout(cr, L);
        pango_layout_set_width(L, -1);
        double py = ty + th + ah + cfg.btn_gap, frac = mus.len > 0 ? std::clamp(double(mus.pos) / mus.len, 0.0, 1.0) : 0;
        rgb(cr, pal.border);
        round_rect(cr, tx, py, tw, cfg.progress_h, cfg.progress_h / 2.0);
        cairo_fill(cr);
        if (frac > 0) {
            rgb(cr, pal.accent);
            round_rect(cr, tx, py, std::max<double>(cfg.progress_h, tw * frac), cfg.progress_h, cfg.progress_h / 2.0);
            cairo_fill(cr);
        }
    }

    // battery, top right
    if (bat >= 0) {
        int n = txt.battery.size(), bw, bh;
        std::string t = (charging ? txt.charging : txt.battery[std::clamp(bat * n / 100, 0, n - 1)]) + " " + std::to_string(bat) + "%";
        set_font(L, cfg.text_pt);
        pango_layout_set_text(L, t.c_str(), -1);
        pango_layout_get_pixel_size(L, &bw, &bh);
        rgb(cr, charging ? pal.accent : bat <= cfg.bat_low ? pal.warn : pal.text);
        cairo_move_to(cr, o.w - cfg.corner - bw, cfg.corner);
        pango_cairo_show_layout(cr, L);
    }
    // power buttons, bottom right; restart and shut down need a second click
    {
        const std::string* icons[] = {&txt.suspend, &txt.reboot, &txt.poweroff};
        double y = o.h - cfg.corner - cfg.power_btn;
        set_font(L, cfg.icon_pt);
        for (int i = 0; i < 3; i++) {
            double x = o.w - cfg.corner - (3 - i) * cfg.power_btn - (2 - i) * cfg.power_gap;
            bool armed = armed_action == 3 + i;
            cairo_arc(cr, x + cfg.power_btn / 2.0, y + cfg.power_btn / 2.0, cfg.power_btn / 2.0, 0, 2 * M_PI);
            rgb(cr, armed ? pal.warn : pal.surface);
            cairo_fill(cr);
            int gw, gh;
            pango_layout_set_text(L, icons[i]->c_str(), -1);
            pango_layout_get_pixel_size(L, &gw, &gh);
            rgb(cr, armed ? pal.surface : pal.text);
            cairo_move_to(cr, x + (cfg.power_btn - gw) / 2.0, y + (cfg.power_btn - gh) / 2.0);
            pango_cairo_show_layout(cr, L);
            o.hits.push_back({x, y, x + cfg.power_btn, y + cfg.power_btn, 3 + i});  // 3 suspend, 4 restart, 5 shut down
        }
        if (armed_action >= 4) {
            const std::string& msg = armed_action == 4 ? txt.confirm_reboot : txt.confirm_poweroff;
            int mw, mh;
            set_font(L, cfg.text_pt);
            pango_layout_set_text(L, msg.c_str(), -1);
            pango_layout_get_pixel_size(L, &mw, &mh);
            rgb(cr, pal.warn);
            cairo_move_to(cr, o.w - cfg.corner - mw, y - cfg.power_gap - mh);
            pango_cairo_show_layout(cr, L);
        }
    }
    g_object_unref(L);
}

void paint_unlock(Output& o, cairo_t* cr) {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    uint32_t bg = pal.background;
    cairo_set_source_rgba(cr, (bg >> 16 & 255) / 255.0, (bg >> 8 & 255) / 255.0, (bg & 255) / 255.0, cfg.unlock_dim);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    double k = o.sw > 0 ? double(o.bw) / o.sw : 1;
    cairo_scale(cr, S * k, S * k);

    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    char tb[160];
    const std::string& title_fmt = unlock_device ? txt.dev_title : txt.unlock_title;
    snprintf(tb, sizeof tb, title_fmt.c_str(), unlock_app.empty() ? txt.app_fallback.c_str() : unlock_app.c_str());
    const std::string& sub_txt = unlock_device && !unlock_detail.empty() ? unlock_detail : txt.unlock_sub;

    double cw = std::min<double>(cfg.unlock_w, o.w - 2 * cfg.corner), p = cfg.unlock_pad, g = cfg.unlock_gap;
    double text_w = std::max(60.0, cw - 2 * p - cfg.unlock_chip - g);
    set_font(L, cfg.unlock_title_pt, true);
    pango_layout_set_width(L, int(text_w * PANGO_SCALE));
    pango_layout_set_text(L, tb, -1);
    int th = 0; pango_layout_get_pixel_size(L, nullptr, &th);
    set_font(L, cfg.unlock_sub_pt);
    pango_layout_set_text(L, sub_txt.c_str(), -1);
    int sh = 0; pango_layout_get_pixel_size(L, nullptr, &sh);
    pango_layout_set_width(L, -1);

    set_font(L, cfg.text_pt);
    pango_layout_set_text(L, "X", -1);
    int mh = 0; pango_layout_get_pixel_size(L, nullptr, &mh);
    bool has_msg = lockout_minutes() > 0 || failed || caps_on || (unlock_mode && o.configured && !kb_focused);
    int msg_lines = (lockout_minutes() > 0 || failed ? (fl.deny > 0 && !lockout_minutes() ? 2 : 1) : 0) +
                    (caps_on ? 1 : 0) + (unlock_mode && o.configured && !kb_focused ? 1 : 0);

    double head_h = std::max<double>(cfg.unlock_chip, th + sh);
    double extra_h = unlock_device || (unlock_left_s > 0 && unlock_left_s <= 15) ? cfg.unlock_row_h + g * 0.5 : 0;
    double ch = p + head_h + g + cfg.field_h + (has_msg ? g * 0.6 + msg_lines * mh : 0) + extra_h + g + cfg.unlock_btn_h + p;
    double cx = (o.w - cw) / 2.0, cy = (o.h - ch) / 2.0;

    round_rect(cr, cx, cy, cw, ch, cfg.unlock_radius);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);

    double ix = cx + p, iy = cy + p + (head_h - cfg.unlock_chip) / 2.0;
    uint32_t ac = pal.accent;
    cairo_set_source_rgba(cr, (ac >> 16 & 255) / 255.0, (ac >> 8 & 255) / 255.0, (ac & 255) / 255.0, cfg.unlock_chip_alpha);
    cairo_arc(cr, ix + cfg.unlock_chip / 2.0, iy + cfg.unlock_chip / 2.0, cfg.unlock_chip / 2.0, 0, 2 * M_PI);
    cairo_fill(cr);
    set_font(L, cfg.icon_pt);
    int iw = 0, ih = 0;
    const std::string& ic_txt = unlock_device ? txt.dev_icon : txt.lock_icon;
    pango_layout_set_text(L, ic_txt.c_str(), -1);
    pango_layout_get_pixel_size(L, &iw, &ih);
    rgb(cr, pal.accent);
    cairo_move_to(cr, ix + (cfg.unlock_chip - iw) / 2.0, iy + (cfg.unlock_chip - ih) / 2.0);
    pango_cairo_show_layout(cr, L);

    double tx = ix + cfg.unlock_chip + g, ty = cy + p + (head_h - th - sh) / 2.0;
    pango_layout_set_width(L, int(text_w * PANGO_SCALE));
    set_font(L, cfg.unlock_title_pt, true);
    pango_layout_set_text(L, tb, -1);
    rgb(cr, pal.text);
    cairo_move_to(cr, tx, ty);
    pango_cairo_show_layout(cr, L);
    set_font(L, cfg.unlock_sub_pt);
    pango_layout_set_text(L, sub_txt.c_str(), -1);
    rgb(cr, pal.muted);
    cairo_move_to(cr, tx, ty + th);
    pango_cairo_show_layout(cr, L);
    pango_layout_set_width(L, -1);

    double fy = cy + p + head_h + g, fw = cw - 2 * p;
    draw_password_field(cr, L, cx + p, fy, fw, cfg.field_h);
    if (has_msg) {
        double my = fy + cfg.field_h + g * 0.5;
        if (lockout_minutes() > 0 || failed || caps_on) draw_auth_msg(cr, L, o.w, my);
        if (unlock_mode && o.configured && !kb_focused) {
            set_font(L, cfg.text_pt);
            centred(cr, L, o.w, my + (msg_lines - 1) * mh, txt.no_kb_focus, pal.warn);
        }
    }

    o.hits.clear();
    double by = cy + ch - p - cfg.unlock_btn_h;
    if (unlock_device || (unlock_left_s > 0 && unlock_left_s <= 15)) {
        double ry = by - g * 0.5 - cfg.unlock_row_h;
        if (unlock_device) {
            double box = std::max(12.0, std::floor(cfg.unlock_row_h * 0.55));
            double bx0 = cx + p, by0 = ry + (cfg.unlock_row_h - box) / 2.0;
            round_rect(cr, bx0, by0, box, box, box / 4.0);
            if (trust_forever) {
                rgb(cr, pal.accent);
                cairo_fill(cr);
                set_font(L, cfg.unlock_sub_pt, true);
                int cw_i = 0, ch_i = 0;
                pango_layout_set_text(L, txt.dev_trust_on.c_str(), -1);
                pango_layout_get_pixel_size(L, &cw_i, &ch_i);
                rgb(cr, pal.surface);
                cairo_move_to(cr, bx0 + (box - cw_i) / 2.0, by0 + (box - ch_i) / 2.0);
                pango_cairo_show_layout(cr, L);
            } else {
                rgb(cr, pal.border);
                cairo_set_line_width(cr, cfg.line_w);
                cairo_stroke(cr);
            }
            set_font(L, cfg.unlock_sub_pt);
            int lw_t = 0, lh_t = 0;
            pango_layout_set_text(L, txt.dev_trust_label.c_str(), -1);
            pango_layout_get_pixel_size(L, &lw_t, &lh_t);
            rgb(cr, trust_forever ? pal.text : pal.muted);
            cairo_move_to(cr, bx0 + box + g * 0.6, ry + (cfg.unlock_row_h - lh_t) / 2.0);
            pango_cairo_show_layout(cr, L);
            o.hits.push_back({bx0, ry, bx0 + box + g + lw_t, ry + cfg.unlock_row_h, 13});
        }

        if (unlock_left_s > 0) {
            char tmb[32];
            snprintf(tmb, sizeof tmb, txt.dev_timeout_fmt.c_str(), unlock_left_s);
            set_font(L, cfg.unlock_sub_pt);
            int tw_t = 0, th_t = 0;
            pango_layout_set_text(L, tmb, -1);
            pango_layout_get_pixel_size(L, &tw_t, &th_t);
            rgb(cr, unlock_left_s <= 10 ? pal.warn : pal.muted);
            cairo_move_to(cr, cx + cw - p - tw_t, ry + (cfg.unlock_row_h - th_t) / 2.0);
            pango_cairo_show_layout(cr, L);
        }
    }

    set_font(L, cfg.unlock_btn_pt, true);
    int uw = 0, uh = 0;
    const std::string& allow_txt = unlock_device ? txt.dev_allow_btn : txt.unlock_btn;
    pango_layout_set_text(L, allow_txt.c_str(), -1);
    pango_layout_get_pixel_size(L, &uw, &uh);
    double ubw = uw + 2 * cfg.unlock_btn_pad, ux = cx + cw - p - ubw;
    round_rect(cr, ux, by, ubw, cfg.unlock_btn_h, cfg.unlock_btn_h / 2.0);
    rgb(cr, pal.accent);
    cairo_fill(cr);
    rgb(cr, pal.surface);
    cairo_move_to(cr, ux + cfg.unlock_btn_pad, by + (cfg.unlock_btn_h - uh) / 2.0);
    pango_cairo_show_layout(cr, L);
    o.hits.push_back({ux, by, ux + ubw, by + cfg.unlock_btn_h, 11});

    set_font(L, cfg.unlock_btn_pt, false);
    int kw = 0, kh = 0;
    const std::string& rej_txt = unlock_device ? txt.dev_reject_btn : txt.cancel_btn;
    pango_layout_set_text(L, rej_txt.c_str(), -1);
    pango_layout_get_pixel_size(L, &kw, &kh);
    double kbw = kw + 2 * cfg.unlock_btn_pad, kx = ux - g / 2.0 - kbw;
    rgb(cr, pal.muted);
    cairo_move_to(cr, kx + cfg.unlock_btn_pad, by + (cfg.unlock_btn_h - kh) / 2.0);
    pango_cairo_show_layout(cr, L);
    o.hits.push_back({kx, by, kx + kbw, by + cfg.unlock_btn_h, 10});
    o.hits.push_back({cx, cy, cx + cw, cy + ch, 12});  // inside card: absorb click
    g_object_unref(L);
}

void draw(Output& o) {
    if (!o.configured) return;
    Buf* b = get_buf(shm, o.bufs, o.bw, o.bh);
    if (!b) { need_redraw = true; return; }
    if (!unlock_mode && !o.bg) o.bg = blurred_wallpaper(o.bw, o.bh);  // full pixel size, painted before the UI scale
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, o.bw, o.bh, o.bw * 4);
    cairo_t* cr = cairo_create(cs);
    if (unlock_mode) paint_unlock(o, cr);
    else paint(o, cr);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    wl_surface_attach(o.surf, b->b, 0, 0);
    wl_surface_damage_buffer(o.surf, 0, 0, o.bw, o.bh);
    scale_show(o.sc, o.sw, o.sh);
    wl_surface_commit(o.surf);
    b->busy = true;
}

void fit_buffer(Output& o) {  // buffer for the surface size at the screen's scale; a new size blurs the wallpaper again
    int bw = o.sc.px(o.sw), bh = o.sc.px(o.sh);
    if (o.bg && (bw != o.bw || bh != o.bh)) { cairo_surface_destroy(o.bg); o.bg = nullptr; }
    o.bw = bw; o.bh = bh;
    dirty = true;
}

const ext_session_lock_surface_v1_listener ls_lis = {
    .configure = [](void* d, ext_session_lock_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        auto* o = static_cast<Output*>(d);
        ext_session_lock_surface_v1_ack_configure(s, serial);
        o->sw = w; o->sh = h; o->w = int(w / S); o->h = int(h / S); o->configured = true;
        fit_buffer(*o);
    },
};

void add_lock_surface(Output& o) {
    o.surf = wl_compositor_create_surface(comp);
    o.ls = ext_session_lock_v1_get_lock_surface(lock, o.surf, o.out);
    ext_session_lock_surface_v1_add_listener(o.ls, &ls_lis, &o);
    scale_attach(o.sc, o.surf, [](Scale& sc) { fit_buffer(*static_cast<Output*>(sc.data)); }, &o);
}

const ext_session_lock_v1_listener lock_lis = {
    .locked = [](void*, ext_session_lock_v1*) {
        locked = true;
        if (const char* fd = getenv("NLOCK_READY_FD")) {  // nidle waits for this before letting the laptop sleep
            int f = atoi(fd);
            (void)!write(f, "1", 1);
            close(f);
        }
    },    .finished = [](void*, ext_session_lock_v1*) {  // refused (another locker) or ended by the compositor
        fprintf(stderr, "nlock: compositor refused or ended the lock\n");
        running = false;
    },
};

// ── keyboard ─────────────────────────────────────────────────────────────────
void pop_utf8(std::string& s) {
    while (!s.empty() && (s.back() & 0xC0) == 0x80) s.pop_back();
    if (!s.empty()) s.pop_back();
}

void handle_key(uint32_t code) {
    xkb_keysym_t sym = xkb_state_key_get_one_sym(kstate, code);
    if (unlock_mode && sym == XKB_KEY_Escape) { wipe(password); running = false; return; }
    if (checking) return;
    failed = false;
    bool ctrl = xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    if (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U || sym == XKB_KEY_BackSpace)) {
        wipe(password);
        dirty = true;
        return;
    }
    switch (sym) {
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: start_auth(); break;
    case XKB_KEY_Tab: if (unlock_device) trust_forever = !trust_forever; break;
    case XKB_KEY_Escape: wipe(password); break;
    case XKB_KEY_BackSpace: pop_utf8(password); break;
    default: {
        char buf[64];
        int n = xkb_state_key_get_utf8(kstate, code, buf, sizeof buf);
        // never past the mlock'ed capacity: a reallocation would leave an unwiped copy behind
        if (n > 0 && (unsigned char)buf[0] >= 0x20 && buf[0] != 0x7f && password.size() + n <= password.capacity())
            password.append(buf, n);
        explicit_bzero(buf, sizeof buf);
    }
    }
    dirty = true;
}

void ensure_keymap() {
    if (kstate || !xkb) return;
    if (!keymap) keymap = xkb_keymap_new_from_names(xkb, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (keymap) kstate = xkb_state_new(keymap);
}

const wl_keyboard_listener kb_lis = {
    .keymap = [](void*, wl_keyboard*, uint32_t fmt, int32_t fd, uint32_t size) {
        if (fmt == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0) {
            void* m = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (m != MAP_FAILED) {
                if (kstate) { xkb_state_unref(kstate); kstate = nullptr; }
                if (keymap) { xkb_keymap_unref(keymap); keymap = nullptr; }
                size_t len = strnlen(static_cast<const char*>(m), size);
                keymap = xkb_keymap_new_from_buffer(xkb, static_cast<const char*>(m), len,
                                                    XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
                kstate = keymap ? xkb_state_new(keymap) : nullptr;
                munmap(m, size);
            }
        }
        close(fd);
        ensure_keymap();
    },
    .enter = [](void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {
        kb_focused = true;
        focus_lost_ms = 0;
        dirty = true;
    },
    .leave = [](void*, wl_keyboard*, uint32_t, wl_surface*) {
        kb_focused = false;
        focus_lost_ms = monotonic_ms();
        dirty = true;
    },
    .key = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t st) {
        ensure_keymap();
        if (kstate && st == WL_KEYBOARD_KEY_STATE_PRESSED) handle_key(key + 8);
    },
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t group) {
        if (!kstate) return;
        xkb_state_update_mask(kstate, dep, lat, lck, 0, 0, group);
        bool c = xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0;
        if (c != caps_on) { caps_on = c; dirty = true; }
    },
    .repeat_info = [](void*, wl_keyboard*, int32_t, int32_t) {},
};

void press(int action) {
    if (action == 10) { wipe(password); running = false; return; }
    if (action == 11) { start_auth(); return; }
    if (action == 12) return;
    if (action == 13) { trust_forever = !trust_forever; dirty = true; return; }
    static const char* media[] = {"Previous", "PlayPause", "Next"};
    if (action < 3) { mpris_call(media[action]); return; }
    if (action == 3) { power("Suspend"); return; }
    if (armed_action == action && time(nullptr) - armed_at <= cfg.confirm_s) {
        armed_action = -1;
        power(action == 4 ? "Reboot" : "PowerOff");
    } else {
        armed_action = action;
        armed_at = time(nullptr);
    }
    dirty = true;
}

Output* ptr_out;
double px, py;

const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface* s, wl_fixed_t x, wl_fixed_t y) {
        ptr_out = nullptr;
        for (auto& o : outputs) if (o->surf == s) ptr_out = o.get();
        px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S;
    },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) { ptr_out = nullptr; },
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) { px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S; },
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t st) {
        if (!ptr_out || st != WL_POINTER_BUTTON_STATE_PRESSED || button != BTN_LEFT) return;
        for (auto& h : ptr_out->hits)
            if (px >= h.x0 && px <= h.x1 && py >= h.y0 && py <= h.y1) { press(h.action); return; }
        if (unlock_mode) { wipe(password); running = false; return; }
        if (armed_action >= 0) { armed_action = -1; dirty = true; }  // clicking elsewhere disarms
    },
    .axis = [](void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {},
    .frame = [](void*, wl_pointer*) {},
    .axis_source = [](void*, wl_pointer*, uint32_t) {},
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
        else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && kb) { wl_keyboard_destroy(kb); kb = nullptr; kb_focused = false; }
        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) { ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(ptr, &ptr_lis, nullptr); }
        else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && ptr) { wl_pointer_destroy(ptr); ptr = nullptr; ptr_out = nullptr; }
    },
    .name = [](void*, wl_seat*, const char*) {},
};

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
        std::string i = iface;
        if (hidpi_global(r, name, iface)) return;
        if (i == wl_compositor_interface.name) comp = (wl_compositor*)wl_registry_bind(r, name, &wl_compositor_interface, 4);
        else if (i == wl_shm_interface.name) shm = (wl_shm*)wl_registry_bind(r, name, &wl_shm_interface, 1);
        else if (i == zwlr_layer_shell_v1_interface.name) lsh = (zwlr_layer_shell_v1*)wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u));
        else if (i == ext_session_lock_manager_v1_interface.name)
            lock_mgr = (ext_session_lock_manager_v1*)wl_registry_bind(r, name, &ext_session_lock_manager_v1_interface, 1);
        else if (i == wl_output_interface.name && !unlock_mode) {
            auto o = std::make_unique<Output>();
            o->out = (wl_output*)wl_registry_bind(r, name, &wl_output_interface, std::min(ver, 3u));
            if (lock) add_lock_surface(*o);  // monitor plugged in while locked
            outputs.push_back(std::move(o));
        } else if (i == wl_seat_interface.name && !seat) {
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, std::min(ver, 5u));
            wl_seat_add_listener(seat, &seat_lis, nullptr);
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t) {},
};

void selftest() {
    std::string s = "pä";
    pop_utf8(s);
    assert(s == "p");  // removes a whole multi-byte character
    s = "secret";
    wipe(s);
    assert(s.empty());
    cairo_surface_t* img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 5, 1);
    auto* px = reinterpret_cast<uint32_t*>(cairo_image_surface_get_data(img));
    px[2] = 0xff969696;  // one grey pixel in a black row
    box_blur(img, 1);
    assert(px[1] == 0x55323232 && px[2] == 0x55323232 && px[3] == 0x55323232 && px[0] == 0 && px[4] == 0);  // spread to neighbours only
    cairo_surface_destroy(img);
    auto rec = [](uint16_t status, uint64_t t) {
        std::string r(64, '\0');
        memcpy(r.data() + 54, &status, 2);
        memcpy(r.data() + 56, &t, 8);
        return r;
    };
    fl = Faillock{};
    std::string tally = rec(1, 1000) + rec(1, 1500) + rec(0, 1600) + rec(1, 100);  // invalid and expired ones skipped
    auto [n, last] = recent_failures(tally, 1700);
    assert(n == 2 && last == 1500);
    assert(!unlock_should_abort_unfocused(true, 1000, 5000, 2500, false));
    assert(!unlock_should_abort_unfocused(false, 1000, 2500, 2500, false));
    assert(!unlock_should_abort_unfocused(false, 1000, 5000, 2500, true));
    assert(unlock_should_abort_unfocused(false, 1000, 3500, 2500, false));
    ensure_keymap();
    assert(kstate != nullptr);
    puts("selftest ok");
}

// `nlock --preview DIR`: idle, typing, wrong password and caps lock on one output (preview_screen), over your lock
// wallpaper. Never locks anything: no Wayland, no PAM.
void preview(const std::string& dir) {
    load_theme();
    fit_sizes();
    S = ui_scale("lock");
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator("/sys/class/power_supply", ec))
        if (e.path().filename().string().starts_with("BAT")) { bat_dir = e.path(); break; }
    read_battery();
    Output o{};
    std::tie(o.bw, o.bh) = preview_screen();
    o.w = int(o.bw / S);
    o.h = int(o.bh / S);
    o.bg = blurred_wallpaper(o.bw, o.bh);
    auto shot = [&](const std::string& n) { preview_png(dir + "/" + n + ".png", o.bw, o.bh, 1, [&](cairo_t* cr) { paint(o, cr); }); };
    shot("idle");
    password = "secret12";
    shot("typing");
    password.clear();
    failed = true;
    shot("wrong");
    failed = false;
    caps_on = true;
    shot("caps");
    caps_on = false;
    kb_focused = true;
    unlock_app = "Firefox";
    password = "secret";
    preview_png(dir + "/unlock-app.png", o.bw, o.bh, 1, [&](cairo_t* cr) { paint_unlock(o, cr); });
    unlock_device = true;
    unlock_app = "SanDisk Ultra";
    unlock_detail = "Mass Storage · 0781:5580 · 5 Gbps";
    unlock_left_s = 38;
    trust_forever = true;
    preview_png(dir + "/unlock-device.png", o.bw, o.bh, 1, [&](cairo_t* cr) { paint_unlock(o, cr); });
    kb_focused = false;
    unlock_device = false;
    trust_forever = false;
    unlock_left_s = 0;
}

int run_unlock_prompt() {
    int lfd = open((runtime_dir() + "/nlock-unlock.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lfd >= 0 && flock(lfd, LOCK_EX | LOCK_NB) != 0) {
        char b[16] = {};
        if (pread(lfd, b, sizeof b - 1, 0) > 0 && atoi(b) > 0) kill(atoi(b), SIGTERM);
        return 1;
    }
    if (lfd >= 0) {
        std::string pid = std::to_string(getpid());
        if (ftruncate(lfd, 0) != 0 || pwrite(lfd, pid.data(), pid.size(), 0) < 0) perror("nlock: lock");
    }
    sig_efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    auto on_sig = [](int) {
        running = false;
        if (sig_efd >= 0) { uint64_t one = 1; (void)!write(sig_efd, &one, sizeof one); }
    };
    struct sigaction sa{};
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nlock: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    wl_display_roundtrip(dpy);  // wait for wl_seat capabilities so kb/ptr bind before surface commit
    if (!comp || !shm || !lsh) { fprintf(stderr, "nlock: compositor lacks layer-shell\n"); return 1; }

    auto o = std::make_unique<Output>();
    o->surf = wl_compositor_create_surface(comp);
    zwlr_layer_surface_v1* ls = zwlr_layer_shell_v1_get_layer_surface(lsh, o->surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nlock-unlock");
    static const zwlr_layer_surface_v1_listener u_lis = {
        .configure = [](void* d, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
            auto* out = static_cast<Output*>(d);
            zwlr_layer_surface_v1_ack_configure(s, serial);
            if (!w || !h) return;
            out->sw = w; out->sh = h; out->w = int(w / S); out->h = int(h / S); out->configured = true;
            if (!kb_focused && focus_lost_ms == 0) focus_lost_ms = monotonic_ms();
            fit_buffer(*out);
        },
        .closed = [](void*, zwlr_layer_surface_v1*) { running = false; },
    };
    zwlr_layer_surface_v1_set_anchor(ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(ls, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(ls, 1);
    zwlr_layer_surface_v1_add_listener(ls, &u_lis, o.get());
    scale_attach(o->sc, o->surf, [](Scale& sc) { fit_buffer(*static_cast<Output*>(sc.data)); }, o.get());
    wl_surface_commit(o->surf);
    outputs.push_back(std::move(o));
    ensure_keymap();

    auth_efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (unlock_timeout_s == 0) unlock_timeout_s = 60;  // never strand a fullscreen unlock modal forever
    unlock_left_s = unlock_timeout_s;
    int tm_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (tm_fd >= 0) {
        itimerspec ts{{0, 250000000L}, {0, 250000000L}};
        timerfd_settime(tm_fd, 0, &ts, nullptr);
    }
    int ticks = 0;
    bool unlock = false;
    while (running && !unlock) {
        wl_display_dispatch_pending(dpy);
        if (dirty && !outputs.empty()) { dirty = false; draw(*outputs[0]); }
        while (wl_display_prepare_read(dpy) != 0) {
            wl_display_dispatch_pending(dpy);
            if (dirty && !outputs.empty()) { dirty = false; draw(*outputs[0]); }
        }
        if (!running) { wl_display_cancel_read(dpy); break; }
        wl_display_flush(dpy);
        pollfd fds[4] = {{wl_display_get_fd(dpy), POLLIN, 0}, {auth_efd, POLLIN, 0}, {sig_efd, POLLIN, 0}, {tm_fd, POLLIN, 0}};
        if (poll(fds, tm_fd >= 0 ? 4 : 3, -1) < 0) { wl_display_cancel_read(dpy); if (errno == EINTR) continue; break; }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        if (fds[1].revents & POLLIN) {
            uint64_t v;
            (void)!read(auth_efd, &v, sizeof v);
            checking = false;
            if (auth_ok) unlock = true;
            else { failed = true; dirty = true; }
        }
        if (fds[2].revents & POLLIN) break;
        if (tm_fd >= 0 && (fds[3].revents & POLLIN)) {
            uint64_t v;
            (void)!read(tm_fd, &v, sizeof v);
            if (unlock_should_abort_unfocused(kb_focused, focus_lost_ms, monotonic_ms(), cfg.focus_watchdog_ms, checking)) {
                fprintf(stderr, "nlock: unlock prompt lost keyboard focus; cancelling safely\n");
                running = false;
                break;
            }
            if (++ticks >= 4) {
                ticks = 0;
                if (!checking && unlock_left_s > 0 && --unlock_left_s <= 0) { running = false; break; }
                if (unlock_device || unlock_left_s <= 15) dirty = true;
            }
        }
    }
    zwlr_layer_surface_v1_destroy(ls);
    if (!outputs.empty()) {
        scale_detach(outputs[0]->sc);
        wl_surface_destroy(outputs[0]->surf);
        for (auto& b : outputs[0]->bufs) buf_free(b);
        outputs.clear();
    }
    wl_display_flush(dpy);
    if (tm_fd >= 0) close(tm_fd);
    if (sig_efd >= 0) close(sig_efd);
    if (auth_efd >= 0) close(auth_efd);
    if (reply_fd >= 0) {
        const char* code = unlock ? (unlock_device ? (trust_forever ? "T" : "A") : "1") : (unlock_device ? "R" : nullptr);
        if (code) (void)!write(reply_fd, code, 1);
        close(reply_fd);
    }
    wipe(password);
    return unlock ? 0 : 1;
}

int main(int argc, char** argv) {
    buf_released = [] { if (need_redraw) { need_redraw = false; dirty = true; } };
    if (argc > 1 && std::string(argv[1]) == "--selftest") { selftest(); return 0; }
    if (argc > 2 && std::string(argv[1]) == "--preview") { preview(argv[2]); return 0; }
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--unlock" && i + 1 < argc) { unlock_mode = true; unlock_app = argv[++i]; }
        else if (a == "--unlock-device" && i + 1 < argc) { unlock_mode = true; unlock_device = true; unlock_app = argv[++i]; }
        else if (a == "--detail" && i + 1 < argc) { unlock_detail = argv[++i]; }
        else if (a == "--timeout" && i + 1 < argc) { unlock_timeout_s = std::clamp(atoi(argv[++i]), 5, 300); }
        else if (a == "--fd" && i + 1 < argc) { reply_fd = atoi(argv[++i]); }
    }
    password.reserve(256);
    load_theme();
    fit_sizes();
    S = ui_scale("lock");
    read_faillock_conf();
    mlock(password.data(), password.capacity());  // keep the typed password out of swap
    if (unlock_mode) return run_unlock_prompt();
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator("/sys/class/power_supply", ec))
        if (e.path().filename().string().starts_with("BAT")) { bat_dir = e.path(); break; }
    read_battery();

    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nlock: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lock_mgr) { fprintf(stderr, "nlock: compositor lacks ext-session-lock-v1\n"); return 1; }

    lock = ext_session_lock_manager_v1_lock(lock_mgr);
    ext_session_lock_v1_add_listener(lock, &lock_lis, nullptr);
    for (auto& o : outputs) add_lock_surface(*o);

    auth_efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    try {
        bus = sdbus::createSessionBusConnection();
        mpris = sdbus::createProxy(*bus, sdbus::ServiceName{"org.mpris.MediaPlayer2.playerctld"}, sdbus::ObjectPath{"/org/mpris/MediaPlayer2"});
        mpris->uponSignal("PropertiesChanged").onInterface("org.freedesktop.DBus.Properties")
            .call([](const std::string&, const std::map<std::string, sdbus::Variant>&, const std::vector<std::string>&) { read_music(); });
        read_music();
        int efd = bus->getEventLoopPollData().eventFd;
        if (efd >= 0) fcntl(efd, F_SETFL, fcntl(efd, F_GETFL) | O_NONBLOCK);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nlock: no session bus, music hidden: %s\n", e.what()); }

    // ticks every second, aligned to the wall clock: redraws on a new minute, or for music progress
    int clock_fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    itimerspec tick{{1, 0}, {time(nullptr) + 1, 0}};
    timerfd_settime(clock_fd, TFD_TIMER_ABSTIME, &tick, nullptr);
    time_t last_min = time(nullptr) / 60;

    bool unlock = false;
    while (running && !(unlock && locked)) {  // a correct password before "locked" waits for it
        wl_display_dispatch_pending(dpy);
        if (dirty) { dirty = false; for (auto& o : outputs) draw(*o); }
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        bus_pump();
        auto pd = bus ? bus->getEventLoopPollData() : sdbus::IConnection::PollData{-1, 0, {}, -1};
        pollfd fds[5] = {{wl_display_get_fd(dpy), POLLIN, 0}, {auth_efd, POLLIN, 0}, {clock_fd, POLLIN, 0},
                         {pd.fd, pd.events, 0}, {pd.eventFd, POLLIN, 0}};
        if (poll(fds, 5, bus ? pd.getPollTimeout() : -1) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        uint64_t v;
        if (fds[1].revents & POLLIN) {
            (void)!read(auth_efd, &v, sizeof v);
            checking = false;
            if (auth_ok) unlock = true;
            else { failed = true; dirty = true; }
        }
        if (fds[2].revents & POLLIN) {
            (void)!read(clock_fd, &v, sizeof v);
            if (time(nullptr) / 60 != last_min) { last_min = time(nullptr) / 60; dirty = true; }
            read_battery();
            if (armed_action >= 0 && time(nullptr) - armed_at > cfg.confirm_s) { armed_action = -1; dirty = true; }
            if (lockout_minutes() > 0) dirty = true;  // keep the countdown fresh
            if (mus.status == "Playing") { mus.pos += 1000000; dirty = true; }  // MPRIS never signals position
        }
        if (fds[4].revents & POLLIN) (void)!read(pd.eventFd, &v, sizeof v);  // drain the sdbus wakeup fd
    }
    if (unlock && locked) {
        ext_session_lock_v1_unlock_and_destroy(lock);
        wl_display_roundtrip(dpy);  // make sure the compositor got it before we exit
    }
    wipe(password);
    return unlock ? 0 : 1;
}
