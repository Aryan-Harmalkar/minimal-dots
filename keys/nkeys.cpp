// nkeys: keyboard shortcut overlay (Mod+Slash). Reads the binds block of niri's config.kdl each time it opens,
// grouped by the `// Section` comments above the binds, titles from hotkey-overlay-title (null = hidden).
// Type to filter, wheel / arrows scroll, Esc, a click outside or Mod+Slash again closes it. Runs only while open.
#include <cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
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
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <unistd.h>

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
struct Strings {
    std::string title = "Keyboard shortcuts", placeholder = "Type to filter…", search = "󰍉", none = "No matching shortcuts";
    std::string hint = "Esc to close", alt_sep = "/", range_sep = "–", other = "Other", tools = "Tools";
    std::string run = "Run %s";
    // keys the kernel and the console handle, not niri: listed after config.kdl's binds.
    // SysRq (Alt+PrtSc) needs kernel.sysrq to allow it, e.g. 244 in /etc/sysctl.d.
    std::string system = "System (kernel)";
    std::vector<std::pair<std::string, std::vector<std::string>>> system_keys = {
        {"Frozen, out of memory: kill the biggest app", {"Alt+Print+F"}},
        {"Write pending data to disk", {"Alt+Print+S"}},
        {"Frozen for good: safe reboot (hold Alt+PrtSc, press slowly)", {"Alt+Print+REISUB"}},
        {"Switch console: F3–F6 text login, the desktop is on F1 or F2", {"Ctrl+Alt+F1–F6"}}};
    // key names as written in config.kdl -> what the keycap shows
    std::map<std::string, std::string> keys = {
        {"Mod", "Super"}, {"Super", "Super"}, {"Ctrl", "Ctrl"}, {"Alt", "Alt"}, {"Shift", "Shift"}, {"Return", "Enter"},
        {"Escape", "Esc"}, {"Space", "Space"}, {"Tab", "Tab"}, {"Print", "PrtSc"}, {"Delete", "Del"}, {"Slash", "/"},
        {"Comma", ","}, {"Period", "."}, {"Minus", "−"}, {"Equal", "="}, {"BracketLeft", "["}, {"BracketRight", "]"},
        {"Left", "←"}, {"Right", "→"}, {"Up", "↑"}, {"Down", "↓"}, {"Home", "Home"}, {"End", "End"},
        {"Page_Up", "PgUp"}, {"Page_Down", "PgDn"}, {"WheelScrollUp", "Wheel ↑"}, {"WheelScrollDown", "Wheel ↓"},
        {"WheelScrollLeft", "Wheel ←"}, {"WheelScrollRight", "Wheel →"}, {"XF86AudioRaiseVolume", "Vol +"},
        {"XF86AudioLowerVolume", "Vol −"}, {"XF86AudioMute", "Mute"}, {"XF86AudioPlay", "Play"}, {"XF86AudioNext", "Next"},
        {"XF86AudioPrev", "Prev"}, {"XF86MonBrightnessUp", "Bright +"}, {"XF86MonBrightnessDown", "Bright −"}};
    // niri actions without a title -> readable text (others: dashes become spaces)
    std::map<std::string, std::string> actions = {
        {"toggle-overview", "Overview"}, {"quit", "Quit niri"}, {"show-hotkey-overlay", "niri's own shortcut list"},
        {"close-window", "Close window"}, {"fullscreen-window", "Fullscreen"}, {"toggle-window-floating", "Float / tile window"},
        {"toggle-keyboard-shortcuts-inhibit", "Let the app have every key"}, {"power-off-monitors", "Screen off"},
        {"switch-focus-between-floating-and-tiling", "Switch floating / tiled focus"}, {"maximize-column", "Maximize column"},
        {"switch-preset-column-width", "Cycle column width"}, {"reset-window-height", "Reset window height"},
        {"center-column", "Center column"}, {"consume-or-expel-window-left", "Window into / out of column, left"},
        {"consume-or-expel-window-right", "Window into / out of column, right"}};
} txt;

struct Config {
    double title_pt = 15, section_pt = 9, row_pt = 10, key_pt = 8.5, small_pt = 8.5;
    double section_spacing = 2;  // pt between the capitals of a section heading
    int max_w = 1180, margin = 60;          // card width cap, distance kept from the screen edges
    int pad = 26, header_h = 58, col_gap = 34, col_min_w = 340;
    int section_h = 30, section_gap = 16, row_h = 30;
    int key_h = 22, key_pad = 7, key_gap = 4, key_radius = 6, alt_gap = 6;
    int radius = 18, line_w = 1;
    int search_w = 260, search_h = 34;
    double dim = 0.55;                      // backdrop darkness
    int scroll_step = 60;
} cfg;

