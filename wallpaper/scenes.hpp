// Interactive wallpapers ("scenes"), drawn by nlive with OpenGL ES 2 on the iGPU. nwall lists them in the picker's
// Interactive tab; a scene is chosen as the pseudo-path "scene:<name>". The names are all nwall needs; the drawing is
// compiled only into nlive (SCENES_GL).
#pragma once
#include <string>

inline const std::string scene_prefix = "scene:";
inline const char* scene_names[] = {"ripples", "particles", "aurora", "fluid", "rain", "petals"};  // picker order; titles in nwall's txt
constexpr int SCENE_COUNT = 6;
enum SceneKind { RIPPLES, PARTICLES, AURORA, FLUID, RAIN, PETALS };
inline bool scene_uses_image(int kind) { return kind == RAIN || kind == PETALS; }  // drawn over a picture (theme scene.image)
inline int scene_kind(const std::string& p) {
    for (int i = 0; i < SCENE_COUNT; i++) if (p == scene_prefix + scene_names[i]) return i;
    return -1;
}
inline bool is_scene(const std::string& p) { return p.rfind(scene_prefix, 0) == 0; }

#ifdef SCENES_GL
#include <GLES3/gl3.h>  // the context is ES 3 when the GPU has it (fluid needs float render targets); shaders stay GLSL ES 1.00
#include "image.hpp"
#include <cmath>
#include <functional>
#include <random>
#include <vector>

struct SceneConfig {
    int fps[SCENE_COUNT] = {60, 60, 30, 60, 30, 30};  // frames per second while animating; aurora drifts slowly and costs the most
    // fluid: velocity grid and dye resolution (short side), solver steps, how fast it fades, swirl, cursor push
    int fluid_sim = 128, fluid_dye = 512, fluid_iters = 20;
    float fluid_vel_fade = 0.2f, fluid_dye_fade = 0.9f, fluid_curl = 25, fluid_force = 6000, fluid_radius = 0.004f;
    float fluid_idle_s = 3.5f;
    float fluid_burst = 40, fluid_ring = 50;  // a click: pixels of cursor movement each push is worth, ring radius
    float fluid_bright = 0.35f;         // dye strength per splat          // with no cursor around, a gentle splat this often keeps it alive
    // rain on glass: drop sizes, blur of the fogged glass (mip bias), how long a cursor wipe stays clear (s)
    float rain_blur = 3.5f, rain_amount = 1.0f, rain_wipe_s = 6, rain_wipe_px = 90;
    // petals over a picture: how far the picture follows the cursor, petal count per layer, colour
    float petal_parallax = 0.018f, petal_zoom = 1.04f, petal_density = 1.0f;
    float petal_rgb[3] = {1.0f, 0.74f, 0.82f};
    float glow = 0.12f;                 // light under the cursor (rain, petals)
    int clicks = 8;                      // ripples remembered at once
    double trail_px = 60, trail_s = 0.12;  // the moving cursor drops a ripple this far / this often
    int particles = 140;
    double link_px = 140, mouse_px = 200, speed = 18;  // particle links, cursor reach, drift (px/s)
    double burst = 420;                  // a click pushes particles away at up to this speed
    double point_px = 2.5;
} scfg;

struct SceneInput {
    double t = 0;                        // seconds since start
    double mx = -1e4, my = -1e4;         // cursor in px, top-left origin; far away = not on the desktop
    float accent[3], bg[3];
};

