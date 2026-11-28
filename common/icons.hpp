// Freedesktop icon-theme lookup and rendering (SVG via librsvg, PNG/JPEG via image.hpp).
// Link librsvg-2.0 and libturbojpeg.
#pragma once
#include <librsvg/rsvg.h>
#include "image.hpp"
#include "xdg.hpp"
#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <vector>
#include <unistd.h>

struct IconTheme {
    std::string name;  // theme name; hicolor and the pixmaps dirs are always searched after it
    int size;          // wanted pixel size, picks the closest fixed-size directory

    IconTheme(std::string theme, int px) : name(std::move(theme)), size(px) {}

    std::string find(const std::string& icon) {
        if (icon.empty()) return {};
        if (icon[0] == '/') return access(icon.c_str(), R_OK) == 0 ? icon : "";
        if (dirs.empty()) {
            std::set<std::string> done;
            add(name, done);
            add("hicolor", done);
            for (auto& d : data_dirs()) dirs.push_back({d + "/pixmaps", false, 0});
        }
        for (auto& d : dirs)
            for (auto ext : {".svg", ".png"}) {
                std::string p = d.path + "/" + icon + ext;
                if (access(p.c_str(), R_OK) == 0) return p;
            }
        return {};
    }

private:
    struct Dir { std::string path; bool scalable; int size; };
    std::vector<Dir> dirs;

    static std::vector<std::string> split(const std::string& s, char sep) {
        std::vector<std::string> v;
        std::stringstream ss(s);
        for (std::string x; std::getline(ss, x, sep);) if (!x.empty()) v.push_back(x);
        return v;
    }

    void add(const std::string& theme, std::set<std::string>& done) {
        if (!done.insert(theme).second) return;
        std::vector<std::string> bases = {data_home() + "/icons", home_dir() + "/.icons"};  // icon-theme spec order
        for (auto& d : data_dirs()) bases.push_back(d + "/icons");
        std::vector<std::string> inherits;
        for (auto& base : bases) {
            std::filesystem::path root = std::filesystem::path(base) / theme;
            std::ifstream f(root / "index.theme");
            if (!f) continue;
            std::map<std::string, std::map<std::string, std::string>> ini;
            std::string section, line;
            while (std::getline(f, line)) {
                if (!line.empty() && line[0] == '[') { section = line.substr(1, line.find(']') - 1); continue; }
                size_t eq = line.find('=');
                if (eq != std::string::npos) ini[section][line.substr(0, eq)] = line.substr(eq + 1);
            }
            std::vector<Dir> mine;
            for (auto& d : split(ini["Icon Theme"]["Directories"], ',')) {
                auto& s = ini[d];
                if (s.count("Context") && s["Context"] != "Applications" && s["Context"] != "Apps") continue;
                mine.push_back({(root / d).string(), s["Type"] == "Scalable", atoi(s["Size"].c_str())});
            }
            int want = size;  // scalable first, then the closest fixed size
            std::stable_sort(mine.begin(), mine.end(), [want](auto& a, auto& b) {
                if (a.scalable != b.scalable) return a.scalable;
                return std::abs(a.size - want) < std::abs(b.size - want);
            });
            dirs.insert(dirs.end(), mine.begin(), mine.end());
            inherits = split(ini["Icon Theme"]["Inherits"], ',');
            break;
        }
        for (auto& i : inherits) add(i, done);
    }
};

// The icon theme the user picked for GTK apps (settings.ini), so launcher and notifications match them.
inline std::string default_icon_theme() {
    for (auto f : {"/gtk-4.0/settings.ini", "/gtk-3.0/settings.ini"}) {
        std::ifstream in(config_home() + f);
        for (std::string line; std::getline(in, line);) {
            line.erase(std::remove(line.begin(), line.end(), ' '), line.end());
            if (line.rfind("gtk-icon-theme-name=", 0) == 0 && line.size() > 20) return line.substr(20);
        }
    }
    return "hicolor";
}

// Render an image file (svg/png/jpeg) into a size×size surface; nullptr if unreadable.
inline cairo_surface_t* render_icon(const std::string& path, int size) {
    if (path.ends_with(".svg")) {
        RsvgHandle* h = rsvg_handle_new_from_file(path.c_str(), nullptr);
        if (!h) return nullptr;
        cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
        cairo_t* cr = cairo_create(out);
        RsvgRectangle vp{0, 0, double(size), double(size)};
        bool ok = rsvg_handle_render_document(h, cr, &vp, nullptr);
        cairo_destroy(cr);
        g_object_unref(h);
        if (!ok) { cairo_surface_destroy(out); return nullptr; }
        return out;
    }
    return to_square(load_image(path), size, false);
}
