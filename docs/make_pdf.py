#!/usr/bin/env python3
"""Builds docs/niri-dots-guide.pdf: the whole of niri-dots in one document.

Most of it is read from the repo each time, so a rebuild keeps it true:
  - each program's chapter: its README section and the usage comment at the top of its source
  - every keybind: niri/config.kdl
  - the Settings window, page by page: `settings/nsettings --index` (build settings first)
  - every theme.conf key with its default: common/theme.hpp's save_theme(), compiled and run once
Flowcharts by Graphviz (dot), the PDF by headless Chromium.

Usage: make docs   (or: python3 docs/make_pdf.py [OUT.pdf])
"""
import base64, datetime, getpass, html, os, pathlib, re, socket, subprocess, sys, tempfile, textwrap

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "docs" / "niri-dots-guide.pdf"
WORK = pathlib.Path(tempfile.mkdtemp(prefix="niri-dots-docs-"))
esc = html.escape


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, check=True, **kw).stdout


def clean_env():  # empty XDG dirs: defaults only, nothing from this machine's settings or data
    env = dict(os.environ)
    for k in ("XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME"):
        env[k] = str(WORK / k.lower())
        os.makedirs(env[k], exist_ok=True)
    return env


def image(m):  # a README picture, embedded: a file path would name this machine's folders
    data = base64.b64encode((ROOT / html.unescape(m.group(2))).read_bytes()).decode()
    return f'<img src="data:image/png;base64,{data}" alt="{m.group(1)}">'


def inline(t):  # ![pictures](path), `code` and **bold** in already escaped text
    t = re.sub(r"!\[([^\]]*)\]\(([^)]+)\)", image, t)
    t = re.sub(r"`([^`]+)`", r"<code>\1</code>", t)
    return re.sub(r"\*\*([^*]+)\*\*", r"<b>\1</b>", t)


def markdown(lines):  # the README's subset: paragraphs, "- " lists with indented continuations, code, tables
    out, para, items, code, table = [], [], [], [], []

    def flush():
        if para: out.append("<p>" + inline(esc(" ".join(para))) + "</p>"); para.clear()
        if items: out.append("<ul>" + "".join(f"<li>{inline(esc(i))}</li>" for i in items) + "</ul>"); items.clear()
        if code: out.append("<pre>" + esc(textwrap.dedent("\n".join(code)).strip("\n")) + "</pre>"); code.clear()
        if table:
            rows = [[c.strip() for c in r.strip("|").split("|")] for r in table if not re.match(r"^\|[-| ]+\|$", r)]
            head = "".join(f"<th>{inline(esc(c))}</th>" for c in rows[0])
            body = "".join("<tr>" + "".join(f"<td>{inline(esc(c))}</td>" for c in r) + "</tr>" for r in rows[1:])
            out.append(f"<table><tr>{head}</tr>{body}</table>"); table.clear()

    for ln in lines:
        if code and ln.strip() and not ln.startswith("    "): flush()  # a code block ends at the first unindented line
        if not ln.strip():
            if code: code.append(""); continue  # blank lines inside a code block belong to it
            flush(); continue
        if ln.startswith("|"): table.append(ln.strip()); continue
        if ln.startswith("    ") and not items: code.append(ln[4:]); continue
        if ln.startswith("- "):
            if para or code: flush()
            items.append(ln[2:].strip()); continue
        if items and ln.startswith(" "): items[-1] += " " + ln.strip(); continue
        if items: flush()
        para.append(ln.strip())
    flush()
    return "\n".join(out)


def readme_sections():
    sections, name = {}, "intro"
    for ln in (ROOT / "README.md").read_text().splitlines():
        if ln.startswith("## "): name = ln[3:].strip(); sections[name] = []; continue
        if ln.startswith("# "): continue
        sections.setdefault(name, []).append(ln)
    return sections


def usage_comment(path):  # the // lines at the top of a source file
    lines = []
    for ln in (ROOT / path).read_text().splitlines():
        if not ln.startswith("//"): break
        lines.append(ln[3:] if ln.startswith("// ") else ln[2:])
    return "\n".join(lines)


def keybinds():  # [(section, [(keys, title, note)])], same action in a section merged like nkeys does
    sections, pending, current = [], None, None
    text = (ROOT / "niri" / "config.kdl").read_text()
    body = text[text.index("\nbinds {"):]
    bind = re.compile(r'^\s*(\S+)((?:\s+[\w-]+=(?:"[^"]*"|\S+))*)\s*\{\s*(.*?)\s*\}\s*(?://\s*(.*))?$')
    for ln in body.splitlines()[1:]:
        s = ln.strip()
        if not s: pending = None; continue
        if s.startswith("//"): pending = s[2:].strip(); continue
        m = re.match(r"^([\w-]+) \{$", s)
        if m and m.group(1) != "binds": pending = m.group(1).replace("-", " ").capitalize(); continue
        m = bind.match(ln)
        if not m: continue
        keys, opts, action, note = m.group(1), m.group(2), m.group(3).rstrip(";").strip(), m.group(4) or ""
        if pending or current is None:
            current = (pending or "Other", {}); sections.append(current); pending = None
        t = re.search(r'hotkey-overlay-title="([^"]*)"', opts)
        if action.startswith("spawn"):
            args = re.findall(r'"([^"]*)"', action)
            title = " ".join(args)
        else:
            title = action.replace("-", " ")
        row = current[1].setdefault(action, [[], None, ""])
        row[0].append(keys)
        if t: row[1] = t.group(1)
        if note and not row[2]: row[2] = note
        if not row[1]: row[1] = title[:1].upper() + title[1:]
    return [(name, [(" / ".join(k), t, n) for k, t, n in rows.values()]) for name, rows in sections]


