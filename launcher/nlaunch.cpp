// nlaunch: app launcher for niri. Starts on Mod+Space, exits after launching,
// so it costs nothing while closed. Raw Wayland layer-shell + cairo/pango.
//   type to fuzzy-search apps · "2+3*4" calculates (Enter copies) · ">cmd" runs a command
#include <cairo.h>
#include <pango/pangocairo.h>
#include <nlohmann/json.hpp>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "icons.hpp"
#include "shm.hpp"
#include "preview.hpp"
#include "wheel.hpp"
#include "font.hpp"
#include "theme.hpp"
#include "hidpi.hpp"
#define namespace namespace_  // the generated header uses a C++ keyword as a parameter name
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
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
namespace fs = std::filesystem;

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
struct Strings {
    std::string placeholder = "Search apps…", no_results = "No matches";
    std::string search = "󰍉", calc = "󰃬", run = "", app_fallback = "󰀻";
    std::string copy_hint = "Enter to copy", run_hint = "Enter to run";
    std::string run_prefix = ">";
} txt;

struct Config {
    double text_pt = 12;     // query, app names
    double small_pt = 9;     // hints, generic names
    double icon_pt = 14;     // glyph icons
    int width = 560;
    int margin_top = 180;    // distance from the top of the screen
    int screen_margin = 24;  // a short screen: at least this much free around it (the margin and then the size give way)
    int pad = 12;
    int input_h = 46;
    int rows = 8;
    int row_h = 40;
    int icon = 26;           // app icon size
    int gap = 12;            // icon to text, text to hint
    int radius = 14, row_radius = 8;
    int caret_w = 2;
    int line_w = 1;
    double freq_weight = 60; // rank boost per doubling of launch count
    std::string terminal = getenv("TERMINAL") ? getenv("TERMINAL") : "kitty";  // for Terminal=true apps
    std::string icon_theme = "";             // empty: the GTK icon theme from settings.ini
    std::string state = "nlaunch";           // under $XDG_STATE_HOME
} cfg;

// Sizes that hold text grow with font.scale above 100 % (common/font.hpp).
void fit_sizes() {
    static const Config d = cfg;
    grow_sizes({{&cfg.width, d.width}, {&cfg.input_h, d.input_h}, {&cfg.row_h, d.row_h}, {&cfg.icon, d.icon}, {&cfg.gap, d.gap}, {&cfg.pad, d.pad}});
}

// ── small helpers ────────────────────────────────────────────────────────────

std::string lower(std::string s) {
    for (auto& c : s) c = std::tolower((unsigned char)c);
    return s;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> v;
    std::stringstream ss(s);
    for (std::string x; std::getline(ss, x, sep);) if (!x.empty()) v.push_back(x);
    return v;
}

// Desktop Exec field codes (%f %U …) are dropped; %% becomes %.
std::string strip_field_codes(const std::string& e) {
    std::string r;
    for (size_t i = 0; i < e.size(); i++) {
        if (e[i] != '%' || i + 1 == e.size()) { r += e[i]; continue; }
        if (e[++i] == '%') r += '%';
    }
    while (!r.empty() && r.back() == ' ') r.pop_back();
    return r;
}

// Score how well query q matches s (both lower-case); -1 = no match.
// fuzzy: also accept the letters in order with gaps (names only; keywords would match everything).
int match(const std::string& q, const std::string& s, bool fuzzy = true) {
    if (q.empty()) return 0;
    size_t pos = s.find(q);
    if (pos == 0) return 1000 - int(s.size());
    if (pos != std::string::npos) return (std::isalnum((unsigned char)s[pos - 1]) ? 600 : 800) - int(pos);
    if (!fuzzy) return -1;
    size_t j = 0;
    int gaps = 0, last = -1;
    for (size_t i = 0; i < s.size() && j < q.size(); i++)
        if (s[i] == q[j]) { if (last >= 0) gaps += int(i) - last - 1; last = int(i); j++; }
    return j == q.size() ? std::max(1, 300 - gaps) : -1;
}

