// nwall: wallpaper for niri-dots.
//   nwall            daemon: draws the current wallpaper on the background layer, then idles
//   nwall set FILE   switch wallpaper (starts the daemon if needed)
//   nwall pick       thumbnail picker (Mod+T), Static / Live / Interactive tabs; a second Mod+T closes it
//   nwall pick lock  the same picker, still images only: sets the lock screen's wallpaper (lock.wallpaper in theme.conf)
//   nwall pick scene the same, for the picture under the rain / petals wallpapers (scene.image)
// A live wallpaper is a video, an interactive one a scene ("scene:NAME"): nwall shows a still frame of it (the
// poster) and starts nlive to play it on top.
#include <cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "image.hpp"
#include "xdg.hpp"
#include "shm.hpp"
#include "preview.hpp"
#include "wheel.hpp"
#include "font.hpp"
#include "theme.hpp"
#include "scenes.hpp"
#include "output.hpp"
#define namespace namespace_  // the generated header uses a C++ keyword as a parameter name
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "hidpi.hpp"

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <random>
#include <sys/resource.h>
#include <set>
#include <string>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <malloc.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
struct Strings {
    std::string title = "Wallpapers", lock_title = "Lock screen wallpaper", scene_title = "Picture for rain / petals", empty = "No images in the wallpaper folders", empty_live = "No videos in the live wallpaper folders";
    std::vector<std::string> scene_titles = {};  // same order as scene_names (scenes.hpp)
    std::string empty_scenes = "No interactive wallpapers yet";
    std::string tabs[3] = {"Static", "Live", "Interactive"}, live_off = "Live wallpapers are off in Settings > Wallpaper", sep = "  ·  ";
    std::string slideshow = "󰒝 Slideshow", slide_opts[5] = {"Off", "5m", "15m", "30m", "1h"};  // picker footer, Static tab
    std::string of_fmt = "of %d";  // fan: under the position on its hub
} txt;

struct Config {
    std::vector<std::string> dirs = {user_dir("PICTURES", "Pictures") + "/Wallpapers", home_dir() + "/Wallpapers"};
    std::vector<std::string> exts = {".jpg", ".jpeg", ".png"};
    std::vector<std::string> live_dirs = {user_dir("VIDEOS", "Videos") + "/Wallpapers", user_dir("PICTURES", "Pictures") + "/Wallpapers/Live"};
    std::vector<std::string> live_exts = {".mp4", ".webm", ".mkv", ".mov", ".gif"};
    std::string player = "nlive";        // on $PATH
    std::string posters = "nwall/posters";  // under $XDG_CACHE_HOME: one still frame per video
    std::string state = "nwall";         // under $XDG_STATE_HOME, holds "current" (nlock reads it)
    std::string thumbs = "nwall/thumbs"; // under $XDG_CACHE_HOME
    std::string mids = "nwall/mid";      // under $XDG_CACHE_HOME: mid-size copies for the strip's cards and the fan's slices
    std::string colours = "nwall/colours";  // under $XDG_CACHE_HOME: each wallpaper's main colour (thumbnail name, bucket)
    int mid_w = 800, mid_h = 450;
    double title_pt = 12, name_pt = 9;
    int cols = 4, rows = 3;
    int screen_margin = 24;  // a small screen: the grid shrinks to keep this much free around it
    int thumb_w = 240, thumb_h = 135;
    int gap = 12, pad = 16;
    int header_h = 36, footer_h = 28;
    int radius = 14, thumb_radius = 8;
    // accent from the wallpaper (theme accent.auto): hue histogram of a sample grid, weighted by saturation x value
    int hue_bins = 24, accent_samples = 160;  // samples along the longer side
    double min_sat = 0.3, min_val = 0.3;      // greys and near-blacks don't vote
    double sat_lo = 0.45, sat_hi = 0.75;      // the accent's saturation is kept in this range
    double val_dark = 0.95, val_light = 0.62; // its brightness, so it reads on dark / light surfaces
    // wallpaper change transitions: a different one each time
    // length and the random pool come from theme.conf (wallpaper.*, Settings > Wallpaper)
    int anim_fallback_ms = 33;  // frames follow the compositor's frame callbacks; a covered wallpaper gets none, so a timer
    std::string screen_cache = "nwall/screen";  // under $XDG_CACHE_HOME: screen-sized JPEGs, decode in ms instead of 150-1000
    int cache_quality = 92;
    int checker = 16, dissolve_cols = 32, dissolve_rows = 18;  // cell grids of those transitions
    double zoom_from = 0.08;  // zoom transition: the new picture starts this much bigger
    int blinds = 12;          // blinds transition: strip count
    // dust: the old picture breaks into blocks that blow up and away in a left-to-right sweep
    int dust_block = 8;                 // block size, px
    double dust_sweep = 0.55, dust_life = 0.45;  // a block starts within the first `sweep` of the time, then flies for `life`
    double dust_rise = 0.45, dust_drift = 0.22, dust_jitter = 0.12;  // how far (of the screen) up / right, start spread
    // tilt: the old picture swings away round its left edge
    double tilt_focal = 1.4, tilt_shade = 0.45;  // perspective depth (of the width); how much it darkens as it turns
    // slices: angled strips of the new picture slide in one after another
    // reveal ("subject first"): the new picture comes in from near to far, by its depth map (ndepth, cached)
    std::string depths = "nwall/depth";  // under $XDG_CACHE_HOME
    std::string depth_cmd = "ndepth", depth_model = "niri-dots/models/depth-anything-v2-small-fp16.onnx";  // $PATH; $XDG_DATA_HOME
    std::string fx_hint = "nwall-fx";    // in $XDG_RUNTIME_DIR: the picker asks for the next change's transition
    int reveal_ms = 1500;                // longer than the others: two beats
    double reveal_subject = 0.25;        // the nearest quarter is "the subject": it comes in during the first beat
    double reveal_beat = 0.45, reveal_scene_from = 0.35;  // the subject's beat; when the rest starts following
    double reveal_soft = 0.07, reveal_glow = 0.4, reveal_dim = 0.35;  // edge softness (of the depth range); light edge; old picture dims
    int slices = 6;
    double slice_slant = 0.3, slice_stagger = 0.08;  // lean (of the height); each strip starts this much later
    int sel_w = 2, line_w = 1, mark = 8;  // selection border, panel border, current-wallpaper dot
    double tab_pt = 10;
    int slide_min[5] = {0, 5, 15, 30, 60};  // minutes behind txt.slide_opts
    int slide_gap = 10;                      // between the slideshow label and its choices
    int tab_pad = 12, tab_h = 26, tab_radius = 8;
    // strip and fan (theme wallpaper.picker): full screen, the choice eases into place
    int move_ms = 260;                   // the strip / fan following the choice
    double strip_card = 0.36, strip_sliver = 0.16;  // card width of the screen, sliver width of the card
    int strip_gap = 10, strip_radius = 16, strip_bar_gap = 18, strip_name_gap = 14;
    double strip_edge = 1.5, strip_edge_alpha = 0.85;  // the chosen card's light edge
    double fan_main = 36, fan_side = 12, fan_decay = 0.82;  // degrees: the chosen slice, its neighbours, shrinking outwards
    int fan_counter_r = 34, fan_hub_in = 46;  // the hub's counter, its centre this far in from the right edge
    double fan_dim = 0.35, fan_line = 2;      // slices away from the chosen one darken; the lines between them
    int scroll_px = 60;                       // touchpad travel per step
    int wrap_min = 12;                        // this many or more: the strip / fan go round (no end)
    // colour filter: dots in the bar, a wallpaper shows when its main colour's dot is on (none on: all show)
    int dot_r = 6, dot_gap = 8;
    uint32_t dot_colours[9] = {0xf7768e, 0xff9e64, 0xe0af68, 0x9ece6a, 0x7dcfff, 0x7aa2f7, 0xbb9af7, 0xff79c6, 0x8a8a8a};
    double hue_edges[8] = {15, 45, 70, 160, 200, 255, 290, 345};  // red | orange | yellow | green | cyan | blue | purple | pink
} cfg;

// Sizes that hold text grow with font.scale above 100 % (common/font.hpp).
void fit_sizes() {
    static const Config d = cfg;
    grow_sizes({{&cfg.header_h, d.header_h}, {&cfg.footer_h, d.footer_h}, {&cfg.tab_pad, d.tab_pad}, {&cfg.tab_h, d.tab_h},
                {&cfg.fan_counter_r, d.fan_counter_r}, {&cfg.fan_hub_in, d.fan_hub_in}});
}

// ── shared helpers ───────────────────────────────────────────────────────────
std::string state_file() { return state_home() + "/" + cfg.state + "/current"; }
std::string live_file() { return state_home() + "/" + cfg.state + "/live"; }  // the video, only while one is chosen

std::string lower(std::string s) {
    for (auto& c : s) c = std::tolower((unsigned char)c);
    return s;
}

bool has_ext(const std::string& p, const std::vector<std::string>& exts) {
    return std::find(exts.begin(), exts.end(), lower(fs::path(p).extension())) != exts.end();
}

std::vector<std::string> list_files(const std::vector<std::string>& dirs, const std::vector<std::string>& exts) {
    std::vector<std::string> v;
    for (auto& d : dirs) {
        std::error_code ec;
        for (auto& e : fs::directory_iterator(d, ec))
            if (e.is_regular_file() && has_ext(e.path(), exts)) v.push_back(e.path());
    }
    std::sort(v.begin(), v.end());
    return v;
}
std::vector<std::string> list_images() { return list_files(cfg.dirs, cfg.exts); }
std::vector<std::string> list_videos() { return list_files(cfg.live_dirs, cfg.live_exts); }

std::string read_line_of(const std::string& file) {
    std::ifstream f(file);
    std::string p;
    std::getline(f, p);
    return p;
}
std::string read_current() { return read_line_of(state_file()); }
std::string read_live() { return read_line_of(live_file()); }

bool write_line_to(const std::string& file, const std::string& p) {
    std::error_code ec;
    fs::create_directories(fs::path(file).parent_path(), ec);
    std::string tmp = file + ".tmp";
    {
        std::ofstream o(tmp);
        o << p << "\n";
        if (!o) return false;
    }
    return rename(tmp.c_str(), file.c_str()) == 0;
}
bool write_current(const std::string& p) { return write_line_to(state_file(), p); }

// Where the still frame of a video or scene is cached. Scenes are drawn in the theme's colours, rain / petals over a
// picture, so those go into the name: a new accent or picture is a new still.
std::string poster_path(const std::string& video) {
    std::error_code ec;
    auto t = fs::last_write_time(video, ec).time_since_epoch().count();
    std::string key = video;
    if (is_scene(video)) {
        load_theme();
        t = int64_t(pal.accent) << 32 | pal.background;
        if (scene_uses_image(scene_kind(video))) {
            std::string img = scene_image_path();
            key += "|" + img + "|" + std::to_string(fs::last_write_time(img, ec).time_since_epoch().count());
        }
    }
    return cache_home() + "/" + cfg.posters + "/" + std::to_string(std::hash<std::string>{}(key + "|" + std::to_string(t))) + ".jpg";
}

// The video's still frame, made by nlive once and cached; "" if it cannot be made.
std::string poster_for(const std::string& video) {
    std::string out = poster_path(video);
    std::error_code ec;
    if (fs::exists(out)) return out;
    fs::create_directories(fs::path(out).parent_path(), ec);
    char* argv[] = {cfg.player.data(), const_cast<char*>("poster"), const_cast<char*>(video.c_str()), out.data(), nullptr};
    pid_t pid;
    int st = 1;
    if (posix_spawnp(&pid, cfg.player.c_str(), nullptr, nullptr, argv, environ) == 0) waitpid(pid, &st, 0);
    return st == 0 && fs::exists(out) ? out : "";
}

std::string lock_path(const char* name) {
    return runtime_dir() + "/" + name;
}

// Returns the lock fd if we got it, -1 if another process holds it (its pid in *holder).
int take_lock(const char* name, pid_t* holder) {
    int fd = open(lock_path(name).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -2;  // cannot lock: behave as if alone
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
        std::string pid = std::to_string(getpid());
        if (ftruncate(fd, 0) == 0 && pwrite(fd, pid.data(), pid.size(), 0) < 0) perror("nwall: lock");
        return fd;
    }
    char b[16] = {};
    *holder = pread(fd, b, sizeof b - 1, 0) > 0 ? atoi(b) : 0;
    close(fd);
    return -1;
}

// True while another process holds the lock (its pid in *holder); never takes it.
bool lock_held(const char* name, pid_t* holder) {
    int fd = open(lock_path(name).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool held = flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    char b[16] = {};
    *holder = held && pread(fd, b, sizeof b - 1, 0) > 0 ? atoi(b) : 0;
    close(fd);
    return held;
}

void start_daemon(const char* self) {
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSID);
    char* argv[] = {const_cast<char*>(self), nullptr};
    pid_t pid;
    if (posix_spawn(&pid, self, nullptr, &a, argv, environ) != 0) perror("nwall: start daemon");
    posix_spawnattr_destroy(&a);
}

// Save the choice and tell the daemon (or start it).
// A video becomes the live wallpaper with its poster as the still (lock screen and accent read that); a picture ends it.
int set_wallpaper(const std::string& file, const char* self) {
    std::error_code ec;
    std::string p = is_scene(file) ? file : fs::canonical(file, ec).string();
    if (!is_scene(p) && (ec || !fs::is_regular_file(p))) { fprintf(stderr, "nwall: no such file: %s\n", file.c_str()); return 1; }
    std::string still = p;
    if (has_ext(p, cfg.live_exts) || is_scene(p)) {
        still = poster_for(p);
        if (still.empty()) { fprintf(stderr, "nwall: cannot read video: %s\n", p.c_str()); return 1; }
        write_line_to(live_file(), p);
    } else {
        fs::remove(live_file(), ec);
        write_line_to(state_home() + "/" + cfg.state + "/static", p);  // the picture rain / petals draw over by default
    }
    if (!write_current(still)) { fprintf(stderr, "nwall: cannot write %s\n", state_file().c_str()); return 1; }
    pid_t holder = 0;
    int fd = take_lock("nwall.lock", &holder);
    if (fd >= 0) { close(fd); start_daemon(self); }  // nobody drawing yet
    else if (holder > 0) kill(holder, SIGUSR1);
    return 0;
}

