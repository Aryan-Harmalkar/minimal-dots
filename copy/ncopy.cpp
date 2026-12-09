// ncopy: copy or move files and folders between drives for niri-dots (Tools panel > Transfer files).
//   ncopy               the window: pick files and folders, a destination, copy or move, confirm, watch progress
//   ncopy compress      the same window for compressing: photos to JPEG / PNG, videos to H.265, the rest to .zip
//   ncopy run JOBFILE   the job itself, started detached by the window so it keeps going when the window closes.
//                       Transfer: rsync, flush to disk, verify against the source, on a move delete verified originals.
//                       Compress: originals are never touched; outputs go next to them or into a chosen folder
//   ncopy --preview DIR the window's screens as PNGs with sample data
// Progress is written to $XDG_RUNTIME_DIR/ncopy-status (JSON), read by the window and the bar.
#include <cairo.h>
#include <pango/pangocairo.h>
#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "shm.hpp"
#include "wheel.hpp"
#include "font.hpp"
#include "theme.hpp"
#include "hidpi.hpp"
#include "xdg.hpp"
#define namespace namespace_  // the generated header uses a C++ keyword as a parameter name
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <spawn.h>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <unistd.h>

using json = nlohmann::json;
namespace fs = std::filesystem;
extern char** environ;
constexpr long fat_magic = 0x4d44, exfat_magic = 0x2011bab0;  // statfs f_type of vfat / exfat

// ── config: every text, text size and pixel size lives here (colours: common/theme.hpp) ──
enum Phase { SCAN, MOVE_FAST, COPY, FLUSH, VERIFY, CLEANUP, DONE, FAILED, CANCELLED, COMPRESS, PACK, PHASE_COUNT };
enum Conflict { REPLACE, SKIP, NEWER };
enum Quality { LOSSLESS, VISUAL, SMALL, QUALITY_COUNT };

struct Strings {
    std::string app = "Transfer files", title = "Transfer files";
    std::string from = "FROM", to = "TO", mode = "Mode", modes[2] = {"Copy", "Move"};
    std::string add = "Add files and folders…", choose = "Choose…", nothing = "Nothing selected yet",
                no_dest = "No destination chosen", folder = "Folder", free_fmt = "%s free";
    std::string next = "Next", back = "Back", cancel = "Cancel", start = "Start", hide = "Hide", close = "Close";
    std::string summary_fmt = "%d items", unknown = "–";
    std::string ready[2] = {"Ready to copy", "Ready to move"};
    std::string totals_fmt = "%s in %llu files", to_fmt = "to %s";
    std::string exist_fmt = "%llu files already exist at the destination", conflicts[3] = {"Replace", "Skip", "Keep newer"};
    std::string move_note = "Originals are deleted only after every copied file has been verified.";
    std::string no_space_fmt = "Not enough space: needs %s, %s free", inside = "The destination is inside one of the items",
                same_name = "Two items have the same name", same_place = "The items are already in that folder";
    std::string phases[PHASE_COUNT] = {"Scanning…", "Moving…", "Copying…", "Writing to disk…", "Verifying…",
                                       "Deleting originals…", "Done", "Failed", "Cancelled", "Compressing…", "Packing into .zip…"};
    // compress
    std::string c_title = "Compress files", save_to = "SAVE TO", same_folder = "Same folder as each item", quality = "Quality";
    std::string qualities[QUALITY_COUNT] = {"Lossless", "Visually lossless", "Small"};
    std::string quality_desc[QUALITY_COUNT] = {"Nothing changes, smaller only where it can be",
                                               "Looks the same, photos about 5–10× smaller", "Smallest, photos resized, slight loss"};
    std::string c_ready = "Ready to compress", c_totals_fmt = "%s in %llu files";
    std::string c_photos_fmt = "%llu photos → JPEG / PNG", c_videos_fmt = "%llu videos → H.265 MP4",
                c_videos_kept_fmt = "%llu videos kept as they are (no lossless saving)", c_other_fmt = "%llu folders and other files → .zip";
    std::string c_next_to = "Saved next to the originals", c_into_fmt = "Saved in %s", c_note = "Originals are never changed.";
    std::string not_writable = "Can't write to that folder";
    std::string size = "Size", processed = "Processed", size_fmt = "%s → %s", saved_fmt = "%s → %s (−%d%%)";
    std::string c_done_fmt = "%llu items: %s → %s", c_kept_fmt = "; %d kept as they were (already small or unreadable)";
    std::string suffix = "-compressed";
    std::string speed = "Speed", left = "Time left", done_bytes = "Transferred", files = "Files", current = "Now";
    std::string of_fmt = "%s of %s", files_fmt = "%llu of %llu", flush_fmt = "%s left to write";
    std::string confirm_cancel = "Click again to cancel";
    std::string done_body[2] = {"%s copied and verified", "%s moved and verified"}, fast_body = "%s moved";
    std::string verify_fail_fmt = "%llu files differ after copying; originals kept", cancelled_body = "Stopped; nothing was deleted";
    std::string browse_title[2] = {"Add files and folders", "Choose the destination"};
    std::string add_sel_fmt = "Add %zu", use_folder = "Use this folder", selected_fmt = "%zu selected", hidden = "Hidden";
    std::string empty_dir = "Empty folder", unreadable = "Can't open this folder", mount_failed = "Couldn't open the drive: %s";
    std::string drive_fmt = "%s drive";
    std::string places[7] = {"Home", "Desktop", "Documents", "Downloads", "Pictures", "Videos", "Music"};
    std::string root = "Computer";
    std::string i_zip = "󰗄", i_photo = "󰋩", i_video = "󰕧";
    std::string i_folder = "󰉋", i_file = "󰈔", i_up = "󰁝", i_drive = "󰋊", i_home = "󰋜", i_root = "󰋊",
                i_on = "󰄵", i_off = "󰄱", i_usb = "󰕓", i_remove = "󰅖", i_arrow = "󰁔", i_ok = "󰄬", i_fail = "󰅚";
} txt;

struct Config {
    int win_w = 860, win_h = 600;
    int screen_margin = 24;  // a small screen: the window shrinks to keep this much free around it
    int pad = 28, gap = 18, radius = 18, card_radius = 14, line_w = 1;
    int row_h = 40, list_row_h = 34, header_h = 30, from_rows = 5, btn_h = 32, btn_pad = 16, seg_h = 30, seg_pad = 14;
    int side_w = 190, check_w = 30, icon_w = 28, size_w = 90, bar_h = 8, stat_h = 56;
    double title_pt = 15, label_pt = 10.5, small_pt = 8.5, value_pt = 9.5, icon_pt = 12, big_pt = 22;
    double card_alpha = 0.55, dim = 0.55;
    int scroll_step = 3;          // list rows per wheel notch
    int ui_tick_ms = 250;         // window refresh while a transfer runs
    int status_ms = 300;          // how often the worker writes the status file
    int confirm_s = 4;            // a Cancel click stays armed this long
    size_t verify_chunk = 1 << 20;
    int rate_window_ms = 3000;    // speed and time left: average over this much of the recent past
    int notify_ms = 8000;
    std::string status_file = "ncopy-status", job_file = "ncopy-job.json", log_file = "ncopy-tool.log", lock_file = "ncopy.lock";
    std::string rsync = "rsync";
    // compress: tools found on $PATH, settings per quality (lossless, visually lossless, small)
    std::string magick = "magick", jpegtran = "jpegtran", optipng = "optipng", pngquant = "pngquant", ffmpeg = "ffmpeg",
                ffprobe = "ffprobe", zip = "zip";
    std::vector<std::string> photo_exts = {".jpg", ".jpeg", ".heic", ".heif", ".webp", ".tif", ".tiff", ".bmp"};
    std::vector<std::string> lossless_photo_exts = {".jpg", ".jpeg", ".tif", ".tiff", ".bmp"};  // the rest have no lossless saving
    std::vector<std::string> video_exts = {".mp4", ".mkv", ".mov", ".avi", ".webm", ".m4v", ".3gp", ".wmv"};
    int jpeg_q[QUALITY_COUNT] = {0, 82, 72};
    std::string png_q[QUALITY_COUNT] = {"", "80-95", "60-80"};
    std::string small_px = "2560x2560>";       // "Small" photos fit in this box
    int video_crf[QUALITY_COUNT] = {0, 23, 28};
    std::string video_preset = "medium", audio_rate = "160k", small_video = "scale=-2:'min(1080,ih)'";
    std::string zip_store = ".jpg:.jpeg:.png:.gif:.heic:.webp:.avif:.mp4:.mkv:.mov:.webm:.mp3:.m4a:.ogg:.opus:.zip:.gz:.xz:.zst:.7z";
    int compress_nice = 10;    // encoders run below the desktop's priority
    std::vector<std::string> mount_roots = {"/run/media", "/media", "/mnt"};  // drives shown in the sidebar
} cfg;

// Sizes that hold text grow with font.scale above 100 % (common/font.hpp).
void fit_sizes() {
    static const Config d = cfg;
    grow_sizes({{&cfg.win_w, d.win_w}, {&cfg.win_h, d.win_h}, {&cfg.pad, d.pad}, {&cfg.gap, d.gap}, {&cfg.row_h, d.row_h}, {&cfg.list_row_h, d.list_row_h}, {&cfg.header_h, d.header_h}, {&cfg.btn_h, d.btn_h}, {&cfg.btn_pad, d.btn_pad}, {&cfg.seg_h, d.seg_h}, {&cfg.seg_pad, d.seg_pad}, {&cfg.side_w, d.side_w}, {&cfg.check_w, d.check_w}, {&cfg.icon_w, d.icon_w}, {&cfg.size_w, d.size_w}, {&cfg.stat_h, d.stat_h}});
}

// ── formatting ───────────────────────────────────────────────────────────────
std::string fmt(const char* f, auto... a) { char b[512]; snprintf(b, sizeof b, f, a...); return b; }

std::string fmt_bytes(double b) {
    const char* u[] = {"B", "KB", "MB", "GB", "TB"};
    int i = 0;
    while (b >= 1024 && i < 4) { b /= 1024; i++; }
    return i == 0 ? fmt("%.0f B", b) : fmt(b < 10 ? "%.2f %s" : b < 100 ? "%.1f %s" : "%.0f %s", b, u[i]);
}

std::string fmt_eta(double s) {
    if (s < 0 || s > 360000) return "–";
    long t = long(s + 0.5);
    return t >= 3600 ? fmt("%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60) : fmt("%ld:%02ld", t / 60, t % 60);
}

int64_t mono_ms() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
std::string runtime(const std::string& f) { return runtime_dir() + "/" + f; }

// ── files ────────────────────────────────────────────────────────────────────
struct Entry { std::string name; bool dir; uint64_t size; };

std::vector<Entry> list_dir(const std::string& path, bool hidden, bool dirs_only, bool& ok) {
    std::vector<Entry> v;
    std::error_code ec;
    fs::directory_iterator it(path, fs::directory_options::skip_permission_denied, ec);
    ok = !ec;
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::string n = it->path().filename();
        if (!hidden && n[0] == '.') continue;
        std::error_code e2;
        bool d = it->is_directory(e2);
        if (dirs_only && !d) continue;
        v.push_back({n, d, d ? 0 : uint64_t(it->is_regular_file(e2) ? it->file_size(e2) : 0)});
    }
    std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) {
        if (a.dir != b.dir) return a.dir;
        return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    return v;
}

