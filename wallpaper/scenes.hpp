// Interactive wallpapers ("scenes"), drawn by nlive with OpenGL ES on the iGPU. nwall lists them in the picker's
// Interactive tab; a scene is chosen as the pseudo-path "scene:<name>". The names are all nwall needs; the drawing is
// compiled only into nlive (SCENES_GL).
// None are installed right now. A new one adds its name to scene_names (and a title to nwall's txt.scene_titles),
// then its shaders and drawing to Scene. The six earlier scenes (ripples … petals) are in git history.
#pragma once
#include <string>
#include <vector>

inline const std::string scene_prefix = "scene:";
inline const std::vector<std::string> scene_names = {};  // picker order; titles in nwall's txt
inline bool scene_uses_image(int) { return false; }      // drawn over a picture (theme scene.image)
inline int scene_kind(const std::string& p) {
    for (size_t i = 0; i < scene_names.size(); i++) if (p == scene_prefix + scene_names[i]) return int(i);
    return -1;
}
inline bool is_scene(const std::string& p) { return p.rfind(scene_prefix, 0) == 0; }

#ifdef SCENES_GL
#include <GLES3/gl3.h>  // the context is ES 3 when the GPU has it; shaders stay GLSL ES 1.00
#include <cstdio>

struct SceneConfig {
    int fps = 60;  // frames per second while animating
} scfg;

struct SceneInput {
    double t = 0;                        // seconds since start
    double mx = -1e4, my = -1e4;         // cursor in px, top-left origin; far away = not on the desktop
    float accent[3], bg[3];
};

namespace scene_gl {
const char* vs_full = "attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }";  // a full-screen quad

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

// One scene: set up once, then drawn every frame and told about the cursor.
struct Scene {
    int kind = -1;

    bool init(const std::string& name, int, int, const std::string& = "") {  // name, size in px, picture under it
        kind = scene_kind(name);
        return kind >= 0;
    }
    void draw(int, int, const SceneInput&, double) {}  // w, h, input, seconds since the last frame
    void moved(double, double, double) {}              // cursor x, y, time
    void click(double, double, double) {}
};
#endif