// ── wayland basics shared by daemon and picker ───────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
zwlr_layer_shell_v1* lsh;
wl_seat* seat;
wl_surface* surf;  // the picker's (the daemon has one per screen)
zwlr_layer_surface_v1* lsurf;
int W, H;          // the picker's size; in the daemon the picture's (the biggest screen)
bool configured, dirty, running = true;
double S = 1;    // ui scale from the theme; W/H are logical, BW/BH the buffer in pixels
int BW, BH;

bool anim_waiting;  // a transition frame waits for a free buffer

Scale psc;    // the picker's screen scale (hidpi.hpp)
int SW, SH;   // the picker's size in logical px; BW x BH is its buffer
const zwlr_layer_surface_v1_listener lsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        if (int(w) != SW || int(h) != SH || !configured) dirty = true;
        SW = w; SH = h; BW = psc.px(w); BH = psc.px(h); W = int(w / S); H = int(h / S); configured = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { running = false; },
};

void seat_caps(wl_seat* s, uint32_t caps);
void screen_added(wl_registry* r, uint32_t id, uint32_t ver);
void screen_removed(uint32_t id);
const wl_seat_listener seat_lis = {
    .capabilities = [](void*, wl_seat* s, uint32_t caps) { seat_caps(s, caps); },
    .name = [](void*, wl_seat*, const char*) {},
};

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
        std::string i = iface;
        if (hidpi_global(r, name, iface)) return;
        if (i == wl_compositor_interface.name) comp = (wl_compositor*)wl_registry_bind(r, name, &wl_compositor_interface, 4);
        else if (i == wl_shm_interface.name) shm = (wl_shm*)wl_registry_bind(r, name, &wl_shm_interface, 1);
        else if (i == zwlr_layer_shell_v1_interface.name) lsh = (zwlr_layer_shell_v1*)wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u));
        else if (i == wl_output_interface.name) screen_added(r, name, ver);
        else if (i == wl_seat_interface.name && !seat) {
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, std::min(ver, 5u));
            wl_seat_add_listener(seat, &seat_lis, nullptr);
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t name) { screen_removed(name); },
};

bool connect_wayland() {
    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nwall: cannot connect to wayland\n"); return false; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lsh) { fprintf(stderr, "nwall: compositor lacks wl_shm or layer-shell\n"); return false; }
    return true;
}

int anim_timeout();
// Runs the wayland loop plus extra fds (read on every pass, -1 = none); on_ready(i) runs when extra fd i is readable.
template <class Draw, class Ready> void run_loop(const std::vector<int*>& extra, Draw draw, Ready on_ready) {
    while (running) {
        wl_display_dispatch_pending(dpy);
        if (dirty && configured) draw();
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        std::vector<pollfd> fds = {{wl_display_get_fd(dpy), POLLIN, 0}};
        for (int* fd : extra) fds.push_back({*fd, POLLIN, 0});
        int r = poll(fds.data(), fds.size(), anim_timeout());
        if (r == 0) { wl_display_cancel_read(dpy); dirty = true; continue; }  // next transition frame
        if (r < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        for (size_t i = 0; i < extra.size(); i++) if (fds[i + 1].revents & (POLLIN | POLLHUP)) on_ready(i);
    }
    wl_display_flush(dpy);
}

// ── daemon ───────────────────────────────────────────────────────────────────
Buf wall;
std::string wall_path;

void rgb_hsv(double r, double g, double b, double& h, double& s, double& v) {  // r g b in 0..1, h in 0..360
    double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    v = mx;
    s = mx > 0 ? d / mx : 0;
    h = d == 0 ? 0 : mx == r ? 60 * std::fmod((g - b) / d + 6, 6) : mx == g ? 60 * ((b - r) / d + 2) : 60 * ((r - g) / d + 4);
}

uint32_t hsv_rgb(double h, double s, double v) {
    double c = v * s, x = c * (1 - std::fabs(std::fmod(h / 60, 2) - 1)), m = v - c, r = 0, g = 0, b = 0;
    int k = int(h / 60) % 6;
    if (k == 0) r = c, g = x; else if (k == 1) r = x, g = c; else if (k == 2) g = c, b = x;
    else if (k == 3) g = x, b = c; else if (k == 4) r = x, b = c; else r = c, b = x;
    auto byte = [m](double t) { return uint32_t(std::lround((t + m) * 255)); };
    return byte(r) << 16 | byte(g) << 8 | byte(b);
}

// The image's most present vivid colour, adjusted to read as an accent in `light` or dark mode; 0 = nothing vivid.
uint32_t vivid_accent(cairo_surface_t* img, bool light) {
    cairo_surface_flush(img);
    int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img), stride = cairo_image_surface_get_stride(img);
    const unsigned char* d = cairo_image_surface_get_data(img);
    std::vector<double> wt(cfg.hue_bins), rs(cfg.hue_bins), gs(cfg.hue_bins), bs(cfg.hue_bins);
    int step = std::max(1, std::max(w, h) / cfg.accent_samples);
    for (int y = 0; y < h; y += step)
        for (int x = 0; x < w; x += step) {
            uint32_t px;
            memcpy(&px, d + size_t(y) * stride + size_t(x) * 4, 4);
            double r = (px >> 16 & 255) / 255.0, g = (px >> 8 & 255) / 255.0, b = (px & 255) / 255.0, hu, s, v;
            rgb_hsv(r, g, b, hu, s, v);
            if (s < cfg.min_sat || v < cfg.min_val) continue;
            int bin = int(hu / 360 * cfg.hue_bins) % cfg.hue_bins;
            double k = s * v;
            wt[bin] += k; rs[bin] += r * k; gs[bin] += g * k; bs[bin] += b * k;
        }
    int best = int(std::max_element(wt.begin(), wt.end()) - wt.begin());
    if (wt[best] <= 0) return 0;
    double hu, s, v;
    rgb_hsv(rs[best] / wt[best], gs[best] / wt[best], bs[best] / wt[best], hu, s, v);
    return hsv_rgb(hu, std::clamp(s, cfg.sat_lo, cfg.sat_hi), light ? cfg.val_light : cfg.val_dark);
}

// same order as wall_transitions[] in theme.hpp
enum Fx { FX_FADE, FX_SLIDE_L, FX_SLIDE_R, FX_SLIDE_U, FX_SLIDE_D, FX_CIRCLE, FX_ZOOM, FX_BLINDS, FX_BLINDS_H, FX_WIPE_R, FX_WIPE_D,
          FX_DOORS, FX_DIAMOND, FX_CLOCK, FX_CHECKER, FX_DISSOLVE, FX_ZOOM_OUT, FX_COVER_L, FX_COVER_U, FX_DUST, FX_TILT, FX_SLICES, FX_REVEAL, FX_COUNT };
static_assert(FX_COUNT == WALL_FX_COUNT);
cairo_surface_t *anim_from, *anim_to;  // old and new picture at screen size, only while a transition runs
Buf anim_buf[3];
std::vector<int> dissolve_rank;  // dissolve: the order cells appear in, new per transition
int anim_fx = -1;
int64_t anim_t0, anim_next;  // start; the next frame when no frame callback comes first
bool anim_cb;                // the compositor wants the next frame
std::mt19937 anim_rng(std::random_device{}());

bool animating() { return anim_to != nullptr; }

int64_t now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int anim_timeout() {  // poll timeout: the next transition frame, or none
    return animating() ? int(std::clamp<int64_t>(anim_next - now_ms(), 0, cfg.anim_fallback_ms)) : -1;
}

double ease(double t) { return t < 0.5 ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3) / 2; }  // in-out cubic

// Random transition from the user's pool, not the same as last time when there is a choice; -1 = none (instant).
int next_fx(int last) {
    std::vector<int> pool;
    for (int i = 0; i < FX_COUNT; i++) if (wall_fx_on(wall_transitions[i]) && (i != last || pool.empty())) pool.push_back(i);
    std::erase_if(pool, [&](int i) { return i == last && pool.size() > 1; });
    return pool.empty() ? -1 : pool[anim_rng() % pool.size()];
}

uint32_t mix(uint32_t a, uint32_t b, int t) {  // a over b at t / 256, opaque pixels
    uint32_t rb = ((a & 0xff00ff) * t + (b & 0xff00ff) * (256 - t)) >> 8 & 0xff00ff;
    uint32_t g = ((a & 0x00ff00) * t + (b & 0x00ff00) * (256 - t)) >> 8 & 0x00ff00;
    return 0xff000000 | rb | g;
}

uint32_t hash32(uint32_t x) {  // a block's own random numbers, the same every frame
    x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16;
    return x;
}

// dust: every block of the old picture starts in a left-to-right sweep (a little random), then rises, drifts right
// and fades over the new picture already painted underneath.
void dust(cairo_t* cr, double e) {
    cairo_surface_t* dst = cairo_get_target(cr);
    cairo_surface_flush(dst);
    cairo_surface_flush(anim_from);
    uint32_t* d = (uint32_t*)cairo_image_surface_get_data(dst);
    const uint32_t* s = (const uint32_t*)cairo_image_surface_get_data(anim_from);
    int ds = cairo_image_surface_get_stride(dst) / 4, ss = cairo_image_surface_get_stride(anim_from) / 4, b = cfg.dust_block;
    int dw = cairo_image_surface_get_width(dst), dh = cairo_image_surface_get_height(dst);
    for (int by = 0; by < H; by += b)
        for (int bx = 0; bx < W; bx += b) {
            uint32_t h = hash32(uint32_t(by / b) * 65537u + uint32_t(bx / b));
            double r1 = (h & 1023) / 1023.0, r2 = (h >> 10 & 1023) / 1023.0, r3 = (h >> 20 & 1023) / 1023.0;
            double start = (double(bx) / W) * cfg.dust_sweep + r1 * cfg.dust_jitter;
            double p = std::clamp((e - start) / cfg.dust_life, 0.0, 1.0);
            if (p >= 1) continue;  // gone
            int ox = int(p * p * W * cfg.dust_drift * (0.5 + r2)), oy = -int(p * p * H * cfg.dust_rise * (0.5 + r3));
            int a = int((1 - p) * 256);
            for (int y = by; y < std::min(by + b, H); y++) {
                int ty = y + oy;
                if (ty < 0 || ty >= dh) continue;
                for (int x = bx; x < std::min(bx + b, W); x++) {
                    int tx = x + ox;
                    if (tx < dw) d[size_t(ty) * ds + tx] = a >= 256 ? s[size_t(y) * ss + x] : mix(s[size_t(y) * ss + x], d[size_t(ty) * ds + tx], a);
                }
            }
        }
    cairo_surface_mark_dirty(dst);
}

// tilt: the old picture turns away round its left edge, in perspective, darkening and fading over the new one.
void tilt(cairo_t* cr, double e) {
    cairo_surface_t* dst = cairo_get_target(cr);
    cairo_surface_flush(dst);
    cairo_surface_flush(anim_from);
    uint32_t* d = (uint32_t*)cairo_image_surface_get_data(dst);
    const uint32_t* s = (const uint32_t*)cairo_image_surface_get_data(anim_from);
    int ds = cairo_image_surface_get_stride(dst) / 4, ss = cairo_image_surface_get_stride(anim_from) / 4;
    double th = e * M_PI / 2, f = cfg.tilt_focal * W, cs = std::cos(th), sn = std::sin(th);
    int fade = int((1 - e) * 256), shade = int((1 - cfg.tilt_shade * sn) * 256);
    int last = -1;
    for (int x = 0; x < W; x++) {  // source column x lands at X, its height scaled by k
        double k = f / (f + x * sn);
        int X = int(x * cs * k);
        if (X == last || X >= W) continue;  // columns squeezed together: the first one shows
        last = X;
        int hh = int(H * k), y0 = (H - hh) / 2;
        for (int y = std::max(0, y0); y < std::min(H, y0 + hh); y++) {
            uint32_t px = s[size_t((y - y0) * H / std::max(1, hh)) * ss + x];
            px = mix(px, 0xff000000, shade);
            d[size_t(y) * ds + X] = mix(px, d[size_t(y) * ds + X], fade);
        }
    }
    cairo_surface_mark_dirty(dst);
}

std::string depth_file(const std::string& still);
bool on_path(const std::string& name);
void reveal_lut(const uint32_t hist[256], uint8_t lut[256]);
std::vector<uint8_t> reveal_rank;  // per screen pixel: 0 nearest .. 255 farthest (equalized), while a reveal runs
double anim_raw;                   // the transition's progress before easing (the reveal times its own beats)

// Depth map (bright = near) to per-pixel ranks over the screen, equalized so the same share comes in each beat.
bool reveal_prepare(const std::string& still) {
    reveal_rank.clear();
    cairo_surface_t* d = load_image(depth_file(still));
    if (!d) return false;
    cairo_surface_flush(d);
    int dw = cairo_image_surface_get_width(d), dh = cairo_image_surface_get_height(d), ds = cairo_image_surface_get_stride(d);
    const unsigned char* p = cairo_image_surface_get_data(d);
    std::vector<uint8_t> val(size_t(W) * H);
    uint32_t hist[256] = {};
    double k = std::max(double(W) / dw, double(H) / dh);
    auto at = [&](int sx, int sy) { return double(p[size_t(std::clamp(sy, 0, dh - 1)) * ds + size_t(std::clamp(sx, 0, dw - 1)) * 4]); };  // grey: any channel
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {  // cover-fit like the wallpaper: the map's middle, scaled smoothly (no stair-step edges)
            double fx = (x + 0.5 - (W - dw * k) / 2) / k - 0.5, fy = (y + 0.5 - (H - dh * k) / 2) / k - 0.5;
            int sx = int(std::floor(fx)), sy = int(std::floor(fy));
            double ax = fx - sx, ay = fy - sy;
            double top = at(sx, sy) * (1 - ax) + at(sx + 1, sy) * ax, bot = at(sx, sy + 1) * (1 - ax) + at(sx + 1, sy + 1) * ax;
            uint8_t v = uint8_t(std::lround(top * (1 - ay) + bot * ay));
            val[size_t(y) * W + x] = v;
            hist[v]++;
        }
    cairo_surface_destroy(d);
    uint8_t lut[256];
    reveal_lut(hist, lut);
    reveal_rank.resize(val.size());
    for (size_t i = 0; i < val.size(); i++) reveal_rank[i] = lut[val[i]];
    return true;
}

