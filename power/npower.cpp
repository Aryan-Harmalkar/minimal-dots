// npower: power menu for niri-dots (Ctrl+Alt+Delete). Runs only while open.
// Lock, suspend, log out, restart, shut down; the last three need a second press.
#include <cairo.h>
#include <pango/pangocairo.h>
#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "font.hpp"
#include "theme.hpp"
#include "xdg.hpp"
#define namespace namespace_  // the generated header uses a C++ keyword as a parameter name
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

using json = nlohmann::json;

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
enum Action { LOCK, SUSPEND, RELOAD, LOGOUT, REBOOT, POWEROFF, ACTION_COUNT };

struct Strings {
    std::string labels[ACTION_COUNT] = {"Lock", "Suspend", "Restart dotfiles", "Log out", "Restart", "Shut down"};
    std::string icons[ACTION_COUNT] = {"󰌾", "󰤄", "󰑓", "󰍃", "󰜉", "󰐥"};
    std::string keys[ACTION_COUNT] = {"L", "S", "D", "E", "R", "P"};  // shown under the labels
    std::string confirm[ACTION_COUNT] = {"", "", "", "Press again to log out", "Press again to restart", "Press again to shut down"};
} txt;

struct Config {
    double icon_pt = 26, label_pt = 11, key_pt = 8.5;
    int btn = 96, gap = 28;            // button diameter, least space between buttons
    int label_space = 24;              // least space between two labels; the gap grows to keep it
    int label_gap = 12, key_gap = 2, confirm_gap = 28;
    int ring_w = 2;                    // selection ring
    double dim = 0.72;                 // background darkening (labels must stay readable on bright wallpapers)
    int confirm_s = 4;                 // seconds a dangerous action stays armed
    xkb_keysym_t hotkeys[ACTION_COUNT] = {XKB_KEY_l, XKB_KEY_s, XKB_KEY_d, XKB_KEY_e, XKB_KEY_r, XKB_KEY_p};
    bool needs_confirm[ACTION_COUNT] = {false, false, false, true, true, true};
    std::string locker = "nlock";  // niri finds it on $PATH
    // "Restart dotfiles": niri reloads its config and these restart (found on $PATH, started through niri)
    std::vector<std::string> daemons = {"nbar", "nwall", "nidle", "nclip", "nnotify"};
    int stop_wait_ms = 2000;       // then SIGKILL whatever is still running
} cfg;

// ── actions ──────────────────────────────────────────────────────────────────
json niri(const json& req) {
    const char* p = getenv("NIRI_SOCKET");
    int fd = p ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (p) strncpy(a.sun_path, p, sizeof a.sun_path - 1);
    std::string reply;
    if (fd >= 0 && connect(fd, (sockaddr*)&a, sizeof a) == 0) {
        std::string s = req.dump() + "\n";
        if (write(fd, s.data(), s.size()) == ssize_t(s.size())) {
            char b[512];
            for (ssize_t n; reply.find('\n') == std::string::npos && (n = read(fd, b, sizeof b)) > 0;) reply.append(b, n);
        }
    } else fprintf(stderr, "npower: no niri socket\n");
    if (fd >= 0) close(fd);
    return json::parse(reply, nullptr, false);
}

void logind(const char* method) {  // polkit allows these for the active session
    try {
        auto bus = sdbus::createSystemBusConnection();
        auto mgr = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.login1"}, sdbus::ObjectPath{"/org/freedesktop/login1"});
        mgr->callMethod(method).onInterface("org.freedesktop.login1.Manager").withArguments(false);
    } catch (const sdbus::Error& e) { fprintf(stderr, "npower: %s: %s\n", method, e.what()); }
}

std::vector<pid_t> pids_named(const std::string& name) {
    std::vector<pid_t> v;
    for (auto& e : std::filesystem::directory_iterator("/proc")) {
        pid_t pid = atoi(e.path().filename().c_str());
        std::ifstream f(e.path() / "comm");
        std::string comm;
        if (pid > 0 && pid != getpid() && std::getline(f, comm) && comm == name) v.push_back(pid);
    }
    return v;
}