namespace scene_gl {
const char* vs_full = "attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }";
const char* fs_head = R"(precision highp float;  // the noise hash needs it
float sq(float x) { return x * x; }  // pow(x, 2.0) is undefined for x < 0
uniform vec2 u_res; uniform float u_time; uniform vec2 u_mouse; uniform vec3 u_accent; uniform vec3 u_bg;
uniform vec3 u_clicks[8];
)";
// water: every click (and the moving cursor, now and then) sends out a fading ring
const char* fs_ripples = R"(
void main() {
    vec2 p = vec2(gl_FragCoord.x, u_res.y - gl_FragCoord.y);
    vec3 col = mix(u_bg, u_bg + u_accent * 0.12, p.y / u_res.y);
    float h = 0.0;
    for (int i = 0; i < 8; i++) {
        float age = u_time - u_clicks[i].z;
        if (u_clicks[i].z < 0.0 || age > 4.0) continue;
        float d = distance(p, u_clicks[i].xy), front = age * 260.0;
        float ring = exp(-sq((d - front) / 50.0));
        h += sin(d * 0.08 - age * 9.0) * ring * exp(-age * 1.1);
    }
    h += 0.25 * exp(-sq(distance(p, u_mouse) / 90.0));
    gl_FragColor = vec4(col + u_accent * max(h, 0.0) * 0.6 - col * max(-h, 0.0) * 0.35, 1.0);  // troughs shade, never black
}
)";
// aurora: drifting noise bands in the accent hue; the cursor bends them
const char* fs_aurora = R"(
float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p), u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), u.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), u.x), u.y);
}
float fbm(vec2 p) { float v = 0.0, a = 0.5; for (int i = 0; i < 4; i++) { v += a * noise(p); p *= 2.0; a *= 0.5; } return v; }
void main() {
    vec2 p = vec2(gl_FragCoord.x, u_res.y - gl_FragCoord.y), uv = p / u_res.y;
    vec2 m = u_mouse / u_res.y;
    uv += (uv - m) * 0.15 * exp(-sq(distance(uv, m) / 0.25));
    float t = u_time * 0.05;
    float n = fbm(vec2(uv.x * 1.5 + t, uv.y * 3.0 - t * 0.6) + fbm(uv * 2.0 - t));
    float band = smoothstep(0.35, 0.75, n) * (1.0 - uv.y * 0.6);
    vec3 col = u_bg + u_accent * band * 0.7 + vec3(0.2, 0.5, 0.6) * pow(band, 3.0) * 0.25;
    gl_FragColor = vec4(col, 1.0);
}
)";
// rain on glass (own shader): sliding drops with trails and small beads over a fogged, blurred picture.
// Drops and trails show the picture sharp and bent; the cursor wipes the fog, which creeps back.
const char* fs_rain = R"(
uniform sampler2D u_img; uniform vec3 u_trail[24]; uniform float u_blur, u_amount, u_wipe_s, u_wipe_px, u_glow;
float h21(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
// one layer of sliding drops; returns bend (xy) and how clear the glass is (z)
vec3 slide(vec2 uv, float t, float scale) {
    vec2 cell = vec2(0.12, 0.36) / scale;
    float col = floor(uv.x / cell.x);
    float speed = 0.04 + 0.05 * h21(vec2(col, scale));
    vec2 q = vec2(uv.x, uv.y + t * speed);
    vec2 id = floor(q / cell), l = fract(q / cell) - 0.5;
    float n = h21(id + scale);
    if (n > 0.55 * u_amount) return vec3(0.0);
    vec2 pos = vec2((h21(id + 3.1) - 0.5) * 0.5 + 0.08 * sin(t * 1.7 + n * 40.0) * l.y, (h21(id + 7.3) - 0.5) * 0.3);
    vec2 d = (l - pos) * cell;
    float r = 0.016 * (0.7 + 0.6 * n) / scale;
    float drop = smoothstep(r, r * 0.45, length(d * vec2(1.0, 0.85)));
    float above = clamp((l.y - pos.y) / (0.5 - pos.y), 0.0, 1.0);
    float band = smoothstep(r * 0.7, 0.0, abs(d.x)) * step(pos.y, l.y) * (1.0 - above);
    float bead = smoothstep(r * 0.35, r * 0.15, length(vec2(d.x, mod(d.y, r * 2.2) - r * 1.1))) * band;
    return vec3(-d / r * max(drop, bead) * 0.6, max(max(drop, bead), band * 0.6));
}
vec3 beads(vec2 uv, float t) {  // small still droplets that come and go
    vec2 cell = vec2(0.04);
    vec2 id = floor(uv / cell), l = fract(uv / cell) - 0.5;
    float n = h21(id);
    vec2 d = (l - (vec2(h21(id + 1.7), h21(id + 4.1)) - 0.5) * 0.8) * cell;  // anywhere in the cell: no visible grid
    float r = 0.007 * (0.4 + n) * smoothstep(0.0, 0.4, 0.5 + 0.5 * sin(t * 0.35 + n * 6.2831));
    float m = smoothstep(r, r * 0.4, length(d)) * step(n, 0.3 * u_amount) * step(0.0025, r);  // tiny ones would read as dust
    return vec3(-d / max(r, 0.0001) * m * 0.5, m);
}
void main() {
    vec2 frag = gl_FragCoord.xy, uv = frag / u_res.y;
    vec2 tuv = vec2(frag.x / u_res.x, 1.0 - frag.y / u_res.y);
    vec3 a = slide(uv, u_time, 1.0), b = slide(uv + 0.37, u_time, 1.7), c = beads(uv, u_time);
    vec2 bend = (a.xy + b.xy + c.xy) * 0.012;
    float clear = clamp(a.z + b.z + c.z, 0.0, 1.0);
    float wipe = 0.0;
    for (int i = 0; i < 24; i++) {
        float age = u_time - u_trail[i].z;
        if (u_trail[i].z < 0.0 || age > u_wipe_s) continue;
        vec2 p = vec2(u_trail[i].x, u_res.y - u_trail[i].y);
        wipe = max(wipe, smoothstep(u_wipe_px, u_wipe_px * 0.5, distance(frag, p)) * (1.0 - age / u_wipe_s));
    }
    clear = max(clear, wipe);
    vec3 fog = vec3(0.0);  // frosted glass: a ring of taps from a small mip level, smooth instead of blocky
    for (int i = 0; i < 8; i++) {
        float an = float(i) * 0.7854;
        fog += texture2D(u_img, tuv + vec2(cos(an), sin(an)) * u_blur * 2.0 / u_res, u_blur).bgr;
    }
    fog = fog / 8.0 * 0.88 + 0.03;
    vec3 sharp = texture2D(u_img, tuv + vec2(bend.x, -bend.y)).bgr;
    vec3 col = mix(fog, sharp, clear);
    vec2 m = vec2(u_mouse.x, u_res.y - u_mouse.y);
    col += u_glow * exp(-sq(distance(frag, m) / 160.0)) * vec3(1.0, 0.95, 0.9);
    gl_FragColor = vec4(col, 1.0);
}
)";
// petals over a picture: the picture leans toward the cursor, three depths of petals fall and sway, clicks gust
const char* fs_petals = R"(
uniform sampler2D u_img; uniform float u_par, u_zoom, u_dens, u_glow; uniform vec3 u_petal;
float h21(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
void main() {
    vec2 frag = gl_FragCoord.xy, res = u_res;
    vec2 m = u_mouse.x < -1000.0 ? vec2(0.0) : u_mouse / res - 0.5;
    vec2 tuv = (vec2(frag.x / res.x, 1.0 - frag.y / res.y) - 0.5) / u_zoom + 0.5 + m * u_par;
    vec3 col = texture2D(u_img, tuv).bgr;
    float gust = 0.0;
    for (int i = 0; i < 8; i++) {
        float age = u_time - u_clicks[i].z;
        if (u_clicks[i].z >= 0.0 && age < 4.0) gust += age * exp(-age * 1.2);
    }
    vec2 uv = frag / res.y;
    for (int k = 0; k < 3; k++) {
        float fk = float(k), scale = 3.5 + fk * 3.0, depth = 1.0 - fk * 0.28;
        vec2 q = uv * scale + vec2(-u_time * (0.25 + 0.1 * fk) - gust * 1.5 - m.x * fk * 0.6, u_time * (0.45 + 0.15 * fk));
        vec2 id = floor(q), l = fract(q) - 0.5;
        float n = h21(id + fk * 17.0);
        if (n > 0.35 * u_dens) continue;
        vec2 pos = (vec2(h21(id + 2.3), h21(id + 5.9)) - 0.5) * 0.6 + vec2(0.18 * sin(u_time * 1.3 + n * 40.0), 0.0);
        vec2 d = l - pos;
        float ang = u_time * (0.8 + n * 2.0) + n * 6.2831, cs = cos(ang), sn = sin(ang);
        d = vec2(cs * d.x - sn * d.y, sn * d.x + cs * d.y);
        float size = 0.07 + 0.08 * n / 0.35;
        float e = length(d * vec2(1.0, 1.9 + 0.6 * sin(u_time * 2.0 + n * 30.0)));   // flutter: it turns its face
        float petal = smoothstep(size, size * 0.6, e) * (1.0 - smoothstep(size * 0.2, 0.0, length(d - vec2(size * 0.9, 0.0))));
        vec3 pc = u_petal * (0.82 + 0.18 * d.y / size);
        col = mix(col, pc, petal * depth * 0.9);
    }
    vec2 mp = vec2(u_mouse.x, res.y - u_mouse.y);
    col += u_glow * exp(-sq(distance(frag, mp) / 220.0)) * vec3(1.0, 0.92, 0.95);
    gl_FragColor = vec4(col, 1.0);
}
)";
// fluid (own GPU stable-fluids solver: advect, vorticity, pressure, project), drawn in the accent's hues
const char* vs_fluid = "attribute vec2 p; varying vec2 vUv, vL, vR, vT, vB; uniform vec2 u_texel;"
    "void main() { vUv = p * 0.5 + 0.5; vL = vUv - vec2(u_texel.x, 0.0); vR = vUv + vec2(u_texel.x, 0.0);"
    " vT = vUv + vec2(0.0, u_texel.y); vB = vUv - vec2(0.0, u_texel.y); gl_Position = vec4(p, 0.0, 1.0); }";