// rank of each depth value: how much of the picture is nearer (0 = the nearest, 255 = the farthest)
void reveal_lut(const uint32_t hist[256], uint8_t lut[256]) {
    uint64_t total = 0, nearer = 0;
    for (int v = 0; v < 256; v++) total += hist[v];
    for (int v = 255; v >= 0; v--) {
        lut[v] = uint8_t(total ? nearer * 255 / total : 0);
        nearer += hist[v];
    }
}

// The reveal's look at t (0..1, not eased): per rank, how much of the new picture shows and how bright its edge is.
void reveal_tables(double t, int alpha[256], int glow[256]) {
    auto smooth = [](double x) { x = std::clamp(x, 0.0, 1.0); return x * x * (3 - 2 * x); };
    double s1 = smooth(t / cfg.reveal_beat), s2 = smooth((t - cfg.reveal_scene_from) / (1 - cfg.reveal_scene_from));
    double front = cfg.reveal_subject * s1 + (1 - cfg.reveal_subject) * s2, w = cfg.reveal_soft;
    front = front * (1 + 2 * w) - w;  // starts before the nearest, ends after the farthest: all hidden at 0, all shown at 1
    for (int r = 0; r < 256; r++) {
        double x = r / 255.0, a = smooth((front - x) / w + 0.5);
        alpha[r] = int(a * 256);
        glow[r] = int(std::max(0.0, 1 - std::fabs(x - front) / w) * cfg.reveal_glow * (1 - s2 * 0.6) * 256);
    }
}

void reveal(cairo_t* cr, double t) {  // old picture dimmed under; the new one where its rank is in, with a light edge
    cairo_surface_t* dst = cairo_get_target(cr);
    cairo_surface_flush(dst);
    cairo_surface_flush(anim_from);
    cairo_surface_flush(anim_to);
    uint32_t* d = (uint32_t*)cairo_image_surface_get_data(dst);
    const uint32_t* a = (const uint32_t*)cairo_image_surface_get_data(anim_from);
    const uint32_t* b = (const uint32_t*)cairo_image_surface_get_data(anim_to);
    int ds = cairo_image_surface_get_stride(dst) / 4, as = cairo_image_surface_get_stride(anim_from) / 4, bs = cairo_image_surface_get_stride(anim_to) / 4;
    int alpha[256], glow[256];
    reveal_tables(t, alpha, glow);
    int dim = int((1 - cfg.reveal_dim * std::clamp(t / cfg.reveal_beat, 0.0, 1.0)) * 256);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int r = reveal_rank[size_t(y) * W + x];
            uint32_t old = mix(a[size_t(y) * as + x], 0xff000000, dim), nw = b[size_t(y) * bs + x];
            if (glow[r]) nw = mix(0xffffffff, nw, glow[r]);
            d[size_t(y) * ds + x] = alpha[r] >= 256 ? nw : alpha[r] <= 0 ? old : mix(nw, old, alpha[r]);
        }
    cairo_surface_mark_dirty(dst);
}

// The transition at progress e (0 = old picture, 1 = new one).
void compose(cairo_t* cr, int fx, double e) {
    auto paint = [cr](cairo_surface_t* img, double x, double y, double alpha) {
        cairo_set_source_surface(cr, img, x, y);
        if (alpha >= 1) cairo_paint(cr);
        else cairo_paint_with_alpha(cr, alpha);
    };
    switch (fx) {
    case FX_SLIDE_L: paint(anim_from, -e * W, 0, 1); paint(anim_to, (1 - e) * W, 0, 1); break;  // new one enters from the right
    case FX_SLIDE_R: paint(anim_from, e * W, 0, 1); paint(anim_to, -(1 - e) * W, 0, 1); break;
    case FX_SLIDE_U: paint(anim_from, 0, -e * H, 1); paint(anim_to, 0, (1 - e) * H, 1); break;
    case FX_SLIDE_D: paint(anim_from, 0, e * H, 1); paint(anim_to, 0, -(1 - e) * H, 1); break;
    case FX_ZOOM: {
        paint(anim_from, 0, 0, 1);
        double z = 1 + cfg.zoom_from * (1 - e);
        cairo_save(cr);
        cairo_translate(cr, W / 2.0, H / 2.0);
        cairo_scale(cr, z, z);
        cairo_translate(cr, -W / 2.0, -H / 2.0);
        paint(anim_to, 0, 0, e);
        cairo_restore(cr);
        break;
    }
    case FX_ZOOM_OUT: {  // the old picture grows and fades away over the new one
        paint(anim_to, 0, 0, 1);
        double z = 1 + 2 * cfg.zoom_from * e;
        cairo_save(cr);
        cairo_translate(cr, W / 2.0, H / 2.0);
        cairo_scale(cr, z, z);
        cairo_translate(cr, -W / 2.0, -H / 2.0);
        paint(anim_from, 0, 0, 1 - e);
        cairo_restore(cr);
        break;
    }
    case FX_COVER_L: paint(anim_from, 0, 0, 1); paint(anim_to, (1 - e) * W, 0, 1); break;  // slides in over the old one
    case FX_DUST: paint(anim_to, 0, 0, 1); dust(cr, e); break;
    case FX_REVEAL:
        if (reveal_rank.size() == size_t(W) * H) reveal(cr, anim_raw);
        else { paint(anim_from, 0, 0, 1); paint(anim_to, 0, 0, e); }  // no depth ranks: a fade
        break;
    case FX_TILT: paint(anim_to, 0, 0, 1); tilt(cr, e); break;
    case FX_SLICES: {
        paint(anim_from, 0, 0, 1);
        double sw = double(W) / cfg.slices, lean = cfg.slice_slant * H, span = 1 - (cfg.slices - 1) * cfg.slice_stagger;
        for (int i = 0; i < cfg.slices; i++) {
            double p = std::clamp((e - i * cfg.slice_stagger) / span, 0.0, 1.0);
            if (p <= 0) continue;
            double q = 1 - std::pow(1 - p, 3), x0 = i * sw - lean / 2, x1 = x0 + sw + 1;  // a parallelogram, a pixel of overlap
            cairo_move_to(cr, x0 + lean, 0);
            cairo_line_to(cr, x1 + lean, 0);
            cairo_line_to(cr, x1, H);
            cairo_line_to(cr, x0, H);
            cairo_close_path(cr);
            cairo_clip(cr);
            paint(anim_to, (1 - q) * W * 0.5, 0, std::min(1.0, p * 2));
            cairo_reset_clip(cr);
        }
        break;
    }
    case FX_COVER_U: paint(anim_from, 0, 0, 1); paint(anim_to, 0, (1 - e) * H, 1); break;
    default: {  // the rest reveal the new picture through a growing shape
        paint(anim_from, 0, 0, 1);
        double cx = W / 2.0, cy = H / 2.0;
        if (fx == FX_BLINDS || fx == FX_BLINDS_H) {
            bool v = fx == FX_BLINDS;
            double sw = (v ? W : H) / double(cfg.blinds);
            for (int i = 0; i < cfg.blinds; i++) v ? cairo_rectangle(cr, i * sw, 0, sw * e, H) : cairo_rectangle(cr, 0, i * sw, W, sw * e);
        } else if (fx == FX_WIPE_R) cairo_rectangle(cr, 0, 0, W * e, H);
        else if (fx == FX_WIPE_D) cairo_rectangle(cr, 0, 0, W, H * e);
        else if (fx == FX_DOORS) cairo_rectangle(cr, cx - W * e / 2, 0, W * e, H);
        else if (fx == FX_DIAMOND) {
            double r = e * (W + H) / 2.0;
            cairo_move_to(cr, cx, cy - r);
            cairo_line_to(cr, cx + r, cy);
            cairo_line_to(cr, cx, cy + r);
            cairo_line_to(cr, cx - r, cy);
            cairo_close_path(cr);
        } else if (fx == FX_CLOCK) {
            cairo_move_to(cr, cx, cy);
            cairo_arc(cr, cx, cy, std::hypot(W, H), -M_PI / 2, -M_PI / 2 + e * 2 * M_PI);
            cairo_close_path(cr);
        } else if (fx == FX_CHECKER) {
            double cs = double(W) / cfg.checker, half = cs * e / 2;
            for (double y = 0; y < H; y += cs)
                for (double x = 0; x < W; x += cs) cairo_rectangle(cr, x + cs / 2 - half, y + cs / 2 - half, 2 * half, 2 * half);
        } else if (fx == FX_DISSOLVE) {
            double cw = double(W) / cfg.dissolve_cols, ch = double(H) / cfg.dissolve_rows;
            int shown = int(e * dissolve_rank.size());
            for (size_t i = 0; i < dissolve_rank.size(); i++)
                if (dissolve_rank[i] < shown) cairo_rectangle(cr, (i % cfg.dissolve_cols) * cw, (i / cfg.dissolve_cols) * ch, cw + 1, ch + 1);
        } else {  // circle
            cairo_arc(cr, cx, cy, e * std::hypot(W, H) / 2, 0, 2 * M_PI);
        }
        cairo_clip(cr);
        paint(anim_to, 0, 0, 1);
        cairo_reset_clip(cr);
        break;
    }
    case FX_FADE: paint(anim_from, 0, 0, 1); paint(anim_to, 0, 0, e); break;
    }
}

// One wallpaper surface per screen. The picture is drawn once at the biggest screen's size (W x H); a screen of
// another size shows it through a viewport, cropped to its shape and scaled (cover).
struct Screen {
    OutputInfo info;
    wl_surface* surf = nullptr;
    zwlr_layer_surface_v1* ls = nullptr;
    Scale scale;  // the screen's scale and the viewport (hidpi.hpp)
    int w = 0, h = 0;
    bool configured = false, late = false;  // late: plugged in after start
    Buf frames[2];                          // its copies of transition frames; the still is shared by every screen
};
std::list<Screen> screens;  // a list: the listeners keep pointers into it
bool daemon_up;             // the surfaces are made: a screen plugged in now gets one at once

// The part of a bw x bh picture a w x h screen shows: the biggest centred piece of the screen's shape.
std::array<double, 4> cover_crop(int bw, int bh, int w, int h) {
    if (double(bw) * h > double(bh) * w) { double cw = double(bh) * w / h; return {(bw - cw) / 2, 0, cw, double(bh)}; }
    double ch = double(bw) * h / w;
    return {0, (bh - ch) / 2, double(bw), ch};
}

void show_on(Screen& s, Buf& b, bool want_frame) {
    if (!s.configured || !b.b) return;
    wl_region* r = wl_compositor_create_region(comp);
    wl_region_add(r, 0, 0, s.w, s.h);
    wl_surface_set_opaque_region(s.surf, r);
    wl_region_destroy(r);
    if (s.scale.vp) {  // shortcut: without wp_viewporter a smaller screen shows the picture's top-left part
        auto [x, y, cw, ch] = cover_crop(b.w, b.h, s.w, s.h);
        wp_viewport_set_source(s.scale.vp, wl_fixed_from_double(x), wl_fixed_from_double(y), wl_fixed_from_double(cw), wl_fixed_from_double(ch));
        wp_viewport_set_destination(s.scale.vp, s.w, s.h);
    }
    if (want_frame) {  // next transition frame at the display's refresh rate
        // only while it runs: a hidden wallpaper's callbacks come late, and one after the end would start it again
        static const wl_callback_listener frame_lis = {.done = [](void*, wl_callback* cb, uint32_t) { wl_callback_destroy(cb); anim_cb = animating(); dirty = dirty || anim_cb; }};
        wl_callback_add_listener(wl_surface_frame(s.surf), &frame_lis, nullptr);
    }
    wl_surface_attach(s.surf, b.b, 0, 0);
    wl_surface_damage_buffer(s.surf, 0, 0, b.w, b.h);
    wl_surface_commit(s.surf);
    b.busy = true;
}

// b on every screen. A transition frame goes to the first as is and to the others as copies, so each buffer comes
// back in order; the still (want_frame false) is one buffer shown everywhere, never drawn into again.
void commit_buf(Buf& b, bool want_frame) {
    bool first = true;
    for (auto& s : screens) {
        if (!s.configured) continue;
        Buf* use = &b;
        if (want_frame && !first) {
            use = get_buf(shm, s.frames, b.w, b.h);
            if (!use) continue;  // both copies still on screen: this screen skips a frame
            memcpy(use->data, b.data, b.size);
        }
        show_on(s, *use, want_frame && first);
        first = false;
    }
}

void keep_as_wall(Buf& b) {  // b becomes the shown wallpaper buffer
    buf_free(wall);
    wall = b;
    b = Buf{};
    wl_buffer_set_user_data(wall.b, &wall);  // keep the release listener pointing at the live Buf
}

bool live_pending;  // a new choice: its video (if any) starts after the transition
void sync_live();
void anim_end() {  // gives back what the transition held
    for (auto& ab : anim_buf) buf_free(ab);
    for (auto& sc : screens) for (auto& f : sc.frames) buf_free(f);
    if (anim_from) cairo_surface_destroy(anim_from);
    if (anim_to) cairo_surface_destroy(anim_to);
    anim_from = anim_to = nullptr;
    reveal_rank = {};
    malloc_trim(0);
}

void anim_step() {
    int64_t now = now_ms();
    if (now < anim_next && !anim_cb) return;  // no frame callback yet: anim_timeout() brings us back
    double t = std::clamp((now - anim_t0) / double(anim_fx == FX_REVEAL ? cfg.reveal_ms : theme.wall_fx_ms), 0.0, 1.0);
    anim_raw = t;
    Buf* b = nullptr;
    for (auto& ab : anim_buf) {
        if (!ab.b && !buf_alloc(shm, ab, W, H)) continue;
        if (!ab.busy) { b = &ab; break; }
    }
    anim_waiting = !b;
    if (!b) return;  // both on screen: the release brings us back
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, W, H, W * 4);
    cairo_t* cr = cairo_create(cs);
    anim_cb = false;
    compose(cr, anim_fx, ease(t));
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    commit_buf(*b, t < 1);
    anim_next = now + cfg.anim_fallback_ms;
    if (t < 1) return;
    keep_as_wall(*b);  // done: one buffer stays, the rest goes
    anim_end();
    if (live_pending) { live_pending = false; sync_live(); }  // the video starts once the change is done
}

