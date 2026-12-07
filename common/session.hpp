// Things the system resets at boot but you expect kept (Bluetooth on/off, power profile, Do Not Disturb):
// a small "key = value" file the programs write when you change them and read back when they start.
#pragma once
#include "xdg.hpp"
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

inline std::string session_path() { return state_home() + "/niri-dots/session"; }

// nbar keeps nidle's lock / screen-off paused (Stay awake, game mode) while this file exists, so a restarted nidle
// stays paused too. In $XDG_RUNTIME_DIR: a reboot never starts with the idle lock off.
inline std::string idle_pause_path() { return runtime_dir() + "/nidle-paused"; }

inline std::map<std::string, std::string> session_read() {
    std::map<std::string, std::string> m;
    std::ifstream f(session_path());
    for (std::string line; std::getline(f, line);)
        if (size_t eq = line.find(" = "); eq != std::string::npos) m[line.substr(0, eq)] = line.substr(eq + 3);
    return m;
}

inline std::string session_get(const std::string& k, const std::string& def = "") {
    auto m = session_read();
    auto it = m.find(k);
    return it == m.end() ? def : it->second;
}

// shortcut: read-modify-write without a lock; nbar and nnotify write different keys, rarely at the same moment.
inline void session_set(const std::string& k, const std::string& v) {
    auto m = session_read();
    if (m.count(k) && m[k] == v) return;
    m[k] = v;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(session_path()).parent_path(), ec);
    std::string tmp = session_path() + ".tmp";
    {
        std::ofstream o(tmp);
        for (auto& [key, val] : m) o << key << " = " << val << "\n";
    }
    std::filesystem::rename(tmp, session_path(), ec);
}