const char* fs_fluid_head = "precision highp float; precision highp sampler2D; varying vec2 vUv, vL, vR, vT, vB;\n";
const char* fs_splat = "uniform sampler2D u_target; uniform float u_aspect, u_radius; uniform vec3 u_color; uniform vec2 u_point;"
    "void main() { vec2 p = vUv - u_point; p.x *= u_aspect; vec3 s = exp(-dot(p, p) / u_radius) * u_color;"
    " gl_FragColor = vec4(texture2D(u_target, vUv).xyz + s, 1.0); }";
const char* fs_advect = "uniform sampler2D u_vel, u_src; uniform vec2 u_simtexel; uniform float u_dt, u_fade;"
    "void main() { vec2 c = vUv - u_dt * texture2D(u_vel, vUv).xy * u_simtexel;"
    " gl_FragColor = texture2D(u_src, c) / (1.0 + u_fade * u_dt); }";
const char* fs_div = "uniform sampler2D u_vel;"
    "void main() { float L = texture2D(u_vel, vL).x, R = texture2D(u_vel, vR).x, T = texture2D(u_vel, vT).y, B = texture2D(u_vel, vB).y;"
    " vec2 C = texture2D(u_vel, vUv).xy; if (vL.x < 0.0) L = -C.x; if (vR.x > 1.0) R = -C.x; if (vT.y > 1.0) T = -C.y; if (vB.y < 0.0) B = -C.y;"
    " gl_FragColor = vec4(0.5 * (R - L + T - B), 0.0, 0.0, 1.0); }";
