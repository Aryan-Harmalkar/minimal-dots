// nlive: live (video) and interactive wallpapers for niri-dots. nwall starts it when the wallpaper is one, stops it otherwise.
//   nlive FILE             play FILE on the background layer: looped, silent
//   nlive scene:NAME       draw an interactive scene (scenes.hpp) that follows the cursor and clicks on the desktop
//   nlive poster FILE OUT  save one frame of FILE as a JPEG (picker thumbnail, the still under the video, lock screen)
//   nlive convert FILE OUT W H FPS  re-encode FILE to cover W x H at most FPS (0 = keep); run by the player itself
// libmpv decodes on the GPU and draws straight into an EGL surface, so frames never pass through the CPU. Playback
// pauses while a window covers the screen (Settings > Wallpaper > Live), on battery if asked, and while the
// compositor stops asking for frames (the wallpaper is hidden).
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <turbojpeg.h>
#include <mpv/client.h>
#include <mpv/render_gl.h>
#include <nlohmann/json.hpp>
#include <wayland-client.h>
#include <wayland-egl.h>
#include "battery.hpp"
#include "theme.hpp"
#include "output.hpp"
#include "hidpi.hpp"
#define SCENES_GL
#include "scenes.hpp"
#define namespace namespace_  // the generated header uses a C++ keyword as a parameter name
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <dlfcn.h>
#include <filesystem>
#include <list>
#include <map>
#include <malloc.h>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>

namespace fs = std::filesystem;
using json = nlohmann::json;

struct Config {
    std::string poster_at = "10%";     // where the poster frame is taken (the first frames are often black)
    int poster_timeout_s = 20;
    std::string demux_bytes = "16MiB"; // read-ahead; the default 150 MiB buys nothing for a local looping file
    double cover = 0.9;                // "maximized": the active window's tile spans this much of the screen both ways
    int hidden_ms = 1500;              // no frame callback for this long: the wallpaper is hidden, pause
    int power_poll_s = 10;             // AC / battery check, only while "pause on battery" is on
    // a video bigger than the screen (or faster than its refresh) is converted once, replacing the original: GPUs decode
    // H.264 only up to 4K, so an 8K file decodes on the CPU (~2 cores) and holds ~50 MB a frame; the screen-size
    // version decodes on the GPU at ~9 % of a core
    double convert_over = 1.25;        // either side this much bigger than the screen
    std::string encoder = "libx264", encoder_opts = "preset=veryfast,crf=20";
    int sleep_s = 30;
    int poster_w = 1920, poster_h = 1080, poster_quality = 90;  // scene stills
    double poster_t = 1.2;             // seconds into the scene
    int poster_steps = 30;             // particles drift this many frames first                  // paused this long: restart without the player (~100 MB less), nwall's still shows
} cfg;