def settings_index():  # [(group, [(page, [(card, [(title, desc)])])])]
    exe = ROOT / "settings" / "nsettings"
    if not exe.exists(): sys.exit("build settings first: make -C settings")
    groups = []
    for ln in run([str(exe), "--index"], env=clean_env()).splitlines():
        group, page, where, title, desc = (ln.split("\t") + [""] * 5)[:5]
        if not groups or groups[-1][0] != group: groups.append((group, []))
        pages = groups[-1][1]
        if where == group and title == page: pages.append((page, [])); continue
        if where == page: pages[-1][1].append((title, [])); continue
        if not pages[-1][1]: pages[-1][1].append(("", []))
        pages[-1][1][-1][1].append((title, desc))
    return groups


def default_theme():  # theme.conf exactly as save_theme() writes it with every default
    src = WORK / "deftheme.cpp"
    src.write_text('#include "theme.hpp"\nint main() { load_theme(); return save_theme() ? 0 : 1; }\n')
    flags = run(["pkg-config", "--cflags", "--libs", "cairo"]).split()
    subprocess.run(["g++", "-std=c++20", "-O0", "-I", str(ROOT / "common"), str(src), "-o", str(WORK / "deftheme")] + flags, check=True)
    env = clean_env()
    subprocess.run([str(WORK / "deftheme")], env=env, check=True)
    rows, notes = [], []
    for ln in (pathlib.Path(env["XDG_CONFIG_HOME"]) / "niri-dots" / "theme.conf").read_text().splitlines():
        if not ln.strip(): notes = []; continue  # the file's own header is not about a key
        if ln.startswith("#"): notes.append(ln[1:].strip()); continue
        m = re.match(r"^(\S+) = (.*?)(?:\s{3}#\s*(.*))?$", ln)
        if m: rows.append((m.group(1), m.group(2), (" ".join(notes) + " " if notes else "") + (m.group(3) or ""))); notes = []
    return rows


# ── diagrams ──────────────────────────────────────────────────────────────────────────────────────────────────────
STYLE = '''
  graph [fontname="Helvetica", fontsize=11, rankdir=TB, nodesep=0.3, ranksep=0.4, pad=0.15, bgcolor="white"];
  node  [fontname="Helvetica", fontsize=10, shape=box, style="rounded,filled", fillcolor="#f2f4fb", color="#5b6bd8", penwidth=1, margin="0.12,0.06"];
  edge  [fontname="Helvetica", fontsize=9, color="#666666", arrowsize=0.7];
'''
ASK = 'shape=diamond, style="filled", fillcolor="#fff6dc", color="#c08a00"'
START = 'shape=ellipse, style="filled", fillcolor="#e6f6ea", color="#2e8b57"'
FILE = 'shape=note, style="filled", fillcolor="#f4f4f4", color="#777777"'