struct Scan { uint64_t bytes = 0, files = 0, existing = 0; };

// Every regular file and symlink under the sources, its path relative to the destination, and whether it exists there.
void walk(const std::vector<std::string>& sources, const std::function<void(const fs::path& src, const std::string& rel)>& f) {
    for (auto& s : sources) {
        fs::path sp(s);
        std::string top = sp.filename();
        std::error_code ec;
        if (!fs::is_directory(fs::symlink_status(sp, ec))) { f(sp, top); continue; }
        for (fs::recursive_directory_iterator it(sp, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (it->is_directory(e2) && !it->is_symlink(e2)) continue;
            f(it->path(), top + "/" + fs::relative(it->path(), sp, e2).string());
        }
    }
}

Scan scan(const std::vector<std::string>& sources, const std::string& dest) {
    Scan r;
    walk(sources, [&](const fs::path& p, const std::string& rel) {
        struct stat st;
        if (lstat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) r.bytes += st.st_size;
        r.files++;
        if (lstat((dest + "/" + rel).c_str(), &st) == 0) r.existing++;
    });
    return r;
}

uint64_t free_bytes(const std::string& dir) { struct statvfs v; return statvfs(dir.c_str(), &v) == 0 ? uint64_t(v.f_bavail) * v.f_frsize : 0; }

bool inside(const std::string& path, const std::string& dir) {  // path is dir or below it
    std::error_code ec;
    std::string p = fs::weakly_canonical(path, ec).string(), d = fs::weakly_canonical(dir, ec).string();
    return p == d || p.rfind(d + "/", 0) == 0;
}

// What stops a transfer before it starts; empty = fine.
std::string problem(const std::vector<std::string>& sources, const std::string& dest, const Scan& sc, bool move) {
    std::set<std::string> names;
    for (auto& s : sources) {
        if (s.size() > 1 && inside(dest, s) && fs::is_directory(s)) return txt.inside;
        if (!names.insert(fs::path(s).filename()).second) return txt.same_name;
        if (fs::path(s).parent_path() == fs::path(dest)) return txt.same_place;
    }
    uint64_t freeb = free_bytes(dest);
    bool same_dev = true;
    struct stat a, b;
    for (auto& s : sources) same_dev = same_dev && stat(s.c_str(), &a) == 0 && stat(dest.c_str(), &b) == 0 && a.st_dev == b.st_dev;
    if (!(move && same_dev) && sc.bytes > freeb) return fmt(txt.no_space_fmt.c_str(), fmt_bytes(sc.bytes).c_str(), fmt_bytes(freeb).c_str());
    return "";
}

struct Place { std::string name, icon, path, obj; };  // obj: udisks object of a drive not mounted yet

// Plugged-in drives from udisks (mounted or not), without the internal ones it marks as system or hidden.
void add_drives(std::vector<Place>& v) {
    using Props = std::map<std::string, sdbus::Variant>;
    std::map<sdbus::ObjectPath, std::map<std::string, Props>> objs;
    try {
        auto bus = sdbus::createSystemBusConnection();
        auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.UDisks2"}, sdbus::ObjectPath{"/org/freedesktop/UDisks2"});
        p->callMethod("GetManagedObjects").onInterface("org.freedesktop.DBus.ObjectManager").storeResultsTo(objs);
    } catch (const sdbus::Error& e) { fprintf(stderr, "ncopy: udisks: %s\n", e.what()); return; }
    for (auto& [path, ifs] : objs) {
        auto b = ifs.find("org.freedesktop.UDisks2.Block"), f = ifs.find("org.freedesktop.UDisks2.Filesystem");
        if (b == ifs.end() || f == ifs.end()) continue;
        try {
            auto& bp = b->second;
            if (bp.at("HintIgnore").get<bool>() || bp.at("HintSystem").get<bool>()) continue;
            std::string label = bp.at("IdLabel").get<std::string>(), mp;
            auto mps = f->second.at("MountPoints").get<std::vector<std::vector<uint8_t>>>();
            if (!mps.empty()) mp = std::string(mps[0].begin(), std::find(mps[0].begin(), mps[0].end(), 0));
            if (label.empty()) label = fmt(txt.drive_fmt.c_str(), fmt_bytes(bp.at("Size").get<uint64_t>()).c_str());
            v.push_back({label, txt.i_usb, mp, mp.empty() ? std::string(path) : ""});
        } catch (const std::exception&) {}  // a property missing: not a drive we can show
    }
}

std::string mount_drive(const std::string& obj, std::string& err) {  // udisks mounts it for the session user
    std::string mp;
    try {
        auto bus = sdbus::createSystemBusConnection();
        auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.UDisks2"}, sdbus::ObjectPath{obj});
        p->callMethod("Mount").onInterface("org.freedesktop.UDisks2.Filesystem").withArguments(std::map<std::string, sdbus::Variant>{}).storeResultsTo(mp);
    } catch (const sdbus::Error& e) { err = e.getMessage(); }
    return mp;
}

std::vector<Place> places() {
    std::vector<Place> v = {{txt.places[0], txt.i_home, home_dir(), ""}};
    const char* keys[] = {"DESKTOP", "DOCUMENTS", "DOWNLOAD", "PICTURES", "VIDEOS", "MUSIC"};
    const char* defs[] = {"Desktop", "Documents", "Downloads", "Pictures", "Videos", "Music"};
    for (int i = 0; i < 6; i++) {
        std::string d = user_dir(keys[i], defs[i]);
        if (fs::is_directory(d) && d != home_dir()) v.push_back({txt.places[i + 1], txt.i_folder, d, ""});
    }
    add_drives(v);
    std::ifstream m("/proc/self/mounts");
    for (std::string dev, mp, rest; m >> dev >> mp && std::getline(m, rest);)
        for (auto& r : cfg.mount_roots)
            if (mp.rfind(r + "/", 0) == 0 && std::none_of(v.begin(), v.end(), [&](const Place& p) { return p.path == mp; }))
                v.push_back({fs::path(mp).filename(), txt.i_drive, mp, ""});
    v.push_back({txt.root, txt.i_root, "/", ""});
    return v;
}

// ── status shared by the worker, the window and the bar ──────────────────────
struct Status {
    pid_t pid = 0;
    int phase = SCAN;
    bool move = false, compress = false;
    uint64_t done = 0, total = 0, files_done = 0, files_total = 0, out = 0;  // out: compressed bytes written
    std::string speed, eta, current, error, dest;
};

void write_status(const Status& s) {
    json j = {{"pid", s.pid}, {"phase", s.phase}, {"move", s.move}, {"done", s.done}, {"total", s.total},
              {"files_done", s.files_done}, {"files_total", s.files_total}, {"speed", s.speed}, {"eta", s.eta},
              {"current", s.current}, {"error", s.error}, {"dest", s.dest}, {"compress", s.compress}, {"out", s.out}};
    std::string p = runtime(cfg.status_file), tmp = p + ".tmp";
    { std::ofstream o(tmp); o << j.dump(-1, ' ', false, json::error_handler_t::replace); }
    std::rename(tmp.c_str(), p.c_str());
}

bool read_status(Status& s) {
    std::ifstream f(runtime(cfg.status_file));
    json j = json::parse(f, nullptr, false);
    if (!j.is_object()) return false;
    s.pid = j.value("pid", 0); s.phase = std::clamp(j.value("phase", 0), 0, PHASE_COUNT - 1); s.move = j.value("move", false);
    s.done = j.value("done", 0ULL); s.total = j.value("total", 0ULL);
    s.files_done = j.value("files_done", 0ULL); s.files_total = j.value("files_total", 0ULL);
    s.speed = j.value("speed", ""); s.eta = j.value("eta", ""); s.current = j.value("current", "");
    s.error = j.value("error", ""); s.dest = j.value("dest", "");
    s.compress = j.value("compress", false); s.out = j.value("out", 0ULL);
    return true;
}

bool finished(int phase) { return phase == DONE || phase == FAILED || phase == CANCELLED; }

// One rsync --info=progress2 line: "  1,234,567  45%   12.34MB/s    0:01:23 (xfr#3, to-chk=10/20)".
bool parse_progress(const std::string& line, Status& s) {
    size_t i = line.find_first_not_of(' ');
    if (i == std::string::npos || !isdigit((unsigned char)line[i])) return false;
    std::string bytes, pct, speed, eta;
    std::istringstream is(line);
    if (!(is >> bytes >> pct >> speed >> eta) || pct.back() != '%') return false;
    bytes.erase(std::remove(bytes.begin(), bytes.end(), ','), bytes.end());
    s.done = std::stoull(bytes);
    s.speed = speed;
    s.eta = eta;
    if (size_t x = line.find("xfr#"); x != std::string::npos) s.files_done = std::stoull(line.substr(x + 4));
    return true;
}

// Bytes per second over the last rate_window_ms, from (time, bytes so far) samples.
struct Rate {
    std::vector<std::pair<int64_t, uint64_t>> s;
    double add(int64_t t, uint64_t bytes) {
        s.push_back({t, bytes});
        while (s.size() > 2 && t - s[1].first >= cfg.rate_window_ms) s.erase(s.begin());
        int64_t dt = s.back().first - s.front().first;
        return dt > 0 && s.back().second >= s.front().second ? (s.back().second - s.front().second) * 1000.0 / dt : 0;
    }
};

void set_rate(Status& st, double rate) {
    st.speed = rate > 0 ? fmt_bytes(rate) + "/s" : "";
    st.eta = rate > 0 ? fmt_eta((st.total - std::min(st.done, st.total)) / rate) : "";
}

// Bytes the kernel has written to the drive holding `dir` (its block device's counter), or -1 when it has none
// (network, btrfs subvolumes...). This is what really reached the drive, not what sits in the page cache.
int64_t disk_written(const std::string& dir) {
    struct stat st;
    if (stat(dir.c_str(), &st) != 0) return -1;
    std::ifstream f("/sys/dev/block/" + std::to_string(major(st.st_dev)) + ":" + std::to_string(minor(st.st_dev)) + "/stat");
    uint64_t v[7];
    for (auto& x : v) if (!(f >> x)) return -1;
    return int64_t(v[6]) * 512;  // field 7: sectors written
}

// ── worker ───────────────────────────────────────────────────────────────────
volatile sig_atomic_t stop_requested;
pid_t child;
bool quiet;  // self-test: no notifications

void notify(const std::string& summary, const std::string& body) {
    if (quiet) return;
    try {
        auto bus = sdbus::createSessionBusConnection();
        auto n = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.Notifications"}, sdbus::ObjectPath{"/org/freedesktop/Notifications"});
        uint32_t id;
        n->callMethod("Notify").onInterface("org.freedesktop.Notifications")
            .withArguments(txt.app, uint32_t(0), std::string(), summary, body, std::vector<std::string>{},
                           std::map<std::string, sdbus::Variant>{}, int32_t(cfg.notify_ms))
            .storeResultsTo(id);
    } catch (const sdbus::Error& e) { fprintf(stderr, "ncopy: notify: %s\n", e.what()); }
}

bool same_file(const std::string& a, const std::string& b, Status& st, Rate& rate) {  // byte compare, dest read from disk
    int fa = open(a.c_str(), O_RDONLY | O_CLOEXEC), fb = open(b.c_str(), O_RDONLY | O_CLOEXEC);
    bool same = fa >= 0 && fb >= 0;
    if (fb >= 0) posix_fadvise(fb, 0, 0, POSIX_FADV_DONTNEED);  // clean after syncfs: drop it so the read hits the disk
    std::vector<char> ba(cfg.verify_chunk), bb(cfg.verify_chunk);
    int64_t last = 0;
    while (same && !stop_requested) {
        ssize_t na = read(fa, ba.data(), ba.size()), nb = na > 0 ? read(fb, bb.data(), na) : read(fb, bb.data(), 1);
        if (na < 0 || nb != std::max<ssize_t>(na, 0) || (na > 0 && memcmp(ba.data(), bb.data(), na))) same = false;
        if (na <= 0) break;
        st.done += na;
        if (int64_t now = mono_ms(); now - last >= cfg.status_ms) {
            last = now;
            set_rate(st, rate.add(now, st.done));
            write_status(st);
        }
    }
    if (fa >= 0) close(fa);
    if (fb >= 0) close(fb);
    return same;
}

uint64_t dirty_bytes() {  // data still waiting to reach a disk, system-wide
    std::ifstream f("/proc/meminfo");
    uint64_t sum = 0;
    for (std::string k; f >> k;) {
        uint64_t v;
        f >> v;
        if (k == "Dirty:" || k == "Writeback:") sum += v * 1024;
        f.ignore(64, '\n');
    }
    return sum;
}

// Runs a tool with stdout read line by line (split on \r or \n) and stderr in the log; on_tick runs every status_ms.
// Returns its exit status (128 + signal when killed, -1 when it could not start). A cancel request stops it.
int run_tool(const std::vector<std::string>& args, const std::string& cwd, const std::function<void(const std::string&)>& on_line,
             const std::function<void()>& on_tick) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    int out[2];
    if (pipe2(out, O_CLOEXEC) != 0) return -1;
    std::string log = runtime(cfg.log_file);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, out[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (!cwd.empty()) posix_spawn_file_actions_addchdir_np(&fa, cwd.c_str());
    int rc = posix_spawnp(&child, args[0].c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(out[1]);
    if (rc != 0) { close(out[0]); child = 0; std::ofstream(log) << args[0] << ": " << strerror(rc) << "\n"; return -1; }
    std::string buf;
    char b[4096];
    int64_t last = 0;
    for (bool open_ = true; open_;) {
        pollfd pf{out[0], POLLIN, 0};
        if (poll(&pf, 1, cfg.status_ms) > 0) {
            ssize_t n = read(out[0], b, sizeof b);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) open_ = false;
            else buf.append(b, n);
            for (size_t e; (e = buf.find_first_of("\r\n")) != std::string::npos; buf.erase(0, e + 1))
                if (e > 0) on_line(buf.substr(0, e));
        }
        if (int64_t now = mono_ms(); now - last >= cfg.status_ms) { last = now; on_tick(); }
    }
    close(out[0]);
    int ws = 0;
    waitpid(child, &ws, 0);
    child = 0;
    return WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
}

std::string last_log_line() {
    std::ifstream lf(runtime(cfg.log_file));
    std::string l, last;
    while (std::getline(lf, l)) if (!l.empty()) last = l;
    return last;
}

int run_compress(const json& job);

int run_job(const std::string& job_path) {
    std::ifstream jf(job_path);
    json job = json::parse(jf, nullptr, false);
    if (!job.is_object()) return 2;
    if (job.value("compress", false)) return run_compress(job);
    std::vector<std::string> sources = job.value("sources", std::vector<std::string>{});
    std::string dest = job.value("dest", "");
    int conflict = job.value("conflict", 0);
    Status st;
    st.pid = getpid();
    st.move = job.value("move", false);
    st.dest = dest;
    signal(SIGTERM, [](int) { stop_requested = 1; if (child > 0) kill(child, SIGTERM); });
    signal(SIGCHLD, SIG_DFL);
    auto finish = [&](int phase, const std::string& err, const std::string& body) {
        st.phase = phase; st.error = err; st.speed.clear(); st.eta.clear(); st.current.clear();
        write_status(st);
        notify(phase == DONE ? txt.phases[DONE] : txt.phases[phase], body.empty() ? err : body);
        return phase == DONE ? 0 : 1;
    };
    write_status(st);
    Scan sc = scan(sources, dest);
    st.total = sc.bytes; st.files_total = sc.files;

    // a move on one drive with nothing in the way: rename, no copy
    bool fast = st.move && sc.existing == 0;
    struct stat a, b;
    for (auto& s : sources) fast = fast && lstat(s.c_str(), &a) == 0 && stat(dest.c_str(), &b) == 0 && a.st_dev == b.st_dev;
    if (fast) {
        st.phase = MOVE_FAST;
        for (auto& s : sources) {
            st.current = fs::path(s).filename();
            write_status(st);
            if (std::rename(s.c_str(), (dest + "/" + st.current).c_str()) != 0) return finish(FAILED, st.current + ": " + strerror(errno), "");
        }
        st.done = st.total; st.files_done = st.files_total;
        return finish(DONE, "", fmt(txt.fast_body.c_str(), fmt_bytes(st.total).c_str()));
    }

    // copy with rsync: temp files renamed into place, so an interrupted file never looks complete
    st.phase = COPY;
    write_status(st);
    std::vector<std::string> args = {cfg.rsync, "-a", "-8", "--no-inc-recursive", "--info=progress2,name1", "--outbuf=N"};  // unbuffered: progress lines end in \r
    if (conflict == SKIP) args.push_back("--ignore-existing");
    if (conflict == NEWER) args.push_back("--update");
    // FAT/exFAT can't hold symlinks: copy what they point to, or rsync fails the whole job on them
    struct statfs sf;
    bool follow = statfs(dest.c_str(), &sf) == 0 && (sf.f_type == fat_magic || sf.f_type == exfat_magic);
    if (follow) args.push_back("--copy-links");
    for (auto& s : sources) args.push_back(fs::path(s).lexically_normal().string());
    args.push_back(dest + "/");
    std::map<std::string, std::string> top;  // first path component -> the source it came from
    for (auto& s : sources) top[fs::path(s).filename()] = fs::path(s).lexically_normal().string();
    std::vector<std::string> copied;  // files rsync wrote, relative to dest
    // progress shown = what reached the drive (rsync's count runs ahead into the page cache), capped by rsync's
    Rate rate;
    int64_t disk0 = disk_written(dest);
    uint64_t sent = 0;
    int rc = run_tool(args, "", [&](const std::string& line) {
        if (parse_progress(line, st)) { sent = st.done; return; }
        if (line.back() != '/') { copied.push_back(line); st.current = line; }
    }, [&] {
        int64_t disk = disk_written(dest);
        st.done = disk0 >= 0 && disk >= disk0 ? std::min<uint64_t>(sent, disk - disk0) : sent;
        set_rate(st, rate.add(mono_ms(), st.done));
        write_status(st);
    });
    if (stop_requested) return finish(CANCELLED, "", txt.cancelled_body);
    if (rc != 0) { std::string l = last_log_line(); return finish(FAILED, l.empty() ? cfg.rsync + " failed" : l, ""); }

    // flush: syncfs on the destination drive; show how much is still waiting to be written
    st.phase = FLUSH;
    st.current.clear();
    std::atomic<bool> flushed = false;
    std::thread th([&] { int d = open(dest.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); if (d >= 0) { syncfs(d); close(d); } flushed = true; });
    while (!flushed) {
        int64_t disk = disk_written(dest);
        if (disk0 >= 0 && disk >= disk0) {  // the drive is still catching up: keep counting what reaches it
            st.done = std::min<uint64_t>(st.total, disk - disk0);
            set_rate(st, rate.add(mono_ms(), st.done));
        } else st.eta = fmt(txt.flush_fmt.c_str(), fmt_bytes(dirty_bytes()).c_str());
        write_status(st);
        usleep(cfg.status_ms * 1000);
    }
    th.join();

    // verify every file rsync wrote, the destination read back from the disk
    st.phase = VERIFY;
    st.done = st.total = 0;
    st.files_done = 0;
    st.files_total = copied.size();
    auto src_of = [&](const std::string& rel) {
        auto it = top.find(rel.substr(0, rel.find('/')));
        if (it == top.end()) return std::string();
        return rel.find('/') == std::string::npos ? it->second : it->second + rel.substr(rel.find('/'));
    };
    for (auto& rel : copied) { struct stat s2; if (lstat(src_of(rel).c_str(), &s2) == 0 && S_ISREG(s2.st_mode)) st.total += s2.st_size; }
    uint64_t bad = 0;
    std::set<std::string> verified;
    Rate vrate;
    for (auto& rel : copied) {
        if (stop_requested) return finish(CANCELLED, "", txt.cancelled_body);
        std::string s = src_of(rel), d = dest + "/" + rel;
        st.current = rel;
        struct stat s2;
        std::error_code ec;
        bool ok = !s.empty() && lstat(s.c_str(), &s2) == 0 &&
                  (S_ISLNK(s2.st_mode) && !follow ? fs::read_symlink(s, ec) == fs::read_symlink(d, ec) && !ec : same_file(s, d, st, vrate));
        if (ok) verified.insert(s); else bad++;
        st.files_done++;
    }
    if (bad) return finish(FAILED, fmt(txt.verify_fail_fmt.c_str(), (unsigned long long)bad), "");

    // move: delete only originals whose copy was verified, or that rsync left because the copy already matched
    // (rsync judged that by size and time only: compare the bytes before deleting)
    if (st.move) {
        st.phase = CLEANUP;
        st.current.clear();
        write_status(st);
        Status scratch;
        walk(sources, [&](const fs::path& p, const std::string& rel) {
            struct stat s1, s2;
            std::string d = dest + "/" + rel;
            std::error_code ec;
            bool match = conflict == REPLACE && lstat(p.c_str(), &s1) == 0 && lstat(d.c_str(), &s2) == 0 &&
                         s1.st_size == s2.st_size && s1.st_mtim.tv_sec == s2.st_mtim.tv_sec &&
                         (S_ISLNK(s1.st_mode) ? fs::read_symlink(p, ec) == fs::read_symlink(d, ec) && !ec : same_file(p, d, scratch, vrate));
            if (verified.count(p.string()) || match) unlink(p.c_str());
        });
        for (auto& s : sources) {  // empty folders, deepest first
            std::error_code ec;
            if (!fs::is_directory(fs::symlink_status(s, ec))) continue;
            std::vector<fs::path> dirs;
            for (fs::recursive_directory_iterator it(s, ec), end; !ec && it != end; it.increment(ec))
                if (it->is_directory(ec) && !it->is_symlink(ec)) dirs.push_back(it->path());
            std::sort(dirs.rbegin(), dirs.rend());
            for (auto& d : dirs) rmdir(d.c_str());
            rmdir(s.c_str());
        }
    }
    st.done = st.total;
    return finish(DONE, "", fmt(txt.done_body[st.move].c_str(), fmt_bytes(st.total).c_str()));
}

// ── compress worker ──────────────────────────────────────────────────────────
std::string lower_ext(const fs::path& p) { std::string e = p.extension(); for (auto& c : e) c = char(tolower(c)); return e; }
bool has(const std::vector<std::string>& v, const std::string& x) { return std::find(v.begin(), v.end(), x) != v.end(); }

// What a file becomes at quality q: ".jpg" / ".png" / ".mp4", or "" when it only goes into a .zip.
std::string media_ext(const fs::path& p, int q) {
    std::string e = lower_ext(p);
    if (e == ".png") return ".png";
    if (has(cfg.photo_exts, e)) return q != LOSSLESS ? ".jpg" : e == ".jpg" || e == ".jpeg" ? ".jpg" : has(cfg.lossless_photo_exts, e) ? ".png" : "";
    if (has(cfg.video_exts, e)) return q != LOSSLESS ? ".mp4" : "";
    return "";
}

std::string unique_path(const fs::path& p) {  // p, or p with -2, -3... before the extension
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(p, ec))) return p;
    for (int i = 2;; i++) {
        fs::path c = p.parent_path() / (p.stem().string() + "-" + std::to_string(i) + p.extension().string());
        if (!fs::exists(fs::symlink_status(c, ec))) return c;
    }
}