// libmpv is opened only when a video is about to play: asleep, nlive maps none of its ~40 libraries.
#define MPV_FNS(X) X(mpv_command) X(mpv_create) X(mpv_get_property) X(mpv_initialize) X(mpv_render_context_create) X(mpv_render_context_free) X(mpv_render_context_render) X(mpv_render_context_report_swap) X(mpv_render_context_set_update_callback) X(mpv_render_context_update) X(mpv_set_option_string) X(mpv_set_property_async) X(mpv_set_property_string) X(mpv_set_wakeup_callback) X(mpv_terminate_destroy) X(mpv_wait_event)
#define X(f) decltype(&::f) f##_p;
MPV_FNS(X)
#undef X
bool load_mpv() {
    static void* h = dlopen("libmpv.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "nlive: %s\n", dlerror()); return false; }
#define X(f) if (!(f##_p = reinterpret_cast<decltype(&::f)>(dlsym(h, #f)))) return false;
    MPV_FNS(X)
#undef X
    return true;
}

// ES 3 when the driver has it (the fluid scene renders into float textures), else ES 2.
EGLContext gles_context(EGLDisplay d, EGLConfig conf) {
    const EGLint es3[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, es2[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext c = eglCreateContext(d, conf, EGL_NO_CONTEXT, es3);
    return c != EGL_NO_CONTEXT ? c : eglCreateContext(d, conf, EGL_NO_CONTEXT, es2);
}

// ── poster ───────────────────────────────────────────────────────────────────
// mpv's image output writes the frame as 00000001.jpg into a folder; it is moved to OUT.
int scene_poster(const std::string& name, const std::string& out);
int poster_main(const std::string& file, const std::string& out) {
    if (is_scene(file)) return scene_poster(file, out);
    std::string dir = out + ".d";
    std::error_code ec;
    fs::create_directories(dir, ec);
    mpv_handle* m = load_mpv() ? mpv_create_p() : nullptr;
    if (!m) return 1;
    for (auto [k, v] : {std::pair{"vo", "image"}, {"vo-image-format", "jpg"}, {"vo-image-outdir", dir.c_str()}, {"frames", "1"},
                        {"start", cfg.poster_at.c_str()}, {"aid", "no"}, {"sid", "no"}, {"hwdec", "no"}, {"terminal", "no"}, {"load-scripts", "no"}})
        mpv_set_option_string_p(m, k, v);
    int rc = 1;
    if (mpv_initialize_p(m) >= 0) {
        const char* cmd[] = {"loadfile", file.c_str(), nullptr};
        mpv_command_p(m, cmd);
        for (int64_t end = time(nullptr) + cfg.poster_timeout_s; time(nullptr) < end;) {
            mpv_event* e = mpv_wait_event_p(m, 1);
            if (e->event_id == MPV_EVENT_END_FILE || e->event_id == MPV_EVENT_SHUTDOWN) break;
        }
        for (auto& e : fs::directory_iterator(dir, ec))
            if (rc && rename(e.path().c_str(), out.c_str()) == 0) rc = 0;
    }
    mpv_terminate_destroy_p(m);
    fs::remove_all(dir, ec);
    return rc;
}

// ── conversion ───────────────────────────────────────────────────────────────
int convert_main(const std::string& file, const std::string& out, int w, int h, int fps) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);  // stops with the player
    setpriority(PRIO_PROCESS, 0, 19);  // a one-off job: everything else first
    mpv_handle* m = load_mpv() ? mpv_create_p() : nullptr;
    if (!m) return 1;
    std::string tmp = out + ".part", vf = "scale=w=" + std::to_string(w) + ":h=" + std::to_string(h) +
                                         ":force_original_aspect_ratio=increase:force_divisible_by=2" +
                                         (fps > 0 ? ",fps=" + std::to_string(fps) : "");
    for (auto [k, v] : {std::pair{"o", tmp.c_str()}, {"of", "mp4"}, {"ovc", cfg.encoder.c_str()}, {"ovcopts", cfg.encoder_opts.c_str()},
                        {"vf", vf.c_str()}, {"hwdec", "vaapi-copy"}, {"aid", "no"}, {"sid", "no"}, {"terminal", "no"}, {"load-scripts", "no"}})
        mpv_set_option_string_p(m, k, v);
    int rc = 1;
    if (mpv_initialize_p(m) >= 0) {
        const char* cmd[] = {"loadfile", file.c_str(), nullptr};
        mpv_command_p(m, cmd);
        for (;;) {
            mpv_event* e = mpv_wait_event_p(m, -1);
            if (e->event_id == MPV_EVENT_END_FILE) { rc = static_cast<mpv_event_end_file*>(e->data)->reason == MPV_END_FILE_REASON_EOF ? 0 : 1; break; }
            if (e->event_id == MPV_EVENT_SHUTDOWN) break;
        }
    }
    mpv_terminate_destroy_p(m);  // finishes the file
    std::error_code ec;
    if (rc == 0 && fs::file_size(tmp, ec) > 0 && rename(tmp.c_str(), out.c_str()) == 0) return 0;
    fs::remove(tmp, ec);
    return 1;
}

// The video's size and frame rate from the container, without decoding: zeros if unreadable.
struct VideoInfo { int w = 0, h = 0; double fps = 0; };
VideoInfo video_info(const std::string& file) {
    mpv_handle* m = load_mpv() ? mpv_create_p() : nullptr;
    if (!m) return {};
    for (auto [k, v] : {std::pair{"vo", "null"}, {"aid", "no"}, {"pause", "yes"}, {"terminal", "no"}, {"load-scripts", "no"}})
        mpv_set_option_string_p(m, k, v);
    int64_t w = 0, h = 0;
    double fps = 0;
    if (mpv_initialize_p(m) >= 0) {
        const char* cmd[] = {"loadfile", file.c_str(), nullptr};
        mpv_command_p(m, cmd);
        for (mpv_event* e; (e = mpv_wait_event_p(m, cfg.poster_timeout_s))->event_id != MPV_EVENT_NONE;) {
            if (e->event_id == MPV_EVENT_FILE_LOADED) {
                mpv_get_property_p(m, "width", MPV_FORMAT_INT64, &w);
                mpv_get_property_p(m, "height", MPV_FORMAT_INT64, &h);
                mpv_get_property_p(m, "container-fps", MPV_FORMAT_DOUBLE, &fps);
                break;
            }
            if (e->event_id == MPV_EVENT_END_FILE || e->event_id == MPV_EVENT_SHUTDOWN) break;
        }
    }
    mpv_terminate_destroy_p(m);
    return {int(w), int(h), fps};
}

// ── wayland + EGL ────────────────────────────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_seat* seat;  // scenes only: the cursor and clicks on the desktop
zwlr_layer_shell_v1* lsh;
EGLDisplay edpy = EGL_NO_DISPLAY;
EGLConfig econf;
EGLContext ectx;
bool running = true;

// One surface per screen, all drawn from the one player: the video is decoded once, each screen gets it scaled to
// its own size. Screens plugged in later come with a restart by nwall (so the video stays above its still).
struct Screen {
    OutputInfo info;
    wl_surface* surf = nullptr;
    zwlr_layer_surface_v1* ls = nullptr;
    wl_egl_window* ewin = nullptr;
    EGLSurface esurf = EGL_NO_SURFACE;
    int w = 0, h = 0;  // logical size; the EGL window is scale.px(w) x scale.px(h)
    bool configured = false, resized = false, pending = false;  // pending: its last frame not shown yet
    Scale scale;       // the screen's scale (hidpi.hpp)
};
std::list<Screen> screens;  // a list: the listeners keep pointers into it
int W, H;                   // the biggest screen: what a video is converted to cover

void screen_drop(Screen& s) {
    if (s.esurf != EGL_NO_SURFACE) eglDestroySurface(edpy, s.esurf);
    if (s.ewin) wl_egl_window_destroy(s.ewin);
    if (s.ls) zwlr_layer_surface_v1_destroy(s.ls);
    scale_detach(s.scale);
    if (s.surf) wl_surface_destroy(s.surf);
    release_output(s.info);
    screens.remove_if([&](const Screen& x) { return &x == &s; });
    if (screens.empty()) running = false;  // nothing left to draw on
}

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
        std::string i = iface;
        if (hidpi_global(r, name, iface)) return;
        if (i == wl_compositor_interface.name) comp = (wl_compositor*)wl_registry_bind(r, name, &wl_compositor_interface, 4);
        else if (i == wl_output_interface.name) bind_output(screens.emplace_back().info, r, name, ver);
        else if (i == wl_seat_interface.name && !seat) seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, std::min(ver, 5u));
        else if (i == zwlr_layer_shell_v1_interface.name) lsh = (zwlr_layer_shell_v1*)wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u));
    },
    .global_remove = [](void*, wl_registry*, uint32_t name) {
        for (auto& s : screens) if (s.info.id == name) { screen_drop(s); return; }
    },
};