DIAGRAMS = {
"architecture": f'''digraph G {{ {STYLE} newrank=true; nodesep=0.35; ranksep=0.5;
  subgraph cluster_niri {{ label="niri"; style=rounded; color="#aaaaaa";
    kdl [label="niri/config.kdl\\n(linked into the niri config dir)", {FILE}];
    niri [label="niri compositor\\nWayland + IPC socket"];
    inc [label="niri-dots-theme.kdl\\ncolours, displays, animations", {FILE}];
    {{ rank=same; kdl; niri; inc; }} kdl -> niri; niri -> inc [dir=back]; }}
  subgraph cluster_always {{ label="always running (started by niri; nnotify by D-Bus)"; style=rounded; color="#aaaaaa";
    nnotify [label="nnotify\\nnotifications"]; nbar [label="nbar\\nbar, panels, OSD, breaks,\\ntimer, saver, game mode"];
    nwall [label="nwall\\nwallpaper"]; nidle [label="nidle\\nidle + sleep lock"]; nclip [label="nclip\\nclipboard"];
    nlive [label="nlive\\nlive / interactive"];
    {{ rank=same; nnotify; nbar; nwall; }} {{ rank=same; nidle; nclip; nlive; }} }}
  subgraph cluster_demand {{ label="on demand (run only while open)"; style=rounded; color="#aaaaaa";
    nlock; nsettings; tools [label="nlaunch · nkeys · npower\\nnshot · ncopy · nfps"]; ndepth;
    {{ rank=same; nlock; nsettings; tools; ndepth; }} }}
  theme [label="theme.conf\\nevery setting", {FILE}];
  state [label="state + cache dirs\\nscreen time, session,\\nhistory, thumbnails", {FILE}];
  dbus [label="D-Bus services\\nNetworkManager, BlueZ, UPower, logind,\\nudisks2, MPRIS, tray, power-profiles, asusd", shape=box3d];
  pulse [label="PipeWire\\n(Pulse API)", shape=box3d];
  {{ rank=same; theme; state; }} {{ rank=same; dbus; pulse; }}
  niri -> nbar [label="IPC events,\\nWayland", dir=both]; nbar -> inc [label="writes"];
  nnotify -> nbar [label="DND, history", dir=both]; nbar -> nclip [style=invis]; nwall -> nlive [label="starts"];
  nlive -> ndepth [style=invis]; nwall -> ndepth [label="depth maps", constraint=false]; nidle -> nlock [label="starts"];
  tools -> nclip [label="nshot: socket", constraint=false]; nclip -> tools [style=invis];
  nsettings -> theme [label="writes"]; theme -> nbar [label="inotify: nbar, nnotify,\\nnidle, nlive reload", constraint=false];
  tools -> state [style=invis]; theme -> dbus [style=invis]; state -> pulse [style=invis];
  nbar -> dbus [constraint=false]; nbar -> pulse [constraint=false]; nclip -> state [constraint=false];
}}''',

"startup": f'''digraph G {{ {STYLE}
  on [label="Power on", {START}];
  sddm [label="SDDM login (niri-dots theme)\\npassword checked by PAM"];
  niri [label="niri starts\\nconfig.kdl + niri-dots-theme.kdl"];
  spawn [label="spawn-at-startup:\\nnbar, nwall, nidle, nclip"];
  nbar [label="nbar: read theme.conf, write niri include,\\nrestore Bluetooth / profile / DND,\\nundo a saver or game mode left on,\\none bar per screen"];
  nwall [label="nwall: draw the wallpaper on every screen;\\nlive one? start nlive;\\nlow-priority 'nwall cache' (screen copies, depth maps)"];
  nidle [label="nidle: idle timers +\\nlogind sleep inhibitor"];
  nclip [label="nclip: record copies"];
  ready [label="Desktop ready", {START}];
  notif [label="first notification:\\nD-Bus starts nnotify"];
  keys [label="keys start the rest:\\nnlaunch, nsettings, nkeys, npower,\\nnshot, nlock, the wallpaper picker"];
  on -> sddm -> niri -> spawn; spawn -> nbar; spawn -> nwall; spawn -> nidle; spawn -> nclip;
  nbar -> ready; nwall -> ready; nidle -> ready; nclip -> ready; ready -> notif; ready -> keys;
}}''',

"theme": f'''digraph G {{ {STYLE}
  change [label="Change a setting\\n(Settings window or a hand edit)", {START}];
  write [label="theme.conf written\\n(temp file + rename)", {FILE}];
  watch [label="nbar, nnotify, nidle, nlive\\nsee it (inotify) and reload"];
  sig [label="nwall: told by a signal\\n(redraw, accent)"];
  inc [label="nbar writes niri-dots-theme.kdl\\n(colours, displays, refresh, animations)"];
  niri [label="niri reloads its config"];
  gtk [label="light / dark: GTK colour scheme"];
  open [label="other programs read it\\nwhen they next open"];
  change -> write -> watch -> inc -> niri; write -> sig; write -> gtk; write -> open;
}}''',

"wallpaper": f'''digraph G {{ {STYLE}
  pick [label="Mod+T picker, 'nwall set FILE'\\nor the slideshow", {START}];
  kind [label="video or scene?", {ASK}];
  poster [label="make a still frame (poster);\\ntoo big or too fast: convert once\\nto screen size (low priority)"];
  copy [label="screen-size copy cached?", {ASK}];
  make [label="make it"];
  from [label="from the Strip or Fan picker?", {ASK}];
  depth [label="depth map ready?", {ASK}];
  subj [label="subject first: near things\\nglow in, far scene follows"];
  rand [label="random transition from the pool\\n(never the same twice)"];
  anim [label="animate at the screen's refresh rate,\\non every screen"];
  save [label="state: nwall/current", {FILE}];
  acc [label="accent from wallpaper on?", {ASK}];
  accent [label="pick its most present vivid colour\\nwrite it to theme.conf: all programs follow"];
  live [label="live? start nlive on top\\nafter the reveal"];
  pick -> kind; kind -> poster [label="yes"]; kind -> copy [label="no"]; poster -> copy;
  copy -> make [label="no"]; copy -> from [label="yes"]; make -> from;
  from -> depth [label="yes"]; from -> rand [label="no"]; depth -> subj [label="yes"]; depth -> rand [label="no"];
  subj -> anim; rand -> anim; anim -> save -> acc; acc -> accent [label="yes"]; acc -> live [label="no"]; accent -> live;
}}''',

"live": f'''digraph G {{ {STYLE}
  play [label="nlive plays the video or scene\\n(VA-API decode, silent, looped)", {START}];
  cover [label="covered?\\nmaximized window / any window /\\non battery (Settings > Live wallpaper)", {ASK}];
  pause [label="pause: the still frame shows,\\nno decoding"];
  long [label="paused 30 s?", {ASK}];
  sleep [label="re-run itself without libmpv\\n(about 1 MB instead of about 105 MB)"];
  back [label="uncovered?", {ASK}];
  resume [label="resume at the same spot"];
  play -> cover; cover -> play [label="no"]; cover -> pause [label="yes"]; pause -> long;
  long -> sleep [label="yes"]; long -> back [label="no"]; sleep -> back; back -> resume [label="yes"]; back -> long [label="no"]; resume -> play;
}}''',

"breaks": f'''digraph G {{ {STYLE}
  use [label="You use the computer\\n(input lately, not locked)", {START}];
  count [label="screen time counts\\ntowards the next break"];
  away [label="away a break's length?\\n(idle, suspend, shut down)", {ASK}];
  taken [label="counts as a break taken:\\nthe clock restarts"];
  due [label="reached break.every?", {ASK}];
  card [label="prompt card on every screen\\n(over fullscreen apps; takes the keyboard\\nover games: Enter / Space, Esc)\\nsound, or the screen flashes twice"];
  answer [label="answer?", {ASK}];
  wait [label="Wait: asks again in break.wait min\\n(break.waits times at most)"];
  auto [label="every wait used:\\nthe break starts by itself"];
  brk [label="full-screen break on every screen\\ncountdown of break.length s, a tip"];
  done [label="'Break done', clock restarts", {START}];
  use -> count -> away; away -> taken [label="yes"]; away -> due [label="no"]; due -> count [label="no"]; due -> card [label="yes"];
  card -> answer; answer -> wait [label="Wait"]; answer -> brk [label="Start break"]; answer -> card [label="no answer:\\nasks again"];
  wait -> auto [label="none left"]; wait -> card [label="time's up"]; auto -> brk; brk -> done; taken -> count;
}}''',

"zones": f'''digraph G {{ {STYLE}
  subgraph cluster_c {{ label="top-right corner: side panel"; style=rounded; color="#aaaaaa";
    c1 [label="pointer enters the corner\\n(the desktop's outer edge only)", {START}];
    c2 [label="rests there panel.corner_delay\\n(200 ms)?", {ASK}];
    c3 [label="side panel opens on that screen"];
    c1 -> c2; c2 -> c3 [label="yes"]; c2 -> c1 [label="flung past:\\nnothing"]; }}
  subgraph cluster_e {{ label="left edge: tools panel"; style=rounded; color="#aaaaaa";
    e1 [label="push into the left edge", {START}];
    e2 [label="second push within\\ntools.edge_window (1.2 s)?", {ASK}];
    e3 [label="tools panel opens"];
    e4 [label="pick a tool: the panel closes,\\nthe tool starts 200 ms later\\n(so it isn't in the shot)"];
    e1 -> e2; e2 -> e3 [label="yes"]; e2 -> e1 [label="no"]; e3 -> e4; }}
  guard [label="a panel a hot zone opened ignores clicks\\nfor 450 ms (a click meant for the app below)"];
  close [label="closes when the pointer leaves,\\non Esc or the key again\\n(crisp, then quickly away)"];
  c3 -> guard; e3 -> guard; guard -> close;
}}''',

"timer": f'''digraph G {{ {STYLE}
  tile [label="side panel > Timer tile", {START}];
  tab [label="tab?", {ASK}];
  sw [label="Stopwatch: start, pause,\\nlaps, reset"];
  set [label="Countdown: starts at timer.default;\\nclick a preset (timer.presets, e.g. 5 · 15 · 25 · 45 · 1h · 2h)\\nor - / + by timer.step"];
  run [label="running: a bar item shows the time;\\nkept over restarts (wall clock)"];
  end [label="countdown ends"];
  ring [label="card over fullscreen apps;\\nring when timer.sound is on", {START}];
  tile -> tab; tab -> sw [label="Stopwatch"]; tab -> set [label="Countdown"]; sw -> run; set -> run -> end -> ring;
}}''',

"saver": f'''digraph G {{ {STYLE}
  lvl [label="battery saver level chosen\\n(side panel tile or Settings)", {START}];
  snap [label="snapshot what it will change:\\nprofile, brightness, keyboard light,\\nWi-Fi, Bluetooth, overlay", {FILE}];
  med [label="Medium: the switched-on actions\\n(profile, 60 Hz, dim, keyboard light,\\nstill wallpaper, slow apps, calmer bar,\\noverlay off, sooner screen-off)"];
  max [label="Max: also no wallpaper, no animations,\\nbrightness cap, Wi-Fi / Bluetooth off\\nwhen unused, pause background apps"];
  follow [label="nwall, nidle and niri follow\\ntheme.conf themselves"];
  off [label="Off: the snapshot is put back", {START}];
  crash [label="bar died with the saver on?\\nnext start puts the snapshot back,\\nthen applies the level again"];
  lvl -> snap -> med; med -> max [label="Max"]; med -> follow; max -> follow; follow -> off [style=dashed]; crash -> snap [style=dashed];
}}''',

"screens": f'''digraph G {{ {STYLE}
  plug [label="a screen is plugged in", {START}];
  out [label="wl_output appears\\n(name, mode, position, scale)"];
  bar [label="nbar: a bar, hot corner and\\nleft-edge strip for that screen"];
  place [label="nbar writes the niri include:\\nthe new screen goes beside the others;\\nsaved modes it lacks are skipped"];
  niri [label="niri reloads"];
  wall [label="nwall: a surface per screen,\\ncropped to cover it; nlive per screen"];
  hidpi [label="every surface draws at its screen's scale\\n(fractional scale + viewport: crisp text)"];
  pop [label="popups, panels, launcher, Settings\\nopen on the focused screen"];
  brk [label="break page and flash on every screen"];
  unplug [label="unplugged: its surfaces go away", {START}];
  plug -> out; out -> bar -> place -> niri; out -> wall; out -> hidpi; bar -> pop; bar -> brk; out -> unplug [style=dashed];
}}''',

"memory": f'''digraph G {{ {STYLE}
  key [label="Ctrl+Alt+Escape", {START}];
  sig [label="niri: pkill --signal SIGRTMIN+5 nbar"];
  read [label="nbar reads every app's memory\\n(app scopes in the user's cgroup:\\nmemory.current); skips niri-dots' own daemons"];
  ask [label="OSD: 'Close Firefox · 4.7 GB? Press again'\\n(4 s)"];
  again [label="pressed again within 4 s?", {ASK}];
  kill [label="systemctl --user kill --signal=SIGKILL <its scope>\\n(the whole app at once, even under memory pressure)"];
  done [label="OSD: 'Closed Firefox'", {START}];
  none [label="nothing happens", {START}];
  key -> sig -> read -> ask -> again; again -> kill [label="yes"]; again -> none [label="no"]; kill -> done;
}}''',

"lock": f'''digraph G {{ {STYLE}
  idle [label="no input", {START}];
  t1 [label="idle.lock_minutes passed?", {ASK}];
  lock [label="nidle starts nlock\\n(ext-session-lock: no bypass)"];
  t2 [label="idle.screen_off_minutes passed?", {ASK}];
  off [label="screens off\\n(any input wakes them)"];
  inhibit [label="an app inhibits idle (video)?\\nthen neither happens", {ASK}];
  sleep [label="suspend or lid closed", {START}];
  pfs [label="logind PrepareForSleep\\n(nidle holds a delay inhibitor)"];
  wait [label="nidle starts nlock and lets sleep go on\\nonce it is locked (3 s at most)"];
  unlock [label="password via PAM;\\nwrong tries and faillock countdown shown", {START}];
  idle -> inhibit; inhibit -> t1 [label="no"]; t1 -> lock [label="yes"]; inhibit -> t2 [label="no"]; t2 -> off [label="yes"];
  sleep -> pfs -> wait -> lock; lock -> unlock;
}}''',
}


