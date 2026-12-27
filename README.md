# niri-dots

Minimal niri setup. Long-running programs in C++ (raw Wayland + cairo/pango).

| Component | Path | Status |
|-----------|------|--------|
| niri config | `niri/config.kdl` | done |
| bar (`nbar`) | `bar/` | done |
| launcher (`nlaunch`) | `launcher/` | done |
| notifications (`nnotify`) | `notify/` | done |
| wallpaper (`nwall`, `nlive`) | `wallpaper/` | done |
| depth maps (`ndepth`) | `depth/` | done (optional) |
| system rules (udev, polkit) | `system/` | done (optional) |
| lock screen (`nlock`) | `lock/` | done |
| idle / sleep lock (`nidle`) | `idle/` | done |
| keyboard shortcuts (`nkeys`) | `keys/` | done |
| clipboard history (`nclip`) | `clipboard/` | done |
| screenshots / OCR / recording (`nshot`) | `screenshot/` | done |
| power menu (`npower`) | `power/` | done |
| settings panel + theme (`nsettings`) | `settings/`, `common/theme.hpp` | done |
| game FPS counter (`nfps`, `libnfps.so`) | `fps/` | done |
| file transfer (`ncopy`) | `copy/` | done |
| login screen (SDDM theme, `nsddm`) | `sddm/` | done |

![Bar, side panel and the now-playing popup](docs/screenshots/desktop.png)

| | |
|---|---|
| ![Now playing: compact, cover, ambient](docs/screenshots/now-playing.png) | ![Bar popups](docs/screenshots/popups.png) |
| ![Settings](docs/screenshots/settings.png) | ![Keyboard shortcuts (Mod+Slash)](docs/screenshots/keys.png) |

Screenshots come from `make preview` with made-up sample data (the backdrop is a plain gradient).

Licence: MIT (`LICENSE`).

The full guide — structure, flowcharts, every key, mouse gesture and setting — is `docs/niri-dots-guide.pdf`
(`make docs` rebuilds it from the sources).


## Install

niri: tested on 26.04. The config uses `include` and the `recent-windows` switcher, so an older niri may refuse it;
`make check` runs `niri validate` on it with yours and says so. CI builds everything and runs the self-tests on Arch
for every push (`.github/workflows/build.yml`).

Arch packages (other distros: the same libraries under their names):

    # build
    sudo pacman -S --needed base-devel wayland wayland-protocols cairo pango librsvg libjpeg-turbo libxkbcommon \
        libpulse sdbus-cpp nlohmann-json curl pam glib2 tesseract leptonica mpv
    # runtime
    sudo pacman -S --needed niri ttf-jetbrains-mono-nerd tesseract-data-eng wf-recorder rsync zip imagemagick optipng pngquant ffmpeg pipewire-pulse wireplumber \
        playerctl brightnessctl networkmanager network-manager-applet bluez power-profiles-daemon kitty
    # the terminal, files and browser keys (Mod+Return, Super+E, Super+W) start kitty, nemo and firefox;
    # install them or change those three binds in niri/config.kdl
    # optional: the "Wi-Fi settings" / "Bluetooth settings" buttons in the bar popups
    sudo pacman -S --needed nm-connection-editor blueman
    # live wallpapers: nlive builds against mpv's headers and opens libmpv only while a video plays.
    # Hardware decoding (VA-API) comes with mesa on AMD / Intel
    # optional: the "subject first" wallpaper reveal (ndepth, built only when this is installed), then
    # `make -C depth model` fetches its 50 MB depth model (Depth Anything V2 Small, Apache-2.0) once, checked against its sha256
    sudo pacman -S --needed onnxruntime-cpu

Other distros, the build libraries (sdbus-c++ must be 2.0 or newer; on older releases build it from source). The
runtime programs keep their names; JetBrainsMono Nerd Font comes from nerdfonts.com. `make check` lists what's missing.

    # Debian / Ubuntu
    sudo apt install build-essential pkg-config libwayland-dev wayland-protocols libcairo2-dev libpango1.0-dev \
        librsvg2-dev libturbojpeg0-dev libxkbcommon-dev libpulse-dev libsdbus-c++-dev nlohmann-json3-dev \
        libcurl4-openssl-dev libpam0g-dev libglib2.0-dev libtesseract-dev libleptonica-dev libegl-dev libgles-dev \
        libmpv-dev
    # Fedora
    sudo dnf install gcc-c++ make pkgconf wayland-devel wayland-protocols-devel cairo-devel pango-devel \
        librsvg2-devel turbojpeg-devel libxkbcommon-devel pulseaudio-libs-devel sdbus-cpp-devel json-devel \
        libcurl-devel pam-devel glib2-devel tesseract-devel leptonica-devel libglvnd-devel mpv-devel

