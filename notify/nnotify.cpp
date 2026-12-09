// nnotify: notification daemon (org.freedesktop.Notifications) for niri-dots.
// D-Bus activated on the first notification. Cards stack top-right under the bar;
// the bar talks to org.niridots.Notifications for Do Not Disturb and history.
#include <cairo.h>
#include <pango/pangocairo.h>
#include <sdbus-c++/sdbus-c++.h>
#include <wayland-client.h>
#include "icons.hpp"
#include "shm.hpp"
#include "preview.hpp"
#include "font.hpp"
#include "theme.hpp"
#include "hidpi.hpp"
#include "session.hpp"
#define namespace namespace_  // the generated header uses a C++ keyword as a parameter name
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <string>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
struct Strings {
    std::string server = "nnotify", vendor = "niri-dots", version = "1.0", spec = "1.2";
    std::string icon_fallback = "󰂚";
} txt;

struct Config {
    double app_pt = 8.5;      // app name line
    double title_pt = 10.5;   // summary
    double body_pt = 9.5;     // body
    double icon_pt = 18;      // fallback glyph
    int width = 360;
    int margin_top = 8;       // gap under the bar
    int margin_right = 10;
    int pad = 12;
    int gap = 8;              // between cards
    int icon = 40;
    int icon_gap = 12;
    int line_gap = 2;
    int radius = 12;
    int line_w = 1;
    int body_lines = 3;
    int max_visible = 4;
    int timeout_ms = 5000;    // when the app asks for the default
    int history_max = 50;
    std::string history_file = "nnotify-history.json";  // in $XDG_RUNTIME_DIR: kept over a restart, gone at logout (texts can be private)
    std::string icon_theme = "";  // empty: the GTK icon theme from settings.ini
} cfg;

// Sizes that hold text grow with font.scale above 100 % (common/font.hpp).
void fit_sizes() {
    static const Config d = cfg;
    grow_sizes({{&cfg.width, d.width}, {&cfg.pad, d.pad}, {&cfg.gap, d.gap}, {&cfg.icon, d.icon}, {&cfg.icon_gap, d.icon_gap}, {&cfg.line_gap, d.line_gap}});
}

constexpr const char* FDO = "org.freedesktop.Notifications";
constexpr const char* OWN = "org.niridots.Notifications";

// ── notifications ────────────────────────────────────────────────────────────
struct Note {
    uint32_t id;
    std::string app, summary, body;
    cairo_surface_t* icon = nullptr;
    bool critical = false;
    int64_t expire = 0;  // CLOCK_MONOTONIC ms, 0 = stays until clicked
    int h = 0, y = 0;    // card height and offset, set while drawing
};
struct Past { uint32_t id; std::string app, summary, body; int64_t time; };

std::deque<Note> shown;
std::deque<Past> history;
uint32_t last_id;
bool dnd, dirty;
std::unique_ptr<sdbus::IObject> obj;
IconTheme icons{cfg.icon_theme.empty() ? default_icon_theme() : cfg.icon_theme, cfg.icon};

int64_t now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

using ImageData = sdbus::Struct<int32_t, int32_t, int32_t, bool, int32_t, int32_t, std::vector<uint8_t>>;

// Raw pixels from the image-data hint; validated because any app can send anything.
cairo_surface_t* from_image_data(const ImageData& d) {
    auto& [w, h, stride, alpha, bits, ch, px] = d;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || bits != 8 || (ch != 3 && ch != 4) || (alpha && ch != 4)) return nullptr;
    if (stride < w * ch || px.size() < size_t(stride) * (h - 1) + size_t(w) * ch) return nullptr;
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_surface_flush(s);
    auto* dst = cairo_image_surface_get_data(s);
    int ds = cairo_image_surface_get_stride(s);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t* p = px.data() + size_t(y) * stride + size_t(x) * ch;
            uint32_t a = alpha ? p[3] : 255;  // cairo wants premultiplied ARGB
            uint32_t r = p[0] * a / 255, g = p[1] * a / 255, b = p[2] * a / 255;
            reinterpret_cast<uint32_t*>(dst + y * ds)[x] = a << 24 | r << 16 | g << 8 | b;
        }
    cairo_surface_mark_dirty(s);
    return s;
}