def svg(name):
    dot = WORK / f"{name}.dot"
    dot.write_text(DIAGRAMS[name])
    s = run(["dot", "-Tsvg", str(dot)])
    return s[s.index("<svg"):]


# ── hand-written chapters ─────────────────────────────────────────────────────────────────────────────────────────
OVERVIEW = """
<p>niri-dots is a complete desktop for the <b>niri</b> scrolling Wayland compositor. Everything you see — the bar,
panels, notifications, wallpaper, lock screen, launcher, settings, screenshots and the rest — is a small C++ program
drawing with raw Wayland, cairo and pango. There is no toolkit, no shell framework and no JavaScript.</p>
<ul>
<li><b>Cheap to run.</b> Programs wait on events and redraw only when something changed. The tools you open
(launcher, settings, power menu, pickers) run only while open and cost nothing while closed.</li>
<li><b>One theme.</b> Every colour, font, size and switch lives in one file, <code>theme.conf</code>, which the
Settings window writes. The running programs and niri follow it live.</li>
<li><b>No machine-specific paths.</b> Locations come from <code>$HOME</code> and the XDG directories, hardware is
found at run time, and every value has an overridable default at the top of its program.</li>
<li><b>Modern, minimal look.</b> Quiet surfaces with a hairline border, one accent colour per view (the main action or
the active state), secondary buttons as plain text, single-line text that ends in "…" instead of wrapping.</li>
<li><b>Any screen.</b> Each view fits small screens, scales with the text size, draws crisply on scaled (HiDPI)
screens and appears on every connected display.</li>
</ul>
"""