const zwlr_layer_surface_v1_listener lsurf_lis = {
    .configure = [](void* d, zwlr_layer_surface_v1* l, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(l, serial);
        auto* s = static_cast<Screen*>(d);
        if (int(w) != s->w || int(h) != s->h) s->resized = true;
        s->w = w; s->h = h; s->configured = true;
        W = H = 0;
        for (auto& x : screens) if (x.configured && x.w * x.h > W * H) { W = x.w; H = x.h; }
    },
    .closed = [](void* d, zwlr_layer_surface_v1*) { screen_drop(*static_cast<Screen*>(d)); },
};

// glvnd tries every EGL vendor in turn and NVIDIA's comes first: merely probing it wakes a sleeping dGPU (and loads
// ~70 MB of driver). The wallpaper belongs on the GPU niri draws with, so offer only Mesa's when it is installed.
void prefer_mesa_egl() {
    if (getenv("__EGL_VENDOR_LIBRARY_FILENAMES") || getenv("__EGL_VENDOR_LIBRARY_DIRS")) return;  // the user decided
    std::vector<std::string> dirs = {"/etc/glvnd/egl_vendor.d"};
    for (auto& d : data_dirs()) dirs.push_back(d + "/glvnd/egl_vendor.d");
    std::error_code ec;
    for (auto& d : dirs)
        for (auto& e : fs::directory_iterator(d, ec)) {
            std::ifstream f(e.path());
            std::string body((std::istreambuf_iterator<char>(f)), {});
            if (body.find("libEGL_mesa") != std::string::npos) { setenv("__EGL_VENDOR_LIBRARY_FILENAMES", e.path().c_str(), 1); return; }
        }
}

bool egl_init() {
    prefer_mesa_egl();
    edpy = eglGetDisplay((EGLNativeDisplayType)dpy);
    if (edpy == EGL_NO_DISPLAY || !eglInitialize(edpy, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_ES_API)) return false;
    const EGLint attr[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                           EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(edpy, attr, &econf, 1, &n) || n < 1) return false;
    ectx = gles_context(edpy, econf);
    if (ectx == EGL_NO_CONTEXT) return false;
    EGLSurface first = EGL_NO_SURFACE;
    for (auto& s : screens) {
        if (!s.configured) continue;
        s.ewin = wl_egl_window_create(s.surf, s.scale.px(s.w), s.scale.px(s.h));
        s.esurf = eglCreateWindowSurface(edpy, econf, (EGLNativeWindowType)s.ewin, nullptr);
        if (s.esurf == EGL_NO_SURFACE || !eglMakeCurrent(edpy, s.esurf, s.esurf, ectx)) return false;
        eglSwapInterval(edpy, 0);  // we pace with frame callbacks; a blocking swap would hang while hidden
        s.resized = false;
        if (first == EGL_NO_SURFACE) first = s.esurf;
    }
    return first != EGL_NO_SURFACE && eglMakeCurrent(edpy, first, first, ectx);
}

// ── pause reasons ────────────────────────────────────────────────────────────
enum { P_COVER = 1, P_BATTERY = 2, P_HIDDEN = 4, P_ASLEEP = 8 };  // asleep: until niri's first window list arrives
mpv_handle* mpv;
Scene scene;
SceneInput scene_in;
bool scene_on;  // a scene is drawing (no mpv)
int64_t scene_t0, scene_last;  // ms
int paused_for, sleep_fd = -1;
bool want_start;

void set_pause(int reason, bool on) {
    int was = paused_for;
    paused_for = on ? paused_for | reason : paused_for & ~reason;
    if (bool(was) == bool(paused_for) || sleep_fd < 0) return;
    itimerspec t{};
    if (paused_for) t.it_value = {cfg.sleep_s, 0};
    timerfd_settime(sleep_fd, 0, &t, nullptr);
    int flag = paused_for != 0;
    if (mpv) mpv_set_property_async_p(mpv, 0, "pause", MPV_FORMAT_FLAG, &flag);
    else if (!paused_for && !scene_on) want_start = true;  // asleep: back to playing (from the main loop, not inside a callback)
}