// Sizes that hold text grow with font.scale above 100 % (common/font.hpp).
void fit_sizes() {
    static const Config d = cfg;
    grow_sizes({{&cfg.pad, d.pad}, {&cfg.header_h, d.header_h}, {&cfg.col_gap, d.col_gap}, {&cfg.col_min_w, d.col_min_w}, {&cfg.section_h, d.section_h}, {&cfg.section_gap, d.section_gap}, {&cfg.row_h, d.row_h}, {&cfg.key_h, d.key_h}, {&cfg.key_pad, d.key_pad}, {&cfg.key_gap, d.key_gap}, {&cfg.alt_gap, d.alt_gap}, {&cfg.search_w, d.search_w}, {&cfg.search_h, d.search_h}});
}

// ── binds from config.kdl ────────────────────────────────────────────────────
struct Row { std::string desc; std::vector<std::string> keys; };  // keys: alternatives ("Mod+H", "Mod+Left")
struct Section { std::string name; std::vector<Row> rows; };

std::string trim(std::string s) {
    s.erase(0, s.find_first_not_of(" \t"));
    s.erase(s.find_last_not_of(" \t\r") + 1);
    return s;
}

std::string lower(std::string s) { for (auto& c : s) c = char(tolower(c)); return s; }

std::string unquote(const std::string& s) { return s.size() >= 2 && s.front() == '"' && s.back() == '"' ? s.substr(1, s.size() - 2) : s; }