MOUSE = [
    ("Top-right corner", "Rest the pointer there (panel.corner_delay, 200 ms): the side panel opens on that screen."),
    ("Left edge", "Push into it twice within tools.edge_window (1.2 s): the tools panel (screenshots, recording, transfer, compress)."),
    ("Top-left corner", "niri's own hot corner: the overview."),
    ("Panels after a hot zone", "Clicks are ignored for 450 ms, so a click meant for the app underneath doesn't hit a tile."),
    ("Bar: workspace dot", "Focus that workspace."),
    ("Bar: music", "Player popup (art, seek by click or drag, previous / play / next). Right click: next track."),
    ("Bar: network, Bluetooth", "Popups to switch, connect, pair or forget."),
    ("Bar: volume", "Click: audio popup (devices, per-app volume). Right click: mute. Wheel: ±5 %."),
    ("Bar: brightness", "Wheel: ±5 %."),
    ("Bar: clock", "Calendar (‹ › or the wheel change month, click the title for today)."),
    ("Bar: bell", "Notification history, Do Not Disturb, Clear all."),
    ("Bar: system monitor, battery, wellbeing", "Their popups (CPU / RAM / top processes, battery, screen time)."),
    ("Bar: power mode", "Cycle the power profile."),
    ("Bar: recording / transfer item", "Stop the recording / reopen the transfer window."),
    ("Notification card", "Click dismisses it."),
    ("Break card", "Click its buttons. Over a fullscreen app or game: Enter / Space for the accent button, Esc for the other."),
    ("Mod + wheel", "Workspace up / down (with Ctrl: move the column there)."),
    ("Interactive wallpaper", "The cursor and clicks stir it, on the bare desktop only."),
    ("Settings window", "Click a page; wheel scrolls the page or the sidebar; the search field filters every setting."),
]

SIGNALS = [
    ("SIGUSR1", "Hide / show the bar", "Mod+Q"),
    ("SIGUSR2", "Next bar style", "Mod+B"),
    ("SIGRTMIN+1", "Brightness changed: show the OSD", "brightness keys"),
    ("SIGRTMIN+2", "Game mode on / off", "Mod+Shift+G"),
    ("SIGRTMIN+3", "Side panel open / close", "Mod+Shift+C"),
    ("SIGRTMIN+4", "Game overlay on / off", "Mod+O"),
    ("SIGRTMIN+5", "Close the app using the most memory (press twice)", "Ctrl+Alt+Escape"),
    ("SIGRTMIN+6", "Lock / unlock switching away from current app", "Mod+K"),
    ("SIGRTMIN+7", "Show app-lock reminder OSD", "blocked keys while locked"),
]

MEMORY = """
<p>When RAM runs out, Linux has to take memory from somewhere. Without swap it can only drop file caches, so the
system slows to a crawl ("thrashing") before anything is killed. Settings &gt; Memory shows how this machine is set
up: RAM in use, swap, zram, and which out-of-memory killer is active.</p>
<table>
<tr><th>Option</th><th>What it does</th><th>How it feels</th></tr>
<tr><td>Kernel OOM killer</td><td>Always present. Acts only when memory is completely gone, then kills the process
with the highest badness score.</td><td>Often a long freeze first; sometimes it never comes back and you have to log
out or reboot.</td></tr>
<tr><td>systemd-oomd</td><td>Watches memory pressure (PSI) per cgroup. When pressure stays high it kills the
heaviest app's cgroup.</td><td>Acts early, before the freeze. Enable with
<code>sudo systemctl enable --now systemd-oomd</code>.</td></tr>
<tr><td>earlyoom</td><td>Kills the biggest process when free memory and swap drop below a threshold
(10 % by default).</td><td>Simple and predictable. Install it, then
<code>sudo systemctl enable --now earlyoom</code>.</td></tr>
<tr><td>Swap / zram</td><td>Gives the kernel room to move cold memory out. zram compresses it in RAM, so there is
no disk wear.</td><td>Delays the problem and smooths spikes; the OOM killers above still decide what dies.</td></tr>
</table>
<p><b>Your own key: Ctrl+Alt+Escape.</b> The first press names the app using the most memory in an OSD
("Close Firefox · 4.7 GB? Press again"); a second press within 4 seconds closes that app at once with
<code>systemctl --user kill --signal=SIGKILL</code> on its scope, which works even when the system is struggling.
niri-dots' own daemons are never picked. If you do nothing, nothing happens. This replaces logging out when an app
runs away. The flowchart is in the Flowcharts chapter.</p>
<p><b>Kernel keys</b> (nkeys lists them too): Alt+PrtSc+F asks the kernel's OOM killer to act now, Alt+PrtSc+R E I S U B
reboots safely. They need <code>kernel.sysrq</code> to allow them, for example <code>kernel.sysrq = 244</code> in
<code>/etc/sysctl.d/90-sysrq.conf</code>.</p>
"""