// niri's window state from its event stream: is the screen covered?
struct Win { int64_t ws = -1; double w = 0, h = 0; };
std::map<int64_t, Win> wins;
std::map<int64_t, int64_t> ws_active_win;  // workspace -> its active window (-1 none)
std::map<int64_t, std::string> ws_output;   // workspace -> its screen
std::map<std::string, int64_t> active_on;   // screen -> the workspace showing on it

void read_win(const json& w) {
    Win& x = wins[w.value("id", int64_t(-1))];
    x.ws = w["workspace_id"].is_number() ? w["workspace_id"].get<int64_t>() : -1;
    if (auto& l = w["layout"]; l.is_object() && l["tile_size"].is_array()) { x.w = l["tile_size"][0]; x.h = l["tile_size"][1]; }
}

// Is the workspace showing on a w x h screen covered?
bool screen_covered(const std::string& out, int w, int h) {
    auto a = active_on.find(out);
    if (a == active_on.end()) return false;
    int64_t ws = a->second;
    if (theme.live_pause == "any") {
        for (auto& [id, x] : wins) if (x.ws == ws) return true;
        return false;
    }
    if (theme.live_pause != "maximized" || !ws_active_win.count(ws)) return false;
    auto it = wins.find(ws_active_win[ws]);
    return it != wins.end() && it->second.ws == ws && it->second.w >= cfg.cover * w && it->second.h >= cfg.cover * h;
}

bool covered() {  // the one player pauses only when no screen shows it
    bool any = false;
    for (auto& s : screens) {
        if (!s.configured) continue;
        if (!screen_covered(s.info.name, s.w, s.h)) return false;
        any = true;
    }
    return any;
}

void niri_event(const std::string& line) {
    json e = json::parse(line, nullptr, false);
    if (!e.is_object() || e.empty()) return;
    const std::string kind = e.begin().key();
    const json& v = e.begin().value();
    if (kind == "WorkspacesChanged") {
        ws_active_win.clear();
        ws_output.clear();
        active_on.clear();
        for (auto& w : v["workspaces"]) {
            int64_t id = w["id"];
            ws_active_win[id] = w["active_window_id"].is_number() ? w["active_window_id"].get<int64_t>() : -1;
            ws_output[id] = w["output"].is_string() ? w["output"].get<std::string>() : "";
            if (w.value("is_active", false)) active_on[ws_output[id]] = id;
        }
    } else if (kind == "WorkspaceActivated") active_on[ws_output[v["id"].get<int64_t>()]] = v["id"];
    else if (kind == "WorkspaceActiveWindowChanged") ws_active_win[v["workspace_id"]] = v["active_window_id"].is_number() ? v["active_window_id"].get<int64_t>() : -1;
    else if (kind == "WindowsChanged") { wins.clear(); for (auto& w : v["windows"]) read_win(w); }
    else if (kind == "WindowOpenedOrChanged") read_win(v["window"]);
    else if (kind == "WindowClosed") wins.erase(v["id"].get<int64_t>());
    else if (kind == "WindowLayoutsChanged") {
        for (auto& c : v["changes"])
            if (auto it = wins.find(c[0].get<int64_t>()); it != wins.end() && c[1]["tile_size"].is_array()) { it->second.w = c[1]["tile_size"][0]; it->second.h = c[1]["tile_size"][1]; }
    } else return;
    set_pause(P_COVER, covered());
    if (kind == "WindowsChanged") set_pause(P_ASLEEP, false);  // the first full picture is in: wake if nothing else holds us
}

int niri_events() {  // the event stream socket, -1 outside niri
    int fd = niri_connect();
    const char req[] = "\"EventStream\"\n";
    if (fd >= 0 && write(fd, req, sizeof req - 1) < 0) { close(fd); return -1; }
    return fd;
}

// ── settings ─────────────────────────────────────────────────────────────────
int power_fd;  // timerfd

void apply_theme() {
    if (mpv) {
        mpv_set_property_string_p(mpv, "hwdec", theme.live_hwdec ? "vaapi" : "no");
        mpv_set_property_string_p(mpv, "keepaspect", theme.live_scaling == "stretch" ? "no" : "yes");
        mpv_set_property_string_p(mpv, "panscan", theme.live_scaling == "fill" ? "1.0" : "0.0");  // fill crops the edges
    }
    itimerspec t{};
    if (theme.live_pause_battery) t.it_value = t.it_interval = {cfg.power_poll_s, 0};
    timerfd_settime(power_fd, 0, &t, nullptr);
    set_pause(P_BATTERY, theme.live_pause_battery && !ac_online());
    set_pause(P_COVER, covered());
}

// ── player ───────────────────────────────────────────────────────────────────
mpv_render_context* rctx;
int wake_fd, hidden_fd;
bool frame_pending, want_render;

