// nidle: runs nlock after a stretch of idle time and before every suspend / lid close.
// Idle comes from ext-idle-notify-v1 (apps that inhibit idle, like video players, still block it);
// sleep comes from logind's PrepareForSleep with a delay inhibitor, so suspend waits for the lock.
#include <sdbus-c++/sdbus-c++.h>
#include <wayland-client.h>
#include "ext-idle-notify-v1-client-protocol.h"
#include "theme.hpp"
#include "session.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <string>
#include <vector>
#include <poll.h>
#include <sys/signalfd.h>
#include <spawn.h>
#include <fcntl.h>
#include <unistd.h>

// ── config: every text, time and path lives here ─────────────────────────────
struct Config {
    int ready_timeout_ms = 3000;   // how long suspend waits for the lock screen to appear
    std::string locker = "nlock";  // found on $PATH
    std::string why = "Lock the screen before sleep";
    std::string screen_off = R"({"Action":{"PowerOffMonitors":{}}})", screen_on = R"({"Action":{"PowerOnMonitors":{}}})";
} cfg;

wl_display* dpy;
wl_seat* seat;
ext_idle_notifier_v1* notifier;

// Starts nlock; with wait = true, blocks until it reports the session is locked (or exits / times out).
void lock(bool wait) {
    int p[2] = {-1, -1};
    if (wait && pipe2(p, O_CLOEXEC) < 0) wait = false;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    std::string env_fd;
    if (wait) {
        posix_spawn_file_actions_adddup2(&fa, p[1], 3);  // nlock sees the write end as fd 3
        env_fd = "NLOCK_READY_FD=3";
    }
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    sigset_t def;
    sigemptyset(&def);
    sigaddset(&def, SIGCHLD);  // we ignore SIGCHLD to auto-reap; nlock must not inherit that
    posix_spawnattr_setsigdefault(&a, &def);
    sigset_t none;
    sigemptyset(&none);  // nor our blocked game-mode signals
    posix_spawnattr_setsigmask(&a, &none);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK);
    std::string path = cfg.locker;
    char* argv[] = {path.data(), nullptr};
    std::vector<char*> envp;
    for (char** e = environ; *e; e++) envp.push_back(*e);
    if (wait) envp.push_back(env_fd.data());
    envp.push_back(nullptr);
    pid_t pid;
    if (posix_spawnp(&pid, path.c_str(), &fa, &a, argv, envp.data()) != 0) perror("nidle: start nlock");
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&a);
    if (!wait) return;
    close(p[1]);
    pollfd f{p[0], POLLIN, 0};
    char c;
    if (poll(&f, 1, cfg.ready_timeout_ms) > 0) (void)!read(p[0], &c, 1);  // '1' = locked, EOF = nlock exited (already locked)
    close(p[0]);
}

// Displays off when idle; niri turns them back on at the first input, the resume is just to be sure.
const ext_idle_notification_v1_listener screen_lis = {
    .idled = [](void*, ext_idle_notification_v1*) { niri_request(cfg.screen_off); },
    .resumed = [](void*, ext_idle_notification_v1*) { niri_request(cfg.screen_on); },
};

const ext_idle_notification_v1_listener idle_lis = {
    .idled = [](void*, ext_idle_notification_v1*) { lock(false); },
    .resumed = [](void*, ext_idle_notification_v1*) {},
};

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
        std::string i = iface;
        if (i == ext_idle_notifier_v1_interface.name)
            notifier = (ext_idle_notifier_v1*)wl_registry_bind(r, name, &ext_idle_notifier_v1_interface, std::min(ver, 1u));
        else if (i == wl_seat_interface.name && !seat)
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, 1);
    },
    .global_remove = [](void*, wl_registry*, uint32_t) {},
};

