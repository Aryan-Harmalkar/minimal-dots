// nshot: screenshots, OCR and screen recording for niri-dots.
//   nshot            freeze the screen, drag a region (click/Enter = full screen, W = pick a window)
//   nshot screen     full screen right away         nshot window   focused window (niri captures it)
//   nshot ocr        drag over text, recognised text goes to the clipboard
//   nshot record     drag a region to record it; run again (or click the bar) to stop
//   nshot record screen   record the whole screen right away
// Shots are saved to cfg.shots_dir and put on the clipboard through nclip.
#include <cairo.h>
#include <pango/pangocairo.h>
#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>
#include <tesseract/baseapi.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "cursor-shape-v1-client-protocol.h"
#include "shm.hpp"
#include "preview.hpp"
#include "font.hpp"
#include "theme.hpp"
#include "hidpi.hpp"
#include "xdg.hpp"
#include "output.hpp"
#include "wlr-screencopy-unstable-v1-client-protocol.h"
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
#include <list>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

using json = nlohmann::json;
namespace fs = std::filesystem;

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
struct Strings {
    std::string hint = "Drag to select  ·  Click or Enter: full screen  ·  W: window  ·  Esc: cancel";
    std::string hint_ocr = "Drag over the text  ·  Esc: cancel";
    std::string hint_record = "Drag to record a region  ·  Click or Enter: full screen  ·  Esc: cancel";
    std::string size_fmt = "%d × %d";
    std::string app = "nshot";
    std::string saved = "Screenshot saved", copied_text = "Text copied", no_text = "No text found";
    std::string rec_saved = "Recording saved", rec_failed = "Recording failed";
    std::string rec_hung = "The recorder stopped responding and was closed";
} txt;

struct Config {
    std::string shots_dir = user_dir("PICTURES", "Pictures") + "/Screenshots";
    std::string videos_dir = user_dir("VIDEOS", "Videos") + "/Recordings";
    std::string file_fmt = "%Y-%m-%d_%H-%M-%S";
    double hint_pt = 10, label_pt = 9;
    double dim = 0.45;       // darkening outside the selection
    int border_w = 2;        // selection outline
    int min_drag = 4;        // smaller drags count as a click (= full screen)
    int hint_top = 24, hint_pad = 16, hint_h = 36, label_gap = 8, label_pad = 8, label_h = 24;
    int screen_margin = 12;  // a pill wider than the screen less this on each side shrinks to fit
    // OCR
    std::string ocr_lang = "eng";
    int ocr_scale = 2, ocr_dpi = 192;  // screen text is ~96 dpi; doubling helps tesseract a lot
    // recording: VAAPI H.264 on the GPU keeps the CPU idle (AMD and Intel with Mesa / intel-media-driver)
    std::string recorder = "wf-recorder", rec_codec = "h264_vaapi";
    std::string rec_device = "";            // empty: first render node not driven by nvidia (no VAAPI encode there)
    std::string rec_soft_codec = "libx264"; // CPU fallback: no such GPU, or one without a VAAPI H.264 encoder
    int rec_gpu_try_s = 3;                  // a GPU recording that ends by itself this soon, with no file, goes again on the CPU
    std::string drm_dir = "/dev/dri", drm_sys = "/sys/class/drm";
    std::string rec_audio = "@DEFAULT_MONITOR@";  // what you hear, not the microphone
    std::string rec_file = "nshot-rec";           // in $XDG_RUNTIME_DIR: "<pid> <start> <path>"; SIGUSR1 to <pid> stops
    std::string rec_log = "nshot-rec.log";        // wf-recorder output, in $XDG_RUNTIME_DIR
    int rec_min = 128;       // VAAPI H.264 fails (or hangs) below 128 px per side on some GPUs
    int rec_stop_s = 5;      // after a stop request, kill a recorder that has not finished by then
    int notify_ms = 4000;
} cfg;

// Sizes that hold text grow with font.scale above 100 % (common/font.hpp).
void fit_sizes() {
    static const Config d = cfg;
    grow_sizes({{&cfg.hint_pad, d.hint_pad}, {&cfg.hint_h, d.hint_h}, {&cfg.label_gap, d.label_gap}, {&cfg.label_pad, d.label_pad}, {&cfg.label_h, d.label_h}});
}