// Reload niri's config and restart the background programs, for when something got stuck.
void restart_dotfiles() {
    niri({{"Action", {{"LoadConfigFile", json::object()}}}});
    for (auto& d : cfg.daemons) for (pid_t p : pids_named(d)) kill(p, SIGTERM);
    for (int waited = 0; waited < cfg.stop_wait_ms; waited += 50) {
        bool any = false;
        for (auto& d : cfg.daemons) any = any || !pids_named(d).empty();
        if (!any) break;
        usleep(50000);
    }
    for (auto& d : cfg.daemons) for (pid_t p : pids_named(d)) kill(p, SIGKILL);
    for (auto& d : cfg.daemons) niri({{"Action", {{"Spawn", {{"command", {d}}}}}}});
}

void run(Action a) {
    switch (a) {
    case LOCK: niri({{"Action", {{"Spawn", {{"command", {cfg.locker}}}}}}}); break;
    case SUSPEND: logind("Suspend"); break;  // nidle locks before the sleep goes through
    case RELOAD: restart_dotfiles(); break;
    case LOGOUT: niri({{"Action", {{"Quit", {{"skip_confirmation", true}}}}}}); break;
    case REBOOT: logind("Reboot"); break;
    case POWEROFF: logind("PowerOff"); break;
    default: break;
    }
}

// ── state ────────────────────────────────────────────────────────────────────
int gap = cfg.gap;  // even spacing wide enough for the longest label (set when drawing)
int sel = LOCK;
int armed = -1;
time_t armed_at;
bool dirty = true, running = true;
Action chosen = ACTION_COUNT;  // run after the overlay is gone

// Returns true when the press should run the action now (dangerous ones need a second press).
bool press(int a, time_t now) {
    if (!cfg.needs_confirm[a] || (armed == a && now - armed_at <= cfg.confirm_s)) return true;
    armed = a;
    armed_at = now;
    return false;
}

void activate(int a) {
    sel = a;
    dirty = true;
    if (!press(a, time(nullptr))) return;
    chosen = Action(a);
    running = false;
}

// ── wayland ──────────────────────────────────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
wl_seat* seat;
zwlr_layer_shell_v1* lsh;
wl_surface* surf;
zwlr_layer_surface_v1* lsurf;
int W, H;
bool configured;
double S = 1;    // ui scale from the theme; W/H are logical, BW/BH the buffer in pixels
int BW, BH;

struct Buf { wl_buffer* b = nullptr; void* data = nullptr; size_t size = 0; int w = 0, h = 0; bool busy = false; };
Buf bufs[2];

const wl_buffer_listener buf_lis = {
    .release = [](void* d, wl_buffer*) { static_cast<Buf*>(d)->busy = false; },
};

Buf* get_buf(int w, int h) {
    for (auto& b : bufs) {
        if (b.busy) continue;
        if (b.b && (b.w != w || b.h != h)) { wl_buffer_destroy(b.b); munmap(b.data, b.size); b = Buf{}; }
        if (!b.b) {
            b.size = size_t(w) * 4 * h;
            int fd = memfd_create("npower", MFD_CLOEXEC);
            if (fd < 0 || ftruncate(fd, b.size) < 0) { if (fd >= 0) close(fd); return nullptr; }
            b.data = mmap(nullptr, b.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (b.data == MAP_FAILED) { close(fd); b = Buf{}; return nullptr; }
            wl_shm_pool* pool = wl_shm_create_pool(shm, fd, b.size);
            b.b = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
            wl_shm_pool_destroy(pool);
            close(fd);
            wl_buffer_add_listener(b.b, &buf_lis, &b);
            b.w = w; b.h = h;
        }
        return &b;
    }
    return nullptr;
}

double row_x0() { return (W - (ACTION_COUNT * cfg.btn + (ACTION_COUNT - 1) * gap)) / 2.0; }
double row_y0() { return (H - cfg.btn) / 2.0; }

int button_at(double x, double y) {
    for (int i = 0; i < ACTION_COUNT; i++) {
        double cx = row_x0() + i * (cfg.btn + gap) + cfg.btn / 2.0, cy = row_y0() + cfg.btn / 2.0;
        if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= cfg.btn * cfg.btn / 4.0) return i;
    }
    return -1;
}