const char* fs_curl = "uniform sampler2D u_vel;"
    "void main() { float L = texture2D(u_vel, vL).y, R = texture2D(u_vel, vR).y, T = texture2D(u_vel, vT).x, B = texture2D(u_vel, vB).x;"
    " gl_FragColor = vec4(0.5 * (R - L - T + B), 0.0, 0.0, 1.0); }";
const char* fs_vort = "uniform sampler2D u_vel, u_curl; uniform float u_curlk, u_dt;"
    "void main() { float L = texture2D(u_curl, vL).x, R = texture2D(u_curl, vR).x, T = texture2D(u_curl, vT).x, B = texture2D(u_curl, vB).x, C = texture2D(u_curl, vUv).x;"
    " vec2 f = 0.5 * vec2(abs(T) - abs(B), abs(R) - abs(L)); f /= length(f) + 0.0001; f *= u_curlk * C; f.y = -f.y;"
    " vec2 v = texture2D(u_vel, vUv).xy + f * u_dt; gl_FragColor = vec4(clamp(v, -1000.0, 1000.0), 0.0, 1.0); }";
const char* fs_press = "uniform sampler2D u_press, u_div;"
    "void main() { float L = texture2D(u_press, vL).x, R = texture2D(u_press, vR).x, T = texture2D(u_press, vT).x, B = texture2D(u_press, vB).x;"
    " gl_FragColor = vec4((L + R + B + T - texture2D(u_div, vUv).x) * 0.25, 0.0, 0.0, 1.0); }";
const char* fs_grad = "uniform sampler2D u_press, u_vel;"
    "void main() { float L = texture2D(u_press, vL).x, R = texture2D(u_press, vR).x, T = texture2D(u_press, vT).x, B = texture2D(u_press, vB).x;"
    " vec2 v = texture2D(u_vel, vUv).xy - vec2(R - L, T - B); gl_FragColor = vec4(v, 0.0, 1.0); }";
const char* fs_scale = "uniform sampler2D u_src; uniform float u_k; void main() { gl_FragColor = u_k * texture2D(u_src, vUv); }";
const char* fs_show = "uniform sampler2D u_dye; uniform vec3 u_bg;"
    "void main() { vec3 c = texture2D(u_dye, vUv).rgb; float a = max(c.r, max(c.g, c.b));"
    " gl_FragColor = vec4(u_bg * (1.0 - min(a, 1.0)) + c, 1.0); }";

// particles: plain coloured lines and points
const char* vs_lines = "attribute vec2 p; attribute vec4 c; varying vec4 v; uniform vec2 u_res; uniform float u_pt;"
                       "void main() { v = c; gl_PointSize = u_pt; gl_Position = vec4(p.x / u_res.x * 2.0 - 1.0, 1.0 - p.y / u_res.y * 2.0, 0.0, 1.0); }";