// ── calculator: + - * / % ^ and parentheses ──────────────────────────────────
struct Calc {
    const std::string& s;
    size_t i = 0;
    bool ok = true;
    void ws() { while (i < s.size() && s[i] == ' ') i++; }
    bool eat(char c) { ws(); if (i < s.size() && s[i] == c) { i++; return true; } return false; }
    double primary() {
        if (eat('(')) { double v = expr(); if (!eat(')')) ok = false; return v; }
        ws();
        size_t start = i;
        while (i < s.size() && (std::isdigit((unsigned char)s[i]) || s[i] == '.')) i++;
        char* end = nullptr;
        double v = std::strtod(s.c_str() + start, &end);  // stod would throw on "." and crash the launcher
        if (start == i || end != s.c_str() + i) ok = false;
        return v;
    }
    double unary() { if (eat('-')) return -unary(); if (eat('+')) return unary(); return primary(); }
    double power() { double b = unary(); return eat('^') ? std::pow(b, power()) : b; }
    double term() {
        double v = power();
        for (;;) {
            if (eat('*')) v *= power();
            else if (eat('/')) v /= power();
            else if (eat('%')) v = std::fmod(v, power());
            else return v;
        }
    }
    double expr() {
        double v = term();
        for (;;) {
            if (eat('+')) v += term();
            else if (eat('-')) v -= term();
            else return v;
        }
    }
};

std::optional<std::string> calculate(const std::string& q) {
    if (q.find_first_of("+-*/%^(") == std::string::npos || q.find_first_of("0123456789") == std::string::npos) return {};
    if (q.find_first_not_of("0123456789.+-*/%^() ") != std::string::npos) return {};
    Calc c{q};
    double v = c.expr();
    c.ws();
    if (!c.ok || c.i != q.size() || !std::isfinite(v)) return {};
    char b[64];
    snprintf(b, sizeof b, "%.10g", v);
    return std::string(b);
}

// ── desktop entries ──────────────────────────────────────────────────────────
struct App {
    std::string id, name, generic, keywords, exec, icon;
    std::string lname, lgeneric, lkeywords, lexec;
    bool terminal = false;
    int count = 0;
};
std::vector<App> apps;

bool shown_here(const std::string& only, const std::string& not_in) {
    auto desk = split(getenv("XDG_CURRENT_DESKTOP") ? getenv("XDG_CURRENT_DESKTOP") : "", ':');
    auto in = [&](const std::string& list) {
        for (auto& d : split(list, ';')) if (std::find(desk.begin(), desk.end(), d) != desk.end()) return true;
        return false;
    };
    return (only.empty() || in(only)) && !in(not_in);
}

bool parse_desktop(const fs::path& p, App& a) {
    std::ifstream f(p);
    std::map<std::string, std::string> k;
    bool group = false;
    for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line[0] == '[') { group = line == "[Desktop Entry]"; continue; }
        size_t eq = line.find('=');
        if (!group || eq == std::string::npos || line[0] == '#') continue;
        k.emplace(line.substr(0, eq), line.substr(eq + 1));  // first wins; localized keys have [..] so differ
    }
    if (k["Type"] != "Application" || k["NoDisplay"] == "true" || k["Hidden"] == "true" || k["Exec"].empty()) return false;
    if (!shown_here(k["OnlyShowIn"], k["NotShowIn"])) return false;
    a.name = k["Name"];
    a.generic = k["GenericName"];
    a.keywords = k["Keywords"];
    a.exec = strip_field_codes(k["Exec"]);
    a.icon = k["Icon"];
    a.terminal = k["Terminal"] == "true";
    a.lname = lower(a.name);
    a.lgeneric = lower(a.generic);
    a.lkeywords = lower(a.keywords);
    a.lexec = lower(fs::path(split(a.exec, ' ').empty() ? "" : split(a.exec, ' ')[0]).filename());
    return !a.name.empty();
}