void centred(cairo_t* cr, PangoLayout* L, double cx, double y, const std::string& s, uint32_t c, double pt) {
    set_font(L, pt);
    pango_layout_set_text(L, s.c_str(), -1);
    int w, h;
    pango_layout_get_pixel_size(L, &w, &h);
    rgb(cr, c);
    cairo_move_to(cr, cx - w / 2.0, y);
    pango_cairo_show_layout(cr, L);
}

void draw() {
    dirty = false;
    if (!configured) return;
    Buf* b = get_buf(BW, BH);
    if (!b) { dirty = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, BW, BH, BW * 4);
    cairo_t* cr = cairo_create(cs);
    cairo_scale(cr, S, S);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, cfg.dim);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    PangoLayout* L = pango_cairo_create_layout(cr);
    set_font(L, cfg.label_pt);
    int widest = 0;
    for (auto& l : txt.labels) {
        pango_layout_set_text(L, l.c_str(), -1);
        int lw;
        pango_layout_get_pixel_size(L, &lw, nullptr);
        widest = std::max(widest, lw);
    }
    gap = std::max(cfg.gap, widest - cfg.btn + cfg.label_space);
    double y = row_y0(), r = cfg.btn / 2.0;
    for (int i = 0; i < ACTION_COUNT; i++) {
        double cx = row_x0() + i * (cfg.btn + gap) + r;
        bool is_armed = armed == i;
        cairo_arc(cr, cx, y + r, r, 0, 2 * M_PI);
        rgb(cr, is_armed ? pal.warn : pal.surface);
        cairo_fill(cr);
        if (i == sel) {
            cairo_arc(cr, cx, y + r, r - cfg.ring_w / 2.0, 0, 2 * M_PI);
            rgb(cr, is_armed ? pal.text : pal.accent);
            cairo_set_line_width(cr, cfg.ring_w);
            cairo_stroke(cr);
        }
        set_font(L, cfg.icon_pt);
        pango_layout_set_text(L, txt.icons[i].c_str(), -1);
        int iw, ih;
        pango_layout_get_pixel_size(L, &iw, &ih);
        rgb(cr, is_armed ? pal.surface : i == sel ? pal.accent : pal.text);
        cairo_move_to(cr, cx - iw / 2.0, y + r - ih / 2.0);
        pango_cairo_show_layout(cr, L);
        double ly = y + cfg.btn + cfg.label_gap;
        centred(cr, L, cx, ly, txt.labels[i], i == sel ? pal.accent : pal.text, cfg.label_pt);
        int lh;
        pango_layout_get_pixel_size(L, nullptr, &lh);
        centred(cr, L, cx, ly + lh + cfg.key_gap, txt.keys[i], pal.text, cfg.key_pt);
    }
    if (armed >= 0) {
        double cy = y + cfg.btn + cfg.label_gap + cfg.confirm_gap * 2;
        centred(cr, L, W / 2.0, cy, txt.confirm[armed], pal.warn, cfg.label_pt);
    }
    g_object_unref(L);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    wl_surface_attach(surf, b->b, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, BW, BH);
    wl_surface_commit(surf);
    b->busy = true;
}

xkb_context* xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
xkb_keymap* keymap;
xkb_state* kstate;

void handle_key(uint32_t code) {
    xkb_keysym_t sym = xkb_state_key_get_one_sym(kstate, code);
    switch (sym) {
    case XKB_KEY_Escape: running = false; return;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space: activate(sel); return;
    case XKB_KEY_Left: case XKB_KEY_h: case XKB_KEY_ISO_Left_Tab: sel = (sel + ACTION_COUNT - 1) % ACTION_COUNT; break;
    case XKB_KEY_Right: case XKB_KEY_Tab: sel = (sel + 1) % ACTION_COUNT; break;
    default:
        for (int i = 0; i < ACTION_COUNT; i++)
            if (sym == cfg.hotkeys[i] || sym == xkb_keysym_to_upper(cfg.hotkeys[i])) { activate(i); return; }
        return;
    }
    if (armed != sel) armed = -1;  // moving away disarms
    dirty = true;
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
    .leave = [](void*, wl_keyboard*, uint32_t, wl_surface*) {},
    .key = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t st) {
        if (kstate && st == WL_KEYBOARD_KEY_STATE_PRESSED) handle_key(key + 8);
    },
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t group) {
        if (kstate) xkb_state_update_mask(kstate, dep, lat, lck, 0, 0, group);
    },
    .repeat_info = [](void*, wl_keyboard*, int32_t, int32_t) {},
};

