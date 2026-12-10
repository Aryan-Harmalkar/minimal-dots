// nclip: clipboard history for niri-dots.
//   nclip          daemon: records every copy (text and images) through ext-data-control
//   nclip pick     picker (Mod+V): Enter puts the entry back on the clipboard, Delete removes it
//   nclip clear    forget the whole history
// Socket commands ($XDG_RUNTIME_DIR/nclip.sock): set ID, del ID, clear, add t|i PATH (record a file and put it on the clipboard)
// Copies that password managers mark as secret are never stored.
#include <cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "ext-data-control-v1-client-protocol.h"
#include "image.hpp"
#include "xdg.hpp"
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
#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

namespace fs = std::filesystem;

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
struct Strings {
    std::string placeholder = "Search clipboard…", empty = "Clipboard history is empty", no_results = "No matches";
    std::string image = "Image", lines = "%d lines", search = "󰍉", text_icon = "󰅍";
} txt;

struct Config {
    std::string state = "nclip";  // under $XDG_STATE_HOME; dir 0700, files 0600
    int max_items = 0;  // 0: theme clipboard.history (the self-test sets its own)
    size_t max_text = 1 << 20, max_image = 8 << 20;  // bytes; bigger copies are skipped
    std::vector<std::string> text_mimes = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT"};
    std::string image_mime = "image/png";
    std::string secret_mime = "x-kde-passwordManagerHint";  // set by KeePassXC, Bitwarden, … on passwords
    double text_pt = 11, small_pt = 9, icon_pt = 13;
    int width = 600, margin_top = 180;
    int screen_margin = 24;  // a short screen: at least this much free around it (the margin and then the size give way)
    int pad = 12, input_h = 46, rows = 8, row_h = 44;
    int thumb_w = 56, thumb_h = 32;  // image previews
    int gap = 12, radius = 14, row_radius = 8, caret_w = 2, line_w = 1;
    size_t preview_bytes = 64 << 10;  // how much of a text entry the picker reads for preview and search
} cfg;

// Sizes that hold text grow with font.scale above 100 % (common/font.hpp).
void fit_sizes() {
    static const Config d = cfg;
    grow_sizes({{&cfg.width, d.width}, {&cfg.input_h, d.input_h}, {&cfg.row_h, d.row_h}, {&cfg.gap, d.gap}, {&cfg.pad, d.pad}, {&cfg.thumb_w, d.thumb_w}, {&cfg.thumb_h, d.thumb_h}});
}

// ── history on disk: index lines "<id> <t|i> <hash> <w> <h>", newest first ───
struct Entry {
    uint64_t id;
    bool image;
    size_t hash;
    int w = 0, h = 0;  // image size
};
std::deque<Entry> hist;

std::string dir() { return state_home() + "/" + cfg.state; }
std::string data_file(const Entry& e) { return dir() + "/" + std::to_string(e.id) + (e.image ? ".png" : ".txt"); }
std::string thumb_file(const Entry& e) { return dir() + "/" + std::to_string(e.id) + ".thumb.png"; }
std::string runtime(const char* name) {
    return runtime_dir() + "/" + name;
}

void load_index() {
    hist.clear();
    std::ifstream f(dir() + "/index");
    Entry e;
    char k;
    while (f >> e.id >> k >> e.hash >> e.w >> e.h) {
        e.image = k == 'i';
        if (fs::exists(data_file(e))) hist.push_back(e);
    }
}

bool write_file(const std::string& path, const std::string& data) {
    std::string tmp = path + ".tmp";
    {
        std::ofstream o(tmp, std::ios::binary);
        o << data;
        if (!o) return false;
    }
    return rename(tmp.c_str(), path.c_str()) == 0;
}

void save_index() {
    std::ostringstream o;
    for (auto& e : hist) o << e.id << ' ' << (e.image ? 'i' : 't') << ' ' << e.hash << ' ' << e.w << ' ' << e.h << '\n';
    write_file(dir() + "/index", o.str());
}

void remove_entry(size_t i) {
    std::error_code ec;
    fs::remove(data_file(hist[i]), ec);
    fs::remove(thumb_file(hist[i]), ec);
    hist.erase(hist.begin() + i);
}