// Icon string: file:// URI, absolute path or theme icon name.
cairo_surface_t* resolve_icon(const std::string& s) {
    if (s.empty()) return nullptr;
    std::string path;
    if (s.starts_with("file://")) {
        if (char* fn = g_filename_from_uri(s.c_str(), nullptr, nullptr)) { path = fn; g_free(fn); }
    } else path = icons.find(s);
    return path.empty() ? nullptr : render_icon(path, cfg.icon);
}

cairo_surface_t* pick_icon(const std::string& app_icon, const std::map<std::string, sdbus::Variant>& hints) {
    for (auto k : {"image-data", "image_data", "icon_data"})
        if (auto it = hints.find(k); it != hints.end() && it->second.containsValueOfType<ImageData>())
            if (auto* s = from_image_data(it->second.get<ImageData>())) return to_square(s, cfg.icon, true);
    for (auto k : {"image-path", "image_path"})
        if (auto it = hints.find(k); it != hints.end() && it->second.containsValueOfType<std::string>())
            if (auto* s = resolve_icon(it->second.get<std::string>())) return s;
    if (auto* s = resolve_icon(app_icon)) return s;
    if (auto it = hints.find("desktop-entry"); it != hints.end() && it->second.containsValueOfType<std::string>())
        return resolve_icon(it->second.get<std::string>());
    return nullptr;
}

std::string history_path() { return runtime_dir() + "/" + cfg.history_file; }

void history_save() {
    nlohmann::json j = nlohmann::json::array();
    for (auto& p : history) j.push_back({p.id, p.app, p.summary, p.body, p.time});
    std::string tmp = history_path() + ".tmp";
    std::ofstream(tmp) << j.dump();
    rename(tmp.c_str(), history_path().c_str());
}

void history_load() {  // our own file; anything unreadable in it is skipped
    std::ifstream f(history_path());
    nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    if (!j.is_array()) return;
    for (auto& e : j) {
        try { history.push_back({e.at(0).get<uint32_t>(), e.at(1), e.at(2), e.at(3), e.at(4).get<int64_t>()}); }
        catch (const nlohmann::json::exception&) { continue; }
        last_id = std::max(last_id, history.back().id);  // new ids go on from there
    }
}

void emit_changed() {  // every history change ends here
    history_save();
    obj->emitSignal("Changed").onInterface(OWN).withArguments(dnd, uint32_t(history.size()));
}

void close_note(uint32_t id, uint32_t reason) {  // reason: 1 expired, 2 dismissed, 3 closed by app
    auto it = std::find_if(shown.begin(), shown.end(), [&](auto& n) { return n.id == id; });
    if (it == shown.end()) return;
    if (it->icon) cairo_surface_destroy(it->icon);
    shown.erase(it);
    dirty = true;
    obj->emitSignal("NotificationClosed").onInterface(FDO).withArguments(id, reason);
}

uint32_t notify(const std::string& app, uint32_t replaces, const std::string& app_icon, const std::string& summary,
                const std::string& body, const std::map<std::string, sdbus::Variant>& hints, int32_t timeout) {
    Note n{replaces ? replaces : ++last_id, app, summary, body};
    if (auto it = hints.find("urgency"); it != hints.end() && it->second.containsValueOfType<uint8_t>())
        n.critical = it->second.get<uint8_t>() == 2;
    bool transient = false;
    if (auto it = hints.find("transient"); it != hints.end() && it->second.containsValueOfType<bool>())
        transient = it->second.get<bool>();
    int ms = timeout < 0 ? cfg.timeout_ms : timeout;
    n.expire = n.critical || ms == 0 ? 0 : now_ms() + ms;

    if (!transient) {
        auto past = std::find_if(history.begin(), history.end(), [&](auto& p) { return p.id == n.id; });
        if (past != history.end()) history.erase(past);
        history.push_front({n.id, app, summary, body, int64_t(time(nullptr))});
        if (history.size() > size_t(cfg.history_max)) history.pop_back();
    }
    if (!dnd || n.critical) {
        n.icon = pick_icon(app_icon, hints);
        auto old = std::find_if(shown.begin(), shown.end(), [&](auto& o) { return o.id == n.id; });
        if (old != shown.end()) {  // replace in place
            if (old->icon) cairo_surface_destroy(old->icon);
            *old = n;
        } else {
            shown.push_front(n);
            while (shown.size() > size_t(cfg.max_visible)) close_note(shown.back().id, 1);
        }
        dirty = true;
    }
    emit_changed();
    return n.id;
}

