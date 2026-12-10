// nfps: start a game (or its launcher) with libnfps loaded, so nbar's overlay shows the game's real FPS.
// Usage: nfps <command> [args...]   e.g. in a launcher's wrapper command field, or nfps java -jar launcher.jar
// Only for offline / single-player games: anti-cheat (EasyAntiCheat, BattlEye, VAC …) can ban for any injected library.
#include "fps.hpp"
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>

struct Strings {
    std::string usage = "usage: nfps <command> [args...]\n", lib_dir = "/../lib/niri-dots/", lib = "libnfps.so",
                missing = "nfps: %s not found\n", failed = "nfps: %s: %s\n";
} txt;

// Self-test: a dlsym'd swap through libnfps must reach the shared counter.
int selftest(const std::string& lib) {
    char dir[] = "/tmp/nfps-test-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    setenv("XDG_RUNTIME_DIR", dir, 1);
    void* h = dlopen(lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
    void* egl = dlopen("libEGL.so.1", RTLD_NOW);
    int rc = 0;
    if (!h || !egl) { fprintf(stderr, "selftest: %s\n", dlerror()); rc = 1; }
    else {
        auto lib_dlsym = reinterpret_cast<void* (*)(void*, const char*)>(dlsym(h, "dlsym"));
        auto swap = reinterpret_cast<unsigned (*)(void*, void*)>(lib_dlsym(egl, "eglSwapBuffers"));
        for (int i = 0; i < 3; i++) swap(nullptr, nullptr);  // no display: EGL just fails, the frame still counts
        if (swap != dlsym(h, "eglSwapBuffers") || fps_counter_read() != 3) { fprintf(stderr, "selftest: counter %lu\n", (unsigned long)fps_counter_read()); rc = 1; }
    }
    std::filesystem::remove_all(dir);
    if (!rc) puts("nfps selftest ok");
    return rc;
}

int main(int argc, char** argv) {
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return 1;
    exe[n] = 0;
    std::string dir = std::filesystem::path(exe).parent_path();
    std::string lib = std::filesystem::exists(dir + "/" + txt.lib) ? dir + "/" + txt.lib : dir + txt.lib_dir + txt.lib;  // build dir, else installed
    if (argc > 1 && !strcmp(argv[1], "--selftest")) return selftest(lib);
    if (argc < 2) { fputs(txt.usage.c_str(), stderr); return 2; }
    if (!std::filesystem::exists(lib)) { fprintf(stderr, txt.missing.c_str(), lib.c_str()); return 1; }
    const char* old = getenv("LD_PRELOAD");
    setenv("LD_PRELOAD", (old && *old ? lib + ":" + old : lib).c_str(), 1);  // first, see the shortcut in libnfps
    execvp(argv[1], argv + 1);
    fprintf(stderr, txt.failed.c_str(), argv[1], strerror(errno));
    return 127;
}