// ── helpers ──────────────────────────────────────────────────────────────────
std::string runtime(const std::string& name) { return runtime_dir() + "/" + name; }

std::string new_path(const std::string& dir, const char* ext) {
    char b[64];
    time_t t = time(nullptr);
    strftime(b, sizeof b, cfg.file_fmt.c_str(), localtime(&t));
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir + "/" + b + ext;
}

struct Rect { int x, y, w, h; };

// Selection from two drag corners, clamped to the screen.
Rect norm_rect(double x0, double y0, double x1, double y1, int W, int H) {
    int ax = std::clamp(int(std::min(x0, x1)), 0, W), ay = std::clamp(int(std::min(y0, y1)), 0, H);
    int bx = std::clamp(int(std::max(x0, x1) + 0.5), 0, W), by = std::clamp(int(std::max(y0, y1) + 0.5), 0, H);
    return {ax, ay, bx - ax, by - ay};
}

// wf-recorder geometry; h264 wants even sizes.
// Grows a too-small selection to at least m×m around its centre, staying on screen.
Rect grow_rect(Rect r, int m, int W, int H) {
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (r.w < m) { r.x = cx - m / 2; r.w = m; }
    if (r.h < m) { r.y = cy - m / 2; r.h = m; }
    r.w = std::min(r.w, W);
    r.h = std::min(r.h, H);
    r.x = std::clamp(r.x, 0, W - r.w);
    r.y = std::clamp(r.y, 0, H - r.h);
    return r;
}

// r on a screen placed at ox, oy: wf-recorder takes desktop coordinates.
std::string rec_geometry(Rect r, int ox = 0, int oy = 0) {
    return std::to_string(ox + r.x) + "," + std::to_string(oy + r.y) + " " + std::to_string(r.w & ~1) + "x" + std::to_string(r.h & ~1);
}

void notify(const std::string& summary, const std::string& body, const std::string& image = "") {
    try {
        auto bus = sdbus::createSessionBusConnection();
        auto n = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.Notifications"}, sdbus::ObjectPath{"/org/freedesktop/Notifications"});
        std::map<std::string, sdbus::Variant> hints;
        if (!image.empty()) hints["image-path"] = sdbus::Variant(image);
        uint32_t id;
        n->callMethod("Notify").onInterface("org.freedesktop.Notifications")
            .withArguments(txt.app, uint32_t(0), std::string(), summary, body, std::vector<std::string>{}, hints, int32_t(cfg.notify_ms))
            .storeResultsTo(id);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nshot: notify: %s\n", e.what()); }
}

// Hands a file to nclip ("add t|i PATH"): it records it and serves it as the clipboard.
bool clip_add(char kind, const std::string& path) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, runtime("nclip.sock").c_str(), sizeof a.sun_path - 1);
    std::string cmd = std::string("add ") + kind + " " + path;
    bool ok = fd >= 0 && connect(fd, (sockaddr*)&a, sizeof a) == 0 && write(fd, cmd.data(), cmd.size()) == ssize_t(cmd.size());
    if (ok) {  // the daemon closes once it has read the file, so the caller may delete it after this
        timeval tv{2, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        char c;
        while (read(fd, &c, 1) > 0) {}
    } else fprintf(stderr, "nshot: nclip not running, not copied\n");
    if (fd >= 0) close(fd);
    return ok;
}

json niri(const json& req) { return json::parse(niri_call(req.dump()), nullptr, false); }

// niri captures windows itself (hidden parts included), copies and announces them.
void shoot_window(json id) {
    niri({{"Action", {{"ScreenshotWindow", {{"id", id}, {"write_to_disk", true}, {"show_pointer", false},
                                              {"path", new_path(cfg.shots_dir, ".png")}}}}}});
}

void pick_window() {
    json r = niri("PickWindow");  // niri shows its own picker cursor until a window is clicked
    if (r.is_object() && r.contains("Ok") && r["Ok"].contains("PickedWindow") && r["Ok"]["PickedWindow"].is_object())
        shoot_window(r["Ok"]["PickedWindow"]["id"]);
}

