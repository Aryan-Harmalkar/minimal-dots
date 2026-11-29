// Interactive wallpapers ("scenes"), drawn by nlive with OpenGL ES 2 on the iGPU. nwall lists them in the picker's
// Interactive tab; a scene is chosen as the pseudo-path "scene:<name>". The names are all nwall needs; the drawing is
// compiled only into nlive (SCENES_GL).
#pragma once
#include <string>

inline const std::string scene_prefix = "scene:";
inline const char* scene_names[] = {"ripples", "particles", "aurora"};  // picker order; titles live in nwall's txt
constexpr int SCENE_COUNT = 3;
inline bool is_scene(const std::string& p) { return p.rfind(scene_prefix, 0) == 0; }

#ifdef SCENES_GL
#include <GLES2/gl2.h>
#include <cmath>
#include <random>
#include <vector>

struct SceneConfig {
    int fps[SCENE_COUNT] = {60, 60, 30};  // frames per second while animating; aurora drifts slowly and costs the most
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
    return p;
}
}  // namespace scene_gl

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

    bool init(const std::string& name, int w, int h) {
        for (int i = 0; i < SCENE_COUNT; i++) if (name == scene_prefix + scene_names[i]) kind = i;
        if (kind < 0) return false;
        clicks.assign(scfg.clicks * 3, -1.0f);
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

    void click(double x, double y, double t) {
        clicks[next_click * 3] = float(x); clicks[next_click * 3 + 1] = float(y); clicks[next_click * 3 + 2] = float(t);
        next_click = (next_click + 1) % scfg.clicks;
        if (kind == 1)  // burst: push nearby particles away
            for (auto& p : parts) {
                double dx = p.x - x, dy = p.y - y, d = std::hypot(dx, dy) + 1;
                if (d < scfg.mouse_px) { double k = scfg.burst * (1 - d / scfg.mouse_px) / d; p.vx += dx * k; p.vy += dy * k; }
            }
    }

    void moved(double x, double y, double t) {  // ripples: the cursor leaves a light trail
        if (kind != 0) return;
        if (t - last_trail_t > scfg.trail_s && std::hypot(x - last_trail_x, y - last_trail_y) > scfg.trail_px) {
            click(x, y, t);
            last_trail_t = t; last_trail_x = x; last_trail_y = y;
        }
    }

    void draw(int w, int h, const SceneInput& in, double dt) {
        glViewport(0, 0, w, h);
        glUseProgram(prog);
        glUniform2f(glGetUniformLocation(prog, "u_res"), w, h);
        if (kind == 1) { draw_particles(w, h, in, dt); return; }
        glUniform1f(glGetUniformLocation(prog, "u_time"), float(in.t));
        glUniform2f(glGetUniformLocation(prog, "u_mouse"), float(in.mx), float(in.my));
        glUniform3fv(glGetUniformLocation(prog, "u_accent"), 1, in.accent);
        glUniform3fv(glGetUniformLocation(prog, "u_bg"), 1, in.bg);
        glUniform3fv(glGetUniformLocation(prog, "u_clicks"), scfg.clicks, clicks.data());
        static const float tri[] = {-1, -1, 3, -1, -1, 3};  // one triangle covering the screen
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
        glEnableVertexAttribArray(0);
        glDisableVertexAttribArray(1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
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