// ── wayland ──────────────────────────────────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
zwlr_layer_shell_v1* lsh;
wl_seat* seat;
wl_pointer* ptr;
wl_surface* surf;
zwlr_layer_surface_v1* lsurf;
int W, H, want_h;
double S = 1;    // ui scale from the theme; W/H are logical, BW/BH the buffer in pixels
int BW, BH;
bool configured;

Buf bufs[2];
Scale sc;    // surf's screen scale (hidpi.hpp)
int SW, SH;  // surf's size in logical px; BW x BH is its buffer

const zwlr_layer_surface_v1_listener lsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        SW = w; SH = h; BW = sc.px(w); BH = sc.px(h); W = int(w / S); H = int(h / S); configured = true; dirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { configured = false; },
};

void destroy_surface() {
    if (lsurf) zwlr_layer_surface_v1_destroy(lsurf);
    scale_detach(sc);
    if (surf) wl_surface_destroy(surf);
    lsurf = nullptr; surf = nullptr; configured = false;
    for (auto& b : bufs) buf_free(b);
}

// Lays out text in width w; lines > 0 caps the line count. Returns the pixel height.
int layout(PangoLayout* L, const std::string& markup, int w, int lines) {
    pango_layout_set_width(L, w * PANGO_SCALE);
    pango_layout_set_height(L, -lines);
    pango_layout_set_markup(L, markup.c_str(), -1);
    int pw, ph;
    pango_layout_get_pixel_size(L, &pw, &ph);
    return ph;
}

int text_w() { return cfg.width - 2 * cfg.pad - cfg.icon - cfg.icon_gap; }

// Measures every card with a scratch surface; returns the total height.
int measure() {
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t* cr = cairo_create(s);
    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    pango_layout_set_wrap(L, PANGO_WRAP_WORD_CHAR);
    int y = 0;
    for (auto& n : shown) {
        set_font(L, cfg.app_pt);
        int th = layout(L, esc(n.app), text_w(), 1) + cfg.line_gap;
        set_font(L, cfg.title_pt, true);
        th += layout(L, esc(n.summary), text_w(), 2);
        if (!n.body.empty()) {
            set_font(L, cfg.body_pt);
            th += cfg.line_gap + layout(L, esc(n.body), text_w(), cfg.body_lines);
        }
        n.h = 2 * cfg.pad + std::max(th, cfg.icon);
        n.y = y;
        y += n.h + cfg.gap;
    }
    g_object_unref(L);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    return y ? y - cfg.gap : 0;
}

// Everything on the surface into cr: the screen buffer, or a --preview PNG.
void paint(cairo_t* cr) {
    cairo_scale(cr, S, S);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    pango_layout_set_wrap(L, PANGO_WRAP_WORD_CHAR);
    int p = cfg.pad, tx = p + cfg.icon + cfg.icon_gap;
    for (auto& n : shown) {
        double lw = cfg.line_w;
        round_rect(cr, lw / 2, n.y + lw / 2, W - lw, n.h - lw, cfg.radius);
        rgb(cr, pal.surface);
        cairo_fill_preserve(cr);
        rgb(cr, pal.border);  // critical: its title and icon say so, not a frame
        cairo_set_line_width(cr, lw);
        cairo_stroke(cr);

        double iy = n.y + p;
        if (n.icon) {
            cairo_save(cr);
            round_rect(cr, p, iy, cfg.icon, cfg.icon, cfg.radius / 2.0);
            cairo_clip(cr);
            cairo_set_source_surface(cr, n.icon, p, iy);
            cairo_paint(cr);
            cairo_restore(cr);
        } else {
            set_font(L, cfg.icon_pt);
            int gh = layout(L, txt.icon_fallback, cfg.icon, 1);
            pango_layout_set_alignment(L, PANGO_ALIGN_CENTER);
            rgb(cr, n.critical ? pal.warn : pal.accent);
            cairo_move_to(cr, p, iy + (cfg.icon - gh) / 2.0);
            pango_cairo_show_layout(cr, L);
            pango_layout_set_alignment(L, PANGO_ALIGN_LEFT);
        }

        double y = n.y + p;
        set_font(L, cfg.app_pt);
        int ah = layout(L, esc(n.app), text_w(), 1);
        rgb(cr, pal.muted);
        cairo_move_to(cr, tx, y);
        pango_cairo_show_layout(cr, L);
        y += ah + cfg.line_gap;
        set_font(L, cfg.title_pt, true);
        int sh = layout(L, esc(n.summary), text_w(), 2);
        rgb(cr, n.critical ? pal.warn : pal.text);
        cairo_move_to(cr, tx, y);
        pango_cairo_show_layout(cr, L);
        y += sh + cfg.line_gap;
        if (!n.body.empty()) {
            set_font(L, cfg.body_pt);
            layout(L, esc(n.body), text_w(), cfg.body_lines);
            rgb(cr, pal.muted);
            cairo_move_to(cr, tx, y);
            pango_cairo_show_layout(cr, L);
        }
    }
    g_object_unref(L);
}