uint64_t size_of(const fs::path& p) { std::error_code ec; uintmax_t n = fs::file_size(p, ec); return ec ? 0 : n; }

// One photo or video into `out`. False when it failed or came out no smaller; `out` is gone then.
// Videos report progress through `frac` (0..1 of this file).
bool compress_media(const fs::path& in, const std::string& out, int q, const std::function<void(double)>& frac,
                    const std::function<void()>& tick) {
    std::string e = lower_ext(in), oe = fs::path(out).extension();
    std::vector<std::string> a;
    double seconds = 0;
    if (oe == ".mp4") {
        run_tool({cfg.ffprobe, "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", in}, "",
                 [&](const std::string& l) { seconds = atof(l.c_str()); }, [] {});
        a = {cfg.ffmpeg, "-nostdin", "-y", "-i", in, "-map", "0:v:0", "-map", "0:a?", "-c:v", "libx265",
             "-crf", std::to_string(cfg.video_crf[q]), "-preset", cfg.video_preset, "-tag:v", "hvc1",
             "-c:a", "aac", "-b:a", cfg.audio_rate, "-map_metadata", "0"};
        if (q == SMALL) a.insert(a.end(), {"-vf", cfg.small_video});
        a.insert(a.end(), {"-progress", "pipe:1", "-nostats", "-loglevel", "error", out});
    } else if (oe == ".png" && e == ".png") {
        if (q == LOSSLESS) a = {cfg.optipng, "-quiet", "-o2", "-out", out, in};
        else a = {cfg.pngquant, "--quality=" + cfg.png_q[q], "--speed", "3", "--skip-if-larger", "--output", out, in};
    } else if (oe == ".png") a = {cfg.magick, in, "-define", "png:compression-level=9", out};  // bmp / tiff, lossless
    else if (q == LOSSLESS) a = {cfg.jpegtran, "-copy", "all", "-optimize", "-progressive", "-outfile", out, in};  // same pixels
    else {
        a = {cfg.magick, in, "-background", "white", "-flatten", "-quality", std::to_string(cfg.jpeg_q[q]),
             "-sampling-factor", "4:2:0", "-interlace", "JPEG"};  // EXIF (date, orientation, place) is kept
        if (q == SMALL) a.insert(a.end(), {"-resize", cfg.small_px});
        a.push_back(out);
    }
    int rc = run_tool(a, "", [&](const std::string& l) {
        if (seconds > 0 && l.rfind("out_time_us=", 0) == 0) frac(std::clamp(atof(l.c_str() + 12) / 1e6 / seconds, 0.0, 1.0));
    }, tick);
    std::error_code ec;
    if (rc != 0 || stop_requested || !fs::exists(out, ec) || size_of(out) >= size_of(in)) { fs::remove(out, ec); return false; }
    return true;
}