void arm_hidden(bool on) {
    itimerspec t{};
    if (on) t.it_value = {cfg.hidden_ms / 1000, (cfg.hidden_ms % 1000) * 1000000L};
    timerfd_settime(hidden_fd, 0, &t, nullptr);
}

int64_t mono_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

void rgbf(uint32_t c, float* f) { f[0] = (c >> 16 & 255) / 255.0f; f[1] = (c >> 8 & 255) / 255.0f; f[2] = (c & 255) / 255.0f; }

// The frame on every screen that showed the last one (a hidden screen's stays pending until it shows again).
void render() {
    want_render = false;
    double dt = 0;
    if (scene_on) {
        int64_t now = mono_ms();
        dt = std::min((now - scene_last) / 1000.0, 0.1);  // after a pause: no jump
        scene_last = now;
        scene_in.t = (now - scene_t0) / 1000.0;
        rgbf(pal.accent, scene_in.accent);
        rgbf(pal.background, scene_in.bg);
    }
    static const wl_callback_listener frame_lis = {.done = [](void* d, wl_callback* cb, uint32_t) {
        wl_callback_destroy(cb);
        for (auto& s : screens) if (&s == d) s.pending = false;  // it may be gone meanwhile
        frame_pending = false;
        arm_hidden(false);
        set_pause(P_HIDDEN, false);
    }};
    bool drew = false;
    for (auto& s : screens) {
        if (s.pending || s.esurf == EGL_NO_SURFACE) continue;
        int pw = s.scale.px(s.w), ph = s.scale.px(s.h);  // pixels: sharp on a scaled screen
        if (s.resized) { wl_egl_window_resize(s.ewin, pw, ph, 0, 0); s.resized = false; }
        eglMakeCurrent(edpy, s.esurf, s.esurf, ectx);
        if (scene_on) scene.draw(pw, ph, scene_in, drew ? 0 : dt);  // time moves once per frame
        else {
            mpv_opengl_fbo fbo{0, pw, ph, 0};
            int flip = 1;
            mpv_render_param p[] = {{MPV_RENDER_PARAM_OPENGL_FBO, &fbo}, {MPV_RENDER_PARAM_FLIP_Y, &flip}, {MPV_RENDER_PARAM_INVALID, nullptr}};
            mpv_render_context_render_p(rctx, p);
        }
        wl_callback_add_listener(wl_surface_frame(s.surf), &frame_lis, &s);
        s.pending = true;
        scale_show(s.scale, s.w, s.h);  // eglSwapBuffers commits it
        eglSwapBuffers(edpy, s.esurf);
        drew = true;
    }
    frame_pending = std::all_of(screens.begin(), screens.end(), [](const Screen& s) { return s.pending || s.esurf == EGL_NO_SURFACE; });
    if (!drew) return;
    arm_hidden(true);
    if (rctx) mpv_render_context_report_swap_p(rctx);
}

// Scenes: the cursor and clicks over the desktop (the surface takes pointer input only in scene mode).
const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t x, wl_fixed_t y) { scene_in.mx = wl_fixed_to_double(x); scene_in.my = wl_fixed_to_double(y); },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) { scene_in.mx = scene_in.my = -1e4; },
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        scene_in.mx = wl_fixed_to_double(x); scene_in.my = wl_fixed_to_double(y);
        scene.moved(scene_in.mx, scene_in.my, (mono_ms() - scene_t0) / 1000.0);
    },
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t, uint32_t st) {
        if (st == WL_POINTER_BUTTON_STATE_PRESSED) scene.click(scene_in.mx, scene_in.my, (mono_ms() - scene_t0) / 1000.0);
    },
    .axis = [](void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {},
    .frame = [](void*, wl_pointer*) {},
    .axis_source = [](void*, wl_pointer*, uint32_t) {},
    .axis_stop = [](void*, wl_pointer*, uint32_t, uint32_t) {},
    .axis_discrete = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_value120 = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_relative_direction = [](void*, wl_pointer*, uint32_t, uint32_t) {},
};

void* get_proc(void*, const char* name) { return (void*)eglGetProcAddress(name); }

std::string video;
double resume_at = -1;  // seconds into the video when the player was freed; -1: from the poster's frame