const char* fs_lines = "precision mediump float; varying vec4 v; void main() { gl_FragColor = v; }";

GLuint compile(const char* vs, const std::string& fs) {
    auto sh = [](GLenum k, const char* src) {
        GLuint s = glCreateShader(k);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) { char log[512]; glGetShaderInfoLog(s, sizeof log, nullptr, log); fprintf(stderr, "nlive: shader: %s\n", log); }
        return s;
    };
    GLuint p = glCreateProgram();
    glAttachShader(p, sh(GL_VERTEX_SHADER, vs));
    glAttachShader(p, sh(GL_FRAGMENT_SHADER, fs.c_str()));
    glBindAttribLocation(p, 0, "p");
    glBindAttribLocation(p, 1, "c");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[512]; glGetProgramInfoLog(p, sizeof log, nullptr, log); fprintf(stderr, "nlive: shader link: %s\n", log); }
    return p;
}
}  // namespace scene_gl

// Render-target textures for the fluid: half floats, linear, clamped. Two of each for ping-pong.
struct Target {
    GLuint tex[2] = {}, fbo[2] = {};
    int w = 0, h = 0, cur = 0;
    bool make(int w_, int h_, bool pair) {
        w = w_; h = h_;
        for (int i = 0; i < (pair ? 2 : 1); i++) {
            glGenTextures(1, &tex[i]);
            glBindTexture(GL_TEXTURE_2D, tex[i]);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glGenFramebuffers(1, &fbo[i]);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo[i]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[i], 0);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            if (GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER); st != GL_FRAMEBUFFER_COMPLETE) {  // no float targets on this GPU
                fprintf(stderr, "nlive: fluid: framebuffer 0x%x (%s)\n", st, (const char*)glGetString(GL_VERSION));
                return false;
            }
        }
        return true;
    }
    GLuint read() const { return tex[cur]; }
    GLuint write() const { return fbo[1 - cur]; }
    void swap() { cur = 1 - cur; }
};

struct Splat { float x, y, dx, dy; };  // pixels from the top-left, and how far the cursor moved

struct Particle { double x, y, vx, vy; };

struct Scene {
    int kind = -1;
    GLuint prog = 0;
    std::vector<float> clicks;  // x, y, start time; start < 0 = free
    int next_click = 0;
    double last_trail_t = -1, last_trail_x = 0, last_trail_y = 0;
    std::vector<Particle> parts;
    std::vector<float> verts;   // x, y, r, g, b, a per vertex
    std::mt19937 rng{std::random_device{}()};
    GLuint img = 0;             // rain, petals: the picture, screen-sized, with mipmaps (the blur)
    std::vector<float> trail;   // rain: cursor wipes, x, y, start time
    int next_trail = 0;
    static constexpr int TRAIL = 24;
    // fluid
    GLuint p_splat = 0, p_advect = 0, p_div = 0, p_curl = 0, p_vort = 0, p_press = 0, p_grad = 0, p_scale = 0, p_show = 0;
    Target vel, dye, press, div, curl;
    std::vector<Splat> splats;
    double last_x = -1, last_y = -1, last_input = -100, last_auto = -100, aspect = 1;
    float accent[3] = {1, 1, 1};