double px, py;
const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t x, wl_fixed_t y) { px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S; },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) {},
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S;
        int i = button_at(px, py);
        if (i >= 0 && i != sel) { sel = i; if (armed != sel) armed = -1; dirty = true; }
    },
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t st) {
        if (st != WL_POINTER_BUTTON_STATE_PRESSED || button != BTN_LEFT) return;
        int i = button_at(px, py);
        if (i >= 0) activate(i);
        else running = false;  // click on the background closes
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
        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) { ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(ptr, &ptr_lis, nullptr); }
    },
    .name = [](void*, wl_seat*, const char*) {},
};

const zwlr_layer_surface_v1_listener lsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        BW = w; BH = h; W = int(w / S); H = int(h / S); configured = true; dirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { running = false; },
};

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
        std::string i = iface;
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

void selftest() {
    armed = -1;
    assert(press(LOCK, 100) && press(SUSPEND, 100) && press(RELOAD, 100));  // safe actions run at once
    assert(pids_named("no-such-program-xyz").empty() && pids_named("npower").empty());  // never matches itself
    assert(!press(POWEROFF, 100) && armed == POWEROFF);  // first press only arms
    assert(press(POWEROFF, 100 + cfg.confirm_s));        // second press in time runs
    armed = -1;
    assert(!press(REBOOT, 100) && !press(REBOOT, 100 + cfg.confirm_s + 1));  // too late: arms again instead
    assert(!press(LOGOUT, 200) && armed == LOGOUT);  // arming another action replaces the old one
    W = 1000; H = 600;
    double cx = row_x0() + cfg.btn / 2.0, cy = row_y0() + cfg.btn / 2.0;
    assert(button_at(cx, cy) == 0 && button_at(cx + cfg.btn + gap, cy) == 1 && button_at(0, 0) == -1);
    puts("selftest ok");
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--selftest") { selftest(); return 0; }
    int lock = open((runtime_dir() + "/npower.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) != 0) {  // second Ctrl+Alt+Delete closes the open menu
        char b[16] = {};
        if (pread(lock, b, sizeof b - 1, 0) > 0 && atoi(b) > 0) kill(atoi(b), SIGTERM);
        return 0;
    }
    std::string pid = std::to_string(getpid());
    if (lock >= 0 && (ftruncate(lock, 0) != 0 || pwrite(lock, pid.data(), pid.size(), 0) < 0)) perror("npower: lock");
    load_theme();
    S = ui_scale("power");

    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "npower: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lsh) { fprintf(stderr, "npower: compositor lacks wl_shm or layer-shell\n"); return 1; }

    surf = wl_compositor_create_surface(comp);
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "npower");
    zwlr_layer_surface_v1_set_anchor(lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(lsurf, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_lis, nullptr);
    wl_surface_commit(surf);

    int tick = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);  // to drop an expired confirmation
    itimerspec second{{1, 0}, {1, 0}};
    timerfd_settime(tick, 0, &second, nullptr);
    while (running) {
        wl_display_dispatch_pending(dpy);
        if (dirty) draw();
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        pollfd fds[2] = {{wl_display_get_fd(dpy), POLLIN, 0}, {tick, POLLIN, 0}};
        if (poll(fds, 2, -1) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        if (fds[1].revents & POLLIN) {
            uint64_t n;
            (void)!read(tick, &n, sizeof n);
            if (armed >= 0 && time(nullptr) - armed_at > cfg.confirm_s) { armed = -1; dirty = true; }
        }
    }
    zwlr_layer_surface_v1_destroy(lsurf);  // close the menu before locking or suspending
    wl_surface_destroy(surf);
    wl_display_roundtrip(dpy);
    if (chosen != ACTION_COUNT) run(chosen);
    return 0;
}
