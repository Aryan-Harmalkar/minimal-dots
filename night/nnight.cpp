// nnight: night light. Warms the screen on the theme.conf schedule (night.*, Settings > Display): sunset to sunrise,
// fixed hours or always, fading over night_ramp_s. Gamma tables go through wlr-gamma-control; by day it holds no
// gamma control at all, so the screen is exactly as without it.
#include <wayland-client.h>
#include "wlr-gamma-control-unstable-v1-client-protocol.h"
#include "night.hpp"

#include <array>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <memory>
#include <vector>
#include <poll.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>

// ── config ───────────────────────────────────────────────────────────────────
struct Config {
    int neutral_k = 6500;  // white point of an untouched screen
    int check_s = 60;      // schedule re-check interval; the fade moves in these steps
} cfg;

struct Out {
    uint32_t name;
    wl_output* o;
    zwlr_gamma_control_v1* g = nullptr;
    uint32_t size = 0;  // ramp length, from the compositor
    int applied = 0;    // kelvin currently set, 0 = none
};
std::vector<std::unique_ptr<Out>> outs;  // listeners hold Out*, so the addresses must stay put
zwlr_gamma_control_manager_v1* mgr;
int target;         // kelvin wanted now
bool refused;       // another program holds the gamma: don't keep asking until theme.conf changes

// RGB multipliers for a black body at `k` kelvin (Tanner Helland's fit), relative to cfg.neutral_k.
std::array<double, 3> white(int k) {
    auto raw = [](double kelvin) {
        double t = kelvin / 100;
        double r = t <= 66 ? 1 : 329.698727446 * pow(t - 60, -0.1332047592) / 255;
        double g = t <= 66 ? (99.4708025861 * log(t) - 161.1195681661) / 255 : 288.1221695283 * pow(t - 60, -0.0755148492) / 255;
        double b = t >= 66 ? 1 : t <= 19 ? 0 : (138.5177312231 * log(t - 10) - 305.0447927307) / 255;
        return std::array<double, 3>{std::clamp(r, 0.0, 1.0), std::clamp(g, 0.0, 1.0), std::clamp(b, 0.0, 1.0)};
    };
    auto w = raw(k), n = raw(cfg.neutral_k);
    for (int i = 0; i < 3; i++) w[i] = std::min(1.0, w[i] / n[i]);
    return w;
}

void set_ramp(Out& o) {
    if (!o.g || o.size < 2 || o.applied == target) return;
    auto w = white(target);
    std::vector<uint16_t> ramp(3 * o.size);  // red, green, blue ramps back to back
    for (int c = 0; c < 3; c++)
        for (uint32_t i = 0; i < o.size; i++) ramp[c * o.size + i] = uint16_t(std::lround(double(i) / (o.size - 1) * w[c] * 65535));
    int fd = memfd_create("nnight", MFD_CLOEXEC);
    ssize_t bytes = ramp.size() * sizeof ramp[0];
    if (fd < 0 || pwrite(fd, ramp.data(), bytes, 0) != bytes) {
        perror("nnight: gamma table");
        if (fd >= 0) close(fd);
        return;
    }
    zwlr_gamma_control_v1_set_gamma(o.g, fd);
    close(fd);
    o.applied = target;
}

void drop(Out& o) {  // the compositor restores the original gamma
    if (o.g) zwlr_gamma_control_v1_destroy(o.g);
    o.g = nullptr;
    o.size = 0;
    o.applied = 0;
}

const zwlr_gamma_control_v1_listener gamma_lis = {
    .gamma_size = [](void* d, zwlr_gamma_control_v1*, uint32_t size) { auto o = (Out*)d; o->size = size; set_ramp(*o); },
    .failed = [](void* d, zwlr_gamma_control_v1*) {
        fprintf(stderr, "nnight: gamma refused (is another night light running?)\n");
        drop(*(Out*)d);
        refused = true;
    },
};

void update() {  // bring every output to `target`
    for (auto& o : outs) {
        if (target >= cfg.neutral_k) drop(*o);
        else if (o->g) set_ramp(*o);
        else if (!refused) {
            o->g = zwlr_gamma_control_manager_v1_get_gamma_control(mgr, o->o);
            zwlr_gamma_control_v1_add_listener(o->g, &gamma_lis, o.get());  // gamma_size then sets the ramp
        }
    }
}

int wanted() { return int(std::lround(cfg.neutral_k - night_strength(time(nullptr), night_ramp_s) * (cfg.neutral_k - theme.night_temp))); }

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t) {
        std::string i = iface;
        if (i == zwlr_gamma_control_manager_v1_interface.name)
            mgr = (zwlr_gamma_control_manager_v1*)wl_registry_bind(r, name, &zwlr_gamma_control_manager_v1_interface, 1);
        else if (i == wl_output_interface.name) {
            outs.push_back(std::make_unique<Out>(Out{name, (wl_output*)wl_registry_bind(r, name, &wl_output_interface, 1)}));
            if (mgr) update();  // plugged in at night: warm it too
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t name) {
        for (auto it = outs.begin(); it != outs.end(); ++it)
            if ((*it)->name == name) {
                drop(**it);
                wl_output_destroy((*it)->o);
                outs.erase(it);
                return;
            }
    },
};

void selftest() {
    auto n = white(cfg.neutral_k);
    assert(n[0] == 1 && n[1] == 1 && n[2] == 1);
    auto w = white(3000);
    assert(w[0] == 1 && w[1] < 1 && w[2] < w[1] && w[2] > 0.3);
    puts("selftest ok");
}

int main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "--selftest")) { selftest(); return 0; }
    wl_display* dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nnight: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!mgr) { fprintf(stderr, "nnight: compositor lacks wlr-gamma-control\n"); return 1; }
    load_theme();
    int theme_fd = watch_theme();
    int tfd = timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC);  // BOOTTIME: fires right after a resume, not a minute later
    itimerspec every{{cfg.check_s, 0}, {cfg.check_s, 0}};
    timerfd_settime(tfd, 0, &every, nullptr);
    target = wanted();
    update();

    for (;;) {
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        pollfd fds[3] = {{wl_display_get_fd(dpy), POLLIN, 0}, {theme_fd, POLLIN, 0}, {tfd, POLLIN, 0}};
        if (poll(fds, 3, -1) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        wl_display_dispatch_pending(dpy);
        bool check = false;
        if (fds[2].revents & POLLIN) { uint64_t n; (void)!read(tfd, &n, sizeof n); check = true; }
        if ((fds[1].revents & POLLIN) && theme_changed(theme_fd)) { load_theme(); refused = false; check = true; }
        if (check) { target = wanted(); update(); }
    }
    return 1;  // wayland went away
}
