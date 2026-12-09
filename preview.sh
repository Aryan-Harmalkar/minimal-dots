#!/bin/sh
# make preview: every program's --preview, offscreen, at the lowest priority, for several font / size cases.
# Each case gets a temporary config dir with a copy of your theme.conf changed for it; the real one is never written.
# PNGs land in $XDG_RUNTIME_DIR/niri-dots-preview/<case>/<program>/.
# Usage: ./preview.sh [program ...]   (default: every program with a --preview)
set -eu
cd "$(dirname "$0")"
out=${XDG_RUNTIME_DIR:?}/niri-dots-preview
conf=${XDG_CONFIG_HOME:-$HOME/.config}
programs=${*:-settings/nsettings bar/nbar launcher/nlaunch clipboard/nclip keys/nkeys power/npower notify/nnotify lock/nlock screenshot/nshot wallpaper/nwall copy/ncopy}

# name|font.scale|scale|font|screen — an empty field keeps your value (screen: your focused one for the bar, else 1920x1080); the first case is what you use now
cases=${PREVIEW_CASES:-"yours||||
big-text|1.5|1.2||
huge-text|2.0|1.0||
small-text|0.7|1.0||
plain|1.0|1.0||
sans|||Adwaita Sans|
small-screen||||1366x768"}

printf '%s\n' "$cases" | while IFS='|' read -r name fs ui font screen; do
    dir=$out/$name
    mkdir -p "$dir/config/niri-dots"
    for link in niri gtk-3.0 gtk-4.0 user-dirs.dirs; do  # read only: niri binds, icon theme, folders
        if [ -e "$conf/$link" ]; then ln -sfn "$conf/$link" "$dir/config/$link"; fi
    done
    sed -e "${fs:+s/^font\.scale *=.*/font.scale = $fs/}" -e "${ui:+s/^scale *=.*/scale = $ui/}" \
        -e "${font:+s/^font *=.*/font = $font/}" "$conf/niri-dots/theme.conf" > "$dir/config/niri-dots/theme.conf"
    for p in $programs; do
        d=$dir/$(basename "$p")
        rm -rf "$d"
        mkdir -p "$d"
        env XDG_CONFIG_HOME="$dir/config" ${screen:+NIRI_DOTS_PREVIEW_SCREEN=$screen} nice -n 19 "./$p" --preview "$d" >/dev/null 2>&1 ||
            echo "preview failed: $name $p" >&2
    done
    echo "$name: $dir"
done