// Tokens of an action like `spawn "nshot" "screen";` (quotes kept together, the ';' dropped).
std::vector<std::string> tokens(const std::string& s) {
    std::vector<std::string> v;
    std::string cur;
    bool q = false;
    for (char c : s) {
        if (c == '"') { q = !q; cur += c; }
        else if (!q && (c == ' ' || c == ';' || c == '\t')) { if (!cur.empty()) v.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if (!cur.empty()) v.push_back(cur);
    return v;
}

std::string describe(const std::string& action) {
    auto t = tokens(action);
    if (t.empty()) return "";
    if (t[0] == "spawn") {
        std::string cmd;
        for (size_t i = 1; i < t.size(); i++) cmd += (i > 1 ? " " : "") + unquote(t[i]);
        char b[256];
        snprintf(b, sizeof b, txt.run.c_str(), cmd.c_str());
        return b;
    }
    std::string d;
    if (auto it = txt.actions.find(t[0]); it != txt.actions.end()) d = it->second;
    else {
        d = t[0];
        std::replace(d.begin(), d.end(), '-', ' ');
        d[0] = char(toupper(d[0]));
    }
    for (size_t i = 1; i < t.size(); i++) d += " " + unquote(t[i]);
    return d;
}

// Merges rows of one section: same text -> one row with alternative keys; "… 1" .. "… 9" -> one "1–9" row.
void merge(Section& s) {
    std::vector<Row> out;
    for (auto& r : s.rows) {
        auto it = std::find_if(out.begin(), out.end(), [&](auto& o) { return o.desc == r.desc; });
        if (it != out.end()) it->keys.insert(it->keys.end(), r.keys.begin(), r.keys.end());
        else out.push_back(r);
    }
    // numbered runs: desc and key both end in the same digit
    auto digit_tail = [](const std::string& x) { return !x.empty() && isdigit((unsigned char)x.back()) && (x.size() < 2 || !isdigit((unsigned char)x[x.size() - 2])); };
    std::vector<Row> done;
    for (size_t i = 0; i < out.size(); i++) {
        Row& r = out[i];
        if (r.keys.size() != 1 || !digit_tail(r.desc) || !digit_tail(r.keys[0]) || r.desc.back() != r.keys[0].back()) { done.push_back(r); continue; }
        std::string dstem = r.desc.substr(0, r.desc.size() - 1), kstem = r.keys[0].substr(0, r.keys[0].size() - 1);
        char lo = r.desc.back(), hi = lo;
        size_t j = i + 1;
        for (; j < out.size(); j++) {
            Row& n = out[j];
            if (n.keys.size() != 1 || n.desc != dstem + char(hi + 1) || n.keys[0] != kstem + char(hi + 1)) break;
            hi++;
        }
        if (hi == lo) { done.push_back(r); continue; }
        std::string range = std::string(1, lo) + txt.range_sep + hi;
        done.push_back({dstem + range, {kstem + range}});
        i = j - 1;
    }
    s.rows = done;
}

std::vector<Section> parse_binds(std::istream& f) {
    std::vector<Section> secs;
    std::string line, pending;
    bool in = false;
    while (std::getline(f, line)) {
        std::string t = trim(line);
        if (!in) { if (t.rfind("binds", 0) == 0 && t.find('{') != std::string::npos) in = true; continue; }
        if (t == "}") break;
        if (t.empty()) continue;
        if (t.rfind("//", 0) == 0) { pending = trim(t.substr(2)); continue; }  // the last comment before a bind names its section
        size_t open = t.find('{'), close = t.rfind('}');
        if (open == std::string::npos || close == std::string::npos || close < open) continue;
        std::string head = t.substr(0, open), action = trim(t.substr(open + 1, close - open - 1));
        std::istringstream hs(head);
        std::string key, opt, title;
        hs >> key;
        bool hidden = false, has_title = false;
        size_t at = head.find("hotkey-overlay-title=");
        if (at != std::string::npos) {
            std::string v = head.substr(at + 21);
            if (v.rfind("null", 0) == 0) hidden = true;
            else if (!v.empty() && v[0] == '"') { title = v.substr(1, v.find('"', 1) - 1); has_title = true; }
        }
        if (hidden || key.empty()) continue;  // a hidden bind leaves the heading for the next visible one
        std::string name = pending.empty() ? (secs.empty() ? txt.other : secs.back().name) : pending;
        pending.clear();
        if (secs.empty() || secs.back().name != name) secs.push_back({name, {}});
        secs.back().rows.push_back({has_title ? title : describe(action), {key}});
    }
    for (auto& s : secs) merge(s);
    std::erase_if(secs, [](auto& s) { return s.rows.empty(); });
    // runs of one-row sections ("// Lock screen" over one bind) read better together
    std::vector<Section> out;
    for (size_t i = 0; i < secs.size(); i++) {
        size_t j = i;
        while (j < secs.size() && secs[j].rows.size() == 1) j++;
        if (j - i >= 2) {
            Section t{txt.tools, {}};
            for (size_t k = i; k < j; k++) t.rows.push_back(secs[k].rows[0]);
            out.push_back(t);
            i = j - 1;
        } else out.push_back(secs[i]);
    }
    return out;
}

std::vector<std::string> keycaps(const std::string& key) {  // "Mod+Shift+S" -> {"Super", "Shift", "S"}
    std::vector<std::string> v;
    std::stringstream ss(key);
    for (std::string p; std::getline(ss, p, '+');) {
        auto it = txt.keys.find(p);
        v.push_back(it != txt.keys.end() ? it->second : p);
    }
    return v;
}

// ── state ────────────────────────────────────────────────────────────────────
std::vector<Section> sections;

Section system_section() {
    Section s{txt.system, {}};
    for (auto& [desc, keys] : txt.system_keys) s.rows.push_back({desc, keys});
    return s;
}
std::string query;
double scroll, content_h;
bool running = true, dirty = true;

// ── wayland ──────────────────────────────────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
zwlr_layer_shell_v1* lsh;
wl_seat* seat;
wl_surface* surf;
zwlr_layer_surface_v1* lsurf;
int W, H, BW, BH;
double S = 1;
bool configured;
double card_x0, card_y0, card_x1, card_y1, body_y0, body_h;  // for clicks outside and scrolling

Buf bufs[2];
Scale sc;    // surf's screen scale (hidpi.hpp)
int SW, SH;  // surf's size in logical px; BW x BH is its buffer

// ── drawing ──────────────────────────────────────────────────────────────────
cairo_t* cr;
PangoLayout* L;

std::pair<int, int> measure(const std::string& markup, double pt, bool bold, int maxw = 0) {
    set_font(L, pt, bold);
    pango_layout_set_width(L, maxw > 0 ? maxw * PANGO_SCALE : -1);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    pango_layout_set_markup(L, markup.c_str(), -1);
    int w, h;
    pango_layout_get_pixel_size(L, &w, &h);
    return {w, h};
}

int text(const std::string& m, double pt, bool bold, double x, double cy, uint32_t c, int maxw = 0) {  // vertically centred
    auto [w, h] = measure(m, pt, bold, maxw);
    rgb(cr, c);
    cairo_move_to(cr, x, cy - h / 2.0);
    pango_cairo_show_layout(cr, L);
    return w;
}

// What to draw for a row: groups of keycaps separated by "/". Alternatives with the same modifiers
// ("Super Shift ←" / "Super Shift H") become one group with the last key alternating: Super Shift ← / H.
const std::string ALT = "\x1f";  // marks "or" inside a group; never a key name, unlike "/"

std::vector<std::vector<std::string>> key_groups(const Row& r) {
    std::vector<std::vector<std::string>> g;
    for (auto& k : r.keys) g.push_back(keycaps(k));
    bool shared = g.size() > 1;
    for (auto& c : g) shared = shared && c.size() == g[0].size() && c.size() > 1 && std::equal(c.begin(), c.end() - 1, g[0].begin());
    if (!shared) return g;
    std::vector<std::string> one(g[0].begin(), g[0].end() - 1);
    for (size_t i = 0; i < g.size(); i++) { if (i) one.push_back(ALT); one.push_back(g[i].back()); }
    return {one};
}

double keys_width(const Row& r) {
    double w = 0;
    auto groups = key_groups(r);
    for (size_t a = 0; a < groups.size(); a++) {
        if (a) w += cfg.alt_gap * 2 + measure(txt.alt_sep, cfg.key_pt, false).first;
        for (size_t i = 0; i < groups[a].size(); i++) {
            bool sep = groups[a][i] == ALT;
            w += (i ? cfg.key_gap : 0) + measure(esc(sep ? txt.alt_sep : groups[a][i]), cfg.key_pt, !sep).first + (sep ? 0 : 2 * cfg.key_pad);
        }
    }
    return w;
}

void draw_keys(const Row& r, double right, double cy) {  // right-aligned keycaps
    double x = right - keys_width(r), kh = cfg.key_h;
    auto groups = key_groups(r);
    for (size_t a = 0; a < groups.size(); a++) {
        if (a) {
            x += cfg.alt_gap;
            x += text(txt.alt_sep, cfg.key_pt, false, x, cy, pal.muted) + cfg.alt_gap;
        }
        auto& caps = groups[a];
        for (size_t i = 0; i < caps.size(); i++) {
            if (i) x += cfg.key_gap;
            if (caps[i] == ALT) { x += text(txt.alt_sep, cfg.key_pt, false, x, cy, pal.muted); continue; }
            double w = measure(esc(caps[i]), cfg.key_pt, true).first + 2 * cfg.key_pad;
            round_rect(cr, x, cy - kh / 2, w, kh, cfg.key_radius);
            rgb(cr, pal.border);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0, 0, 0, 0.18);  // a shade on the lower edge reads as a key
            cairo_set_line_width(cr, cfg.line_w);
            cairo_stroke(cr);
            text(esc(caps[i]), cfg.key_pt, true, x + cfg.key_pad, cy, pal.text);
            x += w;
        }
    }
}

bool row_matches(const Section& s, const Row& r, const std::string& q) {
    if (q.empty()) return true;
    std::string hay = lower(s.name) + " " + lower(r.desc);
    for (auto& k : r.keys) {
        hay += " " + lower(k);
        for (auto& c : keycaps(k)) hay += " " + lower(c);
    }
    std::istringstream ss(q);
    for (std::string tok; ss >> tok;)
        if (hay.find(tok) == std::string::npos) return false;
    return true;
}

// Everything on the surface into cr: the screen buffer, or a --preview PNG.
void paint() {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, cfg.dim);  // dim everything behind
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, S, S);
    L = pango_cairo_create_layout(cr);

    // columns: as many as fit, sections placed into the shortest column
    double cw_total = std::min<double>(W - 2 * cfg.margin, cfg.max_w);
    int cols = std::max(1, int((cw_total - 2 * cfg.pad + cfg.col_gap) / (cfg.col_min_w + cfg.col_gap)));
    double colw = (cw_total - 2 * cfg.pad - (cols - 1) * cfg.col_gap) / cols;
    std::string q = lower(query);
    struct Placed { const Section* s; std::vector<const Row*> rows; int col; double y; };
    std::vector<Placed> placed;
    std::vector<double> colh(cols, 0);
    for (auto& s : sections) {
        std::vector<const Row*> rows;
        for (auto& r : s.rows) if (row_matches(s, r, q)) rows.push_back(&r);
        if (rows.empty()) continue;
        int c = int(std::min_element(colh.begin(), colh.end()) - colh.begin());
        placed.push_back({&s, rows, c, colh[c]});
        colh[c] += cfg.section_h + rows.size() * cfg.row_h + cfg.section_gap;
    }
    content_h = placed.empty() ? cfg.row_h : *std::max_element(colh.begin(), colh.end());
    double max_body = H - 2 * cfg.margin - cfg.header_h - 2 * cfg.pad;
    body_h = std::min(content_h, max_body);
    scroll = std::clamp(scroll, 0.0, std::max(0.0, content_h - body_h));
    double ch = cfg.header_h + body_h + 2 * cfg.pad;
    card_x0 = (W - cw_total) / 2;
    card_y0 = (H - ch) / 2;
    card_x1 = card_x0 + cw_total;
    card_y1 = card_y0 + ch;

    round_rect(cr, card_x0, card_y0, cw_total, ch, cfg.radius);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);

    // header: title, search field, hint
    double hx = card_x0 + cfg.pad, hy = card_y0 + cfg.pad + cfg.header_h / 2 - 8;
    double title_end = hx + text(txt.title, cfg.title_pt, true, hx, hy, pal.text);
    double sx1 = card_x1 - cfg.pad, sx0 = sx1 - cfg.search_w;
    round_rect(cr, sx0, hy - cfg.search_h / 2.0, cfg.search_w, cfg.search_h, cfg.search_h / 2.0);
    rgb(cr, pal.background);
    cairo_fill(cr);
    double ix = sx0 + 14 + text(txt.search, cfg.row_pt, false, sx0 + 14, hy, pal.muted) + 8;
    double cx = ix;
    if (query.empty()) text(txt.placeholder, cfg.row_pt, false, ix, hy, pal.muted);
    else cx += text(esc(query), cfg.row_pt, false, ix, hy, pal.text, int(sx1 - ix - 14));
    cairo_rectangle(cr, cx + 1, hy - 8, 2, 16);  // caret
    rgb(cr, pal.accent);
    cairo_fill(cr);
    double hint_x = sx0 - 18 - measure(txt.hint, cfg.small_pt, false).first;
    if (hint_x > title_end + 18) text(txt.hint, cfg.small_pt, false, hint_x, hy, pal.muted);  // only where it fits
    double line_y = card_y0 + cfg.pad + cfg.header_h - 4;
    cairo_rectangle(cr, card_x0 + cfg.pad, line_y, cw_total - 2 * cfg.pad, cfg.line_w);
    rgb(cr, pal.border);
    cairo_fill(cr);

    // body, clipped and scrolled
    body_y0 = card_y0 + cfg.pad + cfg.header_h + cfg.pad / 2.0;
    cairo_save(cr);
    cairo_rectangle(cr, card_x0, body_y0, cw_total, body_h + cfg.pad / 2.0);
    cairo_clip(cr);
    if (placed.empty()) text(txt.none, cfg.row_pt, false, card_x0 + cfg.pad, body_y0 + cfg.row_h / 2.0, pal.muted);
    for (auto& p : placed) {
        double x = card_x0 + cfg.pad + p.col * (colw + cfg.col_gap), y = body_y0 + p.y - scroll;
        std::string head = p.s->name;  // small spaced capitals, muted
        for (auto& ch : head) ch = char(toupper((unsigned char)ch));
        text("<span letter_spacing=\"" + std::to_string(int(cfg.section_spacing * 1024)) + "\">" + esc(head) + "</span>", cfg.section_pt, true, x,
             y + cfg.section_h / 2.0, pal.muted, int(colw));
        y += cfg.section_h;
        for (auto* r : p.rows) {
            double cy = y + cfg.row_h / 2.0, kw = keys_width(*r);
            text(esc(r->desc), cfg.row_pt, false, x, cy, pal.text, int(std::max(40.0, colw - kw - 12)));
            draw_keys(*r, x + colw, cy);
            y += cfg.row_h;
        }
    }
    cairo_restore(cr);

    g_object_unref(L);
}