std::string cache_path(const std::string& img, int w, int h) {
    std::error_code ec;
    auto t = fs::last_write_time(img, ec).time_since_epoch().count();
    std::string key = img + "|" + std::to_string(t) + "|" + std::to_string(fs::file_size(img, ec)) + "|" + std::to_string(w) + "x" + std::to_string(h);
    return cache_home() + "/" + cfg.screen_cache + "/" + std::to_string(std::hash<std::string>{}(key)) + ".jpg";
}

bool save_jpeg(cairo_surface_t* s, const std::string& path) {
    cairo_surface_flush(s);
    tjhandle tj = tj3Init(TJINIT_COMPRESS);
    if (!tj) return false;
    tj3Set(tj, TJPARAM_QUALITY, cfg.cache_quality);
    tj3Set(tj, TJPARAM_SUBSAMP, TJSAMP_420);
    unsigned char* out = nullptr;
    size_t n = 0;
    bool ok = tj3Compress8(tj, cairo_image_surface_get_data(s), cairo_image_surface_get_width(s), cairo_image_surface_get_stride(s),
                           cairo_image_surface_get_height(s), TJPF_BGRA, &out, &n) == 0;
    if (ok) {
        std::error_code ec;
        fs::create_directories(fs::path(path).parent_path(), ec);
        std::string tmp = path + "." + std::to_string(getpid()) + ".tmp";  // the cache process may write the same entry
        std::ofstream(tmp, std::ios::binary).write((const char*)out, n);
        ok = rename(tmp.c_str(), path.c_str()) == 0;
    }
    tj3Free(out);
    tj3Destroy(tj);
    return ok;
}

// The picture at screen size: from the cache when there, else decoded (and cached for next time).
cairo_surface_t* decode_cover(const std::string& img, int w, int h, bool write_cache) {
    std::string c = cache_path(img, w, h);
    cairo_surface_t* s = fs::exists(c) ? load_image(c, w) : nullptr;
    if (s && cairo_image_surface_get_width(s) == w && cairo_image_surface_get_height(s) == h) return s;
    if (s) cairo_surface_destroy(s);
    s = load_image(img, w);
    if (s) s = to_cover(s, w, h);
    if (s && write_cache) save_jpeg(s, c);
    return s;
}

// `nwall cache W H`: fill the cache for every wallpaper, one at a time at the lowest priority. A separate process,
// so every byte the decodes used goes back to the system when it exits.
// shortcut: entries of deleted wallpapers stay in the cache dir, prune if it ever matters.
int cache_main(int w, int h) {
    pid_t holder;
    if (take_lock("nwall-cache.lock", &holder) == -1) return 0;  // another one is at it
    setpriority(PRIO_PROCESS, 0, 19);
    for (auto& img : list_images())
        if (!fs::exists(cache_path(img, w, h)))
            if (cairo_surface_t* s = decode_cover(img, w, h, true)) cairo_surface_destroy(s);
    // depth maps for the reveal: stills, and videos' posters; only with ndepth and its model (optional, ~1 s each)
    if (!on_path(cfg.depth_cmd) || !fs::exists(data_home() + "/" + cfg.depth_model)) return 0;
    std::vector<std::string> stills = list_images();
    for (auto& v : list_videos()) if (std::string pp = poster_path(v); fs::exists(pp)) stills.push_back(pp);
    std::string todo;
    for (auto& s : stills) if (!fs::exists(depth_file(s))) todo += s + "\t" + depth_file(s) + "\n";
    if (todo.empty()) return 0;
    if (FILE* p = popen((cfg.depth_cmd + " --batch > /dev/null").c_str(), "w")) {  // inherits our lowest priority
        fwrite(todo.data(), 1, todo.size(), p);
        pclose(p);
    }
    return 0;
}

extern const char* self_path;
void warm_cache(int w, int h) {
    std::string ws = std::to_string(w), hs = std::to_string(h);
    char* argv[] = {const_cast<char*>(self_path), const_cast<char*>("cache"), ws.data(), hs.data(), nullptr};
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&a, &none);  // not the daemon's blocked signals
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK);
    pid_t pid;
    if (posix_spawn(&pid, self_path, nullptr, &a, argv, environ) != 0) perror("nwall: cache");
    posix_spawnattr_destroy(&a);
}

bool walled = true;  // false while battery saver max shows no wallpaper (plain background colour)

void draw_wallpaper() {
    dirty = false;
    if (anim_to) { anim_step(); return; }
    cairo_surface_t* img = walled ? decode_cover(wall_path, W, H, true) : nullptr;
    static bool warmed;
    if (!warmed && W > 0) { warmed = true; warm_cache(W, H); }
    load_theme();  // the switch may have changed since we started
    if (img && theme.accent_auto) {
        uint32_t a = vivid_accent(img, theme.mode == "light");
        if (a && a != pal.accent) { pal.accent = a; save_theme(); }  // every program follows theme.conf live
    }
    int fx = img && wall.b && wall.w == W && wall.h == H ? next_fx(anim_fx) : -1;
    std::string hint_file = runtime_dir() + "/" + cfg.fx_hint, hint = read_line_of(hint_file);  // the picker's wish
    if (!hint.empty()) unlink(hint_file.c_str());
    if (fx >= 0 && hint == wall_transitions[FX_REVEAL]) fx = FX_REVEAL;
    for (int tries = 0; fx == FX_REVEAL && !reveal_prepare(wall_path) && tries < 8; tries++) fx = next_fx(FX_REVEAL);  // no depth map yet
    if (fx == FX_REVEAL && reveal_rank.empty()) fx = FX_FADE;
    if (fx >= 0) {  // a picture is showing and a transition is allowed: animate to the new one
        anim_from = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
        cairo_surface_flush(anim_from);
        memcpy(cairo_image_surface_get_data(anim_from), wall.data, wall.size);
        cairo_surface_mark_dirty(anim_from);
        anim_to = img;
        anim_fx = fx;
        if (anim_fx == FX_DISSOLVE) {
            dissolve_rank.resize(size_t(cfg.dissolve_cols) * cfg.dissolve_rows);
            for (size_t i = 0; i < dissolve_rank.size(); i++) dissolve_rank[i] = int(i);
            std::shuffle(dissolve_rank.begin(), dissolve_rank.end(), anim_rng);
        }
        anim_t0 = anim_next = now_ms();
        anim_step();
        return;
    }
    Buf next;  // first picture (or new screen size): no transition
    if (!buf_alloc(shm, next, W, H)) { if (img) cairo_surface_destroy(img); return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)next.data, CAIRO_FORMAT_ARGB32, W, H, W * 4);
    cairo_t* cr = cairo_create(cs);
    if (img) cairo_set_source_surface(cr, img, 0, 0);
    else rgb(cr, walled ? pal.surface : pal.background);  // unreadable file / battery saver: plain background
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    if (img) cairo_surface_destroy(img);
    malloc_trim(0);  // give the decode buffers back to the system
    commit_buf(next, false);
    keep_as_wall(next);
    if (live_pending) { live_pending = false; sync_live(); }
}

void load_choice() {
    wall_path = read_current();
    if (!wall_path.empty() && fs::is_regular_file(wall_path)) return;
    auto imgs = list_images();  // first run or file deleted: pick one at random
    if (imgs.empty()) { wall_path.clear(); return; }
    std::mt19937 rng(std::random_device{}());
    wall_path = imgs[rng() % imgs.size()];
    write_current(wall_path);
}

// Slideshow (theme wallpaper.slideshow): a new still every N minutes, all of them in a shuffled round before any repeats.
// It rests while a live or interactive wallpaper is chosen, and picks up again when a still is.
int slide_fd = -1, slide_armed = -1;
std::vector<std::string> slide_deck;  // stills left in this round

void arm_slideshow() {
    if (theme.slideshow_min == slide_armed) return;  // unchanged: keep the running countdown
    slide_armed = theme.slideshow_min;
    itimerspec t{};
    if (slide_armed > 0) t.it_value = t.it_interval = {slide_armed * 60L, 0};
    timerfd_settime(slide_fd, 0, &t, nullptr);
}

void slideshow_next() {
    if (!read_live().empty() || !walled) return;
    for (int tries = 0; tries < 2; tries++) {
        if (slide_deck.empty()) {
            slide_deck = list_images();
            std::shuffle(slide_deck.begin(), slide_deck.end(), anim_rng);
        }
        while (!slide_deck.empty()) {
            std::string next = slide_deck.back();
            slide_deck.pop_back();
            if (next == wall_path) continue;
            set_wallpaper(next, self_path);  // we hold the lock, so this signals ourselves: the usual SIGUSR1 redraw
            return;
        }
    }
}

// nlive plays the video above our still; it dies with us (PR_SET_PDEATHSIG).
pid_t live_pid;
std::string live_playing, live_image;  // the picture under a rain / petals scene when it started

void sync_live() {
    load_theme();
    bool saver = saver_does("wallpaper") || saver_does("nowall");  // battery saver: the still (or nothing) instead
    std::string want = theme.live_enabled && !saver ? read_live() : "";
    if (!want.empty() && !is_scene(want) && !fs::is_regular_file(want)) want.clear();
    std::string image = is_scene(want) && scene_uses_image(scene_kind(want)) ? scene_image_path() : "";
    if (live_pid > 0 && (want != live_playing || image != live_image || kill(live_pid, 0) != 0)) { kill(live_pid, SIGTERM); live_pid = 0; }
    if (want.empty() || live_pid > 0) return;
    char* argv[] = {cfg.player.data(), want.data(), nullptr};
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&a, &none);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK);
    if (posix_spawnp(&live_pid, cfg.player.c_str(), nullptr, &a, argv, environ) != 0) { perror("nwall: nlive"); live_pid = 0; }
    else { live_playing = want; live_image = image; }
    posix_spawnattr_destroy(&a);
}

// The picture's size follows the biggest screen; a change redraws it (no transition: the old frame has the old size).
void fit_render() {
    int w = 0, h = 0;
    for (auto& sc : screens)  // in pixels: a scaled screen gets the picture at its full sharpness
        if (int pw = sc.scale.px(sc.w), ph = sc.scale.px(sc.h); sc.configured && pw * ph > w * h) { w = pw; h = ph; }
    if (w != W || h != H) {
        if (animating()) anim_end();  // its frames have the old size
        W = w; H = h; dirty = true;
    }
    configured = W > 0;
}

void restart_live() {  // its surfaces stack in creation order: after a new wallpaper surface, the video's come again
    if (live_pid > 0) { kill(live_pid, SIGTERM); live_pid = 0; }
    sync_live();
}

const zwlr_layer_surface_v1_listener screen_lis = {
    .configure = [](void* d, zwlr_layer_surface_v1* l, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(l, serial);
        auto* sc = static_cast<Screen*>(d);
        bool fresh = !sc->configured;
        sc->w = w; sc->h = h; sc->configured = true;
        fit_render();
        if (!dirty && !animating()) show_on(*sc, wall, false);  // same picture size: the still as it is
        if (fresh && sc->late) restart_live();
    },
    .closed = [](void* d, zwlr_layer_surface_v1*) {  // its screen is going: only this surface ends
        auto* sc = static_cast<Screen*>(d);
        scale_detach(sc->scale);
        zwlr_layer_surface_v1_destroy(sc->ls);
        wl_surface_destroy(sc->surf);
        for (auto& f : sc->frames) buf_free(f);
        sc->ls = nullptr; sc->surf = nullptr;
        sc->configured = false;
        fit_render();
    },
};

