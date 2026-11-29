// Digital wellbeing (screen time) data: one file per day under $XDG_STATE_HOME/niri-dots/screentime, lines
// "<ms> <app>". nbar writes them; nbar's popup and nsettings read them.
#pragma once
#include "xdg.hpp"
#include <algorithm>
#include <ctime>
#include <fstream>
#include <map>
#include <string>
#include <vector>

inline std::string wb_dir() { return state_home() + "/niri-dots/screentime"; }

inline tm wb_tm(int days_ago) {  // local noon `days_ago` days back (mktime handles month ends and DST)
    time_t t = time(nullptr);
    tm l;
    localtime_r(&t, &l);
    l.tm_mday -= days_ago;
    l.tm_hour = 12;
    l.tm_isdst = -1;
    mktime(&l);
    return l;
}

inline std::string wb_date(int days_ago, const char* fmt = "%F") {
    tm l = wb_tm(days_ago);
    char b[32];
    strftime(b, sizeof b, fmt, &l);
    return b;
}

inline std::map<std::string, int64_t> wb_load(const std::string& day) {
    std::map<std::string, int64_t> m;
    std::ifstream f(wb_dir() + "/" + day);
    int64_t ms;
    std::string app;
    while (f >> ms && std::getline(f >> std::ws, app)) m[app] += ms;
    return m;
}

inline int64_t wb_total(const std::map<std::string, int64_t>& m) {
    int64_t t = 0;
    for (auto& [a, ms] : m) t += ms;
    return t;
}

inline std::vector<std::pair<std::string, int64_t>> wb_top(const std::map<std::string, int64_t>& m, size_t n) {
    std::vector<std::pair<std::string, int64_t>> v(m.begin(), m.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
    if (v.size() > n) v.resize(n);
    return v;
}

// A stretch of days added up: total, average per day, the apps across them.
struct WbWeek { int64_t total = 0, avg = 0; std::map<std::string, int64_t> apps; };
inline WbWeek wb_week(const std::vector<std::map<std::string, int64_t>>& days) {
    WbWeek w;
    for (auto& d : days) for (auto& [a, ms] : d) { w.apps[a] += ms; w.total += ms; }
    w.avg = days.empty() ? 0 : w.total / int64_t(days.size());
    return w;
}

inline std::string wb_dur(int64_t ms, const std::string& hm_fmt, const std::string& m_fmt) {  // "2h 05m" / "45m"
    int m = int(ms / 60000);
    char b[32];
    if (m >= 60) snprintf(b, sizeof b, hm_fmt.c_str(), m / 60, m % 60);
    else snprintf(b, sizeof b, m_fmt.c_str(), m);
    return b;
}