int run_compress(const json& job) {
    std::vector<std::string> sources = job.value("sources", std::vector<std::string>{});
    std::string dest = job.value("dest", "");
    int q = std::clamp(job.value("quality", int(VISUAL)), 0, QUALITY_COUNT - 1);
    Status st;
    st.pid = getpid();
    st.compress = true;
    st.dest = dest;
    st.phase = COMPRESS;
    signal(SIGTERM, [](int) { stop_requested = 1; if (child > 0) kill(child, SIGTERM); });
    signal(SIGCHLD, SIG_DFL);
    setpriority(PRIO_PROCESS, 0, cfg.compress_nice);  // the encoders inherit it
    walk(sources, [&](const fs::path& p, const std::string&) { st.total += size_of(p); st.files_total++; });
    write_status(st);
    Rate rate;
    uint64_t base = 0;  // bytes of finished files
    auto tick = [&] { set_rate(st, rate.add(mono_ms(), st.done)); write_status(st); };
    int kept = 0;
    unsigned long long items = 0;
    std::vector<std::string> partial;  // outputs to remove if cancelled
    auto finish = [&](int phase, const std::string& err, const std::string& body) {
        std::error_code ec;
        if (phase != DONE) for (auto& f : partial) fs::remove_all(f, ec);
        st.phase = phase; st.error = err; st.speed.clear(); st.eta.clear(); st.current.clear();
        write_status(st);
        notify(txt.phases[phase], body.empty() ? err : body);
        return phase == DONE ? 0 : 1;
    };
    auto one = [&](const fs::path& in, const std::string& out) {  // a media file; true when it got smaller
        uint64_t n = size_of(in);
        st.current = in.filename();
        bool ok = compress_media(in, out, q, [&](double f) { st.done = base + uint64_t(f * n); }, tick);
        base += n; st.done = base; st.files_done++;
        return ok;
    };
    // a .zip of `name` inside `cwd`; files in `count` (relative paths) add their size to the progress as they go in
    auto pack = [&](const std::string& cwd, const std::string& name, const std::string& out, const std::map<std::string, uint64_t>& count) {
        st.phase = PACK;
        // "./": a name like -T is a file, not a zip option
        int rc = run_tool({cfg.zip, "-r", "-9", "-n", cfg.zip_store, out, "./" + name}, cwd, [&](const std::string& l) {
            size_t a = l.find("adding: "), b = l.rfind(" (");
            if (a == std::string::npos || b == std::string::npos || b < a + 8) return;
            std::string rel = l.substr(a + 8, b - a - 8);
            st.current = rel;
            if (auto it = count.find(rel); it != count.end()) { base += it->second; st.done = base; st.files_done++; }
        }, tick);
        st.phase = COMPRESS;
        return rc == 0;
    };
    for (auto& src : sources) {
        if (stop_requested) break;
        fs::path in(src);
        std::string dir = dest.empty() ? in.parent_path().string() : dest;
        std::error_code ec;
        items++;
        if (fs::is_directory(fs::symlink_status(in, ec))) {
            std::string out = unique_path(fs::path(dir) / (in.filename().string() + ".zip"));
            partial.push_back(out);
            std::map<std::string, uint64_t> count;  // files the zip pass accounts for
            std::string cwd = in.parent_path(), stage;
            if (q == LOSSLESS) walk({src}, [&](const fs::path& p, const std::string& rel) { count[rel] = size_of(p); });
            else {  // a staging tree: compressed media, links to everything else (zip follows them)
                stage = unique_path(fs::path(dir) / ("." + in.filename().string() + ".ncopy-tmp"));
                partial.push_back(stage);
                cwd = stage;
                walk({src}, [&](const fs::path& p, const std::string& rel) {
                    if (stop_requested) return;
                    fs::path t = fs::path(stage) / rel;
                    fs::create_directories(t.parent_path(), ec);
                    std::string me = media_ext(p, q);
                    // unique names: x.heic and x.jpg both become x.jpg, neither may replace the other
                    if (!me.empty() && one(p, unique_path(fs::path(t).replace_extension(me)))) return;
                    if (!me.empty()) kept++;
                    std::string link = unique_path(t);
                    fs::create_symlink(fs::absolute(p), link, ec);
                    if (me.empty()) count[fs::relative(link, stage).string()] = size_of(p);
                });
            }
            if (stop_requested) break;
            bool ok = pack(cwd, in.filename(), out, count);
            if (!stage.empty()) { fs::remove_all(stage, ec); partial.pop_back(); }
            if (!ok) return finish(FAILED, last_log_line(), "");
            st.out += size_of(out);
            partial.clear();
            continue;
        }
        std::string me = media_ext(in, q);
        if (!me.empty()) {
            std::string out = unique_path(fs::path(dir) / (in.stem().string() + txt.suffix + me));
            partial = {out};
            if (one(in, out)) st.out += size_of(out); else { kept++; st.out += size_of(in); }
        } else if (has(cfg.video_exts, lower_ext(in))) {  // lossless video: nothing to gain, left alone
            kept++;
            base += size_of(in); st.done = base; st.files_done++; st.out += size_of(in);
        } else {  // any other single file: a .zip of it
            std::string out = unique_path(fs::path(dir) / (in.stem().string() + ".zip"));
            partial = {out};
            if (!pack(in.parent_path(), in.filename(), out, {{in.filename().string(), size_of(in)}})) return finish(FAILED, last_log_line(), "");
            st.out += size_of(out);
        }
        partial.clear();
    }
    if (stop_requested) return finish(CANCELLED, "", txt.cancelled_body);
    st.done = st.total;
    std::string body = fmt(txt.c_done_fmt.c_str(), items, fmt_bytes(st.total).c_str(), fmt_bytes(st.out).c_str());
    if (kept) body += fmt(txt.c_kept_fmt.c_str(), kept);
    return finish(DONE, "", body);
}

// ── window state ─────────────────────────────────────────────────────────────
enum View { MAIN, BROWSE, CONFIRM, PROGRESS };
View view = MAIN;
bool compress_mode;  // `ncopy compress`
int quality = VISUAL;
struct Kinds { unsigned long long photos = 0, videos = 0, other = 0, files = 0; uint64_t bytes = 0; } kinds;
std::vector<std::string> sources;
std::string dest;
bool move_mode = false;
int conflict = REPLACE;
Scan sc;
std::string blocker;
Status status;
int64_t cancel_armed;  // mono ms of the first Cancel click, 0 = not armed

// browser
bool pick_dest;  // false: adding sources
std::string cwd;
std::vector<Entry> entries;
bool dir_ok = true, show_hidden;
std::string browse_msg;  // shown in an empty list: a drive that would not mount
std::set<std::string> picked;
int cursor, top_row;
std::vector<Place> side;

bool dirty = true, running = true;
double S = 1;
int W, H;

void open_dir(const std::string& d) {
    browse_msg.clear();
    cwd = d;
    entries = list_dir(cwd, show_hidden, pick_dest, dir_ok);
    cursor = 0; top_row = 0;
    dirty = true;
}

void browse(bool dest_mode) {
    pick_dest = dest_mode;
    picked.clear();
    side = places();
    view = BROWSE;
    open_dir(dest_mode && !dest.empty() ? dest : !sources.empty() ? fs::path(sources.back()).parent_path().string() : home_dir());
}

void go_up() { if (cwd != "/") open_dir(fs::path(cwd).parent_path()); }

void browse_done() {
    if (pick_dest) dest = cwd;
    else for (auto& p : picked) if (std::find(sources.begin(), sources.end(), p) == sources.end()) sources.push_back(p);
    view = MAIN;
    dirty = true;
}