std::string read_file(const std::string& path, size_t limit = SIZE_MAX) {
    std::ifstream f(path, std::ios::binary);
    std::string d(std::min<size_t>(limit, fs::exists(path) ? fs::file_size(path) : 0), '\0');
    f.read(d.data(), d.size());
    d.resize(f.gcount());
    return d;
}

cairo_surface_t* png_from_memory(const std::string& data) {
    struct Reader { const std::string* s; size_t off; } r{&data, 0};
    cairo_surface_t* s = cairo_image_surface_create_from_png_stream(
        [](void* c, unsigned char* out, unsigned int n) {
            auto* r = static_cast<Reader*>(c);
            if (r->off + n > r->s->size()) return CAIRO_STATUS_READ_ERROR;
            memcpy(out, r->s->data() + r->off, n);
            r->off += n;
            return CAIRO_STATUS_SUCCESS;
        }, &r);
    if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
    cairo_surface_destroy(s);
    return nullptr;
}

// Records a copy: duplicates move to the top, the oldest beyond max_items are deleted.
void store(bool image, const std::string& data) {
    if (data.empty() || (!image && data.find_first_not_of(" \t\r\n") == std::string::npos)) return;
    size_t h = std::hash<std::string>{}(data) ^ size_t(image);
    if (auto it = std::find_if(hist.begin(), hist.end(), [&](auto& e) { return e.hash == h; }); it != hist.end()) {
        Entry e = *it;
        hist.erase(it);
        hist.push_front(e);
        save_index();
        return;
    }
    uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    uint64_t top = 0;  // highest id, not the front one: a re-copied entry moves up with its old id
    for (auto& x : hist) top = std::max(top, x.id);
    Entry e{std::max(now, top + 1), image, h};
    if (image) {
        cairo_surface_t* s = png_from_memory(data);
        if (!s) return;  // not a valid PNG: skip
        e.w = cairo_image_surface_get_width(s);
        e.h = cairo_image_surface_get_height(s);
        double k = std::min(double(cfg.thumb_w) / e.w, double(cfg.thumb_h) / e.h);
        int tw = std::max(1, int(e.w * k)), th = std::max(1, int(e.h * k));
        cairo_surface_t* t = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, tw, th);
        cairo_t* cr = cairo_create(t);
        cairo_scale(cr, k, k);
        cairo_set_source_surface(cr, s, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
        cairo_paint(cr);
        cairo_destroy(cr);
        cairo_surface_write_to_png(t, thumb_file(e).c_str());
        cairo_surface_destroy(t);
        cairo_surface_destroy(s);
    }
    if (!write_file(data_file(e), data)) return;
    hist.push_front(e);
    load_theme();  // Settings > Clipboard may have changed the length since
    while (hist.size() > size_t(cfg.max_items ? cfg.max_items : theme.clip_history)) remove_entry(hist.size() - 1);
    save_index();
}

// Which mime to read from an offer: "" means don't record it.
std::string choose_mime(const std::vector<std::string>& mimes) {
    auto has = [&](const std::string& m) { return std::find(mimes.begin(), mimes.end(), m) != mimes.end(); };
    if (has(cfg.secret_mime)) return "";  // password manager secret
    for (auto& m : cfg.text_mimes) if (has(m)) return m;
    return has(cfg.image_mime) ? cfg.image_mime : "";
}

// ── daemon ───────────────────────────────────────────────────────────────────
wl_display* dpy;
wl_seat* seat;
ext_data_control_manager_v1* dcm;
ext_data_control_device_v1* device;
std::map<ext_data_control_offer_v1*, std::vector<std::string>> offers;
bool skip_next;  // the selection event that follows our own set_selection

struct Pending { int fd; bool image; std::string data; };
std::vector<Pending> pending;

ext_data_control_source_v1* our_source;
std::shared_ptr<const std::string> our_data;

const ext_data_control_offer_v1_listener offer_lis = {
    .offer = [](void*, ext_data_control_offer_v1* o, const char* mime) { offers[o].push_back(mime); },
};

void drop_offer(ext_data_control_offer_v1* o) {
    if (!o) return;
    offers.erase(o);
    ext_data_control_offer_v1_destroy(o);
}