// ── wayland: capture + selection overlay ─────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
std::list<OutputInfo> outputs;
wl_output* output;  // the screen we shoot: the focused one
int out_x, out_y;   // its place on the desktop
int out_lw;         // its logical width (a scaled screen: fewer than its capture pixels)
wl_seat* seat;
zwlr_layer_shell_v1* lsh;
zwlr_screencopy_manager_v1* scm;
wp_cursor_shape_manager_v1* shapes;

struct Capture {
    void* data = nullptr; size_t size = 0;
    wl_buffer* buf = nullptr;
    uint32_t format = 0; int w = 0, h = 0, stride = 0;
    bool y_invert = false, done = false, failed = false;
} cap;
cairo_surface_t* frozen;

const zwlr_screencopy_frame_v1_listener frame_lis = {
    .buffer = [](void*, zwlr_screencopy_frame_v1*, uint32_t fmt, uint32_t w, uint32_t h, uint32_t stride) {
        cap.format = fmt; cap.w = w; cap.h = h; cap.stride = stride;
    },
    .flags = [](void*, zwlr_screencopy_frame_v1*, uint32_t flags) { cap.y_invert = flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT; },
    .ready = [](void*, zwlr_screencopy_frame_v1*, uint32_t, uint32_t, uint32_t) { cap.done = true; },
    .failed = [](void*, zwlr_screencopy_frame_v1*) { cap.failed = true; },
    .damage = [](void*, zwlr_screencopy_frame_v1*, uint32_t, uint32_t, uint32_t, uint32_t) {},
    .linux_dmabuf = [](void*, zwlr_screencopy_frame_v1*, uint32_t, uint32_t, uint32_t) {},
    .buffer_done = [](void*, zwlr_screencopy_frame_v1* f) {  // all buffer types announced: copy into shm
        cap.size = size_t(cap.stride) * cap.h;
        int fd = memfd_create("nshot", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, cap.size) < 0) { cap.failed = true; if (fd >= 0) close(fd); return; }
        cap.data = mmap(nullptr, cap.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        wl_shm_pool* pool = wl_shm_create_pool(shm, fd, cap.size);
        cap.buf = wl_shm_pool_create_buffer(pool, 0, cap.w, cap.h, cap.stride, cap.format);
        wl_shm_pool_destroy(pool);
        close(fd);
        zwlr_screencopy_frame_v1_copy(f, cap.buf);
    },
};

// Grabs the whole output into `frozen` (cairo RGB24).
bool capture() {
    auto* f = zwlr_screencopy_manager_v1_capture_output(scm, 0, output);
    zwlr_screencopy_frame_v1_add_listener(f, &frame_lis, nullptr);
    while (!cap.done && !cap.failed && wl_display_dispatch(dpy) >= 0) {}
    zwlr_screencopy_frame_v1_destroy(f);
    if (!cap.done) { fprintf(stderr, "nshot: screen capture failed\n"); return false; }
    auto* px = static_cast<uint8_t*>(cap.data);
    if (cap.format == WL_SHM_FORMAT_XBGR8888 || cap.format == WL_SHM_FORMAT_ABGR8888)  // cairo wants BGRX in memory
        for (int y = 0; y < cap.h; y++)
            for (int x = 0; x < cap.w; x++) std::swap(px[y * cap.stride + x * 4], px[y * cap.stride + x * 4 + 2]);
    else if (cap.format != WL_SHM_FORMAT_XRGB8888 && cap.format != WL_SHM_FORMAT_ARGB8888) {
        fprintf(stderr, "nshot: unsupported capture format %u\n", cap.format);  // shortcut: 8-bit RGB formats only
        return false;
    }
    if (cap.y_invert)
        for (int y = 0; y < cap.h / 2; y++)
            std::swap_ranges(px + y * cap.stride, px + (y + 1) * cap.stride, px + (cap.h - 1 - y) * cap.stride);
    frozen = cairo_image_surface_create_for_data(px, CAIRO_FORMAT_RGB24, cap.w, cap.h, cap.stride);
    return true;
}

cairo_surface_t* crop(Rect r) {
    cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_RGB24, r.w, r.h);
    cairo_t* cr = cairo_create(out);
    cairo_set_source_surface(cr, frozen, -r.x, -r.y);
    cairo_paint(cr);
    cairo_destroy(cr);
    return out;
}