int main() {
    signal(SIGCHLD, SIG_IGN);  // auto-reap nlock
    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "nidle: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!notifier || !seat) { fprintf(stderr, "nidle: compositor lacks ext-idle-notify-v1\n"); return 1; }
    // idle.lock_minutes / idle.lock_on_sleep come from theme.conf (nsettings > Lock & idle) and follow it live
    load_theme();
    ext_idle_notification_v1 *idle = nullptr, *screen = nullptr;
    bool paused = std::filesystem::exists(idle_pause_path());  // nbar (Stay awake, game mode): SIGUSR1 pauses lock / screen-off, SIGUSR2 resumes
    auto arm = [&](ext_idle_notification_v1*& n, int minutes, const ext_idle_notification_v1_listener* lis) {
        if (n) ext_idle_notification_v1_destroy(n);
        n = nullptr;
        if (minutes <= 0 || paused) return;  // never / game mode
        n = ext_idle_notifier_v1_get_idle_notification(notifier, uint32_t(minutes) * 60000, seat);
        ext_idle_notification_v1_add_listener(n, lis, nullptr);
    };
    auto arm_idle = [&] { arm(idle, theme.idle_lock_min, &idle_lis); };
    // battery saver: the screen goes off sooner (its minutes, if yours are longer or never)
    auto screen_min = [] {
        int m = theme.idle_screen_off_min, cap = theme.saver >= 2 ? theme.saver_idle_max : theme.saver_idle_medium;
        return saver_does("idle") && (m <= 0 || m > cap) ? cap : m;
    };
    auto arm_screen = [&] { arm(screen, screen_min(), &screen_lis); };
    arm_idle();
    arm_screen();
    int theme_fd = watch_theme();
    sigset_t ss;
    sigemptyset(&ss);
    sigaddset(&ss, SIGUSR1);
    sigaddset(&ss, SIGUSR2);
    sigprocmask(SIG_BLOCK, &ss, nullptr);
    int sig_fd = signalfd(-1, &ss, SFD_CLOEXEC);

    std::unique_ptr<sdbus::IConnection> bus;
    std::unique_ptr<sdbus::IProxy> mgr, session;
    sdbus::UnixFd inhibitor;
    auto inhibit = [&] {
        if (!theme.lock_on_sleep) { inhibitor = sdbus::UnixFd{}; return; }  // no lock before sleep: don't delay it
        try {
            mgr->callMethod("Inhibit").onInterface("org.freedesktop.login1.Manager")
                .withArguments(std::string("sleep"), std::string("nidle"), cfg.why, std::string("delay"))
                .storeResultsTo(inhibitor);
        } catch (const sdbus::Error& e) { fprintf(stderr, "nidle: inhibit: %s\n", e.what()); }
    };
    try {
        bus = sdbus::createSystemBusConnection();
        mgr = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.login1"}, sdbus::ObjectPath{"/org/freedesktop/login1"});
        mgr->uponSignal("PrepareForSleep").onInterface("org.freedesktop.login1.Manager").call([&](bool start) {
            if (start) {
                if (theme.lock_on_sleep) lock(true);
                inhibitor = sdbus::UnixFd{};  // closing the fd lets the suspend continue
            } else inhibit();  // woke up: guard the next sleep
        });
        // `loginctl lock-session` locks too
        session = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.login1"}, sdbus::ObjectPath{"/org/freedesktop/login1/session/auto"});
        session->uponSignal("Lock").onInterface("org.freedesktop.login1.Session").call([] { lock(false); });
        inhibit();
        int efd = bus->getEventLoopPollData().eventFd;
        if (efd >= 0) fcntl(efd, F_SETFL, fcntl(efd, F_GETFL) | O_NONBLOCK);
    } catch (const sdbus::Error& e) { fprintf(stderr, "nidle: system bus, no lock-before-sleep: %s\n", e.what()); }

    for (;;) {
        if (bus) while (bus->processPendingEvent()) {}
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        auto pd = bus ? bus->getEventLoopPollData() : sdbus::IConnection::PollData{-1, 0, {}, -1};
        pollfd fds[5] = {{wl_display_get_fd(dpy), POLLIN, 0}, {pd.fd, pd.events, 0}, {pd.eventFd, POLLIN, 0}, {theme_fd, POLLIN, 0}, {sig_fd, POLLIN, 0}};
        if (poll(fds, 5, bus ? pd.getPollTimeout() : -1) < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        wl_display_dispatch_pending(dpy);
        if (fds[2].revents & POLLIN) { uint64_t v; (void)!read(pd.eventFd, &v, sizeof v); }
        signalfd_siginfo si;
        if ((fds[4].revents & POLLIN) && read(sig_fd, &si, sizeof si) == sizeof si) {
            paused = si.ssi_signo == SIGUSR1;
            arm_idle();  // paused: drops both timers; resumed: starts them fresh
            arm_screen();
        }
        if ((fds[3].revents & POLLIN) && theme_changed(theme_fd)) {
            int old_min = theme.idle_lock_min, old_screen = screen_min();
            bool old_sleep = theme.lock_on_sleep;
            load_theme();
            if (theme.idle_lock_min != old_min) arm_idle();
            if (screen_min() != old_screen) arm_screen();
            if (theme.lock_on_sleep != old_sleep && mgr) inhibit();
        }
    }
    return 1;  // wayland went away
}