bool player_start() {
    want_start = false;
    if (!egl_init()) { fprintf(stderr, "nlive: EGL setup failed\n"); return false; }
    if (is_scene(video)) {
        if (!scene.init(video, W, H, scene_image_path())) { fprintf(stderr, "nlive: no such scene: %s\n", video.c_str()); return false; }
        scene_on = true;
        scene_t0 = scene_last = mono_ms();
        if (seat) wl_pointer_add_listener(wl_seat_get_pointer(seat), &ptr_lis, nullptr);
        apply_theme();
        return true;
    }
    mpv = load_mpv() ? mpv_create_p() : nullptr;
    if (!mpv) return false;
    std::string start = resume_at >= 0 ? std::to_string(resume_at) : cfg.poster_at;  // nwall showed that frame until now
    for (auto [k, v] : {std::pair{"vo", "libmpv"}, {"loop-file", "inf"}, {"aid", "no"}, {"sid", "no"}, {"profile", "fast"},
                        {"demuxer-max-bytes", cfg.demux_bytes.c_str()}, {"demuxer-max-back-bytes", "0"}, {"cache", "no"},
                        {"terminal", "no"}, {"load-scripts", "no"}, {"input-default-bindings", "no"}, {"ytdl", "no"},
                        {"gpu-hwdec-interop", "vaapi"},  // probing the rest loads CUDA and wakes an NVIDIA dGPU
                        {"start", start.c_str()}, {"pause", paused_for ? "yes" : "no"}})
        mpv_set_option_string_p(mpv, k, v);
    if (mpv_initialize_p(mpv) < 0) return false;
    mpv_opengl_init_params gl{get_proc, nullptr};
    mpv_render_param rp[] = {{MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL)},
                             {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl}, {MPV_RENDER_PARAM_WL_DISPLAY, dpy},  // lets VA-API share frames with GL
                             {MPV_RENDER_PARAM_INVALID, nullptr}};
    if (mpv_render_context_create_p(&rctx, mpv, rp) < 0) { fprintf(stderr, "nlive: mpv render context failed\n"); return false; }
    auto wake = [](void*) { uint64_t one = 1; (void)!write(wake_fd, &one, sizeof one); };
    mpv_render_context_set_update_callback_p(rctx, wake, nullptr);
    mpv_set_wakeup_callback_p(mpv, wake, nullptr);
    apply_theme();
    const char* cmd[] = {"loadfile", video.c_str(), nullptr};
    mpv_command_p(mpv, cmd);
    return true;
}

// The file to play. A video bigger than the screen or faster than its refresh is converted first, in a child process
// (the decoder's memory goes back when it ends; the still poster shows meanwhile), and the result replaces the
// original as NAME.mp4 in the same folder. "" when we were told to stop during the conversion.
std::string convert_if_big(const std::string& file, int sfd) {
    if (is_scene(file)) return file;
    VideoInfo v = video_info(file);
    int refresh_hz = 0;  // the fastest screen's
    for (auto& s : screens) refresh_hz = std::max(refresh_hz, (s.info.refresh_mhz + 500) / 1000);
    bool too_fast = refresh_hz > 0 && v.fps > refresh_hz + 0.5;
    if (!too_fast && v.w <= cfg.convert_over * W && v.h <= cfg.convert_over * H) return file;
    fs::path src = file, out = src.parent_path() / (src.stem().string() + ".mp4");
    for (int n = 2; out != src && fs::exists(out); n++) out = src.parent_path() / (src.stem().string() + "-" + std::to_string(n) + ".mp4");  // never over another video
    std::string exe = fs::read_symlink("/proc/self/exe").string(), ws = std::to_string(W), hs = std::to_string(H),
                fs_ = std::to_string(too_fast ? refresh_hz : 0), outs = out.string();
    char* argv[] = {exe.data(), const_cast<char*>("convert"), const_cast<char*>(file.c_str()), outs.data(), ws.data(), hs.data(), fs_.data(), nullptr};
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&a, &none);  // not our blocked signals
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGMASK);
    pid_t pid;
    int rc = posix_spawn(&pid, exe.c_str(), nullptr, &a, argv, environ);
    posix_spawnattr_destroy(&a);
    if (rc != 0) return file;
    int pfd = int(syscall(SYS_pidfd_open, pid, 0));
    if (pfd < 0) { int st = 1; waitpid(pid, &st, 0); return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? outs : file; }  // kernel < 5.3
    for (;;) {
        wl_display_flush(dpy);
        pollfd fds[] = {{pfd, POLLIN, 0}, {sfd, POLLIN, 0}, {wl_display_get_fd(dpy), POLLIN, 0}};
        if (poll(fds, 3, -1) < 0 && errno != EINTR) break;
        if (fds[1].revents & POLLIN) { kill(pid, SIGTERM); waitpid(pid, nullptr, 0); return ""; }
        if ((fds[2].revents & POLLIN) && wl_display_dispatch(dpy) < 0) break;
        if (fds[0].revents & POLLIN) {
            int st = 1;
            waitpid(pid, &st, 0);
            close(pfd);
            if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) return file;
            if (out != src) {  // another container (webm, gif...): the old file goes, nwall learns the new name
                int fd = open(outs.c_str(), O_RDONLY | O_CLOEXEC);  // new file on disk before the old one goes
                bool synced = fd >= 0 && fsync(fd) == 0;
                if (fd >= 0) close(fd);
                if (!synced) return outs;
                std::error_code ec;
                fs::remove(src, ec);
                std::ofstream(state_home() + "/nwall/live") << outs << "\n";
            }
            return outs;
        }
    }
    kill(pid, SIGTERM);
    return file;
}

// Paused for a while: exec ourselves afresh, asleep. Only a new process gives every byte of the player back.
void go_to_sleep() {
    double t = 0;
    if (mpv) mpv_get_property_p(mpv, "time-pos", MPV_FORMAT_DOUBLE, &t);
    std::string exe = fs::read_symlink("/proc/self/exe").string(), at = std::to_string(t);
    char* argv[] = {exe.data(), video.data(), const_cast<char*>("--asleep"), at.data(), nullptr};
    execv(exe.c_str(), argv);  // every fd is close-on-exec
}