// ── what happens with a selection ────────────────────────────────────────────
enum Mode { SHOT, OCR, RECORD };
Mode mode = SHOT;

void finish_shot(Rect r) {
    cairo_surface_t* img = crop(r);
    std::string path = new_path(cfg.shots_dir, ".png");
    bool ok = cairo_surface_write_to_png(img, path.c_str()) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(img);
    if (!ok) { fprintf(stderr, "nshot: cannot write %s\n", path.c_str()); return; }
    clip_add('i', path);
    notify(txt.saved, fs::path(path).filename(), path);
}

std::string ocr(Rect r) {
    int k = cfg.ocr_scale, w = r.w * k, h = r.h * k;
    cairo_surface_t* big = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    cairo_t* cr = cairo_create(big);
    cairo_scale(cr, k, k);
    cairo_set_source_surface(cr, frozen, -r.x, -r.y);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(big);
    tesseract::TessBaseAPI api;
    std::string out;
    if (api.Init(nullptr, cfg.ocr_lang.c_str()) == 0) {
        api.SetImage(cairo_image_surface_get_data(big), w, h, 4, cairo_image_surface_get_stride(big));
        api.SetSourceResolution(cfg.ocr_dpi);
        if (char* t = api.GetUTF8Text()) { out = t; delete[] t; }
        api.End();
    } else fprintf(stderr, "nshot: tesseract has no '%s' language data\n", cfg.ocr_lang.c_str());
    cairo_surface_destroy(big);
    while (!out.empty() && isspace((unsigned char)out.back())) out.pop_back();
    return out;
}

void finish_ocr(Rect r) {
    std::string text = ocr(r);
    if (text.empty()) { notify(txt.no_text, ""); return; }
    std::string tmp = runtime("nshot-ocr.txt");  // runtime dir is private to the user
    { std::ofstream(tmp) << text; }
    clip_add('t', tmp);
    unlink(tmp.c_str());
    notify(txt.copied_text, text.substr(0, 200));
}

// Returns the recorder's pid if a recording is running.
pid_t recording_pid() {
    std::ifstream f(runtime(cfg.rec_file));
    pid_t pid = 0;
    f >> pid;
    return pid > 0 && kill(pid, 0) == 0 ? pid : 0;
}

// A GPU render node for hardware encoding: cfg.rec_device, else the first one whose driver is not nvidia.
std::string render_node() {
    if (!cfg.rec_device.empty()) return cfg.rec_device;
    std::vector<std::string> nodes;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(cfg.drm_dir, ec))
        if (e.path().filename().string().starts_with("renderD")) nodes.push_back(e.path().filename());
    std::sort(nodes.begin(), nodes.end());
    for (auto& n : nodes) {
        std::string drv = fs::read_symlink(cfg.drm_sys + "/" + n + "/device/driver", ec).filename();
        if (!ec && drv != "nvidia") return cfg.drm_dir + "/" + n;
    }
    return "";
}