Kinds count_kinds(const std::vector<std::string>& srcs, int q) {
    Kinds k;
    walk(srcs, [&](const fs::path& p, const std::string&) { k.files++; k.bytes += size_of(p); });
    for (auto& s : srcs) {
        std::string me = fs::is_directory(s) ? "" : media_ext(s, q), e = lower_ext(s);
        if (me.empty() && has(cfg.video_exts, e) && !fs::is_directory(s)) k.videos++;  // lossless: a video stays as it is
        else if (me.empty()) k.other++;
        else if (me == ".mp4") k.videos++;
        else k.photos++;
    }
    return k;
}

void to_confirm() {
    if (compress_mode) {
        if (sources.empty()) return;
        kinds = count_kinds(sources, quality);
        blocker = !dest.empty() && access(dest.c_str(), W_OK) != 0 ? txt.not_writable : "";
        view = CONFIRM;
        dirty = true;
        return;
    }
    if (sources.empty() || dest.empty()) return;
    sc = scan(sources, dest);
    blocker = problem(sources, dest, sc, move_mode);
    view = CONFIRM;
    dirty = true;
}

void start_transfer() {
    if (!blocker.empty()) return;
    json job = {{"sources", sources}, {"dest", dest}, {"move", move_mode}, {"conflict", sc.existing ? conflict : REPLACE},
                {"compress", compress_mode}, {"quality", quality}};
    std::string jp = runtime(cfg.job_file);
    { std::ofstream o(jp); o << job.dump(); }
    Status s;
    s.move = move_mode; s.dest = dest; s.total = compress_mode ? kinds.bytes : sc.bytes; s.files_total = compress_mode ? kinds.files : sc.files;
    s.compress = compress_mode; s.phase = compress_mode ? COMPRESS : SCAN;
    std::string self = fs::read_symlink("/proc/self/exe");
    char* argv[] = {self.data(), const_cast<char*>("run"), jp.data(), nullptr};
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
    pid_t pid;
    if (posix_spawn(&pid, self.c_str(), nullptr, &at, argv, environ) == 0) { s.pid = pid; write_status(s); }
    posix_spawnattr_destroy(&at);
    status = s;
    view = PROGRESS;
    dirty = true;
}

void cancel_click() {
    if (cancel_armed && mono_ms() - cancel_armed <= cfg.confirm_s * 1000) { if (status.pid > 0) kill(status.pid, SIGTERM); cancel_armed = 0; }
    else cancel_armed = mono_ms();
    dirty = true;
}

// ── drawing ──────────────────────────────────────────────────────────────────
cairo_t* cr;
PangoLayout* L;
struct Hit { double x0, y0, x1, y1; std::function<void()> click; };
std::vector<Hit> hits;
struct ListHit { double y0, y1; int row; };
std::vector<ListHit> list_hits;
double list_x0, list_x1, list_y0, list_y1;
int list_rows;

void fill(uint32_t c, double a = 1) { cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, a); cairo_fill(cr); }

std::pair<int, int> text_size(const std::string& s) {
    pango_layout_set_width(L, -1);
    pango_layout_set_text(L, s.c_str(), -1);
    int w, h;
    pango_layout_get_pixel_size(L, &w, &h);
    return {w, h};
}

// Text vertically centred in [y, y+h]; align 0 left, 1 centre, 2 right; maxw > 0 ellipsizes.
double text(double x, double y, double h, const std::string& s, uint32_t c, int align = 0, int maxw = 0,
            PangoEllipsizeMode el = PANGO_ELLIPSIZE_END) {
    pango_layout_set_text(L, s.c_str(), -1);
    pango_layout_set_ellipsize(L, maxw > 0 ? el : PANGO_ELLIPSIZE_NONE);
    pango_layout_set_width(L, maxw > 0 ? maxw * PANGO_SCALE : -1);
    int w, th;
    pango_layout_get_pixel_size(L, &w, &th);
    rgb(cr, c);
    cairo_move_to(cr, align == 1 ? x - w / 2.0 : align == 2 ? x - w : x, y + (h - th) / 2.0);
    pango_cairo_show_layout(cr, L);
    pango_layout_set_width(L, -1);
    return w;
}

double button(double right, double y, const std::string& label, std::function<void()> click, uint32_t bg, uint32_t fg, bool off = false) {
    set_font(L, cfg.value_pt, true);
    double w = text_size(label).first + 2 * cfg.btn_pad, x = right - w;
    bool secondary = bg == pal.border;  // a secondary action: plain muted text, no box
    if (!secondary) {
        round_rect(cr, x, y, w, cfg.btn_h, cfg.btn_h / 2.0);
        fill(off ? pal.border : bg, off ? 0.5 : 1);
    }
    text(x + w / 2, y, cfg.btn_h, label, off || secondary ? pal.muted : fg, 1);
    if (!off) hits.push_back({x, y, right, y + cfg.btn_h, std::move(click)});
    return x;
}

double segmented(double x, double y, const std::vector<std::string>& opts, int sel, std::function<void(int)> pick) {
    set_font(L, cfg.value_pt);
    std::vector<double> ws;
    double total = 0;
    for (auto& o : opts) { ws.push_back(text_size(o).first + 2 * cfg.seg_pad); total += ws.back(); }
    round_rect(cr, x, y, total, cfg.seg_h, cfg.seg_h / 2.0);
    fill(pal.border, 0.6);
    for (size_t i = 0; i < opts.size(); i++) {
        if (int(i) == sel) { round_rect(cr, x + 2, y + 2, ws[i] - 4, cfg.seg_h - 4, (cfg.seg_h - 4) / 2.0); fill(pal.accent); }
        set_font(L, cfg.value_pt, int(i) == sel);
        text(x + ws[i] / 2, y, cfg.seg_h, opts[i], int(i) == sel ? pal.surface : pal.text, 1);
        hits.push_back({x, y, x + ws[i], y + cfg.seg_h, [=] { pick(int(i)); }});
        x += ws[i];
    }
    return total;
}

void card(double x, double y, double w, double h) { round_rect(cr, x, y, w, h, cfg.card_radius); fill(pal.background, cfg.card_alpha); }

void header(double x, double y, const std::string& t) { set_font(L, cfg.small_pt, true); text(x, y, cfg.header_h, t, pal.muted); }

std::string entry_size(const std::string& p) {
    std::error_code ec;
    if (fs::is_directory(p, ec)) return txt.folder;
    uintmax_t n = fs::file_size(p, ec);
    return ec ? txt.unknown : fmt_bytes(n);
}

void draw_main() {
    double p = cfg.pad, w = W - 2 * p, y = p;
    set_font(L, cfg.title_pt, true);
    text(p, y, cfg.header_h, compress_mode ? txt.c_title : txt.title, pal.text);
    y += cfg.header_h + cfg.gap;
    header(p, y, txt.from);
    button(W - p, y - 1, txt.add, [] { browse(false); }, pal.border, pal.text);
    y += cfg.header_h + 4;
    double ch = cfg.from_rows * cfg.row_h;
    card(p, y, w, ch);
    if (sources.empty()) { set_font(L, cfg.label_pt); text(p + w / 2, y, ch, txt.nothing, pal.muted, 1); }
    for (size_t i = 0; i < sources.size() && i < size_t(cfg.from_rows); i++) {
        double ry = y + i * cfg.row_h;
        std::error_code ec;
        bool d = fs::is_directory(sources[i], ec);
        set_font(L, cfg.icon_pt);
        text(p + 16, ry, cfg.row_h, d ? txt.i_folder : txt.i_file, d ? pal.accent : pal.muted);
        set_font(L, cfg.label_pt);
        text(p + 16 + cfg.icon_w, ry, cfg.row_h, fs::path(sources[i]).filename(), pal.text, 0, int(w - cfg.icon_w - cfg.size_w - 80));
        set_font(L, cfg.small_pt);
        text(p + w - 48, ry, cfg.row_h, entry_size(sources[i]), pal.muted, 2);
        set_font(L, cfg.icon_pt);
        text(p + w - 18, ry, cfg.row_h, txt.i_remove, pal.muted, 2);
        hits.push_back({p + w - 40, ry, p + w, ry + cfg.row_h, [i] { sources.erase(sources.begin() + i); dirty = true; }});
    }
    if (sources.size() > size_t(cfg.from_rows)) {
        set_font(L, cfg.small_pt);
        text(p + w / 2, y + ch - 14, 14, fmt("+%zu", sources.size() - cfg.from_rows), pal.muted, 1);
    }
    y += ch + cfg.gap;
    header(p, y, compress_mode ? txt.save_to : txt.to);
    button(W - p, y - 1, txt.choose, [] { browse(true); }, pal.border, pal.text);
    y += cfg.header_h + 4;
    card(p, y, w, cfg.row_h);
    set_font(L, cfg.icon_pt);
    text(p + 16, y, cfg.row_h, txt.i_drive, pal.accent);
    set_font(L, cfg.label_pt);
    std::string none = compress_mode ? txt.same_folder : txt.no_dest;
    text(p + 16 + cfg.icon_w, y, cfg.row_h, dest.empty() ? none : dest, dest.empty() ? pal.muted : pal.text, 0,
         int(w - cfg.icon_w - 160), PANGO_ELLIPSIZE_START);
    if (!dest.empty() && compress_mode) {  // optional: × goes back to "next to each item"
        set_font(L, cfg.icon_pt);
        text(p + w - 18, y, cfg.row_h, txt.i_remove, pal.muted, 2);
        hits.push_back({p + w - 40, y, p + w, y + cfg.row_h, [] { dest.clear(); dirty = true; }});
    } else if (!dest.empty()) { set_font(L, cfg.small_pt); text(p + w - 16, y, cfg.row_h, fmt(txt.free_fmt.c_str(), fmt_bytes(free_bytes(dest)).c_str()), pal.muted, 2); }
    y += cfg.row_h + cfg.gap;
    set_font(L, cfg.label_pt);
    if (compress_mode) {
        text(p, y, cfg.seg_h, txt.quality, pal.text);
        segmented(p + 80, y, {txt.qualities[0], txt.qualities[1], txt.qualities[2]}, quality, [](int i) { quality = i; dirty = true; });
        set_font(L, cfg.small_pt);
        text(p + 80, y + cfg.seg_h + 4, cfg.header_h, txt.quality_desc[quality], pal.muted);
    } else {
        text(p, y, cfg.seg_h, txt.mode, pal.text);
        segmented(p + 80, y, {txt.modes[0], txt.modes[1]}, move_mode, [](int i) { move_mode = i; dirty = true; });
    }

    double by = H - p - cfg.btn_h;
    set_font(L, cfg.small_pt);
    if (!sources.empty()) text(p, by, cfg.btn_h, fmt(txt.summary_fmt.c_str(), int(sources.size())), pal.muted);
    double x = button(W - p, by, txt.next, to_confirm, pal.accent, pal.surface, sources.empty() || (dest.empty() && !compress_mode));
    button(x - 10, by, txt.cancel, [] { running = false; }, pal.border, pal.text);
}