void load_apps() {
    std::vector<std::string> dirs = {data_home()};
    for (auto& d : data_dirs()) dirs.push_back(d);
    std::set<std::string> seen;  // desktop IDs: earlier dirs override later ones, even when hidden
    for (auto& d : dirs) {
        fs::path root = fs::path(d) / "applications";
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (it->path().extension() != ".desktop") continue;
            std::string id = fs::relative(it->path(), root, ec).string();
            std::replace(id.begin(), id.end(), '/', '-');
            if (!seen.insert(id).second) continue;
            App a;
            a.id = id;
            if (parse_desktop(it->path(), a)) apps.push_back(std::move(a));
        }
    }
}

// launch counts: "count id" per line
std::string history_path() { return state_home() + "/" + cfg.state + "/history"; }

void load_history() {
    std::ifstream f(history_path());
    std::map<std::string, int> h;
    int n;
    std::string id;
    while (f >> n >> id) h[id] = n;
    for (auto& a : apps) if (auto it = h.find(a.id); it != h.end()) a.count = it->second;
}

void bump_history(const App& launched) {
    std::map<std::string, int> h;
    {
        std::ifstream f(history_path());
        int n;
        std::string id;
        while (f >> n >> id) h[id] = n;
    }
    h[launched.id]++;
    std::error_code ec;
    fs::create_directories(fs::path(history_path()).parent_path(), ec);
    std::string tmp = history_path() + ".tmp";
    {
        std::ofstream o(tmp);
        for (auto& [id, n] : h) o << n << " " << id << "\n";
        if (!o) return;
    }
    rename(tmp.c_str(), history_path().c_str());
}

// ── icons ────────────────────────────────────────────────────────────────────
IconTheme icons{cfg.icon_theme.empty() ? default_icon_theme() : cfg.icon_theme, cfg.icon};
std::map<int, cairo_surface_t*> icon_cache;  // app index -> icon (nullptr = none found)

cairo_surface_t* icon_for(int app) {
    auto it = icon_cache.find(app);
    if (it != icon_cache.end()) return it->second;
    std::string p = icons.find(apps[app].icon);
    return icon_cache[app] = p.empty() ? nullptr : render_icon(p, cfg.icon);
}

// ── results ──────────────────────────────────────────────────────────────────
enum Kind { APP, CALC, RUN };
struct Result { Kind kind; int app; std::string text; };
std::vector<Result> results;
std::string query;
int sel, scroll;
bool dirty = true, running = true;

void refilter() {
    results.clear();
    sel = scroll = 0;
    dirty = true;
    if (query.starts_with(txt.run_prefix)) {
        std::string cmd = query.substr(txt.run_prefix.size());
        cmd.erase(0, cmd.find_first_not_of(' '));
        if (!cmd.empty()) results.push_back({RUN, -1, cmd});
        return;
    }
    if (auto v = calculate(query)) results.push_back({CALC, -1, *v});
    std::string q = lower(query);
    std::vector<std::pair<double, int>> scored;
    for (size_t i = 0; i < apps.size(); i++) {
        const App& a = apps[i];
        int m = match(q, a.lname);
        for (auto* f : {&a.lgeneric, &a.lkeywords, &a.lexec})
            if (int k = match(q, *f, false); k >= 0) m = std::max(m, k / 2);  // -1 / 2 would round to a 0 "match"
        if (m < 0) continue;
        scored.push_back({m + cfg.freq_weight * std::log2(1 + a.count), int(i)});
    }
    std::stable_sort(scored.begin(), scored.end(), [](auto& a, auto& b) {
        return a.first != b.first ? a.first > b.first : apps[a.second].lname < apps[b.second].lname;
    });
    for (auto& [s, i] : scored) results.push_back({APP, i, apps[i].name});
}

// ── niri IPC ─────────────────────────────────────────────────────────────────
void niri_spawn(const std::vector<std::string>& argv) {
    // niri spawns it, so the app gets niri's environment and outlives us
    if (niri_call(json{{"Action", {{"Spawn", {{"command", argv}}}}}}.dump()).empty()) fprintf(stderr, "nlaunch: no niri socket\n");
}