void draw() {
    dirty = false;
    int h = measure();
    if (h == 0) { destroy_surface(); return; }
    if (!surf) {
        surf = wl_compositor_create_surface(comp);
        lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "nnotify");
        zwlr_layer_surface_v1_set_anchor(lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_margin(lsurf, int(cfg.margin_top * S), int(cfg.margin_right * S), 0, 0);
        zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_lis, nullptr);
        scale_attach(sc, surf, [](Scale&) { BW = sc.px(SW); BH = sc.px(SH); dirty = true; });
        want_h = 0;
    }
    if (h != want_h) {  // new size: wait for the configure before drawing
        want_h = h;
        configured = false;
        zwlr_layer_surface_v1_set_size(lsurf, int(cfg.width * S), int(h * S));
        wl_surface_commit(surf);
        return;
    }
    if (!configured) return;
    Buf* b = get_buf(shm, bufs, BW, BH);
    if (!b) { dirty = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, BW, BH, BW * 4);
    cairo_t* cr = cairo_create(cs);
    cairo_scale(cr, double(BW) / SW, double(BH) / SH);  // the screen's scale; paint adds the ui scale
    paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    wl_surface_attach(surf, b->b, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, BW, BH);
    scale_show(sc, SW, SH);
    wl_surface_commit(surf);
    b->busy = true;
}

double ptr_y;

const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t y) { ptr_y = wl_fixed_to_double(y) / S; },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) {},
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t, wl_fixed_t y) { ptr_y = wl_fixed_to_double(y) / S; },
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t st) {
        if (st != WL_POINTER_BUTTON_STATE_PRESSED || button != BTN_LEFT) return;
        for (auto& n : shown)
            if (ptr_y >= n.y && ptr_y < n.y + n.h) { close_note(n.id, 2); return; }  // click dismisses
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

const wl_seat_listener seat_lis = {
    .capabilities = [](void*, wl_seat* s, uint32_t caps) {
        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) { ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(ptr, &ptr_lis, nullptr); }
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
        else if (i == wl_seat_interface.name && !seat) {
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, std::min(ver, 5u));
            wl_seat_add_listener(seat, &seat_lis, nullptr);
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t) {},
};

// ── expiry timer ─────────────────────────────────────────────────────────────
int tfd = -1;

void arm_timer() {
    int64_t next = 0;
    for (auto& n : shown) if (n.expire && (!next || n.expire < next)) next = n.expire;
    itimerspec t{};
    if (next) {
        int64_t d = std::max<int64_t>(1, next - now_ms());
        t.it_value = {d / 1000, (d % 1000) * 1000000L};
    }
    timerfd_settime(tfd, 0, &t, nullptr);
}

void expire() {
    int64_t t = now_ms();
    std::vector<uint32_t> done;
    for (auto& n : shown) if (n.expire && n.expire <= t) done.push_back(n.id);
    for (auto id : done) close_note(id, 1);
}

void selftest() {
    ImageData ok{2, 1, 8, true, 8, 4, {255, 0, 0, 255, 0, 0, 255, 128}};
    cairo_surface_t* s = from_image_data(ok);
    assert(s);
    auto* px = reinterpret_cast<uint32_t*>(cairo_image_surface_get_data(s));
    assert(px[0] == 0xffff0000u && px[1] == 0x80000080u);  // opaque red, half-transparent blue premultiplied
    cairo_surface_destroy(s);
    ImageData short_data{4, 4, 16, true, 8, 4, {1, 2, 3}};
    assert(!from_image_data(short_data));  // pixel buffer smaller than claimed: rejected
    ImageData bad{2, 2, 6, true, 8, 3, std::vector<uint8_t>(12)};
    assert(!from_image_data(bad));  // alpha with 3 channels: rejected
    puts("selftest ok");
}