Then, from the repo root:

    make check      # what is still missing here, and what each piece is for
    make            # build everything
    make test       # self-tests
    make preview    # every screen as PNGs at several font sizes, nothing shown on screen ($XDG_RUNTIME_DIR/niri-dots-preview)
    make install    # binaries to ~/.local/bin (change with PREFIX=... / DESTDIR=...)
    make config     # copy niri/config.kdl to ~/.config/niri (an existing one is kept as config.kdl.<date>);
                    # run it again after updating; LINK=1 links it instead, to edit it here in the clone

Optional, with sudo: `sudo make -C system install` lets the side panel's Camera tile switch webcams off (a udev rule
that gives the `video` group that switch; your user must be in it: `sudo usermod -aG video $USER`, then log in again).
For kernel-level USB password gating (`Settings > External devices`), install `usbguard` and run
`sudo make -C system install-usbguard`. The login screen has its own steps (SDDM login screen, below).

`$(PREFIX)/bin` must be on niri's `$PATH`, because niri starts the programs by name; log out and in to start them.
Each program also builds on its own: `make -C <dir>`, `make -C <dir> test`, `make -C <dir> install`.

To remove it: `make uninstall` (the programs, libnfps and the notification service; your settings and history in the
XDG dirs stay), `sudo make -C sddm uninstall` (login theme), `sudo make -C system uninstall` (camera rule) and
`sudo make -C system uninstall-usbguard` (USBGuard rules and services).
niri's config.kdl stays where `make config` put it; the one it replaced is next to it as config.kdl.<date>.
Data lives in the XDG dirs (`$XDG_STATE_HOME`, `$XDG_CACHE_HOME`, `$XDG_DATA_HOME`); screenshots and recordings go
to your Pictures/Videos folders from `user-dirs.dirs`. Machine-specific bits: displays in theme.conf (Settings >
Displays), everything else in each program's `cfg` defaults.

## Theme and nsettings

Build: `cd settings && make && make test && make install`. Needs gio, sdbus-c++, nlohmann-json, libturbojpeg too.

- One theme for everything: `$XDG_CONFIG_HOME/niri-dots/theme.conf` — mode (dark/light), font family / size /
  weight, global and per-program size, bar style and items, lock timing, displays, colours. Missing file =
  built-in defaults; hand edits are fine.
- `Mod+Comma` opens the settings window: 28 pages in six groups (Look, Desktop, Wallpaper, Focus, Power, System).
  Search with the field at the top, `/` or Ctrl+F: Enter opens the page at that row. Mouse or keyboard (↑↓ in the
  sidebar, → into a page, ↑↓ between controls, ←→ change, Esc back).
  Every change is saved at once. Light/dark also switches GTK apps (color-scheme and the -dark GTK theme).
- Displays: resolution, scale, adaptive sync per output; with an external display: extend (left/right/above/
  below), external only, laptop only. Mirroring is shown but disabled: niri can't duplicate outputs. Option to
  open new windows maximized (`Mod+D` restores column width).
- nbar, nnotify and nidle reload the file live; the other programs read it when they open. nbar writes niri's
  colours and displays to `~/.config/niri/niri-dots-theme.kdl` (included by `config.kdl`) and reloads niri;
  `nsettings apply` does the same by hand.

Keyboard backlight (Settings > Keyboard): brightness levels for any `*kbd_backlight` LED through logind; with asusd
also effect, any colour (hue + saturation; Breathe has two), speed, "use the accent colour"
(nbar re-applies it when the accent changes, writing only on a real change) and when it is lit (awake / asleep / boot / shutdown), found through asusd's object manager.

## nkeys

- Mod+Slash: every shortcut from the `binds` block of niri's config.kdl, read each time it opens. Sections come from
  the `// comment` above a group of binds (runs of one-bind sections are shown together as Tools); names from
  `hotkey-overlay-title` (null hides a bind), else from the action. Same action on several keys shows once
  (`Super ← / H`), numbered binds as a range (`1–9`). Type to filter (multi-word and keycap names supported; Ctrl+U clears), wheel / arrows scroll, Esc / click outside /
  Mod+Slash closes. Runs only while open.
