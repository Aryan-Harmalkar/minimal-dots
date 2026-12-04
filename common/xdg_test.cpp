// Tests for xdg.hpp: make -C common test
#include "xdg.hpp"
#include <cassert>
#include <cstdio>
#include <filesystem>
int main() {
    std::string d = std::string(getenv("XDG_RUNTIME_DIR")) + "/xdgtest";
    std::filesystem::create_directories(d + "/cfg");
    setenv("HOME", "/h", 1);
    setenv("XDG_CONFIG_HOME", (d + "/cfg").c_str(), 1);
    { std::ofstream f(d + "/cfg/user-dirs.dirs"); f << "XDG_PICTURES_DIR=\"$HOME/\"\nXDG_VIDEOS_DIR=\"$HOME/Vids/\"\nXDG_MUSIC_DIR=\"/abs/music\"\n"; }
    assert(user_dir("PICTURES", "Pictures") == "/h/Pictures");  // $HOME = disabled
    assert(user_dir("VIDEOS", "Videos") == "/h/Vids");          // trailing slash trimmed
    assert(user_dir("MUSIC", "Music") == "/abs/music");
    assert(user_dir("DOWNLOAD", "Downloads") == "/h/Downloads");  // missing key
    setenv("XDG_STATE_HOME", "relative/path", 1);
    assert(state_home() == "/h/.local/state");  // relative values ignored per spec
    unsetenv("XDG_DATA_DIRS");
    assert(data_dirs().size() == 2 && data_dirs()[1] == "/usr/share");
    unsetenv("HOME");
    assert(home_dir() == getpwuid(getuid())->pw_dir);  // never /tmp
    setenv("XDG_RUNTIME_DIR", "relative", 1);
    if (std::filesystem::is_directory("/run/user/" + std::to_string(getuid())))
        assert(runtime_dir() == "/run/user/" + std::to_string(getuid()));
    std::filesystem::remove_all(d);
    puts("xdg selftest ok");
}