void record(Rect r, int lock_fd) {
    std::string path = new_path(cfg.videos_dir, ".mp4");
    std::string dev = render_node();
    double k = out_lw > 0 ? double(cap.w) / out_lw : 1;  // capture pixels to the desktop's (logical) ones
    Rect lr{int(r.x / k), int(r.y / k), int(r.w / k), int(r.h / k)};
    // we supervise: SIGUSR1 = stop request, SIGALRM = recorder did not finish in time, SIGCHLD = it exited
    sigset_t ss, none;
    sigemptyset(&ss);
    sigemptyset(&none);
    for (int sig : {SIGUSR1, SIGALRM, SIGCHLD}) sigaddset(&ss, sig);
    sigprocmask(SIG_BLOCK, &ss, nullptr);
    std::string log = runtime(cfg.rec_log);
    auto spawn = [&](bool soft, pid_t& pid) {  // the recorder on the GPU's encoder, or on the CPU's
        std::vector<std::string> args = {cfg.recorder, "-y", "-g", rec_geometry(lr, out_x, out_y), "-f", path};
        if (theme.shot_audio) args.insert(args.begin() + 4, "--audio=" + cfg.rec_audio);  // Settings > Screenshots
        if (soft) args.insert(args.end(), {"-c", cfg.rec_soft_codec});
        else args.insert(args.end(), {"-c", cfg.rec_codec, "-d", dev});
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        posix_spawnattr_t at;
        posix_spawnattr_init(&at);
        posix_spawnattr_setsigmask(&at, &none);  // the recorder must not inherit our blocked signals
        posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK);
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 2, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        int rc = posix_spawnp(&pid, cfg.recorder.c_str(), &fa, &at, argv.data(), environ);
        posix_spawn_file_actions_destroy(&fa);
        posix_spawnattr_destroy(&at);
        return rc;
    };
    bool soft = dev.empty(), stopping = false;
    pid_t pid;
    int rc = spawn(soft, pid);
    if (rc != 0) { notify(txt.rec_failed, cfg.recorder + ": " + strerror(rc)); return; }
    time_t started = time(nullptr);
    { std::ofstream(runtime(cfg.rec_file)) << getpid() << " " << time(nullptr) << " " << path << "\n"; }
    close(lock_fd);  // the selector is gone: the next Mod+Shift+R must reach the "stop" branch
    wl_display_disconnect(dpy);
    dpy = nullptr;
    int status = 0;
    bool killed = false;
    std::error_code ec;
    for (;;) {
        siginfo_t si;
        if (sigwaitinfo(&ss, &si) < 0) continue;
        if (si.si_signo == SIGUSR1) { stopping = true; kill(pid, SIGINT); alarm(cfg.rec_stop_s); }  // wf-recorder finalises on SIGINT
        else if (si.si_signo == SIGALRM) { kill(pid, SIGKILL); killed = true; }
        else if (waitpid(pid, &status, WNOHANG) == pid) {
            // a GPU without a VAAPI H.264 encoder (no media driver, a virtual GPU) makes the recorder quit at once
            bool empty = !fs::exists(path, ec) || fs::file_size(path, ec) == 0;
            if (!soft && !stopping && empty && time(nullptr) - started <= cfg.rec_gpu_try_s && spawn(soft = true, pid) == 0) continue;
            break;
        }
    }
    unlink(runtime(cfg.rec_file).c_str());
    if (!killed && fs::exists(path, ec) && fs::file_size(path, ec) > 0) { notify(txt.rec_saved, path); return; }
    std::ifstream lf(log);  // explain the failure with the recorder's last message
    std::string line, last;
    while (std::getline(lf, line)) if (line.find_first_not_of(" \t\r") != std::string::npos) last = line;
    notify(txt.rec_failed, killed ? txt.rec_hung : last.empty() ? path : last.substr(0, 200));
}

// ── selection overlay ────────────────────────────────────────────────────────
wl_surface* surf;
zwlr_layer_surface_v1* lsurf;
int W, H;
bool configured, dirty, running = true, dragging;
double drag_x, drag_y, px, py;
enum Result { NONE, REGION, FULL, WINDOW } result = NONE;
double S = 1;  // ui scale for hints and labels only; the frozen screen stays 1:1
double K = 1;  // buffer pixels per surface pixel: the screen's scale (the buffer is the capture, pixel for pixel)
Scale sc;      // the overlay's screen scale (hidpi.hpp)
int SW, SH;    // the overlay's size in logical px; W x H is its buffer, in capture pixels
Rect sel;      // capture pixels

Buf bufs[2];

// Positions are screen pixels; h, pad and pt are theme units, multiplied by the ui scale S here.
void pill(cairo_t* cr, PangoLayout* L, double cx, double y, double h, double pad, const std::string& text, double pt) {
    h *= S * K; pad *= S * K; pt *= S * K;
    set_font(L, pt);
    pango_layout_set_text(L, text.c_str(), -1);
    int tw, th;
    pango_layout_get_pixel_size(L, &tw, &th);
    double room = W - 2.0 * cfg.screen_margin * S * K;
    if (tw + 2 * pad > room) {  // a narrow screen: the whole pill smaller, never cut off
        double k = room / (tw + 2 * pad);
        h *= k; pad *= k; pt *= k;
        set_font(L, pt);
        pango_layout_get_pixel_size(L, &tw, &th);
    }
    double w = tw + 2 * pad, x = std::clamp(cx - w / 2, 0.0, std::max(0.0, double(W) - w));
    round_rect(cr, x, y, w, h, h / 2);
    rgb(cr, pal.surface);
    cairo_fill(cr);
    rgb(cr, pal.text);
    cairo_move_to(cr, x + pad, y + (h - th) / 2);
    pango_cairo_show_layout(cr, L);
}

