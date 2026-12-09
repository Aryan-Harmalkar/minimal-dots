// One screen (wl_output) as niri-dots programs need it: niri's name for it ("eDP-1", "HDMI-A-1", the same as in
// niri's IPC) and its current mode. Programs keep one per screen and add / drop them as screens come and go.
#pragma once
#include <wayland-client.h>
#include <algorithm>
#include <string>

struct OutputInfo {
    uint32_t id = 0;  // the registry name, matched in global_remove
    wl_output* out = nullptr;
    std::string name;
    int x = 0, y = 0;                              // position on the desktop (logical)
    int w = 0, h = 0, refresh_mhz = 0, scale = 1;  // current mode in pixels
    void (*changed)(OutputInfo&) = nullptr;        // after each "done": name and mode are known (or changed)
};

inline const wl_output_listener output_info_lis = {
    .geometry = [](void* d, wl_output*, int32_t x, int32_t y, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {
        auto* o = static_cast<OutputInfo*>(d);
        o->x = x; o->y = y;
    },
    .mode = [](void* d, wl_output*, uint32_t flags, int32_t w, int32_t h, int32_t mhz) {
        if (!(flags & WL_OUTPUT_MODE_CURRENT)) return;
        auto* o = static_cast<OutputInfo*>(d);
        o->w = w; o->h = h; o->refresh_mhz = mhz;
    },
    .done = [](void* d, wl_output*) { auto* o = static_cast<OutputInfo*>(d); if (o->changed) o->changed(*o); },
    .scale = [](void* d, wl_output*, int32_t f) { static_cast<OutputInfo*>(d)->scale = std::max(1, f); },
    .name = [](void* d, wl_output*, const char* n) { static_cast<OutputInfo*>(d)->name = n; },
    .description = [](void*, wl_output*, const char*) {},
};

// Binds output global `id` into o; o must not move afterwards (the listener points at it).
inline void bind_output(OutputInfo& o, wl_registry* r, uint32_t id, uint32_t ver) {
    o.id = id;
    o.out = (wl_output*)wl_registry_bind(r, id, &wl_output_interface, std::min(ver, 4u));
    wl_output_add_listener(o.out, &output_info_lis, &o);
}

inline void release_output(OutputInfo& o) {
    if (!o.out) return;
    if (wl_output_get_version(o.out) >= WL_OUTPUT_RELEASE_SINCE_VERSION) wl_output_release(o.out);
    else wl_output_destroy(o.out);
    o.out = nullptr;
}
