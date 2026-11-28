// Keyboard backlight: the first LED whose name contains kbd_backlight (auto-detected). Brightness is set through
// logind's SetBrightness("leds", ...), which needs no root; effects / colours come from asusd's Aura when it runs.
#pragma once
#include <filesystem>
#include <fstream>
#include <string>

inline std::string find_kbd_led() {  // directory under /sys/class/leds, empty = none
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator("/sys/class/leds", ec))
        if (e.path().filename().string().find("kbd_backlight") != std::string::npos) return e.path();
    return "";
}

inline int kbd_read(const std::string& dir, const char* file) {  // brightness / max_brightness, -1 = unreadable
    std::ifstream f(dir + "/" + file);
    int v = -1;
    f >> v;
    return v;
}