int play_main(const std::string& file, bool asleep) {
    prctl(PR_SET_PDEATHSIG, SIGTERM);  // goes with nwall, however it ends
    if (getppid() == 1) return 0;
    load_theme();
    signal(SIGCHLD, SIG_DFL);  // nwall ignores it and exec keeps that: waitpid on the conversion would find nothing
    sigset_t ss;
    sigemptyset(&ss);
    for (int s : {SIGTERM, SIGINT, SIGHUP}) sigaddset(&ss, s);
    sigprocmask(SIG_BLOCK, &ss, nullptr);
    int sfd = signalfd(-1, &ss, SFD_CLOEXEC);

    dpy = wl_display_connect(nullptr);
    if (!dpy) return 1;
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !lsh) return 1;
    for (auto& s : screens) {
        s.surf = wl_compositor_create_surface(comp);
        s.ls = zwlr_layer_shell_v1_get_layer_surface(lsh, s.surf, s.info.out, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "nlive");
        zwlr_layer_surface_v1_set_anchor(s.ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(s.ls, -1);
        zwlr_layer_surface_v1_add_listener(s.ls, &lsurf_lis, &s);
        scale_attach(s.scale, s.surf, [](Scale& x) { static_cast<Screen*>(x.data)->resized = true; want_render = true; }, &s);
        if (!is_scene(file)) {
            wl_region* empty = wl_compositor_create_region(comp);
            wl_surface_set_input_region(s.surf, empty);  // clicks on the desktop go to nwall as before
            wl_region_destroy(empty);
        }
        wl_surface_commit(s.surf);
    }
    auto unconfigured = [] { return std::any_of(screens.begin(), screens.end(), [](const Screen& s) { return !s.configured; }); };
    while (running && unconfigured() && wl_display_dispatch(dpy) >= 0) {}
    if (!running) return 0;
    for (auto& s : screens) {
        wl_region* opaque = wl_compositor_create_region(comp);
        wl_region_add(opaque, 0, 0, s.w, s.h);
        wl_surface_set_opaque_region(s.surf, opaque);  // niri can skip drawing the still wallpaper underneath
        wl_region_destroy(opaque);
    }
    wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    sleep_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    hidden_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    power_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    video = asleep ? file : convert_if_big(file, sfd);  // asleep: file is already the one to play
    if (video.empty()) return 0;
    int theme_fd = watch_theme(), niri_fd = niri_events();
    if (asleep && niri_fd >= 0) paused_for = P_ASLEEP;
    else if (!player_start()) return 1;
    apply_theme();

    std::string niri_buf;
    while (running) {
        wl_display_dispatch_pending(dpy);
        if (want_start && !mpv && !player_start()) break;
        int timeout = -1;
        if (scene_on && !paused_for && !frame_pending) {  // scenes animate on their own, at scfg.fps
            int64_t due = scene_last + 1000 / scfg.fps, now = mono_ms();
            if (now >= due) render();
            else timeout = int(due - now);
        }
        if (want_render && !frame_pending && rctx) render();
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        pollfd fds[] = {{wl_display_get_fd(dpy), POLLIN, 0}, {wake_fd, POLLIN, 0}, {sfd, POLLIN, 0}, {theme_fd, POLLIN, 0},
                        {niri_fd, POLLIN, 0}, {hidden_fd, POLLIN, 0}, {power_fd, POLLIN, 0}, {sleep_fd, POLLIN, 0}};
        if (poll(fds, 8, timeout) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        uint64_t n;
        if (fds[1].revents & POLLIN) {
            (void)!read(wake_fd, &n, sizeof n);
            if (rctx && (mpv_render_context_update_p(rctx) & MPV_RENDER_UPDATE_FRAME)) want_render = true;
            for (mpv_event* e; mpv && (e = mpv_wait_event_p(mpv, 0))->event_id != MPV_EVENT_NONE;)
                if (e->event_id == MPV_EVENT_SHUTDOWN) running = false;
        }
        if (fds[2].revents & POLLIN) running = false;
        if ((fds[3].revents & POLLIN) && theme_changed(theme_fd)) { load_theme(); apply_theme(); }
        if (fds[4].revents & POLLIN) {
            char b[65536];
            ssize_t r = read(niri_fd, b, sizeof b);
            if (r <= 0) { close(niri_fd); niri_fd = -1; set_pause(P_COVER, false); }  // niri gone: stop listening
            else {
                niri_buf.append(b, r);
                for (size_t nl; (nl = niri_buf.find('\n')) != std::string::npos; niri_buf.erase(0, nl + 1)) niri_event(niri_buf.substr(0, nl));
            }
        }
        if (fds[5].revents & POLLIN) { (void)!read(hidden_fd, &n, sizeof n); if (frame_pending) set_pause(P_HIDDEN, true); }
        if (fds[6].revents & POLLIN) { (void)!read(power_fd, &n, sizeof n); set_pause(P_BATTERY, !ac_online()); }
        if (fds[7].revents & POLLIN) { (void)!read(sleep_fd, &n, sizeof n); if (paused_for && (mpv || scene_on)) go_to_sleep(); }
    }
    if (mpv) { mpv_render_context_free_p(rctx); mpv_terminate_destroy_p(mpv); }
    return 0;
}

// A scene's still: drawn once off-screen (an FBO, no window) and saved as a JPEG.
int scene_poster(const std::string& name, const std::string& out) {
    load_theme();
    prefer_mesa_egl();
    wl_display* wd = wl_display_connect(nullptr);  // niri's GPU; Mesa's surfaceless mode would probe (and wake) a dGPU
    EGLDisplay d = wd ? eglGetDisplay((EGLNativeDisplayType)wd) : EGL_NO_DISPLAY;
    if (d == EGL_NO_DISPLAY || !eglInitialize(d, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_ES_API)) return 1;
    const EGLint attr[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
    EGLConfig conf;
    EGLint n = 0;
    if (!eglChooseConfig(d, attr, &conf, 1, &n) || n < 1) return 1;
    EGLContext c = gles_context(d, conf);
    if (c == EGL_NO_CONTEXT || !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c)) return 1;
    int w = cfg.poster_w, h = cfg.poster_h;
    GLuint tex, fbo;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    Scene sc;
    if (!sc.init(name, w, h, scene_image_path())) return 1;
    SceneInput in;
    in.t = cfg.poster_t;
    in.mx = w / 2.0; in.my = h / 2.0;
    rgbf(pal.accent, in.accent);
    rgbf(pal.background, in.bg);
    sc.click(w / 2.0, h / 2.0, 0);  // a ripple / burst caught mid-way
    for (int i = 0; i < cfg.poster_steps; i++) sc.draw(w, h, in, 1.0 / scfg.fps);
    std::vector<unsigned char> px(size_t(w) * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    tjhandle tj = tj3Init(TJINIT_COMPRESS);
    tj3Set(tj, TJPARAM_QUALITY, cfg.poster_quality);
    tj3Set(tj, TJPARAM_SUBSAMP, TJSAMP_420);
    tj3Set(tj, TJPARAM_BOTTOMUP, 1);  // GL rows start at the bottom
    unsigned char* jpg = nullptr;
    size_t len = 0;
    int rc = tj3Compress8(tj, px.data(), w, w * 4, h, TJPF_RGBA, &jpg, &len) == 0 ? 0 : 1;
    if (!rc) { std::ofstream(out, std::ios::binary).write((const char*)jpg, len); }
    tj3Free(jpg);
    tj3Destroy(tj);
    return rc;
}

void selftest() {
    Screen& lap = screens.emplace_back();
    lap.info.name = "eDP-1";
    lap.w = 1920; lap.h = 1080; lap.configured = true;
    auto ev = [](const char* s) { niri_event(s); };
    ev(R"({"WorkspacesChanged":{"workspaces":[{"id":1,"output":"eDP-1","is_active":true,"active_window_id":2},{"id":3,"output":"eDP-1","is_active":false,"active_window_id":null},)"
       R"({"id":7,"output":"HDMI-A-1","is_active":true,"active_window_id":null}]}})");
    ev(R"({"WindowsChanged":{"windows":[{"id":2,"workspace_id":1,"layout":{"tile_size":[960.0,1043.0]}}]}})");
    theme.live_pause = "maximized";
    assert(!covered());  // half-width column
    ev(R"({"WindowLayoutsChanged":{"changes":[[2,{"tile_size":[1920.0,1043.0]}]]}})");
    assert(covered());   // maximized under the bar
    theme.live_pause = "never";
    assert(!covered());
    theme.live_pause = "any";
    ev(R"({"WorkspaceActivated":{"id":3,"focused":true}})");
    assert(!covered());  // empty workspace
    ev(R"({"WindowOpenedOrChanged":{"window":{"id":5,"workspace_id":3,"layout":{"tile_size":[400.0,300.0]}}}})");
    assert(covered());
    ev(R"({"WindowClosed":{"id":5}})");
    assert(!covered());
    ev(R"({"WindowOpenedOrChanged":{"window":{"id":5,"workspace_id":3,"layout":{"tile_size":[400.0,300.0]}}}})");
    Screen& ext = screens.emplace_back();  // a second screen with an empty workspace: the video still shows there
    ext.info.name = "HDMI-A-1";
    ext.w = 2560; ext.h = 1440; ext.configured = true;
    assert(!covered());
    ev(R"({"WindowOpenedOrChanged":{"window":{"id":8,"workspace_id":7,"layout":{"tile_size":[300.0,200.0]}}}})");
    assert(covered());  // both covered
    ev(R"({"WorkspaceActivated":{"id":1,"focused":true}})");  // the laptop back on workspace 1: its window 2 still counts
    assert(covered());
    ev("not json");
    puts("selftest ok");
}

int main(int argc, char** argv) {
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "poster" && argc > 3) return poster_main(argv[2], argv[3]);
    if (cmd == "convert" && argc > 6) return convert_main(argv[2], argv[3], atoi(argv[4]), atoi(argv[5]), atoi(argv[6]));
    if (cmd == "--selftest") { selftest(); return 0; }
    if (argc == 2 && cmd[0] != '-') return play_main(cmd, false);
    if (argc == 4 && !strcmp(argv[2], "--asleep")) { resume_at = atof(argv[3]); return play_main(cmd, true); }  // from go_to_sleep
    fprintf(stderr, "usage: nlive FILE | nlive poster FILE OUT\n");
    return 2;
}