- A last System (kernel) section lists keys niri doesn't own: Alt+PrtSc+F (kill the biggest app when memory runs
  out), +S (sync), +R E I S U B (safe reboot), Ctrl+Alt+F1–F6 (consoles). SysRq needs `kernel.sysrq` to allow it,
  e.g. `kernel.sysrq = 244` in `/etc/sysctl.d/90-sysrq.conf`.
- Mod+S (`nkeys --scripts`): searchable overlay of your local custom scripts (auto-scans `~/.local/bin` skipping
  compiled binaries, niri-dots tools, and tool symlinks; optional `~/.config/niri-dots/scripts.conf` for custom
  descriptions, `dir = ...`, `hide = ...`, and `term`/`gui` flags — kept strictly local, not committed to git).
  Enter or left click runs a script (`Term` scripts open in `kitty`; `Shift+Enter` or middle click forces terminal).

## nlaunch

Build: `cd launcher && make && make test && make install`. Needs librsvg, xkbcommon too.

- `Mod+Space` opens (again closes). Runs only while open, so nothing stays in memory.
- Type to search apps (name fuzzy, generic name/keywords/command substring); often-launched apps rank higher
  (`~/.local/state/nlaunch/history`). Icons from `cfg.icon_theme`.
- `2+3*4` shows the result, Enter copies it. `>cmd` runs a shell command. Esc closes.
- Up/Down, Tab, Ctrl+J/K move; Ctrl+U clears; Ctrl+Backspace deletes a word; mouse hover/click/scroll work too.

## npower

Build: `cd power && make && make test && make install`.

- Restart dotfiles (D): niri reloads its config, then nbar, nwall, nidle, nclip and nnotify are stopped (SIGTERM, SIGKILL
  after 2 s) and started again through niri. For when something got stuck; the notification history is cleared.
- `Ctrl+Alt+Delete`: dimmed overlay with Lock, Suspend, Restart dotfiles, Log out, Restart, Shut down. Arrows/Tab/h,
  Enter or click; hotkeys L S D E R P. Log out, restart and shut down need a second press within `cfg.confirm_s`. Esc, a
  background click or `Ctrl+Alt+Delete` again closes. Runs only while open.

## nshot

Build: `cd screenshot && make && make test && make install`. Needs tesseract (+ eng data), wf-recorder.

- `Print` / `Mod+Shift+S`: screen freezes (wlr-screencopy); drag a region, click or Enter = full screen,
  `W` = click a window (niri captures it, hidden parts too), Esc / right click cancels.
- `Ctrl+Print` full screen at once, `Alt+Print` focused window.
- Saved to `~/Pictures/Screenshots/%Y-%m-%d_%H-%M-%S.png`, put on the clipboard via nclip (`add i PATH`),
  notification with thumbnail.
- `Mod+Shift+X` OCR: drag over text, tesseract (`cfg.ocr_lang`) reads it at 2×, text goes to the clipboard.
- `Mod+Shift+R` record: drag a region (or full screen; `nshot record screen` skips the selector); wf-recorder with VAAPI H.264 on the GPU (AMD, or Intel with intel-media-driver; else libx264 on the CPU) + desktop
  audio (Settings > Screenshots > Record sound) to `~/Videos/Recordings/*.mp4`. The bar shows `● mm:ss`; click it or press `Mod+Shift+R` again to stop.
  Selections under 128 px per side grow to 128 (the GPU encoder fails or hangs below that); a recorder that does
  not finish within 5 s of a stop is killed. wf-recorder output: `$XDG_RUNTIME_DIR/nshot-rec.log`.

## nclip

Build: `cd clipboard && make && make test && make install`. Started by niri.

- Records every copy (text, PNG images) via ext-data-control into `~/.local/state/nclip` (dir 0700, files 0600),
  newest first, `clipboard.history` copies (50; Settings > Clipboard), duplicates move up. Copies marked `x-kde-passwordManagerHint` (password managers) are skipped.
- Socket command `add t|i PATH` records a file and puts it on the clipboard (used by nshot).
- `Mod+V` picker: type to search, Enter (or click) puts the entry back on the clipboard, Delete (or middle click)
  forgets it, Esc / Mod+V closes. `nclip clear` wipes the history.