void draw() {
    dirty = false;
    if (!configured) return;
    Buf* b = get_buf(shm, bufs, BW, BH);
    if (!b) { dirty = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, BW, BH, BW * 4);
    cr = cairo_create(cs);
    cairo_scale(cr, double(BW) / SW, double(BH) / SH);  // the screen's scale; paint adds the ui scale
    paint();
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    wl_surface_attach(surf, b->b, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, BW, BH);
    scale_show(sc, SW, SH);
    wl_surface_commit(surf);
    b->busy = true;
}

void scroll_by(double d) { scroll += d; dirty = true; }

// ── input ────────────────────────────────────────────────────────────────────
xkb_context* xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
xkb_keymap* keymap;
xkb_state* kstate;

void handle_key(uint32_t code) {
    xkb_keysym_t sym = xkb_state_key_get_one_sym(kstate, code);
    bool ctrl = xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    if (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U)) { query.clear(); scroll = 0; dirty = true; return; }
    switch (sym) {
    case XKB_KEY_Escape: running = false; return;
    case XKB_KEY_Up: scroll_by(-cfg.row_h); return;
    case XKB_KEY_Down: scroll_by(cfg.row_h); return;
    case XKB_KEY_Page_Up: scroll_by(-body_h * 0.8); return;
    case XKB_KEY_Page_Down: scroll_by(body_h * 0.8); return;
    case XKB_KEY_BackSpace:
        while (!query.empty() && (query.back() & 0xC0) == 0x80) query.pop_back();
        if (!query.empty()) query.pop_back();
        scroll = 0;
        dirty = true;
        return;
    default: break;
    }
    char buf[64];
    int n = xkb_state_key_get_utf8(kstate, code, buf, sizeof buf);
    if (n > 0 && (unsigned char)buf[0] >= 0x20 && buf[0] != 0x7f) { query.append(buf, n); scroll = 0; dirty = true; }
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
        if (kstate && st == WL_KEYBOARD_KEY_STATE_PRESSED) handle_key(key + 8);  // evdev to xkb keycode
    },
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
        if (kstate) xkb_state_update_mask(kstate, dep, lat, lock, 0, 0, group);
    },
    .repeat_info = [](void*, wl_keyboard*, int32_t, int32_t) {},
};

