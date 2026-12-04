// XDG base and user directories with the spec's fallbacks. Every niri-dots path is built from these,
// so nothing depends on a particular user name or home layout.
#pragma once
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

inline std::string home_dir() {
    if (const char* h = getenv("HOME"); h && *h) return h;
    const passwd* pw = getpwuid(getuid());
    return pw && pw->pw_dir ? pw->pw_dir : "/";
}

inline std::string xdg_dir(const char* var, const char* fallback) {
    const char* v = getenv(var);
    return v && *v == '/' ? v : home_dir() + "/" + fallback;  // the spec ignores relative values
}
inline std::string data_home() { return xdg_dir("XDG_DATA_HOME", ".local/share"); }
inline std::string state_home() { return xdg_dir("XDG_STATE_HOME", ".local/state"); }
inline std::string cache_home() { return xdg_dir("XDG_CACHE_HOME", ".cache"); }
inline std::string config_home() { return xdg_dir("XDG_CONFIG_HOME", ".config"); }
// Never /tmp: sockets, locks and job files must not sit where other users can read or pre-create them.
inline std::string runtime_dir() {
    if (const char* v = getenv("XDG_RUNTIME_DIR"); v && *v == '/') return v;
    std::string d = "/run/user/" + std::to_string(getuid());
    struct stat st;
    if (stat(d.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid() && !(st.st_mode & 077)) return d;
    fprintf(stderr, "XDG_RUNTIME_DIR is not set and %s is missing\n", d.c_str());
    exit(1);
}

inline std::vector<std::string> data_dirs() {  // $XDG_DATA_DIRS, system data (icons, applications)
    const char* v = getenv("XDG_DATA_DIRS");
    std::stringstream ss(v && *v ? v : "/usr/local/share:/usr/share");
    std::vector<std::string> out;
    for (std::string d; std::getline(ss, d, ':');) if (!d.empty()) out.push_back(d);
    return out;
}

// A user folder from user-dirs.dirs (xdg-user-dirs), e.g. user_dir("PICTURES", "Pictures"), so localized names work.
inline std::string user_dir(const std::string& key, const char* fallback) {
    std::ifstream f(config_home() + "/user-dirs.dirs");
    std::string want = "XDG_" + key + "_DIR=";
    for (std::string line; std::getline(f, line);) {
        if (line.rfind(want, 0) != 0) continue;
        std::string v = line.substr(want.size());
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        if (v.rfind("$HOME", 0) == 0) v = home_dir() + v.substr(5);
        while (v.size() > 1 && v.back() == '/') v.pop_back();
        if (!v.empty() && v[0] == '/' && v != home_dir()) return v;  // set to $HOME = disabled (xdg-user-dirs)
    }
    return home_dir() + "/" + fallback;
}