// ── wayland ──────────────────────────────────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
zwlr_layer_shell_v1* lsh;
wl_seat* seat;
wl_data_device_manager* ddm;
wl_surface* surf;
zwlr_layer_surface_v1* lsurf;
int W, H, rows_y0;
double S = 1;    // ui scale from the theme; W/H are logical, BW/BH the buffer in pixels
int BW, BH;
bool configured;
uint32_t last_serial;
int lock_fd = -1;
std::string clip;

Buf bufs[2];
Scale sc;    // surf's screen scale (hidpi.hpp)
int SW, SH;  // surf's size in logical px; BW x BH is its buffer

void hide() {
    if (lsurf) zwlr_layer_surface_v1_destroy(lsurf);
    scale_detach(sc);
    if (surf) wl_surface_destroy(surf);
    lsurf = nullptr; surf = nullptr; configured = false;
}

// ── clipboard: we must keep serving the text until someone else takes the selection ──
const wl_data_source_listener src_lis = {
    .target = [](void*, wl_data_source*, const char*) {},
    .send = [](void*, wl_data_source*, const char*, int32_t fd) {
        if (write(fd, clip.data(), clip.size()) < 0) perror("nlaunch: clipboard");
        close(fd);
    },
    .cancelled = [](void*, wl_data_source* s) { wl_data_source_destroy(s); running = false; },
    .dnd_drop_performed = [](void*, wl_data_source*) {},
    .dnd_finished = [](void*, wl_data_source*) {},
    .action = [](void*, wl_data_source*, uint32_t) {},
};

void copy(const std::string& text) {
    if (!ddm || !seat) { running = false; return; }
    clip = text;
    wl_data_source* src = wl_data_device_manager_create_data_source(ddm);
    for (auto m : {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "TEXT", "STRING"}) wl_data_source_offer(src, m);
    wl_data_source_add_listener(src, &src_lis, nullptr);
    wl_data_device_set_selection(wl_data_device_manager_get_data_device(ddm, seat), src, last_serial);
    hide();
    close(lock_fd);  // the next Mod+Space must start a fresh launcher, not kill this clipboard holder
    lock_fd = -1;
}

void activate(int i) {
    if (i < 0 || i >= int(results.size())) return;
    const Result& r = results[i];
    if (r.kind == CALC) { copy(r.text); return; }
    if (r.kind == RUN) niri_spawn({"sh", "-c", r.text});
    else {
        const App& a = apps[r.app];
        // shortcut: Exec is handed to sh (its quoting matches the spec for real-world entries), write a spec tokenizer if one breaks
        std::vector<std::string> cmd = {"sh", "-c", "exec " + a.exec};
        if (a.terminal) cmd.insert(cmd.begin(), {cfg.terminal, "-e"});
        niri_spawn(cmd);
        bump_history(a);
    }
    running = false;
}

// ── drawing ──────────────────────────────────────────────────────────────────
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

int surface_h() { return 2 * cfg.pad + cfg.input_h + cfg.line_w + cfg.rows * cfg.row_h; }