FILES = [
    ("$XDG_CONFIG_HOME/niri-dots/theme.conf", "Every setting (the Settings window writes it; hand edits are fine)."),
    ("$XDG_CONFIG_HOME/niri/config.kdl", "A link to the repo's niri/config.kdl (make config)."),
    ("$XDG_CONFIG_HOME/niri/niri-dots-theme.kdl", "Generated by nbar (or nsettings apply): colours, displays, refresh rate, animations."),
    ("$XDG_STATE_HOME/niri-dots/session", "Bluetooth, power profile, Do Not Disturb, camera and mic state, kept over reboots."),
    ("$XDG_STATE_HOME/niri-dots/screentime/", "One small file per day: seconds per app."),
    ("$XDG_STATE_HOME/niri-dots/battery-health", "One line a day for the health chart."),
    ("$XDG_STATE_HOME/nwall/current, live", "The wallpaper and the live wallpaper in use."),
    ("$XDG_STATE_HOME/nclip/", "Clipboard history (folder 0700, files 0600)."),
    ("$XDG_STATE_HOME/nlaunch/history", "How often each app was launched (ranking)."),
    ("$XDG_CACHE_HOME/nwall/", "Screen-size copies, thumbnails, colours, depth maps, video posters. Safe to clear (Settings > Storage)."),
    ("$XDG_CACHE_HOME/nbar/art", "Album art of songs that played."),
    ("$XDG_DATA_HOME/niri-dots/models", "The depth model for the subject-first transition (make -C depth model)."),
    ("$XDG_RUNTIME_DIR", "nclip.sock, ncopy-status, niri-dots-fps, nshot-rec.log (gone at logout)."),
    ("Pictures/Screenshots, Videos/Recordings", "Screenshots and recordings (from user-dirs.dirs)."),
]

NETWORK = """
<p>niri-dots goes online in two cases only: <b>nbar fetches album art</b> from the URL the music player reports
(http/https), and <b>make -C depth model</b> downloads the depth model once, when you run it. There is no telemetry
and no update check. Everything else talks to local services over D-Bus (NetworkManager, BlueZ, UPower, logind,
udisks2, MPRIS players, notifications, the tray) and to niri over its IPC socket.</p>
"""

PERF = [
    ("nbar (bar, panels, breaks, timer, saver)", "about 0.25 % of one core", "about 12 MB"),
    ("nwall, still wallpaper", "0", "about 8 MB"),
    ("nlive, live wallpaper while visible", "about 5 to 12 % of one core", "about 105 to 273 MB; about 1 MB after 30 s paused"),
    ("Interactive wallpapers (1080p)", "2.5 to 4.5 % CPU, 6 to 11 % GPU", "about 39 MB"),
    ("nidle", "0", "about 0.7 MB"),
    ("nclip", "0", "about 1.4 MB"),
    ("nnotify", "0", "about 4 MB"),
    ("ndepth, once per new wallpaper", "about 1.1 to 1.3 s", "415 MB peak, then exits"),
    ("Wallpaper transition frame (1080p)", "about 7.5 ms per frame", "about 30 MB while it runs"),
    ("Launcher, Settings, pickers, menus", "only while open", "freed when closed"),
]

TROUBLE = [
    ("Something looks stuck", "Power menu (Ctrl+Alt+Delete) > Restart dotfiles (D): niri reloads its config and the daemons restart."),
    ("An app eats all memory", "Ctrl+Alt+Escape, then again within 4 s (see Memory)."),
    ("Locked and nlock crashed", "From a TTY: WAYLAND_DISPLAY=wayland-1 XDG_RUNTIME_DIR=/run/user/$(id -u) nlock, then switch back."),
    ("niri config error", "niri validate -c ~/.config/niri/config.kdl shows the line."),
    ("Hand-edited theme.conf", "nsettings apply regenerates niri's include and reloads niri."),
    ("A new screen is placed wrong", "Settings > Displays: External display is left / right / above / below."),
    ("Live wallpaper glitches", "Settings > Live wallpaper > Hardware decoding off."),
    ("Break card over a game won't click", "Use Enter / Space or Esc: over fullscreen apps the card takes the keyboard."),
    ("Check a change before installing", "make test (self-tests) and make preview (every screen as PNGs, nothing on screen)."),
]