const ext_data_control_device_v1_listener dev_lis = {
    .data_offer = [](void*, ext_data_control_device_v1*, ext_data_control_offer_v1* o) {
        offers[o];
        ext_data_control_offer_v1_add_listener(o, &offer_lis, nullptr);
    },
    .selection = [](void*, ext_data_control_device_v1*, ext_data_control_offer_v1* o) {
        if (!o) return;  // clipboard emptied: history stays
        std::string mime = skip_next ? "" : choose_mime(offers[o]);
        skip_next = false;
        int p[2];
        if (!mime.empty() && pipe2(p, O_CLOEXEC) == 0) {
            ext_data_control_offer_v1_receive(o, mime.c_str(), p[1]);
            wl_display_flush(dpy);
            close(p[1]);
            fcntl(p[0], F_SETFL, O_NONBLOCK);
            pending.push_back({p[0], mime == cfg.image_mime, {}});
        }
        drop_offer(o);
    },
    .finished = [](void*, ext_data_control_device_v1*) { fprintf(stderr, "nclip: data device finished\n"); exit(1); },
    .primary_selection = [](void*, ext_data_control_device_v1*, ext_data_control_offer_v1* o) { drop_offer(o); },
};

const ext_data_control_source_v1_listener src_lis = {
    .send = [](void*, ext_data_control_source_v1*, const char*, int32_t fd) {
        std::thread([d = our_data, fd] {  // a thread, so a slow reader never blocks the daemon
            for (size_t off = 0; off < d->size();) {
                ssize_t n = write(fd, d->data() + off, d->size() - off);
                if (n <= 0) break;
                off += n;
            }
            close(fd);
        }).detach();
    },
    .cancelled = [](void*, ext_data_control_source_v1* s) {
        ext_data_control_source_v1_destroy(s);
        if (s == our_source) our_source = nullptr;
    },
};

void set_clipboard(uint64_t id) {
    auto it = std::find_if(hist.begin(), hist.end(), [&](auto& e) { return e.id == id; });
    if (it == hist.end()) return;
    Entry e = *it;
    our_data = std::make_shared<const std::string>(read_file(data_file(e)));
    if (our_source) ext_data_control_source_v1_destroy(our_source);
    our_source = ext_data_control_manager_v1_create_data_source(dcm);
    if (e.image) ext_data_control_source_v1_offer(our_source, cfg.image_mime.c_str());
    else for (auto& m : cfg.text_mimes) ext_data_control_source_v1_offer(our_source, m.c_str());
    ext_data_control_source_v1_add_listener(our_source, &src_lis, nullptr);
    ext_data_control_device_v1_set_selection(device, our_source);
    skip_next = true;
    hist.erase(it);
    hist.push_front(e);
    save_index();
}

void handle_command(const std::string& line) {
    std::istringstream in(line);
    std::string cmd;
    in >> cmd;
    if (cmd == "add") {  // used by nshot for screenshots and OCR text
        char kind = 0;
        std::string path;
        in >> kind >> std::ws;
        std::getline(in, path);
        bool image = kind == 'i';
        if (fs::is_regular_file(path) && fs::file_size(path) <= (image ? cfg.max_image : cfg.max_text)) {
            store(image, read_file(path));
            if (!hist.empty()) set_clipboard(hist.front().id);
        }
        return;
    }
    uint64_t id = 0;
    in >> id;
    if (cmd == "set") set_clipboard(id);
    else if (cmd == "del") {
        auto it = std::find_if(hist.begin(), hist.end(), [&](auto& e) { return e.id == id; });
        if (it != hist.end()) { remove_entry(it - hist.begin()); save_index(); }
    } else if (cmd == "clear") {
        while (!hist.empty()) remove_entry(0);
        save_index();
    }
}

const wl_registry_listener daemon_reg = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t) {
        std::string i = iface;
        if (i == ext_data_control_manager_v1_interface.name)
            dcm = (ext_data_control_manager_v1*)wl_registry_bind(r, name, &ext_data_control_manager_v1_interface, 1);
        else if (i == wl_seat_interface.name && !seat)
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, 1);
    },
    .global_remove = [](void*, wl_registry*, uint32_t) {},
};

