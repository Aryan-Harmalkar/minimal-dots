// Crisp drawing on scaled screens (niri's 125 %, 150 %, 200 % …). A surface draws its buffer at its screen's scale
// and shows it at its logical size through a viewport. At 100 %, or without the two protocols, f stays 1.
// Programs pass registry globals to hidpi_global(), then per surface:
//   scale_attach(sc, surf, changed)  after creating it; changed runs when the screen's scale changes (redraw)
//   a w x h surface gets a sc.px(w) x sc.px(h) buffer; cairo_scale(cr, sc.f, sc.f) before drawing in surface units
//   scale_show(sc, w, h) before each commit; scale_detach(sc) before destroying the surface
// The Scale must not move after scale_attach (the listener points at it).
#pragma once
#include <wayland-client.h>
#include <cmath>
#include <cstring>
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

inline wp_fractional_scale_manager_v1* hidpi_fsm;
inline wp_viewporter* hidpi_vpr;

inline bool hidpi_global(wl_registry* r, uint32_t name, const char* iface) {  // true: it was one of ours
    if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name))
        hidpi_fsm = (wp_fractional_scale_manager_v1*)wl_registry_bind(r, name, &wp_fractional_scale_manager_v1_interface, 1);
    else if (!strcmp(iface, wp_viewporter_interface.name))
        hidpi_vpr = (wp_viewporter*)wl_registry_bind(r, name, &wp_viewporter_interface, 1);
    else return false;
    return true;
}

struct Scale {
    wp_fractional_scale_v1* fs = nullptr;
    wp_viewport* vp = nullptr;
    double f = 1;
    void (*changed)(Scale&) = nullptr;
    void* data = nullptr;  // the program's, for changed
    int px(double logical) const { return int(std::ceil(logical * f - 1e-6)); }  // buffer pixels for a surface size
};

inline const wp_fractional_scale_v1_listener scale_lis = {
    .preferred_scale = [](void* d, wp_fractional_scale_v1*, uint32_t s120) {
        auto* sc = static_cast<Scale*>(d);
        double f = s120 / 120.0;
        if (f <= 0 || f == sc->f) return;
        sc->f = f;
        if (sc->changed) sc->changed(*sc);
    },
};

inline void scale_attach(Scale& sc, wl_surface* surf, void (*changed)(Scale&) = nullptr, void* data = nullptr) {
    sc = Scale{};
    sc.changed = changed;
    sc.data = data;
    if (!hidpi_fsm || !hidpi_vpr || !surf) return;  // a scaled buffer needs the viewport, so both or neither
    sc.fs = wp_fractional_scale_manager_v1_get_fractional_scale(hidpi_fsm, surf);
    wp_fractional_scale_v1_add_listener(sc.fs, &scale_lis, &sc);
    sc.vp = wp_viewporter_get_viewport(hidpi_vpr, surf);
}

inline void scale_show(const Scale& sc, int w, int h) {  // the surface's logical size, whatever the buffer's
    if (sc.vp && w > 0 && h > 0) wp_viewport_set_destination(sc.vp, w, h);
}

inline void scale_detach(Scale& sc) {
    if (sc.vp) wp_viewport_destroy(sc.vp);
    if (sc.fs) wp_fractional_scale_v1_destroy(sc.fs);
    sc = Scale{};
}