# ── assembling ────────────────────────────────────────────────────────────────────────────────────────────────────
PROGRAM_SECTIONS = [  # README section, sources whose usage comment is shown
    ("nbar", ["bar/nbar.cpp", "fps/nfps.cpp"]), ("nwall", ["wallpaper/nwall.cpp", "wallpaper/nlive.cpp", "depth/ndepth.cpp"]),
    ("nnotify", ["notify/nnotify.cpp"]), ("nidle", ["idle/nidle.cpp"]), ("nlock", ["lock/nlock.cpp"]),
    ("nclip", ["clipboard/nclip.cpp"]), ("Theme and nsettings", ["settings/nsettings.cpp"]), ("nlaunch", ["launcher/nlaunch.cpp"]),
    ("nkeys", ["keys/nkeys.cpp"]), ("npower", ["power/npower.cpp"]), ("nshot", ["screenshot/nshot.cpp"]),
    ("ncopy", ["copy/ncopy.cpp"]), ("SDDM login screen", ["sddm/nsddm.cpp"]),
]


def table(head, rows, cls=""):
    h = "".join(f"<th>{esc(c)}</th>" for c in head)
    b = "".join("<tr>" + "".join(f"<td>{inline(esc(c))}</td>" for c in r) + "</tr>" for r in rows)
    return f'<table class="{cls}"><tr>{h}</tr>{b}</table>'


def structure():
    rows = []
    for d in sorted(p for p in ROOT.iterdir() if p.is_dir() and not p.name.startswith(".")):
        srcs = sorted(d.glob("*.cpp")) + sorted(d.glob("*.hpp"))
        first = ""
        for s in srcs:
            if s.name.endswith("_test.cpp"): continue
            c = usage_comment(s.relative_to(ROOT))
            if c: first = c.splitlines()[0]; break
        if not first and (d / "Makefile").exists():
            m = (d / "Makefile").read_text().splitlines()[0]
            first = m.lstrip("# ")
        rows.append((d.name + "/", ", ".join(s.name for s in srcs if not s.name.endswith("_test.cpp")) or "—", first))
    return table(["Folder", "Sources", "What it is"], rows, "small")


def common_headers():
    rows = []
    for h in sorted((ROOT / "common").glob("*.hpp")):
        c = usage_comment(h.relative_to(ROOT))
        rows.append((h.name, c.splitlines()[0] if c else ""))
    return table(["Header", "What it gives every program"], rows, "small")


def main():
    readme = readme_sections()
    commit = run(["git", "-C", str(ROOT), "log", "-1", "--format=%h · %cs"]).strip()
    chapters = []  # (id, title, html)

    chapters.append(("overview", "Overview", OVERVIEW + "<h3>Components</h3>" + markdown(readme.get("intro", []))))
    chapters.append(("structure", "Repository structure",
        "<p>Each folder builds on its own (<code>make -C folder</code>); the top Makefile builds them all.</p>"
        + structure() + "<h3>Shared headers (common/)</h3>" + common_headers()))
    chapters.append(("architecture", "Architecture",
        "<p>How the programs, niri, the theme file and the system services connect.</p>" + svg("architecture")
        + '<div class="flow" style="break-before: page"><h3>A setting changes</h3>' + svg("theme") + "</div>"))
    chapters.append(("startup", "Login and startup", svg("startup")))

    progs = ""
    for name, srcs in PROGRAM_SECTIONS:
        if name not in readme: continue
        progs += f'<h3 id="p-{esc(name)}">{esc(name)}</h3>' + markdown(readme[name])
        for s in srcs:
            if (ROOT / s).exists(): progs += f'<div class="usage"><span>{esc(s)}</span><pre>{esc(usage_comment(s))}</pre></div>'
    chapters.append(("programs", "Programs", progs))

    flows = [("wallpaper", "Wallpaper change"), ("live", "Live wallpaper pausing"), ("breaks", "Break reminders"),
             ("zones", "Hot corner and left edge"), ("timer", "Timer"), ("saver", "Battery saver"),
             ("screens", "Several screens and hot-plug"), ("lock", "Idle, sleep and lock"),
             ("memory", "Close the app using the most memory")]
    chapters.append(("flowcharts", "Flowcharts", "".join(f'<div class="flow"><h3>{t}</h3>{svg(n)}</div>' for n, t in flows)))

    keys = "<p>Mod is the Super (Windows) key. Read from niri/config.kdl; nkeys (Mod+Slash) lists keybinds and nkeys --scripts (Mod+S) lists local custom scripts.</p>"
    for sec, rows in keybinds():
        keys += f"<h3>{esc(sec)}</h3>" + table(["Keys", "Does", "Note"], rows, "keys")
    keys += "<h3>Signals nbar answers</h3><p>Keys reach nbar as signals (<code>pkill --signal … -x nbar</code>).</p>" \
        + table(["Signal", "Does", "Sent by"], SIGNALS, "small")
    chapters.append(("keys", "Keyboard", keys))
    chapters.append(("mouse", "Mouse and hot zones", table(["Where", "What happens"], MOUSE) + svg("zones")))

    st = """<p>Mod+Comma opens Settings. Pages sit in six groups in the sidebar. Every change is saved at once.</p>
<ul><li><b>Search:</b> click the field, or press <code>/</code> or Ctrl+F, and type. Results show the setting with its page
and section; Enter or a click opens the page at that row and lights it. Esc clears, Esc again leaves the field.</li>
<li><b>Keyboard:</b> ↑↓ or j / k move between pages, → enters a page, ↑↓ move between its controls, ←→ change one,
Esc goes back, q closes.</li></ul>"""
    for group, pages in settings_index():
        st += f'<h3 class="group">{esc(group)}</h3>'
        for page, cards in pages:
            st += f'<div class="page"><h4>{esc(page)}</h4>'
            for card, rows in cards:
                if card: st += f'<div class="card">{esc(card)}</div>'
                if rows: st += "<ul class='rows'>" + "".join(
                    f"<li><b>{esc(t)}</b>" + (f" — {esc(d)}" if d else "") + "</li>" for t, d in rows) + "</ul>"
            st += "</div>"
    chapters.append(("settings", "Settings window", st))

    chapters.append(("theme", "theme.conf reference",
        "<p>Every key with its default, exactly as Settings writes it. Missing keys take these defaults; "
        "<code>output.NAME.*</code> lines appear once a display was set up.</p>"
        + table(["Key", "Default", "Notes"], default_theme(), "small mono")))
    chapters.append(("memory", "Memory and the OOM killer", MEMORY))
    chapters.append(("files", "Files and network", table(["Where", "What"], FILES, "small") + NETWORK))
    chapters.append(("performance", "Performance",
        "<p>Measured on a mid-range laptop at 1080p (60 s samples of /proc, at the lowest priority). "
        "Your numbers will differ with hardware and use.</p>" + table(["Part", "CPU", "Memory"], PERF, "small")))
    build = markdown(readme.get("Install", []))
    chapters.append(("build", "Build, install and troubleshooting", build + "<h3>Troubleshooting</h3>"
        + table(["Problem", "What to do"], TROUBLE, "small")))

    chapters.append(("credits", "Credits and licences", markdown(readme.get("Credits and licences", []))))
    toc = "".join(f'<li><a href="#{cid}">{esc(t)}</a></li>' for cid, t, _ in chapters)
    body = "".join(f'<section id="{cid}"><h2>{esc(t)}</h2>{h}</section>' for cid, t, h in chapters)
    doc = f"""<!doctype html><html><head><meta charset="utf-8"><title>niri-dots guide</title><style>{CSS}</style></head><body>
<div class="cover"><h1>niri-dots</h1><p class="sub">The complete guide: structure, programs, flowcharts, every key,
every setting.</p><p class="meta">Generated from the repository · {esc(commit)} · {datetime.date.today():%d %B %Y}</p>
<ol class="toc">{toc}</ol></div>{body}</body></html>"""

    # the repo is public: nothing from this machine may end up in the PDF
    home, user, host = str(pathlib.Path.home()), getpass.getuser(), socket.gethostname()
    for bad in (home, "/home/", f"/run/user/{os.getuid()}") + ((user,) if len(user) > 2 else ()) + ((host,) if len(host) > 2 else ()):
        if re.search(re.escape(bad) if "/" in bad else rf"\b{re.escape(bad)}\b", doc):
            sys.exit(f"refusing to write the PDF: it contains {bad!r}")

    page = WORK / "guide.html"
    page.write_text(doc)
    subprocess.run(["chromium", "--headless", "--disable-gpu", "--no-pdf-header-footer", f"--print-to-pdf={OUT}",
                    page.as_uri()], check=True, capture_output=True)
    print(OUT)