int daemon_main() {
    int lock = open(runtime("nclip.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) != 0) return 0;  // already running
    signal(SIGPIPE, SIG_IGN);  // a reader closing early must not kill us
    umask(077);
    std::error_code ec;
    fs::create_directories(dir(), ec);
    load_index();

    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nclip: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &daemon_reg, nullptr);
    wl_display_roundtrip(dpy);
    if (!dcm || !seat) { fprintf(stderr, "nclip: compositor lacks ext-data-control-v1\n"); return 1; }
    device = ext_data_control_manager_v1_get_data_device(dcm, seat);
    ext_data_control_device_v1_add_listener(device, &dev_lis, nullptr);

    std::string sock_path = runtime("nclip.sock");
    unlink(sock_path.c_str());
    int srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, sock_path.c_str(), sizeof a.sun_path - 1);
    if (bind(srv, (sockaddr*)&a, sizeof a) < 0 || listen(srv, 4) < 0) { perror("nclip: socket"); return 1; }

    for (;;) {
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        std::vector<pollfd> fds = {{wl_display_get_fd(dpy), POLLIN, 0}, {srv, POLLIN, 0}};
        for (auto& p : pending) fds.push_back({p.fd, POLLIN, 0});
        if (poll(fds.data(), fds.size(), -1) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        wl_display_dispatch_pending(dpy);

        if (fds[1].revents & POLLIN) {
            int c = accept4(srv, nullptr, nullptr, SOCK_CLOEXEC);
            if (c >= 0) {
                char b[4200] = {};  // room for a command plus a full path
                timeval tv{1, 0};  // never hang on a stuck client
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
                if (read(c, b, sizeof b - 1) > 0) handle_command(b);
                close(c);
            }
        }
        // finish reads; fds[2..] match pending entries in the same order
        for (size_t i = pending.size(); i-- > 0;) {
            if (!(fds[2 + i].revents & (POLLIN | POLLHUP))) continue;
            Pending& p = pending[i];
            char b[65536];
            ssize_t n;
            while ((n = read(p.fd, b, sizeof b)) > 0) p.data.append(b, n);
            size_t limit = p.image ? cfg.max_image : cfg.max_text;
            bool done = n == 0 || p.data.size() > limit || (n < 0 && errno != EAGAIN);
            if (!done) continue;
            close(p.fd);
            if (n == 0 && p.data.size() <= limit) store(p.image, p.data);
            explicit_bzero(p.data.data(), p.data.size());
            pending.erase(pending.begin() + i);
        }
    }
    return 1;  // wayland went away
}

bool send_command(const std::string& cmd) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, runtime("nclip.sock").c_str(), sizeof a.sun_path - 1);
    bool ok = fd >= 0 && connect(fd, (sockaddr*)&a, sizeof a) == 0 && write(fd, cmd.data(), cmd.size()) == ssize_t(cmd.size());
    if (fd >= 0) close(fd);
    if (!ok) fprintf(stderr, "nclip: daemon not running\n");
    return ok;
}

// ── picker ───────────────────────────────────────────────────────────────────
struct Item { Entry e; std::string text, preview, lower; int lines = 0; cairo_surface_t* thumb = nullptr; };
std::vector<Item> items;
std::vector<int> shown;  // indices into items matching the query
std::string query;
int sel, scroll;
bool dirty = true, running = true;

std::string lower(std::string s) {
    for (auto& c : s) c = std::tolower((unsigned char)c);
    return s;
}

// One line for the list: whitespace runs collapse to single spaces.
std::string one_line(const std::string& s) {
    std::string r;
    bool space = false;
    for (char c : s) {
        if (c == '\n' || c == '\t' || c == '\r' || c == ' ') { space = !r.empty(); continue; }
        if (space) { r += ' '; space = false; }
        r += c;
    }
    return r;
}

void load_items() {
    load_index();
    for (auto& e : hist) {
        Item it{e};
        if (e.image) it.thumb = load_image(thumb_file(e));
        else {
            it.text = read_file(data_file(e), cfg.preview_bytes);
            it.preview = one_line(it.text.substr(0, 512));
            it.lower = lower(it.text);
            it.lines = std::count(it.text.begin(), it.text.end(), '\n') + (it.text.empty() || it.text.back() == '\n' ? 0 : 1);
        }
        items.push_back(std::move(it));
    }
}