void screen_surface(Screen& sc) {
    sc.surf = wl_compositor_create_surface(comp);
    sc.ls = zwlr_layer_shell_v1_get_layer_surface(lsh, sc.surf, sc.info.out, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "nwall");
    zwlr_layer_surface_v1_set_anchor(sc.ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(sc.ls, -1);  // reach under the bar too
    zwlr_layer_surface_v1_add_listener(sc.ls, &screen_lis, &sc);
    scale_attach(sc.scale, sc.surf, [](Scale&) { fit_render(); dirty = true; });
    wl_surface_commit(sc.surf);
}

void screen_added(wl_registry* r, uint32_t id, uint32_t ver) {
    Screen& sc = screens.emplace_back();
    bind_output(sc.info, r, id, ver);
    if (daemon_up) { sc.late = true; screen_surface(sc); }
}

void screen_removed(uint32_t id) {
    for (auto it = screens.begin(); it != screens.end(); ++it) {
        if (it->info.id != id) continue;
        if (it->surf) screen_lis.closed(&*it, it->ls);
        release_output(it->info);
        screens.erase(it);
        return;
    }
}

int daemon_main() {
    pid_t holder = 0;
    if (take_lock("nwall.lock", &holder) == -1) return 0;  // already drawing
    sigset_t ss;
    sigemptyset(&ss);
    for (int s : {SIGUSR1, SIGUSR2, SIGTERM, SIGINT, SIGHUP}) sigaddset(&ss, s);  // USR1: new wallpaper, USR2: live settings, picker open
    sigprocmask(SIG_BLOCK, &ss, nullptr);
    int sfd = signalfd(-1, &ss, SFD_CLOEXEC);
    signal(SIGCHLD, SIG_IGN);  // reap the cache process
    if (!connect_wayland()) return 1;
    load_choice();

    for (auto& sc : screens) screen_surface(sc);
    daemon_up = true;
    wl_display_roundtrip(dpy);  // our surfaces first, so nlive's stack above them
    sync_live();
    slide_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    arm_slideshow();
    walled = !saver_does("nowall");

    // shortcut: scale 1 (HiDPI screens get the picture at their logical size)
    run_loop({&sfd, &slide_fd}, draw_wallpaper, [&](size_t i) {
        if (i == 1) {
            uint64_t n;
            if (read(slide_fd, &n, sizeof n) == sizeof n) slideshow_next();
            return;
        }
        signalfd_siginfo si;
        if (read(sfd, &si, sizeof si) != sizeof si) return;
        if (si.ssi_signo == SIGUSR1) {  // a new choice: the old video stops now, the new one starts after the transition
            load_choice();
            dirty = true;
            if (live_pid > 0) { kill(live_pid, SIGTERM); live_pid = 0; }
            live_pending = true;
        }
        else if (si.ssi_signo == SIGUSR2) {  // live settings, battery saver, picker open (new files get their screen-size copy)
            sync_live();
            arm_slideshow();
            if (walled == saver_does("nowall")) { walled = !walled; dirty = true; }
            if (W > 0) warm_cache(W, H);
        }
        else running = false;
    });
    if (live_pid > 0) kill(live_pid, SIGTERM);
    return 0;
}

// ── picker ───────────────────────────────────────────────────────────────────
std::vector<std::string> imgs, lists[3];  // imgs: the open tab's list (0 static, 1 live, 2 interactive)
std::map<std::string, cairo_surface_t*> thumbs;  // by item, kept across tabs; nullptr = unreadable
int sel, scroll, grid_y0, tab;
int style;  // 0 grid, 1 strip, 2 fan (theme wallpaper.picker); the lock picker is always the grid
double pos, pos_from;  // strip / fan: where they show the choice (glides to sel)
int64_t now_ms();
void move_sel(int d);
double shown_pos();
bool gliding();
void open_tab(int t);
double tab_x[4], tab_y0;  // tab edges in the header, for clicks
double slide_x[6], slide_y0 = -1;  // slideshow choices in the footer (Static tab), for clicks
bool lock_pick;           // `nwall pick lock` / `nwall pick scene`: still images only, the choice goes to theme.conf
bool scene_pick;          // `nwall pick scene`: to scene.image instead of lock.wallpaper
int ntabs = 3;
std::string current, current_live;

std::string display_name(const std::string& p) {
    for (size_t i = 0; i < scene_names.size() && i < txt.scene_titles.size(); i++) if (p == scene_prefix + scene_names[i]) return txt.scene_titles[i];
    return fs::path(p).filename().string();
}

const char* self_path;

std::string thumb_file(const std::string& p) {
    std::string k = is_scene(p) ? poster_path(p) : p;  // a scene's look is in its poster's name
    std::error_code ec;
    auto t = fs::last_write_time(k, ec).time_since_epoch().count();
    return cache_home() + "/" + cfg.thumbs + "/" + std::to_string(std::hash<std::string>{}(k + std::to_string(t))) + ".png";
}

// `nwall thumbs`: makes the thumbnails the picker asks for on stdin (one path a line), newest request first (what is
// on screen now), and answers each path on stdout when its file is ready. A picture takes 0.1-0.25 s, a video's
// poster ~0.3 s: off the picker's thread it stays responsive. It finishes what was asked even if the picker closed.
std::string depth_file(const std::string& still) {  // the depth map of a picture on screen (a video's: its poster's)
    return cache_home() + "/" + cfg.depths + "/" + fs::path(thumb_file(still)).stem().string() + ".png";
}

bool on_path(const std::string& name) {
    const char* p = getenv("PATH");
    std::istringstream dirs(p ? p : "");
    for (std::string d; std::getline(dirs, d, ':');) if (access((d + "/" + name).c_str(), X_OK) == 0) return true;
    return false;
}

std::string mid_file(const std::string& p) {  // same key as the thumbnail, its own folder
    return cache_home() + "/" + cfg.mids + "/" + fs::path(thumb_file(p)).stem().string() + ".jpg";
}

void make_mid(const std::string& p) {
    std::string mf = mid_file(p), src = has_ext(p, cfg.live_exts) || is_scene(p) ? poster_for(p) : p;
    if (fs::exists(mf) || src.empty()) return;
    cairo_surface_t* s = to_cover(load_image(src, cfg.mid_w), cfg.mid_w, cfg.mid_h);
    if (!s) return;
    std::error_code ec;
    fs::create_directories(fs::path(mf).parent_path(), ec);
    save_jpeg(s, mf);  // shortcut: cache never shrinks, ~60 KB per wallpaper
    cairo_surface_destroy(s);
}

void make_thumb(const std::string& p) {
    std::string tf = thumb_file(p), src = has_ext(p, cfg.live_exts) || is_scene(p) ? poster_for(p) : p;
    if (fs::exists(tf) || src.empty()) return;
    cairo_surface_t* s = to_cover(load_image(src, cfg.thumb_w), cfg.thumb_w, cfg.thumb_h);
    if (!s) return;
    std::error_code ec;
    fs::create_directories(fs::path(tf).parent_path(), ec);
    std::string tmp = tf + ".tmp";
    if (cairo_surface_write_to_png(s, tmp.c_str()) == CAIRO_STATUS_SUCCESS) fs::rename(tmp, tf, ec);  // shortcut: cache never shrinks, ~50 KB per wallpaper
    cairo_surface_destroy(s);
}

int thumbs_main() {
    signal(SIGPIPE, SIG_IGN);
    setpriority(PRIO_PROCESS, 0, 10);
    std::vector<std::string> todo;
    std::string buf;
    for (bool open = true;;) {
        pollfd p{0, POLLIN, 0};
        if (open && poll(&p, 1, todo.empty() ? -1 : 0) > 0) {  // take every waiting request before the next thumbnail
            char b[4096];
            ssize_t n = read(0, b, sizeof b);
            if (n <= 0) open = false;
            else buf.append(b, n);
            for (size_t nl; (nl = buf.find('\n')) != std::string::npos; buf.erase(0, nl + 1)) todo.push_back(buf.substr(0, nl));
            continue;
        }
        if (todo.empty()) { if (open) continue; return 0; }
        std::string path = todo.back();  // "m<TAB>file": its mid-size copy; else its thumbnail
        todo.pop_back();
        if (path.rfind("m\t", 0) == 0) make_mid(path.substr(2));
        else make_thumb(path);
        path += "\n";
        (void)!write(1, path.data(), path.size());
    }
}

std::map<std::string, cairo_surface_t*> mids;  // by file: mid-size copies (strip, fan), nullptr = unreadable
unsigned colour_mask;                          // colour dots on (bit per bucket); 0 = every colour
void refilter();
int worker_in = -1, worker_out = -1;  // pipes to and from `nwall thumbs`, started at the first missing thumbnail
std::set<std::string> asked;          // sent to it, no answer yet
std::string worker_buf;

bool previewing;  // --preview: show what is cached, start no worker

void ask_thumb(const std::string& p) {  // a request line: a file (its thumbnail) or "m<TAB>file" (its mid-size copy)
    if (previewing || asked.count(p)) return;
    if (worker_in < 0) {
        int in[2], out[2];
        if (pipe2(in, O_CLOEXEC) < 0) return;
        if (pipe2(out, O_CLOEXEC) < 0) { close(in[0]); close(in[1]); return; }
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, in[0], 0);
        posix_spawn_file_actions_adddup2(&fa, out[1], 1);
        char* argv[] = {const_cast<char*>(self_path), const_cast<char*>("thumbs"), nullptr};
        pid_t pid;
        bool ok = posix_spawn(&pid, self_path, &fa, nullptr, argv, environ) == 0;
        posix_spawn_file_actions_destroy(&fa);
        close(in[0]);
        close(out[1]);
        if (!ok) { close(in[1]); close(out[0]); return; }
        worker_in = in[1];
        worker_out = out[0];
    }
    std::string line = p + "\n";
    if (write(worker_in, line.data(), line.size()) == ssize_t(line.size())) asked.insert(p);
}

void worker_answer() {  // thumbnails that are ready: load them and redraw
    char b[4096];
    ssize_t n = read(worker_out, b, sizeof b);
    if (n <= 0) {  // the worker died: forget what it owed, the next draw asks a new one
        close(worker_out);
        close(worker_in);
        worker_in = worker_out = -1;
        asked.clear();
        worker_buf.clear();
        return;
    }
    worker_buf.append(b, n);
    for (size_t nl; (nl = worker_buf.find('\n')) != std::string::npos; worker_buf.erase(0, nl + 1)) {
        std::string p = worker_buf.substr(0, nl);
        asked.erase(p);
        if (p.rfind("m\t", 0) == 0) mids[p.substr(2)] = load_image(mid_file(p.substr(2)));
        else thumbs[p] = load_image(thumb_file(p));  // nullptr: unreadable, shown as an empty tile
        if (colour_mask && p.rfind("m\t", 0) != 0) refilter();  // its colour is known now
        dirty = true;
    }
}

// The thumbnail when it is ready; nullptr while the worker makes it (an empty tile is drawn meanwhile).
cairo_surface_t* thumb_for(int i) {
    const std::string& p = imgs[i];
    if (auto it = thumbs.find(p); it != thumbs.end()) return it->second;
    if (cairo_surface_t* s = load_image(thumb_file(p))) return thumbs[p] = s;
    ask_thumb(p);
    return nullptr;
}

cairo_surface_t* mid_for(int i) {  // mid-size copy when ready; the thumbnail meanwhile
    const std::string& p = imgs[i];
    if (auto it = mids.find(p); it != mids.end() && it->second) return it->second;
    if (!mids.count(p)) {
        if (cairo_surface_t* s = load_image(mid_file(p))) return mids[p] = s;
        ask_thumb("m\t" + p);
    }
    return thumb_for(i);
}

// Main colour: vivid_accent()'s hue in one of 8 buckets, 8 = no vivid colour (greys). From the thumbnail, cached.
int colour_bucket(uint32_t rgb) {
    if (!rgb) return 8;
    double h, s, v;
    rgb_hsv((rgb >> 16 & 255) / 255.0, (rgb >> 8 & 255) / 255.0, (rgb & 255) / 255.0, h, s, v);
    for (int b = 0; b < 8; b++) if (h < cfg.hue_edges[b]) return b;
    return 0;  // past pink: red again
}

std::map<std::string, int> colour_cache;  // thumbnail name -> bucket
bool colours_read;
int colour_of(const std::string& p) {  // -1: not known yet (its thumbnail is being made)
    std::string key = fs::path(thumb_file(p)).filename();
    std::string file = cache_home() + "/" + cfg.colours;
    if (!colours_read) {
        colours_read = true;
        std::ifstream f(file);
        std::string k;
        for (int b; f >> k >> b;) colour_cache[k] = b;
    }
    if (auto it = colour_cache.find(key); it != colour_cache.end()) return it->second;
    cairo_surface_t* t = thumbs.count(p) ? thumbs[p] : (thumbs[p] = load_image(thumb_file(p)));
    if (!t) { thumbs.erase(p); ask_thumb(p); return -1; }
    int b = colour_bucket(vivid_accent(t, false));
    colour_cache[key] = b;
    std::error_code ec;
    fs::create_directories(fs::path(file).parent_path(), ec);
    std::ofstream(file, std::ios::app) << key << " " << b << "\n";
    return b;
}

int panel_w() { return 2 * cfg.pad + cfg.cols * cfg.thumb_w + (cfg.cols - 1) * cfg.gap; }
int panel_h() { return 2 * cfg.pad + cfg.header_h + cfg.rows * cfg.thumb_h + (cfg.rows - 1) * cfg.gap + cfg.footer_h; }

Buf pbufs[2];