CSS = """
@page { size: A4; margin: 16mm 15mm 18mm;
  @bottom-center { content: counter(page); font: 9px sans-serif; color: #888; } }
body { font: 10.5px/1.5 "Inter", "Noto Sans", "DejaVu Sans", sans-serif; color: #1d1f24; }
h1, h2, h3, h4 { font-family: "JetBrainsMono Nerd Font Propo", "JetBrains Mono", monospace; font-weight: 700; }
h1 { font-size: 46px; margin: 0 0 6px; }
h2 { font-size: 22px; margin: 0 0 10px; padding-bottom: 6px; border-bottom: 1px solid #e3e5ea; }
h3 { font-size: 14px; margin: 18px 0 6px; break-after: avoid; }
h4 { font-size: 12px; margin: 10px 0 4px; }
section { break-before: page; }
.cover { padding-top: 70px; }
.sub { font-size: 15px; color: #4a4f59; max-width: 520px; }
.meta { color: #8a8f99; margin-bottom: 36px; }
.toc { columns: 2; font-size: 12px; line-height: 2; }
.toc a { color: #3d4fd0; text-decoration: none; }
code { font: 9.5px "JetBrains Mono", monospace; background: #f1f2f5; padding: 0 3px; border-radius: 3px; }
pre { font: 9px/1.45 "JetBrains Mono", monospace; background: #f6f7f9; border: 1px solid #e6e8ec; border-radius: 6px;
  padding: 8px 10px; white-space: pre-wrap; }
table { border-collapse: collapse; width: 100%; margin: 6px 0 12px; }
th { text-align: left; font-size: 9px; letter-spacing: .06em; text-transform: uppercase; color: #7a7f89; padding: 4px 6px;
  border-bottom: 1px solid #d9dce2; }
td { padding: 4px 6px; border-bottom: 1px solid #eceef1; vertical-align: top; }
tr { break-inside: avoid; }
table.small td { font-size: 9.5px; }
table.mono td:first-child, table.mono td:nth-child(2), table.keys td:first-child { font-family: "JetBrains Mono", monospace; font-size: 9px; white-space: nowrap; }
.usage span { font: 9px "JetBrains Mono", monospace; color: #7a7f89; }
.flow { break-inside: avoid; margin-bottom: 14px; }
svg { max-width: 100%; height: auto; display: block; margin: 6px auto 10px; }
img { max-width: 100%; height: auto; display: block; margin: 6px auto; border-radius: 6px; }
.flow svg { max-height: 225mm; }
h3.group { font-size: 11px; letter-spacing: .12em; color: #7a7f89; margin-top: 22px; }
.page { break-inside: avoid; border: 1px solid #e6e8ec; border-radius: 8px; padding: 2px 12px 8px; margin-bottom: 10px; }
.card { font-size: 8.5px; letter-spacing: .1em; text-transform: uppercase; color: #8a8f99; margin: 8px 0 2px; }
ul.rows { margin: 0; padding-left: 14px; }
ul.rows li { font-size: 9.5px; }
"""

if __name__ == "__main__":
    main()