void refilter() {
    shown.clear();
    std::string q = lower(query);
    for (size_t i = 0; i < items.size(); i++) {
        const Item& it = items[i];
        if (q.empty() || (it.e.image ? lower(txt.image).find(q) != std::string::npos : it.lower.find(q) != std::string::npos))
            shown.push_back(int(i));
    }
    sel = std::min(sel, std::max(0, int(shown.size()) - 1));
    scroll = std::min(scroll, sel);
    dirty = true;
}

void move_sel(int d) {
    if (shown.empty()) return;
    sel = std::clamp(sel + d, 0, int(shown.size()) - 1);
    if (sel < scroll) scroll = sel;
    if (sel >= scroll + cfg.rows) scroll = sel - cfg.rows + 1;
    dirty = true;
}

void choose(int i) {
    if (i < 0 || i >= int(shown.size())) return;
    send_command("set " + std::to_string(items[shown[i]].e.id));
    running = false;
}

void forget(int i) {
    if (i < 0 || i >= int(shown.size())) return;
    if (!send_command("del " + std::to_string(items[shown[i]].e.id))) return;
    if (items[shown[i]].thumb) cairo_surface_destroy(items[shown[i]].thumb);
    items.erase(items.begin() + shown[i]);
    refilter();
}

wl_compositor* comp;
wl_shm* shm;
zwlr_layer_shell_v1* lsh;
wl_surface* surf;
zwlr_layer_surface_v1* lsurf;
int W, H, rows_y0;
double S = 1;    // ui scale from the theme; W/H are logical, BW/BH the buffer in pixels
int BW, BH;
bool configured;

Buf bufs[2];
Scale sc;    // surf's screen scale (hidpi.hpp)
int SW, SH;  // surf's size in logical px; BW x BH is its buffer