// Everything on the surface into cr: the screen buffer, or a --preview PNG.
void paint(cairo_t* cr) {
    cairo_set_source_surface(cr, frozen, 0, 0);
    cairo_paint(cr);
    cairo_set_source_rgba(cr, 0, 0, 0, cfg.dim);
    cairo_paint(cr);
    PangoLayout* L = pango_cairo_create_layout(cr);
    if (dragging) {
        Rect r = norm_rect(drag_x, drag_y, px, py, W, H);
        cairo_save(cr);
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
        cairo_clip(cr);
        cairo_set_source_surface(cr, frozen, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
        double bw = cfg.border_w * S * K;
        cairo_rectangle(cr, r.x - bw / 2, r.y - bw / 2, r.w + bw, r.h + bw);
        rgb(cr, pal.accent);
        cairo_set_line_width(cr, bw);
        cairo_stroke(cr);
        char label[64];
        snprintf(label, sizeof label, txt.size_fmt.c_str(), r.w, r.h);
        double gap = cfg.label_gap * S * K, lh = cfg.label_h * S * K;
        double ly = r.y + r.h + gap;
        if (ly + lh > H) ly = r.y - gap - lh;  // no room below: put it above
        pill(cr, L, r.x + r.w / 2.0, std::max(0.0, ly), cfg.label_h, cfg.label_pad, label, cfg.label_pt);
    } else {
        const std::string& h = mode == OCR ? txt.hint_ocr : mode == RECORD ? txt.hint_record : txt.hint;
        pill(cr, L, W / 2.0, cfg.hint_top * S * K, cfg.hint_h, cfg.hint_pad, h, cfg.hint_pt);
    }
    g_object_unref(L);
}

void draw() {
    dirty = false;
    if (!configured) return;
    Buf* b = get_buf(shm, bufs, W, H);
    if (!b) { dirty = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_RGB24, W, H, W * 4);
    cairo_t* cr = cairo_create(cs);
    paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    wl_surface_attach(surf, b->b, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, W, H);
    scale_show(sc, SW, SH);
    wl_surface_commit(surf);
    b->busy = true;
}

void done(Result r) { result = r; running = false; }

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
        switch (xkb_state_key_get_one_sym(kstate, key + 8)) {
        case XKB_KEY_Escape: done(NONE); break;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space: if (mode != OCR) done(FULL); break;
        case XKB_KEY_w: if (mode == SHOT) done(WINDOW); break;
        default: break;
        }
    },
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t group) {
        if (kstate) xkb_state_update_mask(kstate, dep, lat, lck, 0, 0, group);
    },
    .repeat_info = [](void*, wl_keyboard*, int32_t, int32_t) {},
};

wp_cursor_shape_device_v1* shape_dev;
const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t serial, wl_surface*, wl_fixed_t x, wl_fixed_t y) {
        px = wl_fixed_to_double(x) * K; py = wl_fixed_to_double(y) * K;
        if (shape_dev) wp_cursor_shape_device_v1_set_shape(shape_dev, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR);
    },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) {},
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        px = wl_fixed_to_double(x) * K; py = wl_fixed_to_double(y) * K;
        if (dragging) dirty = true;
    },
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t st) {
        if (button == BTN_RIGHT && st == WL_POINTER_BUTTON_STATE_PRESSED) { done(NONE); return; }
        if (button != BTN_LEFT) return;
        if (st == WL_POINTER_BUTTON_STATE_PRESSED) { dragging = true; drag_x = px; drag_y = py; dirty = true; return; }
        if (!dragging) return;
        dragging = false;
        sel = norm_rect(drag_x, drag_y, px, py, W, H);
        if (sel.w >= cfg.min_drag && sel.h >= cfg.min_drag) done(REGION);
        else if (mode != OCR) done(FULL);  // a click: whole screen
        else dirty = true;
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
bool want_input;
const wl_seat_listener seat_lis = {
    .capabilities = [](void*, wl_seat* s, uint32_t caps) {
        if (!want_input) return;
        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kb) { kb = wl_seat_get_keyboard(s); wl_keyboard_add_listener(kb, &kb_lis, nullptr); }
        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) {
            ptr = wl_seat_get_pointer(s);
            wl_pointer_add_listener(ptr, &ptr_lis, nullptr);
            if (shapes) shape_dev = wp_cursor_shape_manager_v1_get_pointer(shapes, ptr);
        }
    },
    .name = [](void*, wl_seat*, const char*) {},
};