// Everything on the surface into cr: the screen buffer, or a --preview PNG.
void paint(cairo_t* cr) {
    cairo_scale(cr, S, S);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    round_rect(cr, cfg.line_w / 2.0, cfg.line_w / 2.0, W - cfg.line_w, H - cfg.line_w, cfg.radius);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);

    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    int p = cfg.pad, iw = cfg.icon;

    // input row
    double iy = p;
    set_font(L, cfg.icon_pt);
    auto [sw, sh] = layout(L, txt.search);
    show(cr, L, p + (iw - sw) / 2.0, iy + (cfg.input_h - sh) / 2.0, pal.muted);
    int tx = p + iw + cfg.gap;
    set_font(L, cfg.text_pt);
    auto [qw, qh] = layout(L, esc(query.empty() ? txt.placeholder : query), W - tx - p);
    show(cr, L, tx, iy + (cfg.input_h - qh) / 2.0, query.empty() ? pal.muted : pal.text);
    rgb(cr, pal.accent);
    cairo_rectangle(cr, tx + (query.empty() ? 0 : qw), iy + (cfg.input_h - qh) / 2.0, cfg.caret_w, qh);
    cairo_fill(cr);

    double sy = p + cfg.input_h;
    rgb(cr, pal.border);
    cairo_rectangle(cr, p, sy, W - 2 * p, cfg.line_w);
    cairo_fill(cr);
    rows_y0 = int(sy) + cfg.line_w;

    if (results.empty() && !query.empty()) {
        auto [w, h] = layout(L, txt.no_results);
        show(cr, L, tx, rows_y0 + (cfg.row_h - h) / 2.0, pal.muted);
    }
    for (int i = scroll; i < int(results.size()) && i < scroll + cfg.rows; i++) {
        const Result& r = results[i];
        double y = rows_y0 + (i - scroll) * cfg.row_h;
        if (i == sel) {
            rgb(cr, pal.border);
            round_rect(cr, p / 2.0, y, W - p, cfg.row_h, cfg.row_radius);
            cairo_fill(cr);
        }
        double icy = y + (cfg.row_h - iw) / 2.0;
        cairo_surface_t* ic = r.kind == APP ? icon_for(r.app) : nullptr;
        if (ic) {
            cairo_set_source_surface(cr, ic, p, icy);
            cairo_paint(cr);
        } else {
            set_font(L, cfg.icon_pt);
            const std::string& g = r.kind == CALC ? txt.calc : r.kind == RUN ? txt.run : txt.app_fallback;
            auto [gw, gh] = layout(L, g);
            show(cr, L, p + (iw - gw) / 2.0, y + (cfg.row_h - gh) / 2.0, r.kind == APP ? pal.muted : pal.accent);
        }
        std::string hint = r.kind == CALC ? txt.copy_hint : r.kind == RUN ? txt.run_hint : apps[r.app].generic;
        set_font(L, cfg.small_pt);
        int hw = hint.empty() ? 0 : layout(L, esc(hint), (W - tx - p) / 3).first;
        if (hw) {
            auto [w, h] = layout(L, esc(hint), (W - tx - p) / 3);
            show(cr, L, W - p - w, y + (cfg.row_h - h) / 2.0, pal.muted);
        }
        set_font(L, cfg.text_pt);
        auto [nw, nh] = layout(L, esc(r.kind == CALC ? "= " + r.text : r.text), W - tx - p - hw - cfg.gap);
        show(cr, L, tx, y + (cfg.row_h - nh) / 2.0, pal.text);
    }
    g_object_unref(L);
}