## nlock

Build: `cd lock && make && make test && make install`. Needs pam.

- `Mod+Alt+L` locks (ext-session-lock-v1). Blurred wallpaper (the desktop's, or a still image set in Settings >
  Lock screen, `lock.wallpaper`), clock, date, password field; shows wrong
  password and Caps Lock. Enter checks via PAM (service `swaylock`), Esc clears.
- While music plays (or is paused) a card shows art, title, artist, progress and prev/play/next buttons; media keys
  work while locked. Art comes from the bar's cache; the locker never goes online.
- Battery top right. After a wrong password: attempts left before faillock locks the account; during a lockout a
  countdown and no PAM call. Bottom right: suspend, restart, shut down (restart/shut down need a second click).
- Also runs as a password prompt for pinned app lock (`nlock --unlock`, `Mod+K`) and USBGuard / SD-card device gating
  (`nlock --unlock-device`).

## SDDM login screen

Build: `cd sddm && make && make test`, then `sudo make install`. `make preview` opens it as a window.
- Looks like nlock: blurred wallpaper, clock, date, password dots, wrong password / Caps Lock, power buttons
  bottom right (restart and shut down need a second click), session bottom left (click to cycle).
- QML (`sddm/theme/Main.qml`), since SDDM themes can only be QML. SDDM can't read your home, so `nsddm` stages a
  copy with the colours, font, size (`scale.lock`) and lock screen wallpaper from theme.conf; run `make` and
  `sudo make install` again after changing them.
- Install selects it in `/etc/sddm.conf.d/99-niri-dots.conf`; delete that file to go back to the previous theme.
- Logs in as the last user (SDDM remembers it); no user picker.

## ncopy

Build: `cd copy && make && make test && make install`. Needs rsync (transfer) and the compress tools below.
- Tools panel > Transfer files. Pick files and folders in its own browser (places, drives under /run/media, /media,
  /mnt and unmounted USB drives through udisks, mounted on click; a click opens a folder, the tick box selects it;
  Ctrl+H hidden files), a destination folder, Copy or Move, then confirm: size, file
  count, what to do with files already there (Replace / Skip / Keep newer). Stops early on missing space, a
  destination inside a source or two items with the same name.
- The transfer runs detached (`ncopy run`), so the window can be hidden: rsync (temp file + rename per file), then
  syncfs on the destination drive, then every copied file is read back from the disk and compared with the source.
  A move deletes only verified originals; a move on the same drive is a rename.
- Progress: speed, time left, bytes, files and the current file in the window; `󰆏 45%` in the bar while it runs
  (click to reopen); a notification at the end. Status in `$XDG_RUNTIME_DIR/ncopy-status`.
- Compress (`ncopy compress`, Tools panel > Compress): same browser and progress. Quality Lossless / Visually
  lossless / Small. Photos to JPEG (ImageMagick, EXIF kept; lossless: jpegtran / optipng, same pixels), PNGs stay PNG
  (pngquant when lossy), videos to H.265 MP4 (ffmpeg libx265; lossless leaves them alone), folders and other files
  to .zip (photos and videos inside a folder are compressed first). Saved as NAME-compressed.* next to each item or in
  an optional folder; originals are never changed, and a result that isn't smaller is dropped. Needs imagemagick,
  libjpeg-turbo, optipng, pngquant, ffmpeg, zip.

## nidle

Build: `cd idle && make && make install`. Started by niri.

- Runs nlock after `idle.lock_minutes` idle and turns the displays off after `idle.screen_off_minutes`
  (theme.conf / Settings > Idle & sleep; any input wakes them). Apps that inhibit idle (video) block both.
- Holds a logind delay inhibitor: before suspend / lid close it starts nlock and lets the sleep continue only once
  the lock is up (or after 3 s). `loginctl lock-session` also locks.
- If nlock crashes the session stays locked (no bypass). Recover from a TTY:
  `WAYLAND_DISPLAY=wayland-1 XDG_RUNTIME_DIR=/run/user/$(id -u) nlock` (or swaylock), then switch back.

## nwall

Build: `cd wallpaper && make && make test && make install`.