const zwlr_layer_surface_v1_listener lsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        SW = w; SH = h;
        if (sc.vp) { W = cap.w; H = cap.h; } else { W = w; H = h; }  // with a viewport: the capture, 1:1 and sharp
        K = double(W) / std::max(1, SW);
        configured = true; dirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { done(NONE); },
};

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
        std::string i = iface;
        if (hidpi_global(r, name, iface)) return;
        if (i == wl_compositor_interface.name) comp = (wl_compositor*)wl_registry_bind(r, name, &wl_compositor_interface, 4);
        else if (i == wl_shm_interface.name) shm = (wl_shm*)wl_registry_bind(r, name, &wl_shm_interface, 1);
        else if (i == wl_output_interface.name) bind_output(outputs.emplace_back(), r, name, ver);
        else if (i == zwlr_layer_shell_v1_interface.name) lsh = (zwlr_layer_shell_v1*)wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u));
        else if (i == zwlr_screencopy_manager_v1_interface.name)
            scm = (zwlr_screencopy_manager_v1*)wl_registry_bind(r, name, &zwlr_screencopy_manager_v1_interface, std::min(ver, 3u));
        else if (i == wp_cursor_shape_manager_v1_interface.name)
            shapes = (wp_cursor_shape_manager_v1*)wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
        else if (i == wl_seat_interface.name && !seat) {
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, std::min(ver, 5u));
            wl_seat_add_listener(seat, &seat_lis, nullptr);
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t) {},
};

// Shows the frozen screen and waits for a selection.
void select_area() {
    surf = wl_compositor_create_surface(comp);
    // shortcut: scale 1 (HiDPI screens are shot at their logical size)
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, surf, output, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "nshot");
    zwlr_layer_surface_v1_set_anchor(lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(lsurf, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_lis, nullptr);
    scale_attach(sc, surf);
    wl_surface_commit(surf);
    while (running) {
        if (dirty) draw();
        if (wl_display_dispatch(dpy) < 0) break;
    }
    zwlr_layer_surface_v1_destroy(lsurf);
    scale_detach(sc);
    wl_surface_destroy(surf);
    wl_display_roundtrip(dpy);  // overlay gone before anything else (window picker, recording) starts
}

void selftest() {
    Rect r = norm_rect(300, 200, 100, 50, 1920, 1080);  // dragged up-left
    assert(r.x == 100 && r.y == 50 && r.w == 200 && r.h == 150);
    r = norm_rect(-20, 1000, 50, 2000, 1920, 1080);  // clamped to the screen
    assert(r.x == 0 && r.y == 1000 && r.w == 50 && r.h == 80);
    assert(rec_geometry({10, 20, 301, 199}) == "10,20 300x198");  // even sizes for h264
    assert(rec_geometry({10, 20, 301, 199}, -1920, 0) == "-1910,20 300x198");  // a screen left of the main one
    Rect g = grow_rect({500, 300, 40, 300}, 128, 1920, 1080);  // too narrow: widened around its centre
    assert(g.x == 456 && g.w == 128 && g.y == 300 && g.h == 300);
    g = grow_rect({0, 1070, 10, 10}, 128, 1920, 1080);  // at the corner: pushed back on screen
    assert(g.x == 0 && g.y == 1080 - 128 && g.w == 128 && g.h == 128);
    g = grow_rect({0, 0, 1920, 1080}, 128, 1920, 1080);
    assert(g.x == 0 && g.y == 0 && g.w == 1920 && g.h == 1080);
    std::string dir = runtime("nshot-test");
    std::string p = new_path(dir, ".png");
    assert(p.ends_with(".png") && p.rfind(dir + "/", 0) == 0 && fs::is_directory(dir));
    std::error_code ec;
    fs::remove_all(dir, ec);
    puts("selftest ok");
}