// The picker into cr: its buffer, or a --preview PNG.
void paint_strip(cairo_t* cr, PangoLayout* L);
void paint_fan(cairo_t* cr, PangoLayout* L);
void paint_picker(cairo_t* cr) {
    cairo_scale(cr, S, S);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    if (style) {  // strip / fan: full screen
        PangoLayout* L = pango_cairo_create_layout(cr);
        pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_MIDDLE);
        if (style == 1) paint_strip(cr, L);
        else paint_fan(cr, L);
        g_object_unref(L);
        return;
    }
    double lw = cfg.line_w;
    round_rect(cr, lw / 2, lw / 2, W - lw, H - lw, cfg.radius);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, lw);
    cairo_stroke(cr);

    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_MIDDLE);
    int p = cfg.pad, tw, th;
    set_font(L, cfg.title_pt, true);
    pango_layout_set_text(L, (scene_pick ? txt.scene_title : lock_pick ? txt.lock_title : txt.title).c_str(), -1);
    pango_layout_get_pixel_size(L, &tw, &th);
    rgb(cr, pal.text);
    cairo_move_to(cr, p, p + (cfg.header_h - th) / 2.0);
    pango_cairo_show_layout(cr, L);
    set_font(L, cfg.tab_pt, true);  // Static | Live, right-aligned; the open one filled
    double tws[3];
    tab_x[0] = W - p;
    for (int t = 0; t < ntabs; t++) {
        pango_layout_set_text(L, (txt.tabs[t] + "  " + std::to_string(lists[t].size())).c_str(), -1);
        pango_layout_get_pixel_size(L, &tw, &th);
        tws[t] = tw + 2 * cfg.tab_pad;
        tab_x[0] -= tws[t];
    }
    for (int t = 0; t < ntabs; t++) tab_x[t + 1] = tab_x[t] + tws[t];
    tab_y0 = p + (cfg.header_h - cfg.tab_h) / 2.0;
    for (int t = 0; t < ntabs; t++) {
        if (t == tab) { round_rect(cr, tab_x[t], tab_y0, tws[t], cfg.tab_h, cfg.tab_radius); rgb(cr, pal.accent); cairo_fill(cr); }
        pango_layout_set_text(L, (txt.tabs[t] + "  " + std::to_string(lists[t].size())).c_str(), -1);
        pango_layout_get_pixel_size(L, &tw, &th);
        rgb(cr, t == tab ? pal.surface : pal.muted);
        cairo_move_to(cr, tab_x[t] + cfg.tab_pad, tab_y0 + (cfg.tab_h - th) / 2.0);
        pango_cairo_show_layout(cr, L);
    }

    grid_y0 = p + cfg.header_h;
    if (imgs.empty()) {
        set_font(L, cfg.name_pt);
        pango_layout_set_text(L, (tab == 2 ? txt.empty_scenes : tab ? txt.empty_live : txt.empty).c_str(), -1);
        rgb(cr, pal.muted);
        cairo_move_to(cr, p, grid_y0);
        pango_cairo_show_layout(cr, L);
    }
    for (int r = 0; r < cfg.rows; r++)
        for (int c = 0; c < cfg.cols; c++) {
            int i = (scroll + r) * cfg.cols + c;
            if (i >= int(imgs.size())) break;
            double x = p + c * (cfg.thumb_w + cfg.gap), y = grid_y0 + r * (cfg.thumb_h + cfg.gap);
            cairo_save(cr);
            round_rect(cr, x, y, cfg.thumb_w, cfg.thumb_h, cfg.thumb_radius);
            cairo_clip(cr);
            if (cairo_surface_t* t = thumb_for(i)) { cairo_set_source_surface(cr, t, x, y); cairo_paint(cr); }
            else { rgb(cr, pal.border); cairo_paint(cr); }
            cairo_restore(cr);
            if (tab ? imgs[i] == current_live : current_live.empty() && imgs[i] == current) {  // tabs 1, 2: what nlive plays
                rgb(cr, pal.accent);
                cairo_arc(cr, x + cfg.thumb_w - 2 * cfg.mark, y + 2 * cfg.mark, cfg.mark / 2.0, 0, 2 * M_PI);
                cairo_fill(cr);
            }
            if (i == sel) {
                double s = cfg.sel_w;
                round_rect(cr, x - s / 2, y - s / 2, cfg.thumb_w + s, cfg.thumb_h + s, cfg.thumb_radius + s / 2);
                rgb(cr, pal.text);  // the cursor: neutral; the accent is the open tab
                cairo_set_line_width(cr, s);
                cairo_stroke(cr);
            }
        }
    double foot_r = W - p;  // the name stops here
    slide_y0 = -1;
    if (tab == 0 && !lock_pick) {  // slideshow: label, then Off 5m 15m 30m 1h, right-aligned; the chosen one filled
        set_font(L, cfg.tab_pt, true);
        double ws[5], total = 0;
        for (int i = 0; i < 5; i++) {
            pango_layout_set_text(L, txt.slide_opts[i].c_str(), -1);
            pango_layout_get_pixel_size(L, &tw, &th);
            ws[i] = tw + 2 * cfg.tab_pad;
            total += ws[i];
        }
        slide_x[0] = W - p - total;
        for (int i = 0; i < 5; i++) slide_x[i + 1] = slide_x[i] + ws[i];
        slide_y0 = H - p - cfg.footer_h + (cfg.footer_h - cfg.tab_h) / 2.0;
        for (int i = 0; i < 5; i++) {
            bool on = theme.slideshow_min == cfg.slide_min[i];
            if (on) { round_rect(cr, slide_x[i], slide_y0, ws[i], cfg.tab_h, cfg.tab_radius); rgb(cr, pal.border); cairo_fill(cr); }
            pango_layout_set_text(L, txt.slide_opts[i].c_str(), -1);
            pango_layout_get_pixel_size(L, &tw, &th);
            rgb(cr, on ? pal.text : pal.muted);
            cairo_move_to(cr, slide_x[i] + cfg.tab_pad, slide_y0 + (cfg.tab_h - th) / 2.0);
            pango_cairo_show_layout(cr, L);
        }
        set_font(L, cfg.name_pt);
        pango_layout_set_text(L, txt.slideshow.c_str(), -1);
        pango_layout_get_pixel_size(L, &tw, &th);
        foot_r = slide_x[0] - cfg.slide_gap - tw;
        rgb(cr, pal.text);
        cairo_move_to(cr, foot_r, H - p - cfg.footer_h + (cfg.footer_h - th) / 2.0);
        pango_cairo_show_layout(cr, L);
        foot_r -= 2 * cfg.slide_gap;
    }
    std::string foot = sel < int(imgs.size()) ? display_name(imgs[sel]) : "";
    if (tab && !theme.live_enabled) foot += (foot.empty() ? "" : txt.sep) + txt.live_off;
    if (!foot.empty()) {
        set_font(L, cfg.name_pt);
        pango_layout_set_width(L, std::max(1.0, foot_r - p) * PANGO_SCALE);
        pango_layout_set_text(L, foot.c_str(), -1);
        pango_layout_get_pixel_size(L, &tw, &th);
        rgb(cr, pal.muted);
        cairo_move_to(cr, p, H - p - cfg.footer_h + (cfg.footer_h - th) / 2.0);
        pango_cairo_show_layout(cr, L);
    }
    g_object_unref(L);
}

// ── strip and fan ──
struct ItemHit { double x0, y0, x1, y1; int i; };
std::vector<ItemHit> item_hits;  // strip: card / slivers
double dot_x[10], dot_y0 = -1;   // the colour dots, for clicks
double fan_hx, fan_hy;            // fan: its hub

// The strip's geometry for an item d away from the choice (d fractional while it glides): its width, and its
// centre's distance from the screen's middle. Widths ease from the card to a sliver over the first step.
int item_at(int k) {  // position k (any integer while the strip / fan go round) to an index, -1 past an end
    int n = int(imgs.size());
    if (n >= cfg.wrap_min) return (k % n + n) % n;
    return k >= 0 && k < n ? k : -1;
}
double strip_w(double d, double cw, double sw) { return cw - (cw - sw) * std::min(std::fabs(d), 1.0); }
double strip_x(double d, double cw, double sw, double g) {
    double a = std::fabs(d), v = a <= 1 ? (cw + g) * a - (cw - sw) * a * a / 2 : (cw + sw) / 2 + g + (sw + g) * (a - 1);
    return d < 0 ? -v : v;
}
// The fan's: a slice's angle (radians) and its middle's angle from straight left.
double fan_a(double d) {
    double a = std::fabs(d), m = cfg.fan_main * M_PI / 180, n = cfg.fan_side * M_PI / 180;
    return a <= 1 ? m - (m - n) * a : n * std::pow(cfg.fan_decay, a - 1);
}
double fan_mid(double d) {
    double a = std::fabs(d), m = cfg.fan_main * M_PI / 180, n = cfg.fan_side * M_PI / 180, k = cfg.fan_decay;
    double v = a <= 1 ? m * a - (m - n) * a * a / 2 : (m + n) / 2 + n * (std::pow(k, a - 1) - 1) / std::log(k);
    return d < 0 ? -v : v;
}

void cover(cairo_t* cr, cairo_surface_t* img, double cx, double cy, double w, double h) {  // img fills w x h round (cx, cy)
    if (!img) { rgb(cr, pal.border); cairo_paint(cr); return; }
    double iw = cairo_image_surface_get_width(img), ih = cairo_image_surface_get_height(img), k = std::max(w / iw, h / ih);
    cairo_save(cr);
    cairo_translate(cr, cx - iw * k / 2, cy - ih * k / 2);
    cairo_scale(cr, k, k);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), gliding() ? CAIRO_FILTER_FAST : CAIRO_FILTER_GOOD);  // cheap while moving
    cairo_paint(cr);
    cairo_restore(cr);
}

// The bar both looks share, centred on cx at y: the tabs (the open one filled), then the colour dots.
double paint_bar(cairo_t* cr, PangoLayout* L, double cx, double y) {
    int tw, th;
    set_font(L, cfg.tab_pt, true);
    double tws[3], tabs_w = 0;
    for (int t = 0; t < ntabs; t++) {
        pango_layout_set_text(L, (txt.tabs[t] + "  " + std::to_string(lists[t].size())).c_str(), -1);
        pango_layout_get_pixel_size(L, &tw, &th);
        tws[t] = tw + 2 * cfg.tab_pad;
        tabs_w += tws[t];
    }
    double h = cfg.tab_h + 2 * cfg.dot_gap / 2.0, dots_w = 9 * 2 * cfg.dot_r + 8 * cfg.dot_gap;
    double w = tabs_w + 3 * cfg.tab_pad + dots_w, x0 = cx - w / 2;
    round_rect(cr, x0, y, w, h, h / 2);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);
    tab_y0 = y + (h - cfg.tab_h) / 2;
    tab_x[0] = x0 + cfg.tab_pad / 2.0;
    for (int t = 0; t < ntabs; t++) {
        tab_x[t + 1] = tab_x[t] + tws[t];
        if (t == tab) { round_rect(cr, tab_x[t], tab_y0, tws[t], cfg.tab_h, cfg.tab_h / 2.0); rgb(cr, pal.accent); cairo_fill(cr); }
        pango_layout_set_text(L, (txt.tabs[t] + "  " + std::to_string(lists[t].size())).c_str(), -1);
        pango_layout_get_pixel_size(L, &tw, &th);
        rgb(cr, t == tab ? pal.surface : pal.muted);
        cairo_move_to(cr, tab_x[t] + cfg.tab_pad, tab_y0 + (cfg.tab_h - th) / 2.0);
        pango_cairo_show_layout(cr, L);
    }
    dot_y0 = y;
    double dx = tab_x[ntabs] + 2 * cfg.tab_pad - cfg.tab_pad / 2.0, cy = y + h / 2;
    for (int b = 0; b < 9; b++, dx += 2 * cfg.dot_r + cfg.dot_gap) {
        dot_x[b] = dx;
        cairo_new_path(cr);
        cairo_arc(cr, dx + cfg.dot_r, cy, cfg.dot_r, 0, 2 * M_PI);
        rgb(cr, cfg.dot_colours[b]);
        cairo_fill(cr);
        if (colour_mask >> b & 1) {  // on: a ring round it
            cairo_arc(cr, dx + cfg.dot_r, cy, cfg.dot_r + 3, 0, 2 * M_PI);
            rgb(cr, pal.text);
            cairo_set_line_width(cr, 1.5);
            cairo_stroke(cr);
        }
    }
    dot_x[9] = dx;
    return h;
}

void paint_name(cairo_t* cr, PangoLayout* L, double cx, double y, double maxw) {  // the chosen file's name, centred
    if (sel >= int(imgs.size())) return;
    set_font(L, cfg.name_pt);
    pango_layout_set_width(L, int(maxw * PANGO_SCALE));
    pango_layout_set_text(L, display_name(imgs[sel]).c_str(), -1);
    int tw, th;
    pango_layout_get_pixel_size(L, &tw, &th);
    double pw = tw + 2 * cfg.tab_pad, ph = th + cfg.tab_pad / 2.0;  // a pill behind it: readable on any desktop
    round_rect(cr, cx - pw / 2, y - cfg.tab_pad / 4.0, pw, ph, ph / 2);
    rgb(cr, pal.surface);
    cairo_fill(cr);
    rgb(cr, pal.text);
    cairo_move_to(cr, cx - tw / 2.0, y);
    pango_cairo_show_layout(cr, L);
    pango_layout_set_width(L, -1);
}

void paint_empty(cairo_t* cr, PangoLayout* L) {
    set_font(L, cfg.name_pt);
    pango_layout_set_text(L, (tab == 2 ? txt.empty_scenes : tab ? txt.empty_live : txt.empty).c_str(), -1);
    int tw, th;
    pango_layout_get_pixel_size(L, &tw, &th);
    rgb(cr, pal.muted);
    cairo_move_to(cr, (W - tw) / 2.0, (H - th) / 2.0);
    pango_cairo_show_layout(cr, L);
}

// Strip: the chosen wallpaper as a big card in the middle, the rest as slivers out to both edges, over the desktop.
void paint_strip(cairo_t* cr, PangoLayout* L) {
    double cw = W * cfg.strip_card, ch = cw * 9 / 16, sw = cw * cfg.strip_sliver, g = cfg.strip_gap, y0 = (H - ch) / 2.0;
    item_hits.clear();
    double bar_h = cfg.tab_h + cfg.dot_gap;
    paint_bar(cr, L, W / 2.0, y0 - cfg.strip_bar_gap - bar_h);
    if (imgs.empty()) { paint_empty(cr, L); return; }
    double ps = shown_pos();
    int reach = int(W / 2 / (sw + g)) + 2;
    for (int k = int(std::floor(ps)) - reach; k <= int(std::ceil(ps)) + reach; k++) {
        int i = item_at(k);
        if (i < 0) continue;
        double d = k - ps, w = strip_w(d, cw, sw), cx = W / 2.0 + strip_x(d, cw, sw, g), x0 = cx - w / 2;
        if (x0 > W || x0 + w < 0) continue;
        cairo_save(cr);
        round_rect(cr, x0, y0, w, ch, cfg.strip_radius);
        cairo_clip(cr);
        cover(cr, mid_for(i), cx, y0 + ch / 2, ch * 16 / 9, ch);  // slivers: the middle of the picture
        cairo_restore(cr);
        bool cur = tab ? imgs[i] == current_live : current_live.empty() && imgs[i] == current;
        if (cur) {
            rgb(cr, pal.accent);
            cairo_new_path(cr);
            cairo_arc(cr, x0 + w - 2 * cfg.mark, y0 + 2 * cfg.mark, cfg.mark / 2.0, 0, 2 * M_PI);
            cairo_fill(cr);
        }
        if (std::fabs(d) < 0.5) {  // the card: a light hairline edge
            round_rect(cr, x0, y0, w, ch, cfg.strip_radius);
            cairo_set_source_rgba(cr, (pal.text >> 16 & 255) / 255.0, (pal.text >> 8 & 255) / 255.0, (pal.text & 255) / 255.0, cfg.strip_edge_alpha);
            cairo_set_line_width(cr, cfg.strip_edge);
            cairo_stroke(cr);
        }
        item_hits.push_back({x0, y0, x0 + w, y0 + ch, i});
    }
    paint_name(cr, L, W / 2.0, y0 + ch + cfg.strip_name_gap, cw);
}

