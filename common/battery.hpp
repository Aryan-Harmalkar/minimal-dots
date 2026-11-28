// Battery facts from /sys/class/power_supply (auto-detected), its health history and the charge limit.
// The limit goes through asusd when it runs (no root needed), else the kernel file if it is writable.
#pragma once
#include "xdg.hpp"
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

struct BatteryInfo {
    bool present = false, ac = false;
    int percent = -1, limit = -1;   // limit: charge stops here, -1 = not supported
    int health = -1, cycles = -1;   // health: full charge now / design, in permille
    double full_ah = 0, design_ah = 0;
    std::string status, model, dir;
};

inline std::string bat_read(const std::string& p) {
    std::ifstream f(p);
    std::string s;
    std::getline(f, s);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n')) s.pop_back();
    return s;
}

inline std::string power_supply_dir() { return "/sys/class/power_supply"; }

// First system battery (device batteries like mice report scope=Device and are skipped).
inline std::string find_battery() {
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(power_supply_dir(), ec))
        if (bat_read(e.path() / "type") == "Battery" && bat_read(e.path() / "scope") != "Device") return e.path();
    return "";
}

inline bool ac_online() {  // any mains / USB-C supply delivering power
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(power_supply_dir(), ec)) {
        std::string t = bat_read(e.path() / "type");
        if ((t == "Mains" || t == "USB") && bat_read(e.path() / "online") == "1") return true;
    }
    return false;
}

inline BatteryInfo read_battery() {
    BatteryInfo b;
    b.dir = find_battery();
    b.ac = ac_online();
    if (b.dir.empty()) return b;
    b.present = true;
    auto num = [&](const char* f) { std::string s = bat_read(b.dir + "/" + f); return s.empty() ? -1.0 : atof(s.c_str()); };
    b.percent = int(num("capacity"));
    b.status = bat_read(b.dir + "/status");
    b.model = bat_read(b.dir + "/model_name");
    b.cycles = int(num("cycle_count"));
    std::string l = bat_read(b.dir + "/charge_control_end_threshold");
    b.limit = l.empty() ? -1 : atoi(l.c_str());
    double full = num("charge_full"), design = num("charge_full_design");  // µAh; some batteries report energy (µWh)
    if (full < 0) { full = num("energy_full"); design = num("energy_full_design"); }
    if (full > 0 && design > 0) {
        b.health = int(full * 1000 / design + 0.5);
        b.full_ah = full / 1e6;
        b.design_ah = design / 1e6;
    }
    return b;
}

// Health history: one line per day, "YYYY-MM-DD <health permille> <cycles>"; nbar adds today's once.
inline std::string health_log() { return state_home() + "/niri-dots/battery-health"; }

struct HealthPoint { std::string day; int health, cycles; };

inline std::vector<HealthPoint> read_health_log() {
    std::vector<HealthPoint> v;
    std::ifstream f(health_log());
    HealthPoint p;
    while (f >> p.day >> p.health >> p.cycles) v.push_back(p);
    return v;
}

inline bool log_health_today(const BatteryInfo& b) {  // true if a line was added
    if (b.health < 0) return false;
    char d[16];
    time_t t = time(nullptr);
    strftime(d, sizeof d, "%F", localtime(&t));
    auto v = read_health_log();
    if (!v.empty() && v.back().day == d) return false;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(health_log()).parent_path(), ec);
    std::ofstream(health_log(), std::ios::app) << d << " " << b.health << " " << b.cycles << "\n";
    return true;
}
