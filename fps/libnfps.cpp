// libnfps: LD_PRELOAD library that counts the frames a game draws (OpenGL through GLX or EGL), so the overlay
// shows the game's real frame rate, above the screen's refresh rate too. Every swap adds one to a shared counter.
// Games (LWJGL/GLFW, SDL) load libGL with dlopen and look the swap up with dlsym, so dlsym is wrapped as well.
#include "fps.hpp"
#include <atomic>
#include <cstring>
#include <dlfcn.h>
#include <sys/mman.h>

namespace {
using dlsym_fn = void* (*)(void*, const char*);
using glx_swap_fn = void (*)(void*, unsigned long);
using egl_swap_fn = unsigned (*)(void*, void*);

dlsym_fn real_dlsym() {
    static dlsym_fn f = [] {
        void* p = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        return dlsym_fn(p ? p : dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5"));
    }();
    return f;
}

std::atomic<uint64_t>* counter() {  // the file shared with nbar, mapped once
    static std::atomic<uint64_t>* c = [] () -> std::atomic<uint64_t>* {
        if (!getenv("XDG_RUNTIME_DIR")) return nullptr;  // runtime_dir() would exit the game without it
        int fd = open(fps_counter_file().c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) return nullptr;
        if (lseek(fd, 0, SEEK_END) < off_t(sizeof(uint64_t)) && ftruncate(fd, sizeof(uint64_t)) < 0) { close(fd); return nullptr; }
        void* m = mmap(nullptr, sizeof(uint64_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        return m == MAP_FAILED ? nullptr : static_cast<std::atomic<uint64_t>*>(m);
    }();
    return c;
}

void count() { if (auto c = counter()) c->fetch_add(1, std::memory_order_relaxed); }

thread_local int depth;  // a swap that calls another hooked swap inside (GLX over EGL) is still one frame
struct Frame {
    Frame() { if (!depth++) count(); }
    ~Frame() { depth--; }
};

glx_swap_fn real_glx;
egl_swap_fn real_egl;
}  // namespace

extern "C" {
void glXSwapBuffers(void* dpy, unsigned long drawable) {
    Frame f;
    if (!real_glx) real_glx = glx_swap_fn(real_dlsym()(RTLD_NEXT, "glXSwapBuffers"));
    if (real_glx) real_glx(dpy, drawable);
}

unsigned eglSwapBuffers(void* dpy, void* surface) {
    Frame f;
    if (!real_egl) real_egl = egl_swap_fn(real_dlsym()(RTLD_NEXT, "eglSwapBuffers"));
    return real_egl ? real_egl(dpy, surface) : 0;
}

// shortcut: RTLD_NEXT lookups resolve from this library, not the caller; fine while libnfps is first in LD_PRELOAD.
void* dlsym(void* handle, const char* name) {
    void* p = real_dlsym()(handle, name);
    if (!p) return p;
    if (!strcmp(name, "glXSwapBuffers")) { real_glx = glx_swap_fn(p); return reinterpret_cast<void*>(glXSwapBuffers); }
    if (!strcmp(name, "eglSwapBuffers")) { real_egl = egl_swap_fn(p); return reinterpret_cast<void*>(eglSwapBuffers); }
    return p;
}
}