- `nwall pick lock`: the same picker with still images only; the choice becomes the lock / login screen wallpaper.
- Every wallpaper change animates with a random transition from the pool chosen in Settings > Wallpaper (23: fade,
  slides, covers, circle, diamond, clock, doors, wipes, blinds, checker, dissolve, zoom in / out, dust, tilt away,
  slices, subject first), never the same twice; length there too. Frames follow the display's refresh rate.
  Screen-size JPEGs in `$XDG_CACHE_HOME/nwall/screen` make the switch start at once; a low-priority `nwall cache`
  process fills them after start and each time the picker opens.
- Subject first: the new wallpaper comes in from near to far, so the character or main object glows in first and the
  scene follows (~1.5 s). Applying from the Strip or Fan picker always plays it. Its depth maps come from `ndepth`
  (depth/, ONNX Runtime): the same `nwall cache` pass makes one per wallpaper (~1 s each, lowest priority, small grey
  PNGs in `$XDG_CACHE_HOME/nwall/depth`). A wallpaper without one yet gets another transition; a live wallpaper's
  video starts after the reveal.
- `nwall` (started by niri) draws `~/.local/state/nwall/current` on the background layer, then idles; also shown
  behind the overview. First run picks a random image.
- `Mod+T` opens the picker (Grid, Strip or Fan in Settings > Wallpaper) over `cfg.dirs`: ~/Pictures/Wallpapers,
  ~/Wallpapers. Colour dots filter by dominant hue; Static tab includes a Slideshow footer (`Off, 5m, 15m, 30m, 1h`,
  `wallpaper.slideshow`). Arrows/hjkl, Enter or click sets it, Esc / Mod+T closes. Thumbnails cached in
  `~/.cache/nwall/thumbs`; missing ones are made by a background `nwall thumbs` process (empty tiles fill in as they
  are ready), so new wallpapers never freeze the picker.
- `nwall set FILE` switches from scripts.
- Live wallpapers: the picker's Live tab (Tab or click switches) lists videos (mp4, webm, mkv, mov, gif) in
  `cfg.live_dirs` (~/Videos/Wallpapers, ~/Pictures/Wallpapers/Live). Choosing one makes a still frame (poster, cached in
  `~/.cache/nwall/posters`) that nwall draws as usual (lock screen and accent use it) and writes the video to
  `~/.local/state/nwall/live`; nwall then starts `nlive` on top. A picture ends it.
- `nlive` (wallpaper/nlive.cpp): libmpv drawing into an EGL surface, silent, looped, VA-API decoding with frames shared
  with GL (no CPU copies). It prefers Mesa's EGL when installed (probing NVIDIA's wakes a sleeping dGPU) and decodes
  with VA-API only (probing CUDA does too); on an NVIDIA-only machine it runs on NVIDIA's EGL and decodes on the CPU. Pauses while a window is maximized / any window is open / on battery (Settings > Live wallpaper,
  greyed out while off). Paused 30 s, it re-executes itself without libmpv loaded (~1 MB instead of ~105 MB)
  and resumes at the same spot when uncovered. Measured at 1080p30: ~4.6 % of one core and ~2 % GPU while visible.