// `nnotify --preview DIR`: a short, a long and a critical notification stacked; nothing shown, no D-Bus.
void preview(const std::string& dir) {
    load_theme();
    fit_sizes();
    S = ui_scale("notify");
    shown.push_back({1, "Telegram", "Sam", "Are we still on for tonight?", nullptr, false, 0});
    shown.push_back({2, "Firefox", "Download finished — a rather long summary that has to wrap or stop",
                     "ubuntu-24.04-desktop-amd64.iso was saved to Downloads. Open the folder to see it, or click to open the file now.", nullptr, false, 0});
    shown.push_back({3, "niri-dots", "Battery low", "5 % left — plug in now", nullptr, true, 0});
    W = cfg.width;
    H = measure();
    preview_png(dir + "/stack.png", W, H, S, [](cairo_t* cr) { paint(cr); });
}

int main(int argc, char** argv) {
    if (argc > 2 && std::string(argv[1]) == "--preview") { preview(argv[2]); return 0; }
    if (argc > 1 && std::string(argv[1]) == "--selftest") { selftest(); return 0; }

    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nnotify: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lsh) { fprintf(stderr, "nnotify: compositor lacks wl_shm or layer-shell\n"); return 1; }

    load_theme();

    fit_sizes();
    S = ui_scale("notify");
    dnd = session_get("dnd") == "on";  // kept across reboots
    history_load();
    int theme_fd = watch_theme();

    std::unique_ptr<sdbus::IConnection> bus;
    try {
        bus = sdbus::createSessionBusConnection();
        obj = sdbus::createObject(*bus, sdbus::ObjectPath{"/org/freedesktop/Notifications"});
        obj->addVTable(
            sdbus::registerMethod("GetCapabilities").implementedAs([] {
                return std::vector<std::string>{"body", "icon-static", "persistence"};
            }),
            sdbus::registerMethod("Notify").implementedAs(
                [](const std::string& app, uint32_t replaces, const std::string& icon, const std::string& summary,
                   const std::string& body, const std::vector<std::string>&, const std::map<std::string, sdbus::Variant>& hints,
                   int32_t timeout) { return notify(app, replaces, icon, summary, body, hints, timeout); }),
            sdbus::registerMethod("CloseNotification").implementedAs([](uint32_t id) { close_note(id, 3); }),
            sdbus::registerMethod("GetServerInformation").implementedAs([] {
                return std::make_tuple(txt.server, txt.vendor, txt.version, txt.spec);
            }),
            sdbus::registerSignal("NotificationClosed").withParameters<uint32_t, uint32_t>(),
            sdbus::registerSignal("ActionInvoked").withParameters<uint32_t, std::string>())
            .forInterface(FDO);
        obj->addVTable(
            sdbus::registerMethod("State").implementedAs([] { return std::make_tuple(dnd, uint32_t(history.size())); }),
            sdbus::registerMethod("SetDnd").implementedAs([](bool on) { dnd = on; session_set("dnd", on ? "on" : "off"); emit_changed(); }),
            sdbus::registerMethod("History").implementedAs([] {
                std::vector<sdbus::Struct<uint32_t, std::string, std::string, std::string, int64_t>> v;
                for (auto& p : history) v.push_back({p.id, p.app, p.summary, p.body, p.time});
                return v;
            }),
            sdbus::registerMethod("Clear").implementedAs([] { history.clear(); emit_changed(); }),
            sdbus::registerSignal("Changed").withParameters<bool, uint32_t>())
            .forInterface(OWN);
        bus->requestName(sdbus::ServiceName{FDO});
    } catch (const sdbus::Error& e) {
        fprintf(stderr, "nnotify: %s (is another notification daemon running?)\n", e.what());
        return 1;
    }

    tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    for (;;) {
        while (bus->processPendingEvent()) {}
        wl_display_dispatch_pending(dpy);
        if (dirty) { draw(); arm_timer(); }
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        auto pd = bus->getEventLoopPollData();
        pollfd fds[5] = {{wl_display_get_fd(dpy), POLLIN, 0}, {pd.fd, pd.events, 0}, {pd.eventFd, POLLIN, 0}, {tfd, POLLIN, 0}, {theme_fd, POLLIN, 0}};
        if (poll(fds, 5, pd.getPollTimeout()) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        if (fds[3].revents & POLLIN) {
            uint64_t n;
            (void)!read(tfd, &n, sizeof n);
            expire();
        }
        if ((fds[4].revents & POLLIN) && theme_changed(theme_fd)) {  // new colours / font / size: re-measure and redraw
            load_theme();
            fit_sizes();
                    S = ui_scale("notify");
            want_h = 0;
            dirty = true;
        }
    }
    return 1;  // wayland went away
}