void draw() {
    dirty = false;
    if (!configured) return;
    Buf* b = get_buf(shm, bufs, BW, BH);
    if (!b) return;  // both busy: redrawn on release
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

void move_sel(int d) {
    if (results.empty()) return;
    sel = std::clamp(sel + d, 0, int(results.size()) - 1);
    if (sel < scroll) scroll = sel;
    if (sel >= scroll + cfg.rows) scroll = sel - cfg.rows + 1;
    dirty = true;
}

// ── keyboard ─────────────────────────────────────────────────────────────────
xkb_context* xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
xkb_keymap* keymap;
xkb_state* kstate;
int rep_fd = -1, rep_rate = 25, rep_delay = 600;
uint32_t rep_key;

void pop_utf8(std::string& s) {
    while (!s.empty() && (s.back() & 0xC0) == 0x80) s.pop_back();  // continuation bytes
    if (!s.empty()) s.pop_back();
}

void handle_key(uint32_t code) {
    xkb_keysym_t sym = xkb_state_key_get_one_sym(kstate, code);
    bool ctrl = xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    switch (sym) {
    case XKB_KEY_Escape: running = false; return;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: activate(sel); return;
    case XKB_KEY_Up: case XKB_KEY_ISO_Left_Tab: move_sel(-1); return;
    case XKB_KEY_Down: case XKB_KEY_Tab: move_sel(1); return;
    case XKB_KEY_Page_Up: move_sel(-cfg.rows); return;
    case XKB_KEY_Page_Down: move_sel(cfg.rows); return;
    case XKB_KEY_BackSpace:
        if (ctrl) {  // delete the last word
            while (!query.empty() && query.back() == ' ') query.pop_back();
            while (!query.empty() && query.back() != ' ') pop_utf8(query);
        } else pop_utf8(query);
        refilter();
        return;
    default: break;
    }
    if (ctrl) {
        if (sym == XKB_KEY_u) { query.clear(); refilter(); }
        else if (sym == XKB_KEY_j || sym == XKB_KEY_n) move_sel(1);
        else if (sym == XKB_KEY_k || sym == XKB_KEY_p) move_sel(-1);
        return;
    }
    char buf[64];
    int n = xkb_state_key_get_utf8(kstate, code, buf, sizeof buf);
    if (n > 0 && (unsigned char)buf[0] >= 0x20 && buf[0] != 0x7f) { query.append(buf, n); refilter(); }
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
    .enter = [](void*, wl_keyboard*, uint32_t serial, wl_surface*, wl_array*) { last_serial = serial; },
    .leave = [](void*, wl_keyboard*, uint32_t, wl_surface*) { set_repeat(0); },
    .key = [](void*, wl_keyboard*, uint32_t serial, uint32_t, uint32_t key, uint32_t st) {
        if (!kstate || !surf) return;
        last_serial = serial;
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

// ── pointer: hover selects, click launches, wheel scrolls ────────────────────
int row_at(double y) {
    int i = scroll + int((y - rows_y0) / cfg.row_h);
    return y >= rows_y0 && i < int(results.size()) && i < scroll + cfg.rows ? i : -1;
}

double ptr_y;

Wheel wheel;
const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t y) { ptr_y = wl_fixed_to_double(y) / S; },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) {},
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t, wl_fixed_t y) {
        ptr_y = wl_fixed_to_double(y) / S;
        if (int i = row_at(ptr_y); i >= 0 && i != sel) { sel = i; dirty = true; }
    },
    .button = [](void*, wl_pointer*, uint32_t serial, uint32_t, uint32_t button, uint32_t st) {
        last_serial = serial;
        if (st == WL_POINTER_BUTTON_STATE_PRESSED && button == BTN_LEFT) activate(row_at(ptr_y));
    },
    .axis = [](void*, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t v) {
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) if (int n = wheel.steps(wl_fixed_to_double(v), cfg.row_h)) move_sel(n);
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
        else if (i == wl_data_device_manager_interface.name) ddm = (wl_data_device_manager*)wl_registry_bind(r, name, &wl_data_device_manager_interface, std::min(ver, 3u));
        else if (i == wl_seat_interface.name && !seat) {
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, std::min(ver, 5u));
            wl_seat_add_listener(seat, &seat_lis, nullptr);
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t) {},
};

// ── single instance: a second Mod+Space closes the open launcher ─────────────
bool take_lock() {
    std::string path = runtime_dir() + "/nlaunch.lock";
    lock_fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock_fd < 0) return true;  // no lock possible: just run
    if (flock(lock_fd, LOCK_EX | LOCK_NB) == 0) {
        std::string pid = std::to_string(getpid());
        if (ftruncate(lock_fd, 0) == 0 && pwrite(lock_fd, pid.data(), pid.size(), 0) < 0) perror("nlaunch: lock");
        return true;
    }
    char b[16] = {};
    if (pread(lock_fd, b, sizeof b - 1, 0) > 0 && atoi(b) > 0) kill(atoi(b), SIGTERM);
    return false;
}

