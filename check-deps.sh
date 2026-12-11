#!/bin/sh
# make check: what niri-dots still needs on this machine. Libraries are pkg-config modules and the rest are command
# names, the same on every distro (package names differ: README > Install lists Arch, Debian and Fedora ones).
miss=0
need() {  # need lib|cmd NAME WHAT [optional]
    kind=$1 name=$2 what=$3 opt=$4
    if [ "$kind" = lib ]; then pkg-config --exists "$name" 2>/dev/null && return; else command -v "$name" >/dev/null 2>&1 && return; fi
    if [ -n "$opt" ]; then printf '  optional  %-20s %s\n' "$name" "$what"; else printf '  MISSING   %-20s %s\n' "$name" "$what"; miss=$((miss + 1)); fi
}

echo "Build:"
command -v c++ >/dev/null 2>&1 || command -v g++ >/dev/null 2>&1 || { printf '  MISSING   %-20s %s\n' "c++" "a C++20 compiler"; miss=$((miss + 1)); }
need cmd make "the build"
need cmd pkg-config "finding the libraries below"
need cmd wayland-scanner "Wayland protocol headers"
need lib wayland-client "every program"
need lib wayland-protocols "crisp scaling, the lock screen"
need lib cairo "drawing"
need lib pangocairo "text"
need lib xkbcommon "keyboard input"
need lib libturbojpeg "JPEG wallpapers and album art"
need lib librsvg-2.0 "SVG app icons"
need lib libpulse "volume"
need lib sdbus-c++ "D-Bus (2.0 or newer)"
if pkg-config --exists sdbus-c++ 2>/dev/null && ! pkg-config --atleast-version=2.0 sdbus-c++; then
    printf '  TOO OLD   %-20s %s\n' "sdbus-c++ $(pkg-config --modversion sdbus-c++)" "needs 2.0 or newer"; miss=$((miss + 1))
fi
need lib nlohmann_json "niri IPC and settings"
need lib libcurl "album art"
need lib pam "lock screen passwords"
need lib gio-2.0 "settings: GTK light / dark"
need lib tesseract "copy text from the screen"
need lib lept "copy text from the screen"
need lib wayland-egl "live wallpapers"
need lib egl "live wallpapers"
need lib glesv2 "live wallpapers"
need lib libonnxruntime "subject-first wallpaper transition (ndepth)" optional

echo "Run:"
need cmd niri "the compositor"
if command -v niri >/dev/null 2>&1 && ! niri validate -c "$(dirname "$0")/niri/config.kdl" >/dev/null 2>&1; then
    printf '  TOO OLD   %-20s %s\n' "niri $(niri --version | cut -d' ' -f2)" "rejects niri/config.kdl (tested on niri 26.04)"; miss=$((miss + 1))
fi
fc-list : family 2>/dev/null | grep -qi "JetBrainsMono Nerd Font" || { printf '  MISSING   %-20s %s\n' "JetBrainsMono Nerd" "the font (icons included)"; miss=$((miss + 1)); }
need cmd wpctl "volume keys (WirePlumber)"
need cmd playerctl "media keys"
need cmd playerctld "the bar's music item"
need cmd brightnessctl "brightness keys"
need cmd nmcli "Wi-Fi (NetworkManager)"
need cmd nm-applet "passwords for new Wi-Fi networks"
need cmd bluetoothctl "Bluetooth (BlueZ)"
need cmd powerprofilesctl "power profiles"
need cmd wf-recorder "screen recording"
need cmd rsync "file transfer"
need cmd xdg-open "opening folders from Settings"
need cmd magick "compress: photos"
need cmd optipng "compress: PNGs"
need cmd pngquant "compress: PNGs"
need cmd ffmpeg "compress: videos"
need cmd zip "compress: folders"
need cmd kitty "the terminal key (or change it in niri/config.kdl)"
{ ldconfig -p 2>/dev/null | grep -q libmpv.so.2; } || printf '  optional  %-20s %s\n' "libmpv (mpv)" "live wallpapers"
need cmd nm-connection-editor "the Wi-Fi settings button" optional
need cmd blueman-manager "the Bluetooth settings button" optional

if [ "$miss" -eq 0 ]; then echo "Everything needed is here."; else echo "$miss missing."; exit 1; fi