    // The picture under rain / petals, cropped to cover the screen; a flat colour when there is none.
    void load_picture(const std::string& path, int w, int h) {
        cairo_surface_t* c = path.empty() ? nullptr : to_cover(load_image(path, w), w, h);
        glGenTextures(1, &img);
        glBindTexture(GL_TEXTURE_2D, img);
        if (c) {
            cairo_surface_flush(c);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, cairo_image_surface_get_stride(c) / 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, cairo_image_surface_get_data(c));
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            cairo_surface_destroy(c);  // the GPU has it now
        } else {
            static const unsigned char grey[4] = {40, 36, 34, 255};
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, grey);
        }
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    bool init_fluid(int w, int h) {
        using namespace scene_gl;
        auto fp = [](const char* body) { return compile(vs_fluid, std::string(fs_fluid_head) + body); };
        p_splat = fp(fs_splat); p_advect = fp(fs_advect); p_div = fp(fs_div); p_curl = fp(fs_curl); p_vort = fp(fs_vort);
        p_press = fp(fs_press); p_grad = fp(fs_grad); p_scale = fp(fs_scale); p_show = fp(fs_show);
        aspect = double(w) / h;
        auto size = [&](int n) { return w > h ? std::pair{int(n * aspect), n} : std::pair{n, int(n / aspect)}; };
        auto [sw, sh] = size(scfg.fluid_sim);
        auto [dw, dh] = size(scfg.fluid_dye);
        GLint screen = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &screen);  // making targets binds them; draw goes back to this one
        bool ok = vel.make(sw, sh, true) && dye.make(dw, dh, true) && press.make(sw, sh, true) && div.make(sw, sh, false) && curl.make(sw, sh, false);
        glBindFramebuffer(GL_FRAMEBUFFER, screen);
        return ok;
    }

    bool init(const std::string& name, int w, int h, const std::string& image = "") {
        for (int i = 0; i < SCENE_COUNT; i++) if (name == scene_prefix + scene_names[i]) kind = i;
        if (kind < 0) return false;
        clicks.assign(scfg.clicks * 3, -1.0f);
        trail.assign(TRAIL * 3, -1.0f);
        if (scene_uses_image(kind)) load_picture(image, w, h);
        if (kind == FLUID) return init_fluid(w, h);
        if (kind == RAIN || kind == PETALS) {
            prog = scene_gl::compile(scene_gl::vs_full, std::string(scene_gl::fs_head) + (kind == RAIN ? scene_gl::fs_rain : scene_gl::fs_petals));
            return prog != 0;
        }
        if (kind == 1) {
            prog = scene_gl::compile(scene_gl::vs_lines, scene_gl::fs_lines);
            std::uniform_real_distribution<double> ux(0, w), uy(0, h), ua(0, 2 * M_PI);
            for (int i = 0; i < scfg.particles; i++) {
                double a = ua(rng);
                parts.push_back({ux(rng), uy(rng), std::cos(a) * scfg.speed, std::sin(a) * scfg.speed});
            }
        } else prog = scene_gl::compile(scene_gl::vs_full, std::string(scene_gl::fs_head) + (kind == 0 ? scene_gl::fs_ripples : scene_gl::fs_aurora));
        return prog != 0;
    }

    // a dye colour near the accent: its hue nudged at random, kept dim so overlapping splats don't blow out
    void fluid_colour(float* c) {
        std::uniform_real_distribution<float> u(0.0f, 1.0f);
        float k = scfg.fluid_bright;
        for (int i = 0; i < 3; i++) c[i] = (accent[i] * 0.6f + u(rng) * 0.4f) * k;
    }

    void click(double x, double y, double t) {
        if (kind == FLUID) {  // a burst: splats pushing outwards all around the click
            for (int i = 0; i < 6; i++) {  // around a ring, each pushing outwards (at one point they would cancel)
                float c = std::cos(i * M_PI / 3), sn = std::sin(i * M_PI / 3);
                splats.push_back({float(x + c * scfg.fluid_ring), float(y + sn * scfg.fluid_ring), c * scfg.fluid_burst, sn * scfg.fluid_burst});
            }
            last_input = t;
            return;
        }
        clicks[next_click * 3] = float(x); clicks[next_click * 3 + 1] = float(y); clicks[next_click * 3 + 2] = float(t);
        next_click = (next_click + 1) % scfg.clicks;
        if (kind == 1)  // burst: push nearby particles away
            for (auto& p : parts) {
                double dx = p.x - x, dy = p.y - y, d = std::hypot(dx, dy) + 1;
                if (d < scfg.mouse_px) { double k = scfg.burst * (1 - d / scfg.mouse_px) / d; p.vx += dx * k; p.vy += dy * k; }
            }
    }

    void moved(double x, double y, double t) {  // ripples: the cursor leaves a light trail
        if (kind == FLUID) {  // the cursor stirs: velocity from its movement
            if (last_x >= 0) splats.push_back({float(x), float(y), float(x - last_x), float(y - last_y)});
            last_x = x; last_y = y; last_input = t;
            return;
        }
        if (kind == RAIN) {  // the cursor wipes the fog
            if (t - last_trail_t > scfg.trail_s / 2 && std::hypot(x - last_trail_x, y - last_trail_y) > scfg.rain_wipe_px / 3) {
                trail[next_trail * 3] = float(x); trail[next_trail * 3 + 1] = float(y); trail[next_trail * 3 + 2] = float(t);
                next_trail = (next_trail + 1) % TRAIL;
                last_trail_t = t; last_trail_x = x; last_trail_y = y;
            }
            return;
        }
        if (kind != 0) return;
        if (t - last_trail_t > scfg.trail_s && std::hypot(x - last_trail_x, y - last_trail_y) > scfg.trail_px) {
            click(x, y, t);
            last_trail_t = t; last_trail_x = x; last_trail_y = y;
        }
    }

    void draw(int w, int h, const SceneInput& in, double dt) {
        if (kind == FLUID) { draw_fluid(w, h, in, dt); return; }
        glViewport(0, 0, w, h);
        glUseProgram(prog);
        glUniform2f(glGetUniformLocation(prog, "u_res"), w, h);
        if (kind == 1) { draw_particles(w, h, in, dt); return; }
        glUniform1f(glGetUniformLocation(prog, "u_time"), float(in.t));
        glUniform2f(glGetUniformLocation(prog, "u_mouse"), float(in.mx), float(in.my));
        glUniform3fv(glGetUniformLocation(prog, "u_accent"), 1, in.accent);
        glUniform3fv(glGetUniformLocation(prog, "u_bg"), 1, in.bg);
        glUniform3fv(glGetUniformLocation(prog, "u_clicks"), scfg.clicks, clicks.data());
        if (img) {
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, img);
            glUniform1i(glGetUniformLocation(prog, "u_img"), 0);
            glUniform1f(glGetUniformLocation(prog, "u_glow"), scfg.glow);
        }
        if (kind == RAIN) {
            glUniform3fv(glGetUniformLocation(prog, "u_trail"), TRAIL, trail.data());
            glUniform1f(glGetUniformLocation(prog, "u_blur"), scfg.rain_blur);
            glUniform1f(glGetUniformLocation(prog, "u_amount"), scfg.rain_amount);
            glUniform1f(glGetUniformLocation(prog, "u_wipe_s"), scfg.rain_wipe_s);
            glUniform1f(glGetUniformLocation(prog, "u_wipe_px"), scfg.rain_wipe_px);
        } else if (kind == PETALS) {
            glUniform1f(glGetUniformLocation(prog, "u_par"), scfg.petal_parallax);
            glUniform1f(glGetUniformLocation(prog, "u_zoom"), scfg.petal_zoom);
            glUniform1f(glGetUniformLocation(prog, "u_dens"), scfg.petal_density);
            glUniform3fv(glGetUniformLocation(prog, "u_petal"), 1, scfg.petal_rgb);
        }
        static const float tri[] = {-1, -1, 3, -1, -1, 3};  // one triangle covering the screen
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
        glEnableVertexAttribArray(0);
        glDisableVertexAttribArray(1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    // One full-target pass of a fluid program into `to` (a framebuffer of size tw×th).
    void pass(GLuint prog_, GLuint to, int tw, int th, const std::vector<std::pair<const char*, GLuint>>& tex,
              const std::function<void(GLuint)>& uniforms = nullptr) {
        glBindFramebuffer(GL_FRAMEBUFFER, to);
        glViewport(0, 0, tw, th);
        glUseProgram(prog_);
        glUniform2f(glGetUniformLocation(prog_, "u_texel"), 1.0f / tw, 1.0f / th);
        for (size_t i = 0; i < tex.size(); i++) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, tex[i].second);
            glUniform1i(glGetUniformLocation(prog_, tex[i].first), i);
        }
        if (uniforms) uniforms(prog_);
        static const float tri[] = {-1, -1, 3, -1, -1, 3};
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
        glEnableVertexAttribArray(0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    void draw_fluid(int w, int h, const SceneInput& in, double dt) {
        GLint screen = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &screen);  // the window, or the poster's FBO
        glDisable(GL_BLEND);
        for (int i = 0; i < 3; i++) accent[i] = in.accent[i];
        float fdt = float(std::min(dt, 1.0 / 60));
        if (in.t - last_input > scfg.fluid_idle_s && in.t - last_auto > scfg.fluid_idle_s) {  // nobody around: a slow drift
            std::uniform_real_distribution<float> u(0.0f, 1.0f);
            float a = u(rng) * 6.2831f;
            splats.push_back({(u(rng) * 0.6f + 0.2f) * w, (u(rng) * 0.6f + 0.2f) * h, std::cos(a) * scfg.fluid_burst, std::sin(a) * scfg.fluid_burst});
            last_auto = in.t;
        }
        for (auto& s : splats) {
            float c[3];
            fluid_colour(c);
            float vx = s.dx / w * float(aspect) * scfg.fluid_force, vy = -s.dy / h * scfg.fluid_force;  // GL's y points up
            auto common = [&](GLuint p) {
                glUniform1f(glGetUniformLocation(p, "u_aspect"), float(aspect));
                glUniform1f(glGetUniformLocation(p, "u_radius"), scfg.fluid_radius);
                glUniform2f(glGetUniformLocation(p, "u_point"), s.x / w, 1 - s.y / h);
            };
            pass(p_splat, vel.write(), vel.w, vel.h, {{"u_target", vel.read()}}, [&](GLuint p) { common(p); glUniform3f(glGetUniformLocation(p, "u_color"), vx, vy, 0); });
            vel.swap();
            pass(p_splat, dye.write(), dye.w, dye.h, {{"u_target", dye.read()}}, [&](GLuint p) { common(p); glUniform3fv(glGetUniformLocation(p, "u_color"), 1, c); });
            dye.swap();
        }
        splats.clear();
        pass(p_curl, curl.fbo[0], curl.w, curl.h, {{"u_vel", vel.read()}});
        pass(p_vort, vel.write(), vel.w, vel.h, {{"u_vel", vel.read()}, {"u_curl", curl.tex[0]}}, [&](GLuint p) {
            glUniform1f(glGetUniformLocation(p, "u_curlk"), scfg.fluid_curl);
            glUniform1f(glGetUniformLocation(p, "u_dt"), fdt);
        });
        vel.swap();
        pass(p_div, div.fbo[0], div.w, div.h, {{"u_vel", vel.read()}});
        pass(p_scale, press.write(), press.w, press.h, {{"u_src", press.read()}}, [](GLuint p) { glUniform1f(glGetUniformLocation(p, "u_k"), 0.8f); });
        press.swap();
        for (int i = 0; i < scfg.fluid_iters; i++) {
            pass(p_press, press.write(), press.w, press.h, {{"u_press", press.read()}, {"u_div", div.tex[0]}});
            press.swap();
        }
        pass(p_grad, vel.write(), vel.w, vel.h, {{"u_press", press.read()}, {"u_vel", vel.read()}});
        vel.swap();
        auto adv = [&](Target& t, float fade) {
            pass(p_advect, t.write(), t.w, t.h, {{"u_vel", vel.read()}, {"u_src", t.read()}}, [&](GLuint p) {
                glUniform2f(glGetUniformLocation(p, "u_simtexel"), 1.0f / vel.w, 1.0f / vel.h);
                glUniform1f(glGetUniformLocation(p, "u_dt"), fdt);
                glUniform1f(glGetUniformLocation(p, "u_fade"), fade);
            });
            t.swap();
        };
        adv(vel, scfg.fluid_vel_fade);
        adv(dye, scfg.fluid_dye_fade);
        pass(p_show, screen, w, h, {{"u_dye", dye.read()}}, [&](GLuint p) { glUniform3fv(glGetUniformLocation(p, "u_bg"), 1, in.bg); });
    }

    void draw_particles(int w, int h, const SceneInput& in, double dt) {
        for (auto& p : parts) {
            double sp = std::hypot(p.vx, p.vy);
            if (sp > scfg.speed) { double k = std::max(scfg.speed / sp, 1 - 2.5 * dt); p.vx *= k; p.vy *= k; }  // bursts calm down
            p.x += p.vx * dt; p.y += p.vy * dt;
            if (p.x < 0 || p.x > w) { p.vx = -p.vx; p.x = std::clamp(p.x, 0.0, double(w)); }
            if (p.y < 0 || p.y > h) { p.vy = -p.vy; p.y = std::clamp(p.y, 0.0, double(h)); }
        }
        verts.clear();
        auto vert = [&](double x, double y, float a) { verts.insert(verts.end(), {float(x), float(y), in.accent[0], in.accent[1], in.accent[2], a}); };
        for (size_t i = 0; i < parts.size(); i++) {
            for (size_t j = i + 1; j < parts.size(); j++) {
                double d = std::hypot(parts[i].x - parts[j].x, parts[i].y - parts[j].y);
                if (d < scfg.link_px) { float a = float(0.5 * (1 - d / scfg.link_px)); vert(parts[i].x, parts[i].y, a); vert(parts[j].x, parts[j].y, a); }
            }
            double dm = std::hypot(parts[i].x - in.mx, parts[i].y - in.my);
            if (dm < scfg.mouse_px) { float a = float(0.8 * (1 - dm / scfg.mouse_px)); vert(parts[i].x, parts[i].y, a); vert(in.mx, in.my, a); }
        }
        size_t lines = verts.size() / 6;
        for (auto& p : parts) vert(p.x, p.y, 0.9f);
        glClearColor(in.bg[0], in.bg[1], in.bg[2], 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glUniform1f(glGetUniformLocation(prog, "u_pt"), float(scfg.point_px));
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), verts.data());
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float), verts.data() + 2);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glDrawArrays(GL_LINES, 0, GLsizei(lines));
        glDrawArrays(GL_POINTS, GLsizei(lines), GLsizei(parts.size()));
    }
};
#endif
