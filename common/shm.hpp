// Shared-memory buffers for wl_shm surfaces, shared by niri-dots programs. Each surface keeps a set of two Bufs:
// one on screen, one to draw into.
#pragma once
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <cstddef>

struct Buf { wl_buffer* b = nullptr; void* data = nullptr; size_t size = 0; int w = 0, h = 0; bool busy = false; };

inline void (*buf_released)() = nullptr;  // set by programs that redraw when the compositor hands a buffer back

inline const wl_buffer_listener buf_lis = {
    .release = [](void* d, wl_buffer*) { static_cast<Buf*>(d)->busy = false; if (buf_released) buf_released(); },
};

inline void buf_free(Buf& b) {
    if (!b.b) return;
    wl_buffer_destroy(b.b);
    munmap(b.data, b.size);
    b = Buf{};
}

inline bool buf_alloc(wl_shm* shm, Buf& b, int w, int h) {  // an ARGB8888 w×h buffer in b
    b.size = size_t(w) * 4 * h;
    int fd = memfd_create("niri-dots", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, b.size) < 0) { if (fd >= 0) close(fd); b = Buf{}; return false; }
    b.data = mmap(nullptr, b.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (b.data == MAP_FAILED) { close(fd); b = Buf{}; return false; }
    wl_shm_pool* pool = wl_shm_create_pool(shm, fd, b.size);
    b.b = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(b.b, &buf_lis, &b);
    b.w = w; b.h = h;
    return true;
}

// A free buffer of the set of two, remade at the new size if needed; nullptr while both are still on screen.
inline Buf* get_buf(wl_shm* shm, Buf* set, int w, int h) {
    for (Buf* b = set; b != set + 2; b++) {
        if (b->busy) continue;
        if (b->b && (b->w != w || b->h != h)) buf_free(*b);
        if (!b->b && !buf_alloc(shm, *b, w, h)) return nullptr;
        return b;
    }
    return nullptr;
}