// Fan: slices from a hub at the right edge, the chosen one wide in the middle; a counter on the hub.
void paint_fan(cairo_t* cr, PangoLayout* L) {
    rgb(cr, pal.background);
    cairo_paint(cr);
    item_hits.clear();
    fan_hx = W - cfg.fan_hub_in;
    fan_hy = H / 2.0;
    double R = std::hypot(W, H) * 1.2, ps = shown_pos();
    if (!imgs.empty()) {
        for (int k = int(std::floor(ps)) - 24; k <= int(std::ceil(ps)) + 24; k++) {
            int i = item_at(k);
            if (i < 0) continue;
            double d = k - ps, mid = fan_mid(d), a = fan_a(d);
            if (std::fabs(mid) - a / 2 > M_PI / 2) continue;  // pointing off the screen to the right
            double a0 = M_PI + mid - a / 2, a1 = M_PI + mid + a / 2;
            cairo_save(cr);
            cairo_move_to(cr, fan_hx, fan_hy);
            cairo_arc(cr, fan_hx, fan_hy, R, a0, a1);
            cairo_close_path(cr);
            cairo_clip(cr);
            cover(cr, mid_for(i), W / 2.0, H / 2.0, W, H);
            double dim = cfg.fan_dim * std::min(std::fabs(d), 1.0);  // the chosen one bright, the rest a little darker
            if (dim > 0) { cairo_set_source_rgba(cr, 0, 0, 0, dim); cairo_paint(cr); }
            cairo_restore(cr);
            cairo_move_to(cr, fan_hx, fan_hy);  // the line along its upper edge
            cairo_line_to(cr, fan_hx + R * std::cos(a0), fan_hy + R * std::sin(a0));
            rgb(cr, pal.background);
            cairo_set_line_width(cr, cfg.fan_line);
            cairo_stroke(cr);
        }
    } else paint_empty(cr, L);
    paint_bar(cr, L, W / 2.0, cfg.pad);
    // the hub: where you are, of how many
    cairo_new_path(cr);
    cairo_arc(cr, fan_hx, fan_hy, cfg.fan_counter_r, 0, 2 * M_PI);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);
    int tw, th, sw2, sh;
    set_font(L, cfg.title_pt, true);
    pango_layout_set_text(L, std::to_string(imgs.empty() ? 0 : sel + 1).c_str(), -1);
    pango_layout_get_pixel_size(L, &tw, &th);
    char of[32];
    snprintf(of, sizeof of, txt.of_fmt.c_str(), int(imgs.size()));
    PangoLayout* L2 = pango_cairo_create_layout(cr);
    set_font(L2, cfg.name_pt * 0.85);
    pango_layout_set_text(L2, of, -1);
    pango_layout_get_pixel_size(L2, &sw2, &sh);
    double ty = fan_hy - (th + sh) / 2.0;
    rgb(cr, pal.text);
    cairo_move_to(cr, fan_hx - tw / 2.0, ty);
    pango_cairo_show_layout(cr, L);
    rgb(cr, pal.muted);
    cairo_move_to(cr, fan_hx - sw2 / 2.0, ty + th);
    pango_cairo_show_layout(cr, L2);
    g_object_unref(L2);
    paint_name(cr, L, W / 2.0, H - cfg.pad - cfg.footer_h, W / 2.0);
}

int fan_hit(double x, double y) {  // the slice under (x, y)
    double ang = std::atan2(y - fan_hy, x - fan_hx), rel = std::remainder(ang - M_PI, 2 * M_PI), ps = shown_pos();
    for (int k = int(std::floor(ps)) - 24; k <= int(std::ceil(ps)) + 24; k++) {
        double d = k - ps;
        if (item_at(k) >= 0 && std::fabs(rel - fan_mid(d)) <= fan_a(d) / 2) return item_at(k);
    }
    return -1;
}

int look_hit(double x, double y) {  // strip / fan: the item under the pointer, -1 none
    if (style == 2) return fan_hit(x, y);
    for (auto& h : item_hits) if (x >= h.x0 && x <= h.x1 && y >= h.y0 && y <= h.y1) return h.i;
    return -1;
}

bool bar_click(double x, double y) {  // tabs and colour dots of the strip / fan bar
    if (dot_y0 < 0 || y < dot_y0 || y > dot_y0 + cfg.tab_h + cfg.dot_gap) return false;
    if (x >= tab_x[0] && x <= tab_x[ntabs]) {
        int t = 0;
        while (t < ntabs - 1 && x > tab_x[t + 1]) t++;
        open_tab(t);
        return true;
    }
    for (int b = 0; b < 9; b++)
        if (x >= dot_x[b] - 2 && x <= dot_x[b] + 2 * cfg.dot_r + 2) {
            colour_mask ^= 1u << b;
            refilter();
            return true;
        }
    return x >= tab_x[0] && x <= dot_x[9];
}

void draw_picker() {
    dirty = false;
    Buf* b = nullptr;
    for (auto& x : pbufs) if (!x.busy) { b = &x; break; }
    if (!b) { dirty = true; return; }
    if (b->b && (b->w != BW || b->h != BH)) buf_free(*b);
    if (!b->b && !buf_alloc(shm, *b, BW, BH)) return;
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, BW, BH, BW * 4);
    cairo_t* cr = cairo_create(cs);
    cairo_scale(cr, double(BW) / SW, double(BH) / SH);  // the screen's scale; paint_picker adds the ui scale
    paint_picker(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    if (style && gliding()) {
        static const wl_callback_listener lis = {.done = [](void*, wl_callback* cb, uint32_t) { wl_callback_destroy(cb); dirty = true; }};
        wl_callback_add_listener(wl_surface_frame(surf), &lis, nullptr);
    }
    wl_surface_attach(surf, b->b, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, BW, BH);
    scale_show(psc, SW, SH);
    wl_surface_commit(surf);
    b->busy = true;
}

int64_t pos_t0;  // strip / fan: the glide's start
double shown_pos() {
    double t = std::clamp((now_ms() - pos_t0) / double(cfg.move_ms), 0.0, 1.0);
    return pos_from + (sel - pos_from) * (1 - std::pow(1 - t, 5));
}
bool gliding() { return now_ms() - pos_t0 < cfg.move_ms && shown_pos() != sel; }

void move_sel(int d) {
    if (imgs.empty()) return;
    pos_from = shown_pos();
    pos_t0 = now_ms();
    int n = int(imgs.size());
    if (style && n >= cfg.wrap_min && std::abs(d) < n) {  // round the end: the glide carries on across the seam
        int t = sel + d, w = (t % n + n) % n;
        pos_from += w - t;
        sel = w;
    } else sel = std::clamp(sel + d, 0, n - 1);
    int row = sel / cfg.cols;
    if (row < scroll) scroll = row;
    if (row >= scroll + cfg.rows) scroll = row - cfg.rows + 1;
    dirty = true;
}

void refilter() {  // imgs = the open tab's list, through the colour dots; the choice stays on its file when it can
    std::string was = sel < int(imgs.size()) ? imgs[sel] : "";
    imgs.clear();
    for (auto& p : lists[tab]) if (!colour_mask || (colour_of(p) >= 0 && colour_mask >> colour_of(p) & 1)) imgs.push_back(p);
    auto it = std::find(imgs.begin(), imgs.end(), was);
    sel = it == imgs.end() ? std::min(sel, std::max(0, int(imgs.size()) - 1)) : int(it - imgs.begin());
    pos = pos_from = sel;
    scroll = std::max(0, sel / cfg.cols - cfg.rows + 1);
    dirty = true;
}

void open_tab(int t) {
    tab = t;
    imgs.clear();
    sel = scroll = 0;
    refilter();
    const std::string& cur = t ? current_live : current;
    if (auto it = std::find(imgs.begin(), imgs.end(), cur); it != imgs.end()) move_sel(int(it - imgs.begin()));
    pos = pos_from = sel;  // opens in place, no glide
    dirty = true;
}

void choose(int i) {
    if (i < 0 || i >= int(imgs.size())) return;
    if (lock_pick) {
        (scene_pick ? theme.scene_image : theme.lock_wallpaper) = imgs[i];
        save_theme();
        std::string live = read_live();  // rain / petals showing: redraw its still and restart it over the new picture
        if (scene_pick && is_scene(live) && scene_uses_image(scene_kind(live))) set_wallpaper(live, self_path);
    }
    else {
        std::string hint = runtime_dir() + "/" + cfg.fx_hint;
        if (style) write_line_to(hint, wall_transitions[FX_REVEAL]);  // strip / fan: subject first
        if (set_wallpaper(imgs[i], self_path) != 0) unlink(hint.c_str());  // no change coming: the hint must not fire later
    }
    running = false;
}

int hit(double x, double y) {
    int c = int((x - cfg.pad) / (cfg.thumb_w + cfg.gap)), r = int((y - grid_y0) / (cfg.thumb_h + cfg.gap));
    if (x < cfg.pad || y < grid_y0 || c >= cfg.cols || r >= cfg.rows) return -1;
    int i = (scroll + r) * cfg.cols + c;
    return i < int(imgs.size()) ? i : -1;
}

xkb_context* xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
xkb_keymap* keymap;
xkb_state* kstate;
int rep_fd = -1, rep_rate = 25, rep_delay = 600;
uint32_t rep_key;

void handle_key(uint32_t code) {
    switch (xkb_state_key_get_one_sym(kstate, code)) {
    case XKB_KEY_Escape: case XKB_KEY_q: running = false; break;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space: choose(sel); break;
    case XKB_KEY_Tab: open_tab((tab + 1) % ntabs); break;
    case XKB_KEY_ISO_Left_Tab: open_tab((tab + ntabs - 1) % ntabs); break;
    case XKB_KEY_Left: case XKB_KEY_h: move_sel(-1); break;
    case XKB_KEY_Right: case XKB_KEY_l: move_sel(1); break;
    case XKB_KEY_Up: case XKB_KEY_k: move_sel(style ? -1 : -cfg.cols); break;
    case XKB_KEY_Down: case XKB_KEY_j: move_sel(style ? 1 : cfg.cols); break;
    case XKB_KEY_Page_Up: move_sel(style ? -5 : -cfg.cols * cfg.rows); break;
    case XKB_KEY_Page_Down: move_sel(style ? 5 : cfg.cols * cfg.rows); break;
    case XKB_KEY_Home: move_sel(-sel); break;
    case XKB_KEY_End: move_sel(int(imgs.size())); break;
    default: break;
    }
}

void set_repeat(uint32_t code) {
    itimerspec t{};
    if (code && rep_rate > 0) {
        t.it_value = {rep_delay / 1000, (rep_delay % 1000) * 1000000L};
        t.it_interval = {0, 1000000000L / rep_rate};
    }
    rep_key = code;
    timerfd_settime(rep_fd, 0, &t, nullptr);
}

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
    .leave = [](void*, wl_keyboard*, uint32_t, wl_surface*) { set_repeat(0); },
    .key = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t st) {
        if (!kstate) return;
        uint32_t code = key + 8;  // evdev to xkb keycode
        if (st == WL_KEYBOARD_KEY_STATE_PRESSED) {
            handle_key(code);
            set_repeat(xkb_keymap_key_repeats(keymap, code) ? code : 0);
        } else if (code == rep_key) set_repeat(0);
    },
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
        if (kstate) xkb_state_update_mask(kstate, dep, lat, lock, 0, 0, group);
    },
    .repeat_info = [](void*, wl_keyboard*, int32_t rate, int32_t delay) { rep_rate = rate; rep_delay = delay; },
};

double px, py;
Wheel wheel;
const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t x, wl_fixed_t y) { px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S; },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) {},
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S;
        if (style) return;  // strip / fan: a click moves, a second click applies
        if (int i = hit(px, py); i >= 0 && i != sel) { sel = i; dirty = true; }
    },
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t st) {
        if (st != WL_POINTER_BUTTON_STATE_PRESSED || button != BTN_LEFT) return;
        if (style) {
            if (bar_click(px, py)) return;
            int i = look_hit(px, py), n = int(imgs.size());
            if (i < 0) { running = false; return; }  // empty space (the strip covers the whole screen): close, like Esc
            if (i == sel) choose(i);
            else if (i >= 0) {
                int d = i - sel;
                if (n >= cfg.wrap_min && std::abs(d) > n / 2) d -= d > 0 ? n : -n;  // the short way round
                move_sel(d);
            }
            return;
        }
        if (py >= tab_y0 && py <= tab_y0 + cfg.tab_h && px >= tab_x[0] && px <= tab_x[ntabs]) open_tab(px >= tab_x[2] ? 2 : px >= tab_x[1]);
        else if (slide_y0 >= 0 && py >= slide_y0 && py <= slide_y0 + cfg.tab_h && px >= slide_x[0] && px <= slide_x[5]) {
            int i = 0;
            while (i < 4 && px > slide_x[i + 1]) i++;
            theme.slideshow_min = cfg.slide_min[i];
            save_theme();
            pid_t daemon = 0;
            if (lock_held("nwall.lock", &daemon) && daemon > 0) kill(daemon, SIGUSR2);  // starts / changes / stops the timer
            dirty = true;
        }
        else choose(hit(px, py));
    },
    .axis = [](void*, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t v) {
        if (style) { if (int n = wheel.steps(wl_fixed_to_double(v), cfg.scroll_px)) move_sel(n); return; }  // either axis
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) if (int n = wheel.steps(wl_fixed_to_double(v), cfg.thumb_h + cfg.gap)) move_sel(n * cfg.cols);
    },
    .frame = [](void*, wl_pointer*) {},
    .axis_source = [](void*, wl_pointer*, uint32_t s) { wheel.source(s); },
    .axis_stop = [](void*, wl_pointer*, uint32_t, uint32_t) {},
    .axis_discrete = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_value120 = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_relative_direction = [](void*, wl_pointer*, uint32_t, uint32_t) {},
    .warp = [](void*, wl_pointer*, wl_fixed_t, wl_fixed_t) {},
};

bool picker_input;
wl_keyboard* kb;
wl_pointer* ptr;

void seat_caps(wl_seat* s, uint32_t caps) {
    if (!picker_input) return;  // the daemon takes no input
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kb) { kb = wl_seat_get_keyboard(s); wl_keyboard_add_listener(kb, &kb_lis, nullptr); }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) { ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(ptr, &ptr_lis, nullptr); }
}