std::pair<int, int> layout(PangoLayout* L, const std::string& text, int maxw = 0) {
    pango_layout_set_width(L, maxw > 0 ? maxw * PANGO_SCALE : -1);
    pango_layout_set_text(L, text.c_str(), -1);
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
    double lw = cfg.line_w;
    round_rect(cr, lw / 2, lw / 2, W - lw, H - lw, cfg.radius);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, lw);
    cairo_stroke(cr);

    PangoLayout* L = pango_cairo_create_layout(cr);
    pango_layout_set_ellipsize(L, PANGO_ELLIPSIZE_END);
    int p = cfg.pad, tx = p + cfg.thumb_w + cfg.gap;
    set_font(L, cfg.icon_pt);
    auto [sw, sh] = layout(L, txt.search);
    show(cr, L, p + (cfg.thumb_w - sw) / 2.0, p + (cfg.input_h - sh) / 2.0, pal.muted);
    set_font(L, cfg.text_pt);
    auto [qw, qh] = layout(L, query.empty() ? txt.placeholder : query, W - tx - p);
    show(cr, L, tx, p + (cfg.input_h - qh) / 2.0, query.empty() ? pal.muted : pal.text);
    rgb(cr, pal.accent);
    cairo_rectangle(cr, tx + (query.empty() ? 0 : qw), p + (cfg.input_h - qh) / 2.0, cfg.caret_w, qh);
    cairo_fill(cr);
    double sy = p + cfg.input_h;
    rgb(cr, pal.border);
    cairo_rectangle(cr, p, sy, W - 2 * p, lw);
    cairo_fill(cr);
    rows_y0 = int(sy + lw);

    if (shown.empty()) {
        auto [w, h] = layout(L, items.empty() ? txt.empty : txt.no_results);
        show(cr, L, tx, rows_y0 + (cfg.row_h - h) / 2.0, pal.muted);
    }
    for (int i = scroll; i < int(shown.size()) && i < scroll + cfg.rows; i++) {
        const Item& it = items[shown[i]];
        double y = rows_y0 + (i - scroll) * cfg.row_h;
        if (i == sel) {
            rgb(cr, pal.border);
            round_rect(cr, p / 2.0, y, W - p, cfg.row_h, cfg.row_radius);
            cairo_fill(cr);
        }
        if (it.thumb) {
            int tw = cairo_image_surface_get_width(it.thumb), th = cairo_image_surface_get_height(it.thumb);
            double ix = p + (cfg.thumb_w - tw) / 2.0, iy = y + (cfg.row_h - th) / 2.0;
            cairo_save(cr);
            round_rect(cr, ix, iy, tw, th, cfg.row_radius / 2.0);
            cairo_clip(cr);
            cairo_set_source_surface(cr, it.thumb, ix, iy);
            cairo_paint(cr);
            cairo_restore(cr);
        } else {
            set_font(L, cfg.icon_pt);
            auto [gw, gh] = layout(L, txt.text_icon);
            show(cr, L, p + (cfg.thumb_w - gw) / 2.0, y + (cfg.row_h - gh) / 2.0, pal.muted);
        }
        char hint[64] = "";
        if (it.e.image) snprintf(hint, sizeof hint, "%d×%d", it.e.w, it.e.h);
        else if (it.lines > 1) snprintf(hint, sizeof hint, txt.lines.c_str(), it.lines);
        set_font(L, cfg.small_pt);
        int hw = hint[0] ? layout(L, hint).first : 0;
        if (hw) {
            auto [w, h] = layout(L, hint);
            show(cr, L, W - p - w, y + (cfg.row_h - h) / 2.0, pal.muted);
        }
        set_font(L, cfg.text_pt);
        auto [nw, nh] = layout(L, it.e.image ? txt.image : it.preview, W - tx - p - hw - cfg.gap);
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

xkb_context* xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
xkb_keymap* keymap;
xkb_state* kstate;
int rep_fd = -1, rep_rate = 25, rep_delay = 600;
uint32_t rep_key;

void pop_utf8(std::string& s) {
    while (!s.empty() && (s.back() & 0xC0) == 0x80) s.pop_back();
    if (!s.empty()) s.pop_back();
}

void handle_key(uint32_t code) {
    xkb_keysym_t sym = xkb_state_key_get_one_sym(kstate, code);
    bool ctrl = xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    switch (sym) {
    case XKB_KEY_Escape: running = false; return;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: choose(sel); return;
    case XKB_KEY_Delete: forget(sel); return;
    case XKB_KEY_Up: case XKB_KEY_ISO_Left_Tab: move_sel(-1); return;
    case XKB_KEY_Down: case XKB_KEY_Tab: move_sel(1); return;
    case XKB_KEY_Page_Up: move_sel(-cfg.rows); return;
    case XKB_KEY_Page_Down: move_sel(cfg.rows); return;
    case XKB_KEY_BackSpace: pop_utf8(query); refilter(); return;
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
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t group) {
        if (kstate) xkb_state_update_mask(kstate, dep, lat, lck, 0, 0, group);
    },
    .repeat_info = [](void*, wl_keyboard*, int32_t rate, int32_t delay) { rep_rate = rate; rep_delay = delay; },
};

int row_at(double y) {
    int i = scroll + int((y - rows_y0) / cfg.row_h);
    return y >= rows_y0 && i < int(shown.size()) && i < scroll + cfg.rows ? i : -1;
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
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t st) {
        if (st != WL_POINTER_BUTTON_STATE_PRESSED) return;
        if (button == BTN_LEFT) choose(row_at(ptr_y));
        else if (button == BTN_MIDDLE) forget(row_at(ptr_y));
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

const wl_registry_listener picker_reg = {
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

int picker_main() {
    int lock = open(runtime("nclip-pick.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) != 0) {  // second Mod+V closes the open picker
        char b[16] = {};
        if (pread(lock, b, sizeof b - 1, 0) > 0 && atoi(b) > 0) kill(atoi(b), SIGTERM);
        return 0;
    }
    std::string pid = std::to_string(getpid());
    if (lock >= 0 && (ftruncate(lock, 0) != 0 || pwrite(lock, pid.data(), pid.size(), 0) < 0)) perror("nclip: lock");

    load_theme();

    fit_sizes();
    auto [sw, sh] = focused_screen();  // where it opens
    S = fit_scale(ui_scale("clipboard"), cfg.width, surface_h(), sw, sh, cfg.screen_margin);
    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nclip: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &picker_reg, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lsh) { fprintf(stderr, "nclip: compositor lacks wl_shm or layer-shell\n"); return 1; }

    surf = wl_compositor_create_surface(comp);
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nclip");
    zwlr_layer_surface_v1_set_anchor(lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
    zwlr_layer_surface_v1_set_size(lsurf, int(cfg.width * S), int(surface_h() * S));
    zwlr_layer_surface_v1_set_margin(lsurf, fit_top(int(cfg.margin_top * S), int(surface_h() * S), sh, cfg.screen_margin), 0, 0, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_lis, nullptr);
    scale_attach(sc, surf, [](Scale&) { BW = sc.px(SW); BH = sc.px(SH); dirty = true; });
    wl_surface_commit(surf);
    load_items();  // while the compositor maps the surface
    refilter();

    rep_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    while (running) {
        wl_display_dispatch_pending(dpy);
        if (dirty) draw();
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
            for (uint64_t k = 0; k < n && rep_key && running; k++) handle_key(rep_key);
        }
    }
    wl_display_flush(dpy);
    return 0;
}

void selftest() {
    std::string tmpl = runtime_dir() + "/nclip-test-XXXXXX";
    setenv("XDG_STATE_HOME", mkdtemp(tmpl.data()), 1);
    std::error_code ec;
    fs::create_directories(dir(), ec);
    cfg.max_items = 3;
    store(false, "one");
    store(false, "two");
    store(false, "   \n");  // whitespace only: skipped
    assert(hist.size() == 2 && read_file(data_file(hist[0])) == "two");
    store(false, "one");  // duplicate moves to the top, no new entry
    assert(hist.size() == 2 && read_file(data_file(hist[0])) == "one");
    store(false, "three");
    store(false, "four");  // over max_items: oldest ("two") deleted with its file
    assert(hist.size() == 3 && std::none_of(hist.begin(), hist.end(), [](auto& e) { return read_file(data_file(e)) == "two"; }));
    std::string oldest = data_file(hist.back());
    load_index();
    assert(hist.size() == 3 && data_file(hist.back()) == oldest);  // index round-trips
    assert(choose_mime({"text/plain", "x-kde-passwordManagerHint"}).empty());  // secrets never recorded
    assert(choose_mime({"image/png", "text/plain;charset=utf-8"}) == "text/plain;charset=utf-8");
    assert(choose_mime({"text/html", "image/png"}) == "image/png" && choose_mime({"text/html"}).empty());
    assert(one_line("  a\n\tb  c \n") == "a b c");
    fs::remove_all(state_home(), ec);
    puts("selftest ok");
}

// `nclip --preview DIR`: the picker with sample entries (never your history), searching, and empty.
void preview(const std::string& dir) {
    load_theme();
    fit_sizes();
    S = ui_scale("clipboard");
    W = cfg.width;
    H = surface_h();
    for (auto t : {"git commit -m \"Fix wallpaper picker freezes and touchpad scrolling\"", "https://github.com/niri-wm/niri/wiki",
                   "Meeting notes\n- picker lag fixed\n- tray icons work\n- settings wider", "",
                   "A very long line of copied text that goes on and on past the width of the clipboard window for sure",
                   "192.168.1.42", "#7aa2f7"}) {
        Item it;
        it.e.image = !*t;
        it.text = t;
        it.preview = one_line(it.text);
        it.lower = it.text;
        it.lines = std::count(it.text.begin(), it.text.end(), '\n') + 1;
        items.push_back(it);
    }
    for (auto [name, q] : {std::pair{"list", ""}, {"search", "git"}, {"nothing", "zzzzqq"}}) {
        query = q;
        refilter();
        preview_png(dir + "/" + name + ".png", W, H, S, [](cairo_t* cr) { paint(cr); });
    }
}

int main(int argc, char** argv) {
    buf_released = [] { dirty = true; };
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "--preview" && argc > 2) { preview(argv[2]); return 0; }
    if (cmd.empty()) return daemon_main();
    if (cmd == "pick") return picker_main();
    if (cmd == "clear") return send_command("clear") ? 0 : 1;
    if (cmd == "--selftest") { selftest(); return 0; }
    fprintf(stderr, "usage: nclip [pick | clear]\n");
    return 2;
}