void selftest() {
    assert(match("fire", "firefox") > match("fire", "campfire"));
    assert(match("fox", "firefox") > 0 && match("ff", "firefox") > 0 && match("zz", "firefox") < 0);
    assert(match("term", "gnome terminal") > match("term", "xterminator"));  // word start beats mid-word
    assert(match("kitt", "file manager folder", false) < 0);
    assert(strip_field_codes("firefox %u") == "firefox" && strip_field_codes("echo 100%% %F") == "echo 100%");
    assert(calculate("2+3*4") == "14" && calculate("(1+2)^2") == "9" && calculate("10/4") == "2.5");
    assert(calculate("-3+5") == "2" && calculate("7%3") == "1");
    assert(!calculate("firefox") && !calculate("12") && !calculate("2+") && !calculate("1/0"));
    apps = {{.id = "a", .name = "Kitty", .keywords = "shell"}, {.id = "b", .name = "Files", .keywords = "folder"}};
    for (auto& x : apps) { x.lname = lower(x.name); x.lkeywords = lower(x.keywords); }
    query = "kitt";
    refilter();
    assert(results.size() == 1 && results[0].app == 0);  // no match on any field must not list the app
    query = "fold";
    refilter();
    assert(results.size() == 1 && results[0].app == 1);  // keyword substring still finds it
    apps.clear();
    assert(!calculate("1+.") && !calculate("2..5*2") && calculate("2+3") == "5" && calculate(".5*4") == "2");
    assert(!calculate("9" + std::string(400, '9') + "+1"));  // too big: no result, no crash
    puts("selftest ok");
}

// `nlaunch --preview DIR`: empty, searching and calculating, with your installed apps; nothing on screen.
void preview(const std::string& dir) {
    load_theme();
    fit_sizes();
    S = ui_scale("launcher");
    load_apps();
    load_history();
    W = cfg.width;
    H = surface_h();
    for (auto [name, q] : {std::pair{"empty", ""}, {"search", "fi"}, {"calculator", "12*7+3"}, {"nothing", "zzzzqq"}}) {
        query = q;
        refilter();
        preview_png(dir + "/" + name + ".png", W, H, S, [](cairo_t* cr) { paint(cr); });
    }
}

int main(int argc, char** argv) {
    buf_released = [] { dirty = true; };
    if (argc > 1 && std::string(argv[1]) == "--selftest") { selftest(); return 0; }
    if (argc > 2 && std::string(argv[1]) == "--preview") { preview(argv[2]); return 0; }
    if (!take_lock()) return 0;
    load_theme();
    fit_sizes();
    auto [sw, sh] = focused_screen();  // where it opens
    S = fit_scale(ui_scale("launcher"), cfg.width, surface_h(), sw, sh, cfg.screen_margin);

    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nlaunch: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lsh) { fprintf(stderr, "nlaunch: compositor lacks wl_shm or layer-shell\n"); return 1; }

    surf = wl_compositor_create_surface(comp);
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nlaunch");
    zwlr_layer_surface_v1_set_anchor(lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
    zwlr_layer_surface_v1_set_size(lsurf, int(cfg.width * S), int(surface_h() * S));
    zwlr_layer_surface_v1_set_margin(lsurf, fit_top(int(cfg.margin_top * S), int(surface_h() * S), sh, cfg.screen_margin), 0, 0, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_lis, nullptr);
    scale_attach(sc, surf, [](Scale&) { BW = sc.px(SW); BH = sc.px(SH); dirty = true; });
    wl_surface_commit(surf);

    // load apps while the compositor maps the surface
    load_apps();
    load_history();
    refilter();

    rep_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    while (running) {
        wl_display_dispatch_pending(dpy);
        if (dirty && surf) draw();
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        pollfd fds[2] = {{wl_display_get_fd(dpy), POLLIN, 0}, {rep_fd, POLLIN, 0}};
        if (poll(fds, 2, -1) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        if (fds[1].revents & POLLIN) {
            uint64_t n = 0;
            (void)!read(rep_fd, &n, sizeof n);
            for (uint64_t k = 0; k < n && rep_key && surf && running; k++) handle_key(rep_key);
        }
    }
    wl_display_flush(dpy);
    return 0;
}