void draw_confirm_compress() {
    double p = cfg.pad, w = W - 2 * p, y = p;
    set_font(L, cfg.title_pt, true);
    text(p, y, cfg.header_h, txt.c_ready, pal.text);
    y += cfg.header_h + cfg.gap;
    struct Line { std::string icon, text; };
    std::vector<Line> lines = {{txt.i_file, fmt(txt.c_totals_fmt.c_str(), fmt_bytes(kinds.bytes).c_str(), kinds.files)}};
    if (kinds.photos) lines.push_back({txt.i_photo, fmt(txt.c_photos_fmt.c_str(), kinds.photos)});
    if (kinds.videos) lines.push_back({txt.i_video, fmt((quality == LOSSLESS ? txt.c_videos_kept_fmt : txt.c_videos_fmt).c_str(), kinds.videos)});
    if (kinds.other) lines.push_back({txt.i_zip, fmt(txt.c_other_fmt.c_str(), kinds.other)});
    lines.push_back({txt.i_arrow, dest.empty() ? txt.c_next_to : fmt(txt.c_into_fmt.c_str(), dest.c_str())});
    card(p, y, w, lines.size() * cfg.row_h);
    for (auto& l : lines) {
        set_font(L, cfg.icon_pt);
        text(p + 16, y, cfg.row_h, l.icon, pal.accent);
        set_font(L, cfg.label_pt);
        text(p + 16 + cfg.icon_w, y, cfg.row_h, l.text, pal.text, 0, int(w - cfg.icon_w - 32), PANGO_ELLIPSIZE_START);
        y += cfg.row_h;
    }
    y += cfg.gap;
    set_font(L, cfg.small_pt);
    text(p, y, cfg.header_h, txt.qualities[quality] + " · " + txt.quality_desc[quality] + ". " + txt.c_note, pal.muted);
    y += cfg.header_h;
    if (!blocker.empty()) { set_font(L, cfg.label_pt, true); text(p, y, cfg.header_h, blocker, pal.warn); }
    double by = H - p - cfg.btn_h;
    double x = button(W - p, by, txt.start, start_transfer, pal.accent, pal.surface, !blocker.empty());
    button(x - 10, by, txt.back, [] { view = MAIN; dirty = true; }, pal.border, pal.text);
}

void draw_confirm() {
    if (compress_mode) { draw_confirm_compress(); return; }
    double p = cfg.pad, w = W - 2 * p, y = p;
    set_font(L, cfg.title_pt, true);
    text(p, y, cfg.header_h, txt.ready[move_mode], pal.text);
    y += cfg.header_h + cfg.gap;
    card(p, y, w, 2 * cfg.row_h);
    set_font(L, cfg.icon_pt);
    text(p + 16, y, cfg.row_h, txt.i_file, pal.accent);
    text(p + 16, y + cfg.row_h, cfg.row_h, txt.i_arrow, pal.accent);
    set_font(L, cfg.label_pt);
    text(p + 16 + cfg.icon_w, y, cfg.row_h, fmt(txt.totals_fmt.c_str(), fmt_bytes(sc.bytes).c_str(), (unsigned long long)sc.files), pal.text);
    text(p + 16 + cfg.icon_w, y + cfg.row_h, cfg.row_h, fmt(txt.to_fmt.c_str(), dest.c_str()), pal.text, 0, int(w - cfg.icon_w - 32), PANGO_ELLIPSIZE_START);
    y += 2 * cfg.row_h + cfg.gap;
    if (sc.existing) {
        card(p, y, w, cfg.row_h + cfg.seg_h + 20);
        set_font(L, cfg.label_pt);
        text(p + 16, y, cfg.row_h, fmt(txt.exist_fmt.c_str(), (unsigned long long)sc.existing), pal.text);
        segmented(p + 16, y + cfg.row_h, {txt.conflicts[0], txt.conflicts[1], txt.conflicts[2]}, conflict, [](int i) { conflict = i; dirty = true; });
        y += cfg.row_h + cfg.seg_h + 20 + cfg.gap;
    }
    set_font(L, cfg.small_pt);
    if (move_mode) { text(p, y, cfg.header_h, txt.move_note, pal.muted); y += cfg.header_h; }
    if (!blocker.empty()) { set_font(L, cfg.label_pt, true); text(p, y, cfg.header_h, blocker, pal.warn); }
    double by = H - p - cfg.btn_h;
    double x = button(W - p, by, txt.start, start_transfer, pal.accent, pal.surface, !blocker.empty());
    button(x - 10, by, txt.back, [] { view = MAIN; dirty = true; }, pal.border, pal.text);
}

void draw_progress() {
    double p = cfg.pad, w = W - 2 * p, y = p;
    bool fin = finished(status.phase);
    set_font(L, cfg.title_pt, true);
    text(p, y, cfg.header_h, (status.phase == DONE ? txt.i_ok + "  " : status.phase == FAILED ? txt.i_fail + "  " : "") + txt.phases[status.phase],
         status.phase == FAILED ? pal.warn : pal.text);
    y += cfg.header_h + cfg.gap;
    double frac = status.total ? std::clamp(double(status.done) / status.total, 0.0, 1.0) : fin ? 1 : 0;
    set_font(L, cfg.big_pt, true);
    text(p, y, 40, fmt("%d%%", int(frac * 100)), pal.text);
    set_font(L, cfg.small_pt);
    text(W - p, y, 40, status.dest.empty() ? txt.same_folder : status.dest, pal.muted, 2, int(w / 2), PANGO_ELLIPSIZE_START);
    y += 40 + 8;
    round_rect(cr, p, y, w, cfg.bar_h, cfg.bar_h / 2.0);
    fill(pal.border);
    if (frac > 0) { round_rect(cr, p, y, std::max(double(cfg.bar_h), w * frac), cfg.bar_h, cfg.bar_h / 2.0); fill(status.phase == FAILED ? pal.warn : pal.accent); }
    y += cfg.bar_h + cfg.gap;
    bool sized = status.compress && status.phase == DONE;  // finished compressing: before → after
    int pct = status.total ? int(100 - status.out * 100.0 / status.total) : 0;
    std::string labels[4] = {txt.speed, txt.left, sized ? txt.size : status.compress ? txt.processed : txt.done_bytes, txt.files};
    std::string vals[4] = {status.speed.empty() ? "–" : status.speed, status.eta.empty() ? "–" : status.eta,
                           sized ? fmt(txt.saved_fmt.c_str(), fmt_bytes(status.total).c_str(), fmt_bytes(status.out).c_str(), std::max(pct, 0))
                                 : fmt(txt.of_fmt.c_str(), fmt_bytes(status.done).c_str(), fmt_bytes(status.total).c_str()),
                           fmt(txt.files_fmt.c_str(), (unsigned long long)status.files_done, (unsigned long long)status.files_total)};
    double cw = (w - cfg.gap) / 2;
    for (int i = 0; i < 4; i++) {
        double cx = p + (i % 2) * (cw + cfg.gap), cy = y + (i / 2) * (cfg.stat_h + 10);
        card(cx, cy, cw, cfg.stat_h);
        set_font(L, cfg.small_pt);
        text(cx + 16, cy + 6, 20, labels[i], pal.muted);
        set_font(L, cfg.label_pt, true);
        text(cx + 16, cy + 26, 24, vals[i], pal.text, 0, int(cw - 32));
    }
    y += 2 * (cfg.stat_h + 10) + cfg.gap / 2;
    set_font(L, cfg.small_pt);
    text(p, y, cfg.header_h, txt.current, pal.muted);
    set_font(L, cfg.label_pt);
    std::string cur = status.phase == FAILED ? status.error : status.current;
    text(p + 50, y, cfg.header_h, cur, status.phase == FAILED ? pal.warn : pal.text, 0, int(w - 50), PANGO_ELLIPSIZE_START);

    double by = H - p - cfg.btn_h;
    if (fin) { button(W - p, by, txt.close, [] { running = false; }, pal.accent, pal.surface); return; }
    bool armed = cancel_armed && mono_ms() - cancel_armed <= cfg.confirm_s * 1000;
    double x = button(W - p, by, txt.cancel, cancel_click, armed ? pal.warn : pal.border, armed ? pal.surface : pal.text);
    button(x - 10, by, txt.hide, [] { running = false; }, pal.border, pal.text);
    if (armed) { set_font(L, cfg.small_pt); text(p, by, cfg.btn_h, txt.confirm_cancel, pal.warn); }
}

void draw_browse() {
    double p = cfg.pad, y = p;
    set_font(L, cfg.title_pt, true);
    text(p, y, cfg.header_h, txt.browse_title[pick_dest], pal.text);
    // sidebar
    double sy = y + cfg.header_h + cfg.gap;
    for (auto& pl : side) {
        bool here = !pl.path.empty() && cwd == pl.path;
        if (here) { round_rect(cr, p - 8, sy, cfg.side_w - 8, cfg.list_row_h, 8); fill(pal.accent, 0.18); }
        set_font(L, cfg.icon_pt);
        text(p, sy, cfg.list_row_h, pl.icon, here ? pal.accent : pal.muted);
        set_font(L, cfg.label_pt, here);
        text(p + cfg.icon_w, sy, cfg.list_row_h, pl.name, here ? pal.accent : pal.text, 0, cfg.side_w - cfg.icon_w - 20);
        Place pc = pl;
        hits.push_back({p - 8, sy, p + cfg.side_w - 16, sy + cfg.list_row_h, [pc]() mutable {
            std::string err;
            if (!pc.obj.empty()) pc.path = mount_drive(pc.obj, err);
            if (pc.path.empty()) { entries.clear(); dir_ok = false; browse_msg = fmt(txt.mount_failed.c_str(), err.c_str()); return; }
            side = places();  // it is mounted now
            open_dir(pc.path);
        }});
        sy += cfg.list_row_h;
    }
    // path bar, under the title beside the sidebar
    double lx = p + cfg.side_w, lw = W - p - lx;
    y += cfg.header_h + cfg.gap;
    set_font(L, cfg.icon_pt);
    round_rect(cr, lx, y + 2, cfg.btn_h, cfg.btn_h - 4, 8);
    fill(pal.border);
    text(lx + cfg.btn_h / 2.0, y + 2, cfg.btn_h - 4, txt.i_up, pal.text, 1);
    hits.push_back({lx, y, lx + cfg.btn_h, y + cfg.btn_h, go_up});
    set_font(L, cfg.small_pt, show_hidden);
    double hw = text_size(txt.hidden).first + 2 * cfg.seg_pad;
    round_rect(cr, W - p - hw, y + 2, hw, cfg.btn_h - 4, (cfg.btn_h - 4) / 2.0);
    fill(show_hidden ? pal.accent : pal.border);
    text(W - p - hw / 2, y + 2, cfg.btn_h - 4, txt.hidden, show_hidden ? pal.surface : pal.text, 1);
    hits.push_back({W - p - hw, y, W - p, y + cfg.btn_h, [] { show_hidden = !show_hidden; open_dir(cwd); }});
    set_font(L, cfg.label_pt);
    text(lx + cfg.btn_h + 12, y, cfg.btn_h, cwd, pal.muted, 0, int(lw - cfg.btn_h - hw - 30), PANGO_ELLIPSIZE_START);
    // list
    double ly = y + cfg.btn_h + cfg.gap / 2.0, lh = H - p - cfg.btn_h - cfg.gap - ly;
    card(lx, ly, lw, lh);
    list_x0 = lx; list_x1 = lx + lw; list_y0 = ly; list_y1 = ly + lh;
    list_rows = std::max(1, int((lh - 8) / cfg.list_row_h));
    cursor = std::clamp(cursor, 0, std::max(0, int(entries.size()) - 1));
    top_row = std::clamp(top_row, std::max(0, cursor - list_rows + 1), cursor);
    list_hits.clear();
    if (entries.empty()) { set_font(L, cfg.label_pt); text(lx + lw / 2, ly, lh, !browse_msg.empty() ? browse_msg : dir_ok ? txt.empty_dir : txt.unreadable, browse_msg.empty() ? pal.muted : pal.warn, 1, int(lw - 40)); }
    for (int i = top_row; i < int(entries.size()) && i < top_row + list_rows; i++) {
        auto& e = entries[i];
        double ry = ly + 4 + (i - top_row) * cfg.list_row_h, x = lx + 12;
        std::string full = (cwd == "/" ? "" : cwd) + "/" + e.name;
        bool on = picked.count(full);
        if (i == cursor) { round_rect(cr, lx + 4, ry, lw - 8, cfg.list_row_h, 8); fill(pal.border, 0.7); }
        set_font(L, cfg.icon_pt);
        if (!pick_dest) { text(x, ry, cfg.list_row_h, on ? txt.i_on : txt.i_off, on ? pal.accent : pal.muted); x += cfg.check_w; }
        text(x, ry, cfg.list_row_h, e.dir ? txt.i_folder : txt.i_file, e.dir ? pal.accent : pal.muted);
        set_font(L, cfg.label_pt, on);
        text(x + cfg.icon_w, ry, cfg.list_row_h, e.name, pal.text, 0, int(lx + lw - x - cfg.icon_w - cfg.size_w - 20));
        if (!e.dir) { set_font(L, cfg.small_pt); text(lx + lw - 16, ry, cfg.list_row_h, fmt_bytes(e.size), pal.muted, 2); }
        list_hits.push_back({ry, ry + cfg.list_row_h, i});
    }
    // footer
    double by = H - p - cfg.btn_h, x;
    if (pick_dest) x = button(W - p, by, txt.use_folder, browse_done, pal.accent, pal.surface, !dir_ok || access(cwd.c_str(), W_OK) != 0);
    else {
        x = button(W - p, by, fmt(txt.add_sel_fmt.c_str(), picked.size()), browse_done, pal.accent, pal.surface, picked.empty());
        set_font(L, cfg.small_pt);
        text(lx, by, cfg.btn_h, fmt(txt.selected_fmt.c_str(), picked.size()), pal.muted);
    }
    button(x - 10, by, txt.cancel, [] { view = MAIN; dirty = true; }, pal.border, pal.text);
}