double ptr_x, ptr_y;

Wheel wheel;
const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t x, wl_fixed_t y) { ptr_x = wl_fixed_to_double(x) / S; ptr_y = wl_fixed_to_double(y) / S; },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) {},
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) { ptr_x = wl_fixed_to_double(x) / S; ptr_y = wl_fixed_to_double(y) / S; },
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t st) {
        bool outside = ptr_x < card_x0 || ptr_x > card_x1 || ptr_y < card_y0 || ptr_y > card_y1;
        if (st == WL_POINTER_BUTTON_STATE_PRESSED && button == BTN_LEFT && outside) running = false;
    },
    .axis = [](void*, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t v) {
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) scroll_by(wheel.pixels(wl_fixed_to_double(v), cfg.scroll_step));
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

// ── single instance: a second Mod+Slash closes the open overlay ──────────────
bool take_lock() {
    std::string path = runtime_dir() + "/nkeys.lock";
    int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return true;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
        std::string pid = std::to_string(getpid());
        if (ftruncate(fd, 0) == 0 && pwrite(fd, pid.data(), pid.size(), 0) < 0) perror("nkeys: lock");
        return true;  // fd stays open: the lock lives as long as we do
    }
    char b[16] = {};
    if (pread(fd, b, sizeof b - 1, 0) > 0 && atoi(b) > 0) kill(atoi(b), SIGTERM);
    close(fd);
    return false;
}