// `nshot --preview DIR`: the region hint, a selection with its size, and the record / OCR hints, over a sample
// screen; nothing is captured or shown.
void preview(const std::string& dir) {
    load_theme();
    fit_sizes();
    S = ui_scale("screenshot");
    std::tie(W, H) = preview_screen();
    frozen = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
    cairo_t* c = cairo_create(frozen);
    cairo_pattern_t* g = cairo_pattern_create_linear(0, 0, W, H);
    cairo_pattern_add_color_stop_rgb(g, 0, 0.25, 0.35, 0.6);
    cairo_pattern_add_color_stop_rgb(g, 1, 0.9, 0.6, 0.4);
    cairo_set_source(c, g);
    cairo_paint(c);
    cairo_pattern_destroy(g);
    cairo_destroy(c);
    auto shot = [&](const std::string& n) { preview_png(dir + "/" + n + ".png", W, H, 1, [](cairo_t* cr) { paint(cr); }); };
    shot("region");
    mode = RECORD;
    shot("record");
    mode = OCR;
    shot("ocr");
    mode = SHOT;
    dragging = true;
    drag_x = 600; drag_y = 300; px = 1300; py = 760;
    shot("selecting");
}

int main(int argc, char** argv) {
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "--selftest") { selftest(); return 0; }
    if (cmd == "--preview" && argc > 2) { preview(argv[2]); return 0; }
    if (cmd == "window") { shoot_window(nullptr); return 0; }
    bool now = cmd == "screen";  // no selector: the whole screen
    if (cmd == "record") {
        if (pid_t pid = recording_pid()) { kill(pid, SIGUSR1); return 0; }  // second press asks the supervising nshot to stop
        mode = RECORD;
        now = argc > 2 && std::string(argv[2]) == "screen";
    } else if (cmd == "ocr") mode = OCR;
    else if (!cmd.empty() && cmd != "screen") { fprintf(stderr, "usage: nshot [screen | window | ocr | record [screen]]\n"); return 2; }

    int lock = open(runtime("nshot.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) != 0) return 0;  // a selector is already open
    want_input = !now;
    load_theme();
    fit_sizes();
    S = ui_scale("screenshot");
    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nshot: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    wl_display_roundtrip(dpy);  // the screens' names and places
    std::string focused;  // niri's focused screen, else the first
    if (json f = niri("FocusedOutput"); f.is_object() && f.contains("Ok") && f["Ok"]["FocusedOutput"].is_object()) {
        focused = f["Ok"]["FocusedOutput"].value("name", "");
        if (auto& lg = f["Ok"]["FocusedOutput"]["logical"]; lg.is_object()) out_lw = lg.value("width", 0);
    }
    const OutputInfo* pick = outputs.empty() ? nullptr : &outputs.front();
    for (auto& o : outputs) if (o.name == focused) pick = &o;
    if (pick) { output = pick->out; out_x = pick->x; out_y = pick->y; }
    if (!comp || !shm || !lsh || !scm || !output) { fprintf(stderr, "nshot: compositor lacks layer-shell or wlr-screencopy\n"); return 1; }
    if (!capture()) return 1;
    Rect full{0, 0, cap.w, cap.h};
    if (now) {
        if (mode == RECORD) record(full, lock); else finish_shot(full);
        return 0;
    }

    wl_display_roundtrip(dpy);  // seat capabilities → keyboard and pointer
    select_area();
    if (result == NONE) return 0;
    Rect r = result == REGION ? sel : full;
    switch (mode) {
    case SHOT: if (result == WINDOW) pick_window(); else finish_shot(r); break;
    case OCR: finish_ocr(r); break;
    case RECORD: record(grow_rect(r, cfg.rec_min, cap.w, cap.h), lock); break;
    }
    return 0;
}