- A video more than 1.25x the screen on either side, or faster than the screen's refresh rate, is converted once
  (libmpv's encoder, libx264, in a low-priority child; the poster shows meanwhile) to screen size at
  min(video fps, refresh rate). The result replaces the original as NAME.mp4 in the same folder (never over another
  video: NAME-2.mp4). GPUs decode H.264 only up to 4K, so an 8K file decoded on the CPU at ~170 % and 1.8 GB; its
  1080p version (made in ~10 s) plays at ~9 % of a core and ~115 MB.
- Interactive wallpapers: none ship right now (six earlier ones were removed in commit `2dd0b99` and stay in git
  history). The support remains: a scene added to `wallpaper/scenes.hpp` (a name in `scene_names`, a title in nwall's
  `txt.scene_titles`, its drawing in `Scene`) unhides the third `Interactive` picker tab, is chosen as `scene:NAME`
  and is played by nlive with the same pause rules as videos.

Accent from wallpaper (Settings > Appearance, `accent.auto`): on every wallpaper change nwall picks the image's most
present vivid colour (hue histogram weighted by saturation x brightness), brightens it for dark mode or darkens it for
light mode, and writes it as the accent; all programs follow live. Picking a swatch by hand turns it off.

## nnotify

Build: `cd notify && make && make test && make install`. Install also writes
`~/.local/share/dbus-1/services/org.freedesktop.Notifications.service`, so D-Bus starts nnotify on the first
notification (it wins over mako/plasma's system files).

- Cards stack top-right under the bar, newest on top, max 4; click dismisses. Shown for `notify.timeout` (5 s,
  Settings > Notifications) unless the app sets its own; critical stays (red border).
- App icon, image-data / image-path hints (album art, avatars), theme icons via `common/icons.hpp`.
- Bar bell shows the count; click it for history, Do not disturb switch and Clear all. DND hides all but critical.
- History is in memory only (lost when nnotify restarts).

## nbar

Build: `cd bar && make && make test && make install` (installs to `~/.local/bin/nbar`).
Needs: wayland-client, cairo, pangocairo, libpulse, sdbus-c++, nlohmann-json, libcurl, libturbojpeg, JetBrainsMono Nerd Font.
Album art is cached in `~/.cache/nbar/art`. New secured networks ask for the password through nm-applet (niri starts it; its tray icon is hidden).

- `Mod+Q` hide/show, `Mod+B` cycle style (fixed, floating, minimal; remembered in `~/.local/state/nbar/style`).
- Click: workspace dot focuses it, music opens a player popup (album art, click/drag the progress bar to seek,
  prev/play/next; right click: next), network opens a Wi-Fi popup (on/off, tap a network to switch or connect,
  trash icon forgets a saved network, Network settings), volume mutes,
  power mode cycles. Scroll on volume or brightness: ±5%.
- Now playing popup (Settings > Now playing, `music.*`): Compact, Cover (large art on top) or Ambient (the cover
  stretched blurry behind it); accent from the theme or the cover's strongest colour. Shuffle and repeat, the player's
  name with ‹ › to switch players (playerctld), album name, the player's own volume and small playing bars, each
  switchable. Motion Full / Subtle / Off: it grows in, a skip slides the new cover and titles in from that side, play /
  pause turns, the progress bar shows a handle on hover and moves smoothly (`music.smooth`). It redraws only while open.
- Digital wellbeing (󱎫 item / panel tile): today's total; click for the top apps, a 7-day chart (click a day to see
  it) and the week's total, daily average and top 3. A weekly summary notification (wellbeing.weekly_report) and a
  Settings > Screen time page with the same figures. Counts the focused window's app
  from niri's events; stops after `cfg.st_idle_s` without input and never counts suspend. One small file per day in
  `$XDG_STATE_HOME/niri-dots/screentime/`.
- Side panel: move the pointer into the top-right corner (or Mod+Shift+C). Clock, quick tiles (Wi-Fi and Bluetooth
  with › for their lists, Do Not Disturb, Camera & mic switch, Stay awake = idle inhibitor, Break reminders, Timer,
  Battery saver, Game mode, Power profile; Sound, Calendar, System, Digital wellbeing open the bar's popups beside it),
  network speed and data, a Disk tile (its popup: read / write speed, totals since boot, each real partition with
  used / total, plus NVMe SMART health; read only while open, with alerts for drive problems or heavy write bursts in
  Settings > Storage), sliders for screen brightness, keyboard backlight (when the laptop has one) and volume, now
  playing, recent notifications, battery / CPU / RAM / screen time. Closes when the pointer leaves, on Esc or the key
  again. Settings > Side panel: hot corner and its delay (`panel.corner_delay`), width, notifications shown, and a
  switch for every tile and section (`panel.*` in theme.conf).
- Background apps (Tray): bar icon and popup for StatusNotifierItem apps with menus, Open and Quit (hidden apps list
  in Settings > Bar).
- Breaks & App limits (Settings > Breaks, Settings > App limits): break reminders count active screen time (paused
  while idle or locked) and show a prompt + full-screen countdown with eye/body tips, sound or screen flash, and
  configurable waits; daily app limits warn on screen (`15 more min` or `Ignore today`).
- Battery saver (Settings > Battery saver): Off, Medium or Max — applies power-saver profile, 60 Hz screen, dim/cap
  brightness, keyboard light off, still or no wallpaper, slow/freeze background tray apps, calmer/minimal bar, game
  overlay off, shorter screen-off, and Wi-Fi/Bluetooth off if unused; restores your state on Off or after a crash.
- Tools panel: push the pointer into the left edge twice within `tools.edge_window` (1.2 s). Screenshot (region / screen / window),
  recording (full screen / select area; while recording shows the time, click to stop), Transfer files and Compress;
  it closes before the tool starts so it isn't in the shot.
  Settings > Tools panel: the edge switch (`tools.left_edge`) and push speed, which tools are shown (`tools.show.*`)
  and the quality Compress starts on (`compress.quality`).
- Timer (side panel tile): a stopwatch with laps, and a countdown with six one-click lengths (`timer.presets`, 5 min
  to 2 h) and − / + by `timer.step` (5 min). Settings > Timer sets them, where it starts and the ring.
- `Ctrl+Alt+Escape`: the first press names the app using the most memory in an OSD ("Close Firefox · 4.7 GB? Press
  again"); a second press within 4 s closes it (`systemctl --user kill` on its app scope). niri-dots' own daemons
  are never picked. For an app that runs away before the system freezes; Settings > Memory explains the OOM options.
- Game mode (Mod+Shift+G or the 󰊴 item): what it does is set in Settings > Game mode (power profile, Do Not
  Disturb, hide the bar, pause nidle's idle lock / screen-off); off undoes exactly what it changed, also after a bar crash.
- App lock (`Mod+K` or the bar pill): pins focus strictly to the active window (`win_id` plus dialogs opened while
  locked), blocks sibling windows, other workspaces/overview, `Alt+F4` and `Ctrl+Alt+Escape` via `niri-dots-lock.kdl`,
  and covers the screen with a lock shield if that window closes until unlocked (`Mod+Shift+E` and `Mod+Escape` stay
  active as safety valves). **Require password to unlock** (`app_lock.password` in theme.conf / Settings > Focus >
  App lock) checks your user password through `nlock --unlock` (`Esc` / `Mod+K` / `Cancel` dismisses the prompt).
- Game overlay (Mod+O): a small click-through box over games with CPU / iGPU / NVIDIA (use + temperature), RAM,
  fan speeds, battery, clock, network, FPS (All / None); style (Minimal, Pills, Outline, Shadow, Bars), background and overall opacity, size, position
  (corners, top, custom X/Y), column or row and items in Settings >
  Game mode (Preview shows it live). Updates once a second, redraws only on change. NVIDIA via NVML only after the
  GPU has been awake 5 s in a row, released after 10 s at 0 % so it can suspend. FPS: a 1x1 screencopy of the screen centre with copy_with_damage, counted per second (real frames reaching the
  screen, capped at the refresh rate); only while FPS is shown. A game started with `nfps` (below) reports its own
  frames instead, so the overlay shows its real FPS above the refresh rate too. Borders: none / subtle / accent, width, corner radius.
- `nfps <command>`: starts a game (or its launcher: children inherit it) with `libnfps.so` in `LD_PRELOAD`. It
  counts every OpenGL swap (GLX or EGL, also when looked up through dlsym as LWJGL/GLFW do) into
  `$XDG_RUNTIME_DIR/niri-dots-fps`, which the overlay reads once a second. Vulkan games are not counted yet (the
  overlay falls back to the screen count). `libnfps.so` installs to `$(PREFIX)/lib/niri-dots`.
  **Only for offline / single-player games.** Anti-cheat systems (EasyAntiCheat, BattlEye, VAC and others) can treat
  any library loaded into a game as a cheat and ban the account, even though libnfps only counts frames. Never start
  a game that has anti-cheat or online multiplayer through `nfps`; the overlay's screen-based FPS needs no injection.
- System monitor: CPU % and RAM % (warn colour from 85 %); click for CPU / RAM meters, CPU and GPU temperature
  (hwmon chips in `cfg.temp_sensors`; the NVIDIA GPU is never read, that would wake it) and the top 5 processes.
  Processes and temperatures are read only while the popup is open.
- Battery item: 󰂄 charging, 󰚥 on the charger but not charging (held at the charge limit), else the level icon.
  Settings > Battery: status, health (full / design capacity), cycles, model, charge limit
  (asusd over D-Bus when it runs, else the kernel's charge_control_end_threshold if writable), one full charge, and a
  health history chart from `$XDG_STATE_HOME/niri-dots/battery-health` (nbar adds a line a day).
- Kept across reboots (`$XDG_STATE_HOME/niri-dots/session`): Bluetooth on/off and the power profile (BlueZ powers
  the adapter on at boot, asusd picks a profile for the charger; nbar puts yours back after login) and Do Not Disturb
  (nnotify). Brightness, keyboard light, volume and Wi-Fi are already kept by systemd / asusd / WirePlumber / NM.
  asusd's own "profile on AC / battery" switching fires shortly after login, after nbar's restore window, and nbar then
  saved it as yours; Settings > Battery > "Profile follows charger" turns that asusd switching off (it is saved in
  asusd's config).
- Low battery (discharging): notification at 20 %, 10 % and 5 % (from 10 % they stay until dismissed); at 5 % a red
  warning also stays on screen until you plug in; suspend level and warnings in Settings > Battery.
- Calendar: click the clock. Month grid (weeks start on `calendar.week_start`), today highlighted; ‹ › or the wheel
  change month, clicking the title jumps back to today.
- Audio: click volume for a popup: choose output and input device, their volume sliders (drag) and mute,
  and a slider + mute per playing app. Right click on volume mutes, scroll changes it.
- Bluetooth: icon / connected device; click for a popup: power switch, devices (paired first, nearby ones while
  it is open and scanning), click to connect / disconnect / pair. nbar's pairing agent only accepts a pairing you
  started from the popup in the last `cfg.bt_pair_window_s` seconds. "Bluetooth settings" opens blueman-manager.
- External devices (Settings > System > External devices + `nbar` / `nlock`): lists connected external USB peripherals,
  drives/SD cards (`Open` / `Eject` via UDisks2), monitors, Bluetooth (`Disconnect`) and Thunderbolt devices live.
  When `usbguard` + `usbguard-dbus` are installed (`sudo make -C system install-usbguard`) and **Password lock on new
  devices** (`device_gate.enabled`) is on, newly plugged USB devices (all by default, or `storage` / `suspicious` for
  BadUSB, RNDIS network and vendor devices, plus optional `device_gate.strict_hid` and `device_gate.sd_cards` via
  UDisks2) are held blocked until unlocked with your login password via `nlock --unlock-device` (`Allow`, `Always trust`,
  or `Reject` / auto-reject after `device_gate.timeout` seconds).
- Too little room: the clock slides into free space first, then items switch to short forms (`↓164K ↑4K`,
  `211M·632M`, icons only), and only then are the least important hidden.
- Volume/brightness OSD: pill near the bottom (overlay layer) on any volume/mute change and on the brightness
  keys (they send `SIGRTMIN+1` to nbar after `brightnessctl`); hides after `cfg.osd_ms`.
- All colours, text sizes and pixel sizes are in `Palette pal` and `Config cfg` at the top of `bar/nbar.cpp`.
- Data usage shares `~/.local/share/quickshell/network_usage.json` with the old DARK_NIRI tracker; run only one of them.


## Credits and licences

niri-dots is MIT (`LICENSE`). Parts that come from others, with their licences:

- `protocols/wlr-layer-shell-unstable-v1.xml` (© 2017 Drew DeVault) and `protocols/wlr-screencopy-unstable-v1.xml`
  (© 2018 Simon Ser, © 2019 Andri Yngvason): wlroots protocol files, each with its licence inside.
- The depth model for the subject-first transition is not in this repo: `make -C depth model` downloads Depth Anything
  V2 Small (Apache-2.0, github.com/DepthAnything/Depth-Anything-V2) as converted by onnx-community on Hugging Face.
- The Fluid interactive wallpaper, in this repo's history (added and later removed in `wallpaper/scenes.hpp`), used GPU
  shaders adapted from Pavel Dobryakov's WebGL-Fluid-Simulation (github.com/PavelDoGreat/WebGL-Fluid-Simulation),
  under this licence:

      MIT License

      Copyright (c) 2017 Pavel Dobryakov

      Permission is hereby granted, free of charge, to any person obtaining a copy
      of this software and associated documentation files (the "Software"), to deal
      in the Software without restriction, including without limitation the rights
      to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
      copies of the Software, and to permit persons to whom the Software is
      furnished to do so, subject to the following conditions:

      The above copyright notice and this permission notice shall be included in all
      copies or substantial portions of the Software.

      THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
      IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
      FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
      AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
      LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
      OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
      SOFTWARE.

- Libraries are linked dynamically or loaded at run time (cairo, pango, libmpv, ONNX Runtime, NVML and others) and keep
  their own licences; this repo ships source code only. Anyone distributing built binaries must follow those licences
  too (libmpv builds are often GPL).
- Nothing else is bundled: no fonts, icons, wallpapers or music. Product names in preview sample data are examples only.