int picker_main(bool lock, bool scene) {
    pid_t holder = 0;
    if (take_lock("nwall-pick.lock", &holder) == -1) {  // second Mod+T closes the open picker
        if (holder > 0) kill(holder, SIGTERM);
        return 0;
    }
    picker_input = true;
    load_theme();
    fit_sizes();
    auto [sw, sh] = focused_screen();  // where it opens (strip and fan fill it anyway)
    S = fit_scale(ui_scale("wallpaper"), panel_w(), panel_h(), sw, sh, cfg.screen_margin);
    if (!connect_wayland()) return 1;
    lists[0] = list_images();
    scene_pick = scene;
    if ((lock_pick = lock || scene)) {
        ntabs = 1;
        current = scene ? theme.scene_image : theme.lock_wallpaper;
        open_tab(0);
    } else {
        lists[1] = list_videos();
        for (auto n : scene_names) lists[2].push_back(scene_prefix + n);
        ntabs = lists[2].empty() ? 2 : 3;  // no empty Interactive tab
        current = read_current();
        current_live = read_live();
        open_tab(is_scene(current_live) && ntabs == 3 ? 2 : !current_live.empty());  // opens on the kind of wallpaper in use
    }

    style = lock_pick ? 0 : theme.picker == "strip" ? 1 : theme.picker == "fan" ? 2 : 0;
    surf = wl_compositor_create_surface(comp);
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nwall-pick");
    if (style) {  // strip / fan: the whole screen
        zwlr_layer_surface_v1_set_anchor(lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(lsurf, -1);
    } else zwlr_layer_surface_v1_set_size(lsurf, int(panel_w() * S), int(panel_h() * S));
    zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_lis, nullptr);
    scale_attach(psc, surf, [](Scale&) { BW = psc.px(SW); BH = psc.px(SH); dirty = true; });
    wl_surface_commit(surf);

    rep_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    pid_t daemon = 0;
    if (lock_held("nwall.lock", &daemon) && daemon > 0) kill(daemon, SIGUSR2);  // screen-size copies of new wallpapers, before one is chosen
    run_loop({&rep_fd, &worker_out}, draw_picker, [](size_t i) {
        if (i == 1) { worker_answer(); return; }
        uint64_t n = 0;
        (void)!read(rep_fd, &n, sizeof n);
        for (uint64_t k = 0; k < n && rep_key && running; k++) handle_key(rep_key);
    });
    return 0;
}

void selftest() {
    {  // each screen shows the biggest centred piece of its own shape
        auto same = cover_crop(1920, 1080, 1280, 720);
        assert(same[0] == 0 && same[1] == 0 && same[2] == 1920 && same[3] == 1080);
        auto taller = cover_crop(1920, 1080, 1920, 1200);  // 16:10 out of 16:9: full height, sides cut evenly
        assert(taller[1] == 0 && taller[3] == 1080 && std::abs(taller[2] - 1728) < 1e-9 && std::abs(taller[0] - 96) < 1e-9);
        auto wider = cover_crop(1920, 1080, 2560, 1080);  // ultrawide: full width, top and bottom cut evenly
        assert(wider[0] == 0 && wider[2] == 1920 && std::abs(wider[3] - 810) < 1e-9 && std::abs(wider[1] - 135) < 1e-9);
    }
    {  // reveal: nearer values rank first; nothing shows at 0, everything at 1; the subject leads
        uint32_t hist[256] = {};
        hist[250] = 10;  // a little near (the subject), a lot far
        hist[10] = 90;
        uint8_t lut[256];
        reveal_lut(hist, lut);
        assert(lut[250] == 0 && lut[10] > lut[250] && lut[10] <= 255 * 10 / 100 + 1);
        int al[256], gl[256];
        reveal_tables(0, al, gl);
        for (int r = 0; r < 256; r++) assert(al[r] == 0);
        reveal_tables(1, al, gl);
        for (int r = 0; r < 256; r++) assert(al[r] == 256);
        reveal_tables(cfg.reveal_beat, al, gl);  // end of the first beat: the subject in, the far scene not yet
        assert(al[0] == 256 && al[255] == 0);
    }
    {  // strip: the card and its neighbours meet with one gap; slivers step evenly; widths ease from card to sliver
        double cw = 600, sw = 100, g = 10;
        assert(strip_x(0, cw, sw, g) == 0 && strip_w(0, cw, sw) == cw && strip_w(1, cw, sw) == sw && strip_w(-3, cw, sw) == sw);
        assert(std::fabs(strip_x(1, cw, sw, g) - sw / 2 - (cw / 2 + g)) < 1e-9);  // the next sliver starts a gap after the card
        assert(std::fabs(strip_x(3, cw, sw, g) - strip_x(2, cw, sw, g) - (sw + g)) < 1e-9 && strip_x(-2, cw, sw, g) == -strip_x(2, cw, sw, g));
        for (double d = 0; d < 3; d += 0.25) assert(strip_x(d + 0.25, cw, sw, g) > strip_x(d, cw, sw, g));  // no jumps while gliding
        for (double d = 0; d < 5; d += 0.5) assert(fan_mid(d + 0.5) > fan_mid(d) && fan_a(d + 0.5) <= fan_a(d));  // fan: outwards, narrower
        assert(std::fabs(fan_mid(1) - (fan_a(0) + fan_a(1)) / 2) < 1e-9);  // neighbours touch the chosen slice
        imgs = std::vector<std::string>(20, "x");  // going round: past the end to the start, the glide continues
        style = 1;
        sel = 19;
        pos_from = pos = 19;
        move_sel(1);
        assert(sel == 0 && pos_from == -1 && item_at(-1) == 19 && item_at(20) == 0);
        move_sel(int(imgs.size()));  // End: the last one
        assert(sel == 19);
        style = 0;
        assert(colour_bucket(0) == 8 && colour_bucket(0xff0000) == 0 && colour_bucket(0x00ff00) == 3 && colour_bucket(0x0000ff) == 5 &&
               colour_bucket(0xff00ff) == 7 && colour_bucket(0xffa500) == 1);
    }
    imgs = std::vector<std::string>(30, "x");
    sel = scroll = 0;
    move_sel(cfg.cols * cfg.rows);  // past the visible rows: scroll follows
    assert(sel == cfg.cols * cfg.rows && scroll == sel / cfg.cols - cfg.rows + 1);
    move_sel(100);
    assert(sel == 29);
    move_sel(-100);
    assert(sel == 0 && scroll == 0);
    grid_y0 = 100;
    assert(hit(cfg.pad + 1, grid_y0 + 1) == 0 && hit(cfg.pad + cfg.thumb_w + cfg.gap + 1, grid_y0 + 1) == 1);
    assert(hit(0, 0) == -1);
    assert(has_ext("/a/b.MP4", cfg.live_exts) && !has_ext("/a/b.png", cfg.live_exts) && has_ext("x.JPG", cfg.exts));
    lists[0] = {"a.png", "b.png"};
    lists[1] = {"c.mp4"};
    current = "b.png";
    current_live = "c.mp4";
    open_tab(0);
    assert(tab == 0 && imgs.size() == 2 && sel == 1);
    open_tab(1);
    assert(tab == 1 && imgs.size() == 1 && sel == 0);
    lists[2] = {"scene:ripples", "scene:aurora"};
    current_live = "scene:aurora";
    open_tab(2);
    assert(sel == 1 && display_name("/x/y.mp4") == "y.mp4");
    cairo_surface_t* t = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 100, 100);  // 70 % grey, 30 % orange
    cairo_t* c = cairo_create(t);
    cairo_set_source_rgb(c, 0.5, 0.5, 0.5);
    cairo_paint(c);
    cairo_set_source_rgb(c, 0.9, 0.45, 0.1);
    cairo_rectangle(c, 0, 0, 30, 100);
    cairo_fill(c);
    cairo_destroy(c);
    double hu, s, v;
    uint32_t a = vivid_accent(t, false);
    rgb_hsv((a >> 16) / 255.0, (a >> 8 & 255) / 255.0, (a & 255) / 255.0, hu, s, v);
    assert(hu > 20 && hu < 35 && std::abs(v - cfg.val_dark) < 0.01 && s <= cfg.sat_hi + 0.01);  // orange, brightened for dark mode
    cairo_set_source_rgb(c = cairo_create(t), 0.5, 0.5, 0.5);
    cairo_paint(c);
    cairo_destroy(c);
    assert(vivid_accent(t, false) == 0);  // all grey: keep the accent
    cairo_surface_destroy(t);
    assert(hsv_rgb(0, 1, 1) == 0xff0000 && hsv_rgb(240, 1, 1) == 0x0000ff);
    assert(ease(0) == 0 && ease(1) == 1 && std::abs(ease(0.5) - 0.5) < 1e-9 && ease(0.25) < 0.25);
    theme.wall_fx.clear();
    theme.wall_fx_none = false;
    std::set<int> seen;
    for (int i = 0, last = -1; i < 400; i++) {  // a different transition every time, every one of them in use
        int fx = next_fx(last);
        assert(fx >= 0 && fx < FX_COUNT && fx != last);
        seen.insert(last = fx);
    }
    assert(int(seen.size()) == FX_COUNT);
    theme.wall_fx = {"doors"};  // a pool of one may repeat
    assert(next_fx(FX_DOORS) == FX_DOORS && next_fx(-1) == FX_DOORS);
    theme.wall_fx_none = true;
    assert(next_fx(-1) == -1);
    theme.wall_fx_none = false;
    theme.wall_fx.clear();
    W = 64; H = 36;  // every transition draws at a few points without trouble
    anim_from = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    anim_to = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    dissolve_rank.assign(size_t(cfg.dissolve_cols) * cfg.dissolve_rows, 0);
    cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    for (int f = 0; f < FX_COUNT; f++)
        for (double e : {0.0, 0.3, 1.0}) { cairo_t* c2 = cairo_create(out); compose(c2, f, e); assert(cairo_status(c2) == CAIRO_STATUS_SUCCESS); cairo_destroy(c2); }
    cairo_surface_destroy(out);
    puts("selftest ok");
}

int main(int argc, char** argv) {
    buf_released = [] { dirty = dirty || anim_waiting; };
    static std::string exe = fs::read_symlink("/proc/self/exe").string();  // absolute, for respawning the daemon
    self_path = exe.c_str();
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd.empty()) return daemon_main();
    if (cmd == "set" && argc > 2) return set_wallpaper(argv[2], self_path);
    std::string sub = argc > 2 ? argv[2] : "";
    if (cmd == "pick") return picker_main(sub == "lock", sub == "scene");
    if (cmd == "cache" && argc > 3) return cache_main(atoi(argv[2]), atoi(argv[3]));
    if (cmd == "thumbs") { load_theme(); return thumbs_main(); }
    if (cmd == "--preview" && argc > 2) {  // the picker's three tabs and the lock picker, from the caches; nothing shown
        previewing = true;
        load_theme();
        fit_sizes();
        S = ui_scale("wallpaper");
        lists[0] = list_images();
        lists[1] = list_videos();
        for (auto n : scene_names) lists[2].push_back(scene_prefix + n);
        ntabs = lists[2].empty() ? 2 : 3;
        current = read_current();
        current_live = read_live();
        W = panel_w();
        H = panel_h();
        for (int t = 0; t < ntabs; t++) {
            open_tab(t);
            preview_png(std::string(argv[2]) + "/tab" + std::to_string(t) + ".png", W, H, S, [](cairo_t* cr) { paint_picker(cr); });
        }
        auto [px, py] = preview_screen();
        int sw = int(px / S), sh = int(py / S);  // strip and fan, full screen
        for (int st = 1; st <= 2; st++) {
            style = st;
            W = sw;
            H = sh;
            open_tab(0);
            preview_png(std::string(argv[2]) + (st == 1 ? "/strip.png" : "/fan.png"), W, H, S, [](cairo_t* cr) { paint_picker(cr); });
        }
        style = 1;
        colour_mask = 1u << 5;  // blue only
        refilter();
        preview_png(std::string(argv[2]) + "/strip-blue.png", W, H, S, [](cairo_t* cr) { paint_picker(cr); });
        colour_mask = 0;
        style = 0;
        if (lists[0].size() >= 2) {  // the three new transitions at a quarter, half, three quarters (small)
            W = 960;
            H = 540;
            std::string from;
            for (auto& p : lists[0]) {  // the first two that decode
                cairo_surface_t* c = decode_cover(p, W, H, false);
                if (!c) continue;
                if (!anim_from) { anim_from = c; from = p; }
                else { anim_to = c; break; }
            }
            if (anim_from && anim_to) {
                for (auto& p : lists[0])  // the reveal onto a picture that has a depth map
                    if (p != from && fs::exists(depth_file(p)))
                        if (cairo_surface_t* c = decode_cover(p, W, H, false)) { cairo_surface_destroy(anim_to); anim_to = c; reveal_prepare(p); break; }
                if (reveal_rank.empty()) {
                    reveal_rank.resize(size_t(W) * H);
                    for (int y = 0; y < H; y++)
                        for (int x = 0; x < W; x++) reveal_rank[size_t(y) * W + x] = uint8_t(std::min(255.0, std::hypot(x - W / 2.0, y - H / 2.0) / (W / 2.0) * 255));
                }
                for (int q : {20, 40, 60, 80}) {
                    anim_raw = q / 100.0;
                    preview_png(std::string(argv[2]) + "/fx-reveal-" + std::to_string(q) + ".png", W, H, 1, [](cairo_t* cr) { reveal(cr, anim_raw); });
                }
            }
            if (anim_from && anim_to)
            for (int fx : {FX_DUST, FX_TILT, FX_SLICES})
                for (int q : {25, 50, 75}) {
                    anim_fx = fx;
                    static double e;
                    e = q / 100.0;
                    preview_png(std::string(argv[2]) + "/fx-" + wall_transitions[fx] + "-" + std::to_string(q) + ".png", W, H, 1,
                                [](cairo_t* cr) { compose(cr, anim_fx, ease(e)); });
                }
        }
        W = panel_w();
        H = panel_h();
        lock_pick = true;
        ntabs = 1;
        open_tab(0);
        preview_png(std::string(argv[2]) + "/lock.png", W, H, S, [](cairo_t* cr) { paint_picker(cr); });
        return 0;
    }
    if (cmd == "--selftest") { selftest(); return 0; }
    fprintf(stderr, "usage: nwall [set FILE | pick]\n");
    return 2;
}