void selftest() {
    std::istringstream f(R"(prefer-no-csd
binds {
    // Kept from your old setup:
    //   Mod+Shift+A lens
    // Session
    Mod+Tab repeat=false { toggle-overview; }
    Mod+Slash hotkey-overlay-title="Keyboard shortcuts" { spawn "nkeys"; }
    Mod+Shift+S hotkey-overlay-title=null { spawn "nshot"; }
    // Focus
    Mod+Left  { focus-column-left; }
    Mod+H     { focus-column-left; }
    Mod+1 { focus-workspace 1; }
    Mod+2 { focus-workspace 2; }
    Mod+3 { focus-workspace 3; }
    Mod+Minus { set-column-width "-10%"; }
    Mod+E { spawn "nemo"; }
}
window-rule { }
)");
    auto s = parse_binds(f);
    assert(s.size() == 2 && s[0].name == "Session" && s[1].name == "Focus");
    assert(s[0].rows.size() == 2 && s[0].rows[0].desc == "Overview" && s[0].rows[1].desc == "Keyboard shortcuts");  // null hidden
    auto& r = s[1].rows;
    assert(r.size() == 4 && r[0].desc == "Focus column left" && r[0].keys.size() == 2);  // arrows and HJKL merged
    assert(r[1].desc == "Focus workspace 1" + txt.range_sep + "3" && r[1].keys[0] == "Mod+1" + txt.range_sep + "3");
    assert(r[2].desc == "Set column width -10%" && r[3].desc == "Run nemo");
    assert((keycaps("Mod+Shift+Page_Down") == std::vector<std::string>{"Super", "Shift", "PgDn"}));
    auto g = key_groups(r[0]);  // Mod+Left / Mod+H -> Super ← / H
    assert(g.size() == 1 && (g[0] == std::vector<std::string>{"Super", "←", ALT, "H"}));
    assert((key_groups(s[0].rows[1])[0] == std::vector<std::string>{"Super", "/"}));  // the Slash key is a key, not a separator
    std::istringstream f3("binds {\n// Hardware\nXF86AudioMute hotkey-overlay-title=null { spawn \"x\"; }\n// Media\nXF86AudioPlay hotkey-overlay-title=null { spawn \"y\"; }\nMod+M { spawn \"z\"; }\n}\n");
    auto s3 = parse_binds(f3);
    assert(s3.size() == 1 && s3[0].name == "Media");  // hidden binds don't eat the heading
    std::istringstream f2("binds {\n// Lock\nMod+L { spawn \"nlock\"; }\n// Power\nMod+P { spawn \"npower\"; }\n}\n");
    assert(system_section().rows.size() == txt.system_keys.size() && keycaps("Alt+Print+F")[1] == "PrtSc");
    auto s2 = parse_binds(f2);
    assert(s2.size() == 1 && s2[0].name == txt.tools && s2[0].rows.size() == 2);  // one-row sections merged
    Section ts{"Tools", {{"Lock / unlock current app (pin)", {"Mod+K"}}}};
    assert(row_matches(ts, ts.rows[0], "app lock") && row_matches(ts, ts.rows[0], "super k") && row_matches(ts, ts.rows[0], "mod k"));
    assert(!row_matches(ts, ts.rows[0], "firefox"));
    puts("selftest ok");
}