void draw_view(cairo_t* c, int w, int h) {
    cr = c; W = w; H = h;
    L = pango_cairo_create_layout(cr);
    hits.clear();
    round_rect(cr, cfg.line_w / 2.0, cfg.line_w / 2.0, W - cfg.line_w, H - cfg.line_w, cfg.radius);
    rgb(cr, pal.surface);
    cairo_fill_preserve(cr);
    rgb(cr, pal.border);
    cairo_set_line_width(cr, cfg.line_w);
    cairo_stroke(cr);
    switch (view) {
    case MAIN: draw_main(); break;
    case CONFIRM: draw_confirm(); break;
    case PROGRESS: draw_progress(); break;
    case BROWSE: draw_browse(); break;
    }
    g_object_unref(L);
}

// ── input ────────────────────────────────────────────────────────────────────
void toggle_pick(int i) {
    std::string full = (cwd == "/" ? "" : cwd) + "/" + entries[i].name;
    if (!picked.erase(full)) picked.insert(full);
}

void activate_row(int i) {  // Enter / double click
    if (i < 0 || i >= int(entries.size())) return;
    if (entries[i].dir) open_dir((cwd == "/" ? "" : cwd) + "/" + entries[i].name);
    else if (!pick_dest) toggle_pick(i);
}


void click(double x, double y) {
    for (auto& h : hits) if (x >= h.x0 && x < h.x1 && y >= h.y0 && y < h.y1) { h.click(); dirty = true; return; }
    if (view != BROWSE || x < list_x0 || x > list_x1) return;
    for (auto& lh : list_hits) {
        if (y < lh.y0 || y >= lh.y1) continue;
        cursor = lh.row;
        bool on_box = !pick_dest && x < list_x0 + 12 + cfg.check_w;
        if (on_box || !entries[lh.row].dir) { if (!pick_dest) toggle_pick(lh.row); }
        else activate_row(lh.row);  // a folder name opens it
        dirty = true;
        return;
    }
}

void key(xkb_keysym_t sym, bool ctrl) {
    if (view == BROWSE) {
        int n = entries.size();
        switch (sym) {
        case XKB_KEY_Escape: view = MAIN; break;
        case XKB_KEY_Down: cursor = std::min(cursor + 1, n - 1); break;
        case XKB_KEY_Up: cursor = std::max(cursor - 1, 0); break;
        case XKB_KEY_Page_Down: cursor = std::min(cursor + list_rows, n - 1); break;
        case XKB_KEY_Page_Up: cursor = std::max(cursor - list_rows, 0); break;
        case XKB_KEY_BackSpace: go_up(); break;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter: activate_row(cursor); break;
        case XKB_KEY_space: if (!pick_dest && n) toggle_pick(cursor); break;
        case XKB_KEY_h: if (ctrl) { show_hidden = !show_hidden; open_dir(cwd); } break;
        default: return;
        }
        dirty = true;
        return;
    }
    if (sym == XKB_KEY_Escape) {
        if (view == CONFIRM) view = MAIN;
        else running = false;  // MAIN: close; PROGRESS: hide, the transfer goes on
        dirty = true;
    } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        if (view == MAIN) to_confirm();
        else if (view == CONFIRM) start_transfer();
    }
}

Wheel wheel;
void scroll_rows(int n) {  // n wheel notches (+ down)
    if (view != BROWSE) return;
    top_row = std::clamp(top_row + n * cfg.scroll_step, 0, std::max(0, int(entries.size()) - list_rows));
    cursor = std::clamp(cursor, top_row, top_row + list_rows - 1);
    dirty = true;
}

// ── wayland ──────────────────────────────────────────────────────────────────
wl_display* dpy;
wl_compositor* comp;
wl_shm* shm;
wl_seat* seat;
zwlr_layer_shell_v1* lsh;
wl_surface* surf;
zwlr_layer_surface_v1* lsurf;
bool configured;
int BW, BH;

Buf bufs[2];
Scale hidpi;  // surf's screen scale (hidpi.hpp)
int SW, SH;  // surf's size in logical px; BW x BH is its buffer
void draw() {
    dirty = false;
    if (!configured) return;
    Buf* b = get_buf(shm, bufs, BW, BH);
    if (!b) { dirty = true; return; }
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)b->data, CAIRO_FORMAT_ARGB32, BW, BH, BW * 4);
    cairo_t* c = cairo_create(cs);
    cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(c, 0, 0, 0, 0);
    cairo_paint(c);
    cairo_set_operator(c, CAIRO_OPERATOR_OVER);
    cairo_scale(c, double(BW) / SW * S, double(BH) / SH * S);  // the screen's scale, then the ui scale
    draw_view(c, int(SW / S), int(SH / S));
    cairo_destroy(c);
    cairo_surface_destroy(cs);
    wl_surface_attach(surf, b->b, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, BW, BH);
    scale_show(hidpi, SW, SH);
    wl_surface_commit(surf);
    b->busy = true;
}

xkb_context* xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
xkb_keymap* keymap;
xkb_state* kstate;
double px, py;

const wl_keyboard_listener kb_lis = {
    .keymap = [](void*, wl_keyboard*, uint32_t fmt_, int32_t fd, uint32_t size) {
        if (fmt_ == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
            void* m = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (m != MAP_FAILED) {
                if (kstate) xkb_state_unref(kstate);
                if (keymap) xkb_keymap_unref(keymap);
                keymap = xkb_keymap_new_from_string(xkb, (const char*)m, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
                kstate = keymap ? xkb_state_new(keymap) : nullptr;
                munmap(m, size);
            }
        }
        close(fd);
    },
    .enter = [](void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {},
    .leave = [](void*, wl_keyboard*, uint32_t, wl_surface*) {},
    .key = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t k, uint32_t st) {
        if (!kstate || st != WL_KEYBOARD_KEY_STATE_PRESSED) return;
        key(xkb_state_key_get_one_sym(kstate, k + 8), xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0);
    },
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t group) {
        if (kstate) xkb_state_update_mask(kstate, dep, lat, lck, 0, 0, group);
    },
    .repeat_info = [](void*, wl_keyboard*, int32_t, int32_t) {},
};

const wl_pointer_listener ptr_lis = {
    .enter = [](void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t x, wl_fixed_t y) { px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S; },
    .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) {},
    .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) { px = wl_fixed_to_double(x) / S; py = wl_fixed_to_double(y) / S; },
    .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t st) {
        if (st == WL_POINTER_BUTTON_STATE_PRESSED && button == BTN_LEFT) click(px, py);
    },
    .axis = [](void*, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t v) {
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) if (int n = wheel.steps(wl_fixed_to_double(v), cfg.list_row_h)) scroll_rows(n);
    },
    .frame = [](void*, wl_pointer*) {},
    .axis_source = [](void*, wl_pointer*, uint32_t s) { wheel.source(s); },
    .axis_stop = [](void*, wl_pointer*, uint32_t, uint32_t) {},
    .axis_discrete = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_value120 = [](void*, wl_pointer*, uint32_t, int32_t) {},
    .axis_relative_direction = [](void*, wl_pointer*, uint32_t, uint32_t) {},
    .warp = [](void*, wl_pointer*, wl_fixed_t, wl_fixed_t) {},
};

wl_keyboard* kb;
wl_pointer* ptr;
const wl_seat_listener seat_lis = {
    .capabilities = [](void*, wl_seat* s, uint32_t caps) {
        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kb) { kb = wl_seat_get_keyboard(s); wl_keyboard_add_listener(kb, &kb_lis, nullptr); }
        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) { ptr = wl_seat_get_pointer(s); wl_pointer_add_listener(ptr, &ptr_lis, nullptr); }
    },
    .name = [](void*, wl_seat*, const char*) {},
};

const zwlr_layer_surface_v1_listener lsurf_lis = {
    .configure = [](void*, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(s, serial);
        SW = w; SH = h; BW = hidpi.px(w); BH = hidpi.px(h); configured = true; dirty = true;
    },
    .closed = [](void*, zwlr_layer_surface_v1*) { running = false; },
};

const wl_registry_listener reg_lis = {
    .global = [](void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
        std::string i = iface;
        if (hidpi_global(r, name, iface)) return;
        if (i == wl_compositor_interface.name) comp = (wl_compositor*)wl_registry_bind(r, name, &wl_compositor_interface, 4);
        else if (i == wl_shm_interface.name) shm = (wl_shm*)wl_registry_bind(r, name, &wl_shm_interface, 1);
        else if (i == zwlr_layer_shell_v1_interface.name) lsh = (zwlr_layer_shell_v1*)wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u));
        else if (i == wl_seat_interface.name && !seat) {
            seat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, std::min(ver, 5u));
            wl_seat_add_listener(seat, &seat_lis, nullptr);
        }
    },
    .global_remove = [](void*, wl_registry*, uint32_t) {},
};

