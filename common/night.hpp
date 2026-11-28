// Night light schedule, shared by nnight (applies it), nbar (shows it) and nsettings (shows sunset / sunrise).
#pragma once
#include "theme.hpp"
#include <ctime>

inline constexpr double night_ramp_s = 30 * 60;  // fade in after the evening start, out before the morning end

struct SunTimes { time_t rise = 0, set = 0; int polar = 0; };  // polar: 1 = the sun never sets that day, -1 = never rises

// Sunrise and sunset of the day around `local_noon` at lat / lon degrees (north and east positive).
// NOAA's simplified sunrise equation: a couple of minutes off at most outside the polar circles.
inline SunTimes sun_times(double lat, double lon, time_t local_noon) {
    const double rad = M_PI / 180;
    double days = local_noon / 86400.0 + 2440587.5 - 2451545.0;  // since J2000
    double js = std::round(days + lon / 360) - lon / 360;          // mean solar noon
    double m = std::fmod(357.5291 + 0.98560028 * js, 360) * rad;
    double c = 1.9148 * sin(m) + 0.02 * sin(2 * m) + 0.0003 * sin(3 * m);
    double l = std::fmod(m / rad + c + 180 + 102.9372, 360) * rad;
    double transit = js + 0.0053 * sin(m) - 0.0069 * sin(2 * l);
    double decl = asin(sin(l) * sin(23.4397 * rad));
    double cos_w = (sin(-0.833 * rad) - sin(lat * rad) * sin(decl)) / (cos(lat * rad) * cos(decl));
    SunTimes s;
    if (cos_w < -1 || cos_w > 1) { s.polar = cos_w < -1 ? 1 : -1; return s; }
    double w = acos(cos_w) / (2 * M_PI);  // half the day length, in days
    auto unix = [](double j2000) { return time_t(std::llround((j2000 + 2451545.0 - 2440587.5) * 86400)); };
    s.rise = unix(transit - w);
    s.set = unix(transit + w);
    return s;
}

// ISO 6709 coordinates as in tzdata: ±DDMM±DDDMM or ±DDMMSS±DDDMMSS.
inline bool parse_iso6709(const std::string& c, double& lat, double& lon) {
    size_t split = c.find_first_of("+-", 1);
    if (c.empty() || split == std::string::npos) return false;
    auto deg = [](const std::string& s, size_t dlen) {
        double v = atof(s.substr(1, dlen).c_str()) + atof(s.substr(1 + dlen, 2).c_str()) / 60;
        if (s.size() > 3 + dlen) v += atof(s.substr(3 + dlen, 2).c_str()) / 3600;
        return s[0] == '-' ? -v : v;
    };
    lat = deg(c.substr(0, split), 2);
    lon = deg(c.substr(split), 3);
    return true;
}

// The timezone's reference city from tzdata's zone1970.tab.
inline bool tz_location(double& lat, double& lon) {
    std::string zone;
    if (const char* tz = getenv("TZ"); tz && *tz) zone = tz[0] == ':' ? tz + 1 : tz;
    else { std::error_code ec; zone = std::filesystem::read_symlink("/etc/localtime", ec).string(); }
    if (size_t z = zone.find("zoneinfo/"); z != std::string::npos) zone = zone.substr(z + 9);
    const char* dir = getenv("TZDIR");
    std::ifstream f(std::string(dir && *dir ? dir : "/usr/share/zoneinfo") + "/zone1970.tab");
    for (std::string line; std::getline(f, line);) {
        std::istringstream s(line);
        std::string codes, coord, name;
        if (line[0] != '#' && s >> codes >> coord >> name && name == zone) return parse_iso6709(coord, lat, lon);
    }
    return false;
}

// Where the sunset schedule looks: night.latitude / night.longitude, else the timezone's city.
// shortcut: one timezone over a wide country gives sunsets up to an hour off; the keys fix that.
inline bool night_location(double& lat, double& lon) {
    if (!std::isnan(theme.night_lat) && !std::isnan(theme.night_lon)) { lat = theme.night_lat; lon = theme.night_lon; return true; }
    static double tz_lat, tz_lon;
    static bool ok = tz_location(tz_lat, tz_lon);
    lat = tz_lat;
    lon = tz_lon;
    return ok;
}

// Local midnight `days` from today's date, plus `min` minutes (mktime keeps it right across DST changes).
inline time_t local_at(time_t now, int days, int min) {
    tm t;
    localtime_r(&now, &t);
    t.tm_mday += days;
    t.tm_hour = 0;
    t.tm_min = min;
    t.tm_sec = 0;
    t.tm_isdst = -1;
    return mktime(&t);
}

// 0 = day, 1 = full night light, in between while fading.
inline double night_strength(time_t now, double ramp_s) {
    if (!theme.night_enabled) return 0;
    if (theme.night_schedule == "always") return 1;
    double best = 0;
    for (int d = -1; d <= 0; d++) {  // the night that began yesterday, or today
        time_t start, end;
        if (theme.night_schedule == "hours") {
            if (theme.night_from == theme.night_to) return 0;
            start = local_at(now, d, theme.night_from);
            end = local_at(now, d + (theme.night_to < theme.night_from), theme.night_to);
        } else {
            double lat, lon;
            if (!night_location(lat, lon)) return 0;
            SunTimes a = sun_times(lat, lon, local_at(now, d, 12 * 60)), b = sun_times(lat, lon, local_at(now, d + 1, 12 * 60));
            if (a.polar || b.polar) {  // shortcut: no fade around polar day / night, today's state decides
                SunTimes today = sun_times(lat, lon, local_at(now, 0, 12 * 60));
                return today.polar < 0 ? 1 : today.polar > 0 ? 0 : best;
            }
            start = a.set;
            end = b.rise;
        }
        if (now >= start && now < end) best = std::max(best, std::min({1.0, (now - start) / ramp_s, (end - now) / ramp_s}));
    }
    return best;
}