// `nkeys --preview DIR`: the shortcuts window for your niri config on a full screen (preview_screen); nothing shown.
void preview(const std::string& dir) {
    load_theme();
    fit_sizes();
    S = ui_scale("keys");
    std::ifstream cf(config_home() + "/niri/config.kdl");
    sections = parse_binds(cf);
    sections.push_back(system_section());
    auto [sw, sh] = preview_screen();
    W = int(sw / S);
    H = int(sh / S);
    preview_png(dir + "/keys.png", W, H, S, [](cairo_t* c) { cr = c; paint(); });
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--selftest") { selftest(); return 0; }
    if (argc > 2 && std::string(argv[1]) == "--preview") { preview(argv[2]); return 0; }
    if (!take_lock()) return 0;
    load_theme();
    fit_sizes();
    S = ui_scale("keys");
    std::ifstream cf(config_home() + "/niri/config.kdl");
    sections = parse_binds(cf);
    sections.push_back(system_section());

    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nkeys: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lsh) { fprintf(stderr, "nkeys: compositor lacks wl_shm or layer-shell\n"); return 1; }

    surf = wl_compositor_create_surface(comp);
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nkeys");
    zwlr_layer_surface_v1_set_anchor(lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(lsurf, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_lis, nullptr);
    scale_attach(sc, surf, [](Scale&) { BW = sc.px(SW); BH = sc.px(SH); dirty = true; });
    wl_surface_commit(surf);

    signal(SIGTERM, [](int) { running = false; });
    while (running) {
        wl_display_dispatch_pending(dpy);
        if (dirty) draw();
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        pollfd fd{wl_display_get_fd(dpy), POLLIN, 0};
        if (poll(&fd, 1, -1) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fd.revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fd.revents & (POLLERR | POLLHUP)) break;
    }
    return 0;
}