// ── self-test and preview ────────────────────────────────────────────────────
void selftest() {
    Status s;
    assert(parse_progress("     1,234,567  45%   12.34MB/s    0:01:23 (xfr#3, to-chk=10/20)", s));
    assert(s.done == 1234567 && s.speed == "12.34MB/s" && s.eta == "0:01:23" && s.files_done == 3);
    assert(!parse_progress("Folder/file 1.txt", s) && !parse_progress("", s));
    assert(fmt_bytes(512) == "512 B" && fmt_bytes(1536) == "1.50 KB" && fmt_bytes(3.5 * (1 << 30)) == "3.50 GB");
    assert(fmt_eta(83) == "1:23" && fmt_eta(3725) == "1:02:05" && fmt_eta(-1) == "–");

    // a real copy + verify + move in a temp dir
    std::string t = fs::temp_directory_path() / ("ncopy-test-" + std::to_string(getpid()));
    fs::create_directories(t + "/src/dir/sub");
    fs::create_directories(t + "/dst");
    std::ofstream(t + "/src/a.txt") << "hello";
    std::ofstream(t + "/src/dir/sub/b.bin") << std::string(3 << 20, 'x');
    std::ofstream(t + "/dst/a.txt") << "old";
    std::vector<std::string> src = {t + "/src/a.txt", t + "/src/dir"};
    Scan r = scan(src, t + "/dst");
    assert(r.files == 2 && r.bytes == 5 + (3u << 20) && r.existing == 1);
    assert(problem(src, t + "/dst", r, false).empty());
    assert(problem(src, t + "/src/dir/sub", r, false) == txt.inside);
    assert(problem({t + "/src/a.txt", t + "/dst/a.txt"}, t + "/x", r, false) == txt.same_name);
    setenv("XDG_RUNTIME_DIR", t.c_str(), 1);
    quiet = true;
    std::ofstream(t + "/job.json") << json({{"sources", src}, {"dest", t + "/dst"}, {"move", true}, {"conflict", REPLACE}}).dump();
    if (system((cfg.rsync + " --version >/dev/null 2>&1").c_str()) == 0) {
        assert(run_job(t + "/job.json") == 0);
        Status st;
        assert(read_status(st) && st.phase == DONE && st.files_total == 2);
        std::ifstream fa(t + "/dst/a.txt");
        std::string a;
        fa >> a;
        assert(a == "hello" && fs::file_size(t + "/dst/dir/sub/b.bin") == (3u << 20));
        assert(!fs::exists(t + "/src/a.txt") && !fs::exists(t + "/src/dir"));  // moved: originals gone after verify
        // rsync skips files whose size and time match; a move deletes only those whose bytes match too
        fs::create_directories(t + "/src2");
        std::ofstream(t + "/src2/c.txt") << "AAAA";
        std::ofstream(t + "/dst/c.txt") << "BBBB";
        std::ofstream(t + "/src2/e.txt") << "same";
        std::ofstream(t + "/dst/e.txt") << "same";
        for (auto n : {"/c.txt", "/e.txt"}) fs::last_write_time(t + "/dst" + n, fs::last_write_time(t + "/src2" + n));
        std::ofstream(t + "/job3.json") << json({{"sources", {t + "/src2/c.txt", t + "/src2/e.txt"}}, {"dest", t + "/dst"}, {"move", true}, {"conflict", REPLACE}}).dump();
        assert(run_job(t + "/job3.json") == 0);
        assert(fs::exists(t + "/src2/c.txt") && !fs::exists(t + "/src2/e.txt"));
    }
    // compress: a JPEG photo shrinks (EXIF kept by the encoder), a folder becomes a .zip, originals stay
    assert(media_ext("a.JPG", VISUAL) == ".jpg" && media_ext("a.heic", LOSSLESS) == "" && media_ext("a.png", SMALL) == ".png");
    assert(media_ext("a.mov", VISUAL) == ".mp4" && media_ext("a.mov", LOSSLESS) == "" && media_ext("a.pdf", VISUAL) == "");
    fs::create_directories(t + "/c/docs");
    std::ofstream(t + "/c/docs/notes.txt") << std::string(100000, 'n');
    std::ofstream(t + "/c/x.txt") << "x";
    assert(unique_path(t + "/c/x.txt") == t + "/c/x-2.txt" && unique_path(t + "/c/y.txt") == t + "/c/y.txt");
    bool tools = system((cfg.magick + " -version >/dev/null 2>&1 && " + cfg.zip + " -v >/dev/null 2>&1").c_str()) == 0;
    if (tools && system((cfg.magick + " -size 1200x900 plasma:fractal -quality 98 " + t + "/c/photo.jpg 2>/dev/null").c_str()) == 0) {
        fs::copy_file(t + "/c/photo.jpg", t + "/c/docs/photo.jpeg");  // docs/photo.jpeg and docs/photo.jpg: both end up .jpg
        fs::copy_file(t + "/c/photo.jpg", t + "/c/docs/photo.jpg");
        std::ofstream(t + "/c/-T") << std::string(1000, 't');  // not a zip option
        std::ofstream(t + "/job2.json") << json({{"compress", true}, {"sources", {t + "/c/photo.jpg", t + "/c/docs", t + "/c/-T"}}, {"dest", ""}, {"quality", VISUAL}}).dump();
        assert(run_job(t + "/job2.json") == 0);
        assert(fs::exists(t + "/c/-T.zip"));
        FILE* l = popen((cfg.zip + " -sf " + t + "/c/docs.zip").c_str(), "r");
        std::string list;
        for (char b[256]; fgets(b, sizeof b, l);) list += b;
        pclose(l);
        assert(list.find("docs/photo.jpg") != std::string::npos && list.find("docs/photo-2.jpg") != std::string::npos);
        assert(fs::exists(t + "/c/photo.jpg") && size_of(t + "/c/photo-compressed.jpg") < size_of(t + "/c/photo.jpg"));
        assert(fs::exists(t + "/c/docs.zip") && size_of(t + "/c/docs.zip") < 100000 + 2 * size_of(t + "/c/photo.jpg") && fs::exists(t + "/c/docs/notes.txt"));
        Status st;
        assert(read_status(st) && st.phase == DONE && st.compress && st.out > 0 && st.out < st.total);
    }
    std::error_code ec;
    fs::remove_all(t, ec);
    puts("selftest ok");
}

void preview(const std::string& dir) {  // each screen as a PNG, sample data
    load_theme();
    fit_sizes();
    S = ui_scale("settings");
    auto shot = [&](const std::string& name) {
        int w = int(cfg.win_w * S), h = int(cfg.win_h * S);
        cairo_surface_t* cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        cairo_t* c = cairo_create(cs);
        cairo_scale(c, S, S);
        draw_view(c, cfg.win_w, cfg.win_h);
        cairo_destroy(c);
        cairo_surface_write_to_png(cs, (dir + "/" + name + ".png").c_str());
        cairo_surface_destroy(cs);
    };
    sources = {user_dir("VIDEOS", "Videos"), user_dir("PICTURES", "Pictures")};
    dest = "/";
    shot("1-main");
    browse(false);
    for (size_t i = 0; i < entries.size() && i < 2; i++) toggle_pick(i);
    shot("2-browse");
    sc = {3870000000ULL, 1284, 5};
    blocker.clear();
    view = CONFIRM;
    shot("3-confirm");
    status = {1, COPY, false, false, 1520000000ULL, 3870000000ULL, 431, 1284, 0, "98.4MB/s", "0:00:24", "Videos/Wallpapers/midnight-meadow.mp4", "", "/run/media/drive/Backup"};
    view = PROGRESS;
    shot("4-progress");
    status.phase = DONE; status.done = status.total; status.files_done = status.files_total; status.speed.clear(); status.eta.clear(); status.current.clear();
    shot("5-done");
    compress_mode = true;
    view = MAIN;
    dest.clear();
    shot("6-compress");
    kinds = {24, 2, 3, 29, 145000000ULL};
    view = CONFIRM;
    shot("7-compress-confirm");
    status = {1, DONE, false, true, 145000000ULL, 145000000ULL, 29, 29, 21300000ULL, "", "", "", "", ""};
    view = PROGRESS;
    shot("8-compress-done");
}

int main(int argc, char** argv) {
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "--selftest") { selftest(); return 0; }
    if (cmd == "--preview" && argc > 2) { preview(argv[2]); return 0; }
    if (cmd == "run" && argc > 2) { load_theme(); return run_job(argv[2]); }
    compress_mode = cmd == "compress";
    if (!cmd.empty() && !compress_mode) { fprintf(stderr, "usage: ncopy [compress | run JOBFILE | --preview DIR | --selftest]\n"); return 2; }

    int lock = open(runtime(cfg.lock_file).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) != 0) {  // already open: a second launch closes it
        char b[16] = {};
        if (pread(lock, b, sizeof b - 1, 0) > 0 && atoi(b) > 0) kill(atoi(b), SIGTERM);
        return 0;
    }
    std::string pid = std::to_string(getpid());
    if (lock >= 0 && (ftruncate(lock, 0) != 0 || pwrite(lock, pid.data(), pid.size(), 0) < 0)) perror("ncopy: lock");
    load_theme();
    fit_sizes();
    auto [sw, sh] = focused_screen();  // where it opens
    S = fit_scale(ui_scale("settings"), cfg.win_w, cfg.win_h, sw, sh, cfg.screen_margin);
    quality = theme.compress_quality;
    if (read_status(status) && !finished(status.phase) && status.pid > 0 && kill(status.pid, 0) == 0) view = PROGRESS;  // reopened while running

    dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "ncopy: cannot connect to wayland\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_lis, nullptr);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !lsh) { fprintf(stderr, "ncopy: compositor lacks wl_shm or layer-shell\n"); return 1; }
    surf = wl_compositor_create_surface(comp);
    lsurf = zwlr_layer_shell_v1_get_layer_surface(lsh, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "ncopy");
    zwlr_layer_surface_v1_set_size(lsurf, int(cfg.win_w * S), int(cfg.win_h * S));
    zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_lis, nullptr);
    scale_attach(hidpi, surf, [](Scale&) { BW = hidpi.px(SW); BH = hidpi.px(SH); dirty = true; });
    wl_surface_commit(surf);

    while (running) {
        wl_display_dispatch_pending(dpy);
        if (dirty) draw();
        while (wl_display_prepare_read(dpy) != 0) wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        pollfd fds[1] = {{wl_display_get_fd(dpy), POLLIN, 0}};
        int timeout = view == PROGRESS || cancel_armed ? cfg.ui_tick_ms : -1;  // wakes only while a transfer is shown
        int n = poll(fds, 1, timeout);
        if (n < 0) {
            wl_display_cancel_read(dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(dpy) < 0) break; }
        else wl_display_cancel_read(dpy);
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        if (n == 0) {
            if (view == PROGRESS) {
                Status s;
                if (read_status(s)) {
                    if (!finished(s.phase) && s.pid > 0 && kill(s.pid, 0) != 0) { s.phase = FAILED; s.error = txt.phases[FAILED]; }
                    status = s;
                }
                dirty = true;
            }
            if (cancel_armed && mono_ms() - cancel_armed > cfg.confirm_s * 1000) { cancel_armed = 0; dirty = true; }
        }
    }
    return 0;
}
