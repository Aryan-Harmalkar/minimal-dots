// External device enumeration, USB class/BadUSB classification, UDisks2/BlueZ/Thunderbolt/USBGuard helpers.
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <linux/netlink.h>
#include <map>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>
#include "xdg.hpp"
#include "theme.hpp"
#ifdef NIRI_DOTS_DEVICES_DBUS
#include <sdbus-c++/sdbus-c++.h>
#endif

enum UsbClass { USB_STORAGE, USB_SUSPICIOUS, USB_HID, USB_AUDIO, USB_VIDEO, USB_NET, USB_HUB, USB_OTHER };

struct UsbRuleSpec {
    uint32_t id = 0;
    std::string target;  // allow | block | reject
    std::string vid_pid;
    std::string serial;
    std::string name;
    std::string hash;
    std::string via_port;
    std::vector<std::string> ifaces;  // full tuples e.g. "08:06:50" or "03:01:01"
    bool valid = false;
};

struct ExtUsb {
    std::string sysname, syspath, vid, pid, serial, vendor, product, speed, power, removable;
    bool authorized = true;
    bool has_storage = false;
    std::string dev_class;
    std::vector<std::string> if_classes;  // e.g. "08:06:50" or "08"
    UsbClass cls = USB_OTHER;
    std::string category;
    uint32_t usbguard_id = 0;
    std::string usbguard_target;  // allow | block | reject | ""
};

struct ExtDrive {
    std::string dev_name, dev_path, vendor, model, fs_type, label, mount_point, bus;
    std::string udisks_block, udisks_drive;
    std::vector<std::string> mounted_blocks;
    uint64_t size_bytes = 0;
    bool removable = false, mmc = false, ro = false, encrypted = false;
};

struct ExtDisplay {
    std::string name, model, mode;
    bool connected = true;
};

struct ExtBt {
    std::string path, name, addr, icon;
    int battery = -1;
    bool connected = false;
};

struct ExtTb {
    std::string sysname, name, vendor, uuid;
    bool authorized = false;
};

struct GateEvent {
    int64_t ts = 0;
    std::string name, detail, action;  // allow | trust | reject | auto | blocked
};

inline std::string dev_trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t')) a++;
    return s.substr(a);
}

inline std::string dev_read(const std::filesystem::path& p) {
    std::ifstream f(p);
    std::string s;
    std::getline(f, s);
    return dev_trim(s);
}

inline std::string dev_lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::string usb_base_class(const std::string& cls) {
    std::string c = dev_lower(cls);
    size_t colon = c.find(':');
    if (colon != std::string::npos) c = c.substr(0, colon);
    if (c.size() == 1) c = "0" + c;
    return c;
}

// Classifies a USB device by device + interface classes and detects BadUSB / suspicious combinations.
inline UsbClass classify_usb(const std::string& dev_class, const std::vector<std::string>& if_classes,
                             std::string* category_out = nullptr, bool* has_storage_out = nullptr) {
    bool has_storage = false, has_mtp = false, has_hid = false, has_net = false;
    bool has_bt = false, has_audio = false, has_video = false, has_hub = false, has_vendor = false;
    bool has_cdc_data = false;

    auto feed = [&](const std::string& raw) {
        std::string full = dev_lower(raw);
        std::string b = usb_base_class(full);
        if (b.empty() || b == "00" || b == "ef") return;
        if (b == "08") has_storage = true;
        else if (b == "06") has_mtp = true;
        else if (b == "03") has_hid = true;
        else if (b == "02") has_net = true;
        else if (b == "0a") has_cdc_data = true;
        else if (b == "e0") {
            if (full == "e0:01:01") has_bt = true;
            else if (full.find(':') != std::string::npos || if_classes.empty()) has_net = true;  // RNDIS (e0:01:03) / wireless net
        } else if (b == "01") has_audio = true;
        else if (b == "0e") has_video = true;
        else if (b == "09") has_hub = true;
        else if (b == "ff") has_vendor = true;
    };

    feed(dev_class);
    for (auto& c : if_classes) feed(c);

    bool storage_flag = has_storage || has_mtp;
    if (has_storage_out) *has_storage_out = storage_flag;

    auto set = [&](UsbClass r, const char* label) {
        if (category_out) *category_out = label;
        return r;
    };

    if (has_hid && (has_storage || has_net || has_cdc_data)) return set(USB_SUSPICIOUS, "Composite HID (BadUSB)");
    if (has_storage) return set(USB_STORAGE, "Mass Storage");
    if (has_mtp) return set(USB_STORAGE, "Phone / MTP");
    if (has_net || has_cdc_data) return set(USB_SUSPICIOUS, "USB Network / RNDIS");
    if (has_hub && !has_hid && !has_audio && !has_video) return set(USB_HUB, "USB Hub");
    if (has_hid) return set(USB_HID, "Input (HID)");
    if (has_audio) return set(USB_AUDIO, "USB Audio");
    if (has_video) return set(USB_VIDEO, "Camera");
    if (has_bt) return set(USB_OTHER, "Bluetooth");
    if (has_vendor) return set(USB_SUSPICIOUS, "Vendor Device");
    return set(USB_OTHER, "USB Device");
}

inline bool should_gate_usb(const std::string& mode, bool strict_hid, bool internal_fixed, UsbClass cls, bool has_storage) {
    if (cls == USB_HUB || internal_fixed) return false;
    if (mode == "storage") return cls == USB_STORAGE || has_storage;
    if (mode == "all") return true;
    return cls == USB_STORAGE || cls == USB_SUSPICIOUS || has_storage || (strict_hid && cls == USB_HID);
}

inline UsbRuleSpec parse_usbguard_rule(const std::string& rule) {
    UsbRuleSpec s;
    std::vector<std::string> toks;
    for (size_t i = 0; i < rule.size();) {
        while (i < rule.size() && std::isspace(static_cast<unsigned char>(rule[i]))) i++;
        if (i >= rule.size()) break;
        if (rule[i] == '"') {
            size_t j = ++i;
            std::string q;
            while (j < rule.size() && rule[j] != '"') {
                if (rule[j] == '\\' && j + 1 < rule.size()) j++;
                q += rule[j++];
            }
            toks.push_back(q);
            i = j < rule.size() ? j + 1 : j;
        } else {
            size_t j = i;
            while (j < rule.size() && !std::isspace(static_cast<unsigned char>(rule[j]))) j++;
            toks.push_back(rule.substr(i, j - i));
            i = j;
        }
    }
    if (toks.empty()) return s;
    if (toks[0] == "allow" || toks[0] == "block" || toks[0] == "reject") {
        s.target = toks[0];
        s.valid = true;
    }
    for (size_t i = 1; i + 1 < toks.size(); i++) {
        if (toks[i] == "id") s.vid_pid = toks[++i];
        else if (toks[i] == "serial") s.serial = toks[++i];
        else if (toks[i] == "name") s.name = toks[++i];
        else if (toks[i] == "hash") s.hash = toks[++i];
        else if (toks[i] == "via-port") s.via_port = toks[++i];
        else if (toks[i] == "with-interface") {
            if (toks[i + 1] == "{") {
                for (i += 2; i < toks.size() && toks[i] != "}"; i++)
                    if (toks[i].find(':') != std::string::npos) s.ifaces.push_back(toks[i]);
            } else if (toks[i + 1] == "equals" || toks[i + 1] == "one-of" || toks[i + 1] == "all-of" || toks[i + 1] == "none-of") {
                if (i + 2 < toks.size() && toks[i + 2] == "{") {
                    for (i += 3; i < toks.size() && toks[i] != "}"; i++)
                        if (toks[i].find(':') != std::string::npos) s.ifaces.push_back(toks[i]);
                }
            } else if (toks[i + 1].find(':') != std::string::npos) {
                s.ifaces.push_back(toks[++i]);
            }
        }
    }
    return s;
}

inline std::string format_usb_speed(const std::string& mbps) {
    int v = atoi(mbps.c_str());
    if (v <= 0) return "";
    if (v >= 1000) {
        char b[24];
        if (v % 1000 == 0) snprintf(b, sizeof b, "%d Gbps", v / 1000);
        else snprintf(b, sizeof b, "%.1f Gbps", v / 1000.0);
        return b;
    }
    return std::to_string(v) + " Mbps";
}

inline std::string format_dev_bytes(uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = double(bytes);
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; u++; }
    char b[32];
    snprintf(b, sizeof b, u <= 1 ? "%.0f %s" : "%.1f %s", v, units[u]);
    return b;
}

inline std::vector<ExtUsb> read_usb_devices(const std::string& usb_dir = "/sys/bus/usb/devices", bool include_internal = false) {
    namespace fs = std::filesystem;
    std::vector<ExtUsb> out;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(usb_dir, ec)) {
        std::string name = e.path().filename();
        if (name.rfind("usb", 0) == 0 || name.find(':') != std::string::npos) continue;
        if (!fs::exists(e.path() / "idVendor", ec)) continue;
        std::string rem = dev_read(e.path() / "removable");
        if (!include_internal && rem == "fixed") continue;
        ExtUsb d;
        d.sysname = name;
        d.syspath = e.path();
        d.vid = dev_read(e.path() / "idVendor");
        d.pid = dev_read(e.path() / "idProduct");
        d.serial = dev_read(e.path() / "serial");
        d.vendor = dev_read(e.path() / "manufacturer");
        d.product = dev_read(e.path() / "product");
        d.speed = format_usb_speed(dev_read(e.path() / "speed"));
        d.power = dev_read(e.path() / "bMaxPower");
        d.removable = rem;
        d.authorized = dev_read(e.path() / "authorized") != "0";
        d.dev_class = dev_read(e.path() / "bDeviceClass");
        std::string pref = name + ":";
        for (auto& sub : fs::directory_iterator(e.path(), ec)) {
            std::string sn = sub.path().filename();
            if (sn.rfind(pref, 0) != 0) continue;
            std::string ic = dev_read(sub.path() / "bInterfaceClass");
            std::string isc = dev_read(sub.path() / "bInterfaceSubClass");
            std::string ipr = dev_read(sub.path() / "bInterfaceProtocol");
            if (!ic.empty()) {
                if (!isc.empty() && !ipr.empty()) d.if_classes.push_back(ic + ":" + isc + ":" + ipr);
                else d.if_classes.push_back(ic);
            }
        }
        d.cls = classify_usb(d.dev_class, d.if_classes, &d.category, &d.has_storage);
        out.push_back(std::move(d));
    }
    std::sort(out.begin(), out.end(), [](const ExtUsb& a, const ExtUsb& b) { return a.sysname < b.sysname; });
    return out;
}

inline std::vector<ExtDrive> read_external_drives(const std::string& block_dir = "/sys/class/block") {
    namespace fs = std::filesystem;
    std::vector<ExtDrive> out;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(block_dir, ec)) {
        std::string name = e.path().filename();
        if (name.rfind("loop", 0) == 0 || name.rfind("zram", 0) == 0 || name.rfind("ram", 0) == 0 ||
            name.rfind("dm-", 0) == 0 || fs::exists(e.path() / "partition", ec)) continue;
        bool rem = dev_read(e.path() / "removable") == "1";
        bool mmc = name.rfind("mmcblk", 0) == 0;
        std::string target = fs::canonical(e.path(), ec);
        bool is_usb = target.find("/usb") != std::string::npos;
        if (!rem && !mmc && !is_usb) continue;
        uint64_t sectors = strtoull(dev_read(e.path() / "size").c_str(), nullptr, 10);
        if (sectors == 0) continue;  // empty card reader slot
        ExtDrive d;
        d.dev_name = name;
        d.dev_path = "/dev/" + name;
        d.removable = rem;
        d.mmc = mmc;
        d.ro = dev_read(e.path() / "ro") == "1";
        d.size_bytes = sectors * 512ULL;
        d.vendor = dev_read(e.path() / "device/vendor");
        d.model = dev_read(e.path() / "device/model");
        if (d.model.empty()) d.model = dev_read(e.path() / "device/name");
        d.bus = is_usb ? "USB" : mmc ? "SD/MMC" : "Removable";
        out.push_back(std::move(d));
    }
    std::sort(out.begin(), out.end(), [](const ExtDrive& a, const ExtDrive& b) { return a.dev_name < b.dev_name; });
    return out;
}

inline std::vector<ExtTb> read_thunderbolt_devices(const std::string& tb_dir = "/sys/bus/thunderbolt/devices") {
    namespace fs = std::filesystem;
    std::vector<ExtTb> out;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(tb_dir, ec)) {
        std::string name = e.path().filename();
        if (name.rfind("domain", 0) == 0 || !fs::exists(e.path() / "authorized", ec)) continue;
        ExtTb t;
        t.sysname = name;
        t.name = dev_read(e.path() / "device_name");
        t.vendor = dev_read(e.path() / "vendor_name");
        t.uuid = dev_read(e.path() / "unique_id");
        t.authorized = dev_read(e.path() / "authorized") != "0";
        out.push_back(std::move(t));
    }
    return out;
}

inline std::vector<ExtDisplay> read_external_displays() {
    std::vector<ExtDisplay> out;
    nlohmann::json r = nlohmann::json::parse(niri_call("\"Outputs\""), nullptr, false);
    if (r.is_object() && r.contains("Ok") && r["Ok"]["Outputs"].is_object()) {
        for (auto& [name, o] : r["Ok"]["Outputs"].items()) {
            if (name.rfind("eDP", 0) == 0) continue;
            ExtDisplay d;
            d.name = name;
            std::string make = o.value("make", ""), mod = o.value("model", "");
            d.model = dev_trim(make + (make.empty() || mod.empty() ? "" : " ") + mod);
            if (o.contains("current_mode") && o["current_mode"].is_number_integer() && o["modes"].is_array()) {
                size_t idx = o["current_mode"].get<size_t>();
                if (idx < o["modes"].size()) {
                    auto& m = o["modes"][idx];
                    char b[48];
                    snprintf(b, sizeof b, "%dx%d @ %.0f Hz", m.value("width", 0), m.value("height", 0), m.value("refresh_rate", 0) / 1000.0);
                    d.mode = b;
                }
            }
            out.push_back(std::move(d));
        }
        return out;
    }
    namespace fs = std::filesystem;
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/sys/class/drm", ec)) {
        std::string n = e.path().filename();
        if (n.rfind("card", 0) != 0 || n.find("-eDP-") != std::string::npos || n.find("Writeback") != std::string::npos) continue;
        if (dev_read(e.path() / "status") == "connected") {
            size_t dash = n.find('-');
            out.push_back({dash == std::string::npos ? n : n.substr(dash + 1), "", "Connected", true});
        }
    }
    return out;
}

inline std::string gate_events_path() { return runtime_dir() + "/niri-dots-usb-events"; }

inline void log_gate_event(const GateEvent& ev, size_t keep = 12) {
    std::string p = gate_events_path();
    std::vector<std::string> lines;
    {
        std::ifstream in(p);
        for (std::string l; std::getline(in, l);) if (!l.empty()) lines.push_back(l);
    }
    auto clean = [](std::string s) {
        for (char& c : s) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
        return s;
    };
    std::string row = std::to_string(ev.ts ? ev.ts : time(nullptr)) + "\t" + clean(ev.action) + "\t" + clean(ev.name) + "\t" + clean(ev.detail);
    lines.insert(lines.begin(), row);
    if (lines.size() > keep) lines.resize(keep);
    std::ofstream out(p + ".tmp");
    for (auto& l : lines) out << l << "\n";
    out.close();
    std::filesystem::rename(p + ".tmp", p);
}

inline std::vector<GateEvent> read_gate_events() {
    std::vector<GateEvent> out;
    std::ifstream in(gate_events_path());
    for (std::string l; std::getline(in, l);) {
        size_t a = l.find('\t'), b = a == std::string::npos ? a : l.find('\t', a + 1),
               c = b == std::string::npos ? b : l.find('\t', b + 1);
        if (c == std::string::npos) continue;
        out.push_back({strtoll(l.substr(0, a).c_str(), nullptr, 10),
                       l.substr(b + 1, c - b - 1), l.substr(c + 1), l.substr(a + 1, b - a - 1)});
    }
    return out;
}

inline int open_udev_monitor_fd() {
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    if (fd < 0) return -1;
    sockaddr_nl sa{};
    sa.nl_family = AF_NETLINK;
    sa.nl_pid = 0;
    sa.nl_groups = 2;  // udev processed events (fallback to kernel group 1 if needed)
    if (bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0) {
        sa.nl_groups = 1;
        if (bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0) { close(fd); return -1; }
    }
    return fd;
}

inline std::vector<std::string> drain_udev_monitor_all(int fd) {
    char buf[4096];
    std::vector<std::string> hits;
    for (ssize_t n; (n = recv(fd, buf, sizeof buf - 1, 0)) > 0;) {
        for (ssize_t i = 0; i < n; i++) if (buf[i] == '\0') buf[i] = '\n';
        buf[n] = '\0';
        std::string msg(buf, n);
        if (msg.find("SUBSYSTEM=usb") != std::string::npos || msg.find("SUBSYSTEM=block") != std::string::npos ||
            msg.find("SUBSYSTEM=drm") != std::string::npos || msg.find("SUBSYSTEM=mmc") != std::string::npos ||
            msg.find("SUBSYSTEM=thunderbolt") != std::string::npos)
            hits.push_back(std::move(msg));
    }
    return hits;
}

inline std::string drain_udev_monitor(int fd) {
    auto hits = drain_udev_monitor_all(fd);
    return hits.empty() ? std::string{} : hits.back();
}

inline std::string uevent_field(const std::string& msg, const std::string& key) {
    std::istringstream in(msg);
    std::string pref = key + "=";
    for (std::string l; std::getline(in, l);)
        if (l.rfind(pref, 0) == 0) return l.substr(pref.size());
    return {};
}

#ifdef NIRI_DOTS_DEVICES_DBUS
inline bool usbguard_available(sdbus::IConnection* bus = nullptr) {
    try {
        std::unique_ptr<sdbus::IConnection> owned;
        if (!bus) { owned = sdbus::createSystemBusConnection(); bus = owned.get(); }
        auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.usbguard1"}, sdbus::ObjectPath{"/org/usbguard1/Devices"});
        std::vector<sdbus::Struct<uint32_t, std::string>> devs;
        p->callMethod("listDevices").onInterface("org.usbguard.Devices1").withTimeout(std::chrono::milliseconds(500)).withArguments(std::string("match")).storeResultsTo(devs);
        return true;
    } catch (const sdbus::Error&) { return false; }
}

// Checks Introspect XML so DevicePresenceChanged works cleanly on both uint32 and string target signatures.
inline bool usbguard_signal_target_is_uint(sdbus::IConnection& bus) {
    try {
        auto p = sdbus::createProxy(bus, sdbus::ServiceName{"org.usbguard1"}, sdbus::ObjectPath{"/org/usbguard1/Devices"});
        std::string xml;
        p->callMethod("Introspect").onInterface("org.freedesktop.DBus.Introspectable").withTimeout(std::chrono::milliseconds(500)).storeResultsTo(xml);
        size_t pos = xml.find("DevicePresenceChanged");
        if (pos == std::string::npos) return false;
        size_t end = xml.find("</signal>", pos);
        std::string sig = xml.substr(pos, end == std::string::npos ? 300 : end - pos);
        return sig.find("name=\"target\" type=\"u\"") != std::string::npos || sig.find("type=\"u\" name=\"target\"") != std::string::npos;
    } catch (const sdbus::Error&) { return false; }
}

inline std::vector<UsbRuleSpec> usbguard_list_devices(const std::string& query = "match", sdbus::IConnection* bus = nullptr) {
    std::vector<UsbRuleSpec> out;
    try {
        std::unique_ptr<sdbus::IConnection> owned;
        if (!bus) { owned = sdbus::createSystemBusConnection(); bus = owned.get(); }
        auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.usbguard1"}, sdbus::ObjectPath{"/org/usbguard1/Devices"});
        std::vector<sdbus::Struct<uint32_t, std::string>> raw;
        p->callMethod("listDevices").onInterface("org.usbguard.Devices1").withTimeout(std::chrono::milliseconds(800)).withArguments(query).storeResultsTo(raw);
        for (auto& r : raw) {
            UsbRuleSpec spec = parse_usbguard_rule(r.get<1>());
            spec.id = r.get<0>();
            if (spec.valid) out.push_back(std::move(spec));
        }
    } catch (const sdbus::Error&) {}
    return out;
}

inline std::vector<UsbRuleSpec> usbguard_list_rules(sdbus::IConnection* bus = nullptr) {
    std::vector<UsbRuleSpec> out;
    try {
        std::unique_ptr<sdbus::IConnection> owned;
        if (!bus) { owned = sdbus::createSystemBusConnection(); bus = owned.get(); }
        auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.usbguard1"}, sdbus::ObjectPath{"/org/usbguard1/Policy"});
        std::vector<sdbus::Struct<uint32_t, std::string>> raw;
        p->callMethod("listRules").onInterface("org.usbguard.Policy1").withTimeout(std::chrono::milliseconds(800)).withArguments(std::string("match")).storeResultsTo(raw);
        for (auto& r : raw) {
            UsbRuleSpec spec = parse_usbguard_rule(r.get<1>());
            spec.id = r.get<0>();
            if (spec.valid) out.push_back(std::move(spec));
        }
    } catch (const sdbus::Error&) {}
    return out;
}

// target: 0 = Allow, 1 = Block, 2 = Reject
inline bool usbguard_apply_device(uint32_t id, uint32_t target, bool permanent, std::string* err = nullptr, sdbus::IConnection* bus = nullptr) {
    try {
        std::unique_ptr<sdbus::IConnection> owned;
        if (!bus) { owned = sdbus::createSystemBusConnection(); bus = owned.get(); }
        auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.usbguard1"}, sdbus::ObjectPath{"/org/usbguard1/Devices"});
        uint32_t rule_id = 0;
        p->callMethod("applyDevicePolicy").onInterface("org.usbguard.Devices1").withTimeout(std::chrono::milliseconds(1500))
            .withArguments(id, target, permanent).storeResultsTo(rule_id);
        return true;
    } catch (const sdbus::Error& e) {
        if (err) *err = e.getMessage();
        return false;
    }
}

inline bool usbguard_remove_rule(uint32_t rule_id, sdbus::IConnection* bus = nullptr) {
    try {
        std::unique_ptr<sdbus::IConnection> owned;
        if (!bus) { owned = sdbus::createSystemBusConnection(); bus = owned.get(); }
        auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.usbguard1"}, sdbus::ObjectPath{"/org/usbguard1/Policy"});
        p->callMethod("removeRule").onInterface("org.usbguard.Policy1").withTimeout(std::chrono::milliseconds(800)).withArguments(rule_id);
        return true;
    } catch (const sdbus::Error&) { return false; }
}

inline void enrich_drives_udisks(std::vector<ExtDrive>& drives, sdbus::IConnection* bus = nullptr) {
    if (drives.empty()) return;
    try {
        std::unique_ptr<sdbus::IConnection> owned;
        if (!bus) { owned = sdbus::createSystemBusConnection(); bus = owned.get(); }
        auto om = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.UDisks2"}, sdbus::ObjectPath{"/org/freedesktop/UDisks2"});
        using Props = std::map<std::string, sdbus::Variant>;
        using Ifaces = std::map<std::string, Props>;
        std::map<sdbus::ObjectPath, Ifaces> objs;
        om->callMethod("GetManagedObjects").onInterface("org.freedesktop.DBus.ObjectManager").withTimeout(std::chrono::milliseconds(800)).storeResultsTo(objs);
        auto bytes_str = [](const sdbus::Variant& v) -> std::string {
            if (!v.containsValueOfType<std::vector<uint8_t>>()) return "";
            auto raw = v.get<std::vector<uint8_t>>();
            std::string s;
            for (uint8_t c : raw) { if (c == 0) break; s += char(c); }
            return s;
        };
        auto array_of_bytes_str = [](const sdbus::Variant& v) -> std::string {
            if (!v.containsValueOfType<std::vector<std::vector<uint8_t>>>()) return "";
            auto list = v.get<std::vector<std::vector<uint8_t>>>();
            if (list.empty()) return "";
            std::string s;
            for (uint8_t c : list[0]) { if (c == 0) break; s += char(c); }
            return s;
        };
        for (auto& d : drives) {
            std::string drive_path;
            for (auto& [op, ifs] : objs) {
                auto bit = ifs.find("org.freedesktop.UDisks2.Block");
                if (bit == ifs.end()) continue;
                std::string dev = bytes_str(bit->second["Device"]);
                std::string drv = bit->second.count("Drive") && bit->second["Drive"].containsValueOfType<sdbus::ObjectPath>()
                    ? std::string(bit->second["Drive"].get<sdbus::ObjectPath>()) : "";
                if (dev == d.dev_path) {
                    d.udisks_block = op;
                    d.udisks_drive = drv;
                    drive_path = drv;
                    if (bit->second.count("IdType") && bit->second["IdType"].containsValueOfType<std::string>())
                        d.fs_type = bit->second["IdType"].get<std::string>();
                    if (bit->second.count("IdLabel") && bit->second["IdLabel"].containsValueOfType<std::string>())
                        d.label = bit->second["IdLabel"].get<std::string>();
                }
            }
            for (auto& [op, ifs] : objs) {
                auto bit = ifs.find("org.freedesktop.UDisks2.Block");
                if (bit == ifs.end()) continue;
                std::string drv = bit->second.count("Drive") && bit->second["Drive"].containsValueOfType<sdbus::ObjectPath>()
                    ? std::string(bit->second["Drive"].get<sdbus::ObjectPath>()) : "";
                bool match = op == d.udisks_block || (!drive_path.empty() && drv == drive_path);
                if (!match) continue;
                if (ifs.count("org.freedesktop.UDisks2.Encrypted")) d.encrypted = true;
                if (d.fs_type.empty() && bit->second.count("IdType") && bit->second["IdType"].containsValueOfType<std::string>())
                    d.fs_type = bit->second["IdType"].get<std::string>();
                if (d.label.empty() && bit->second.count("IdLabel") && bit->second["IdLabel"].containsValueOfType<std::string>())
                    d.label = bit->second["IdLabel"].get<std::string>();
                auto fit = ifs.find("org.freedesktop.UDisks2.Filesystem");
                if (fit != ifs.end() && fit->second.count("MountPoints")) {
                    std::string mp = array_of_bytes_str(fit->second["MountPoints"]);
                    if (!mp.empty()) {
                        d.mount_point = mp;
                        d.mounted_blocks.push_back(op);
                    }
                }
            }
        }
    } catch (const sdbus::Error&) {}
}

inline bool udisks_eject_drive(const ExtDrive& d, std::string* err = nullptr, sdbus::IConnection* bus = nullptr) {
    try {
        std::unique_ptr<sdbus::IConnection> owned;
        if (!bus) { owned = sdbus::createSystemBusConnection(); bus = owned.get(); }
        std::map<std::string, sdbus::Variant> opts;
        for (auto& bp : d.mounted_blocks) {
            auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.UDisks2"}, sdbus::ObjectPath{bp});
            p->callMethod("Unmount").onInterface("org.freedesktop.UDisks2.Filesystem").withTimeout(std::chrono::milliseconds(5000)).withArguments(opts);
        }
        if (!d.udisks_drive.empty() && d.udisks_drive != "/") {
            auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.freedesktop.UDisks2"}, sdbus::ObjectPath{d.udisks_drive});
            p->callMethod("PowerOff").onInterface("org.freedesktop.UDisks2.Drive").withTimeout(std::chrono::milliseconds(5000)).withArguments(opts);
        }
        return true;
    } catch (const sdbus::Error& e) {
        if (err) *err = e.getMessage();
        return false;
    }
}

inline std::vector<ExtBt> read_bt_external(sdbus::IConnection* bus = nullptr) {
    std::vector<ExtBt> out;
    try {
        std::unique_ptr<sdbus::IConnection> owned;
        if (!bus) { owned = sdbus::createSystemBusConnection(); bus = owned.get(); }
        auto om = sdbus::createProxy(*bus, sdbus::ServiceName{"org.bluez"}, sdbus::ObjectPath{"/"});
        using Props = std::map<std::string, sdbus::Variant>;
        using Ifaces = std::map<std::string, Props>;
        std::map<sdbus::ObjectPath, Ifaces> objs;
        om->callMethod("GetManagedObjects").onInterface("org.freedesktop.DBus.ObjectManager").withTimeout(std::chrono::milliseconds(600)).storeResultsTo(objs);
        for (auto& [op, ifs] : objs) {
            auto dit = ifs.find("org.bluez.Device1");
            if (dit == ifs.end()) continue;
            bool conn = dit->second.count("Connected") && dit->second["Connected"].containsValueOfType<bool>() && dit->second["Connected"].get<bool>();
            if (!conn) continue;
            ExtBt b;
            b.path = op;
            b.connected = true;
            if (dit->second.count("Name") && dit->second["Name"].containsValueOfType<std::string>()) b.name = dit->second["Name"].get<std::string>();
            if (dit->second.count("Address") && dit->second["Address"].containsValueOfType<std::string>()) b.addr = dit->second["Address"].get<std::string>();
            if (dit->second.count("Icon") && dit->second["Icon"].containsValueOfType<std::string>()) b.icon = dit->second["Icon"].get<std::string>();
            auto bit = ifs.find("org.bluez.Battery1");
            if (bit != ifs.end() && bit->second.count("Percentage") && bit->second["Percentage"].containsValueOfType<uint8_t>())
                b.battery = bit->second["Percentage"].get<uint8_t>();
            out.push_back(std::move(b));
        }
    } catch (const sdbus::Error&) {}
    return out;
}

inline bool bt_disconnect_external(const std::string& path, sdbus::IConnection* bus = nullptr) {
    try {
        std::unique_ptr<sdbus::IConnection> owned;
        if (!bus) { owned = sdbus::createSystemBusConnection(); bus = owned.get(); }
        auto p = sdbus::createProxy(*bus, sdbus::ServiceName{"org.bluez"}, sdbus::ObjectPath{path});
        p->callMethod("Disconnect").onInterface("org.bluez.Device1").withTimeout(std::chrono::milliseconds(2000));
        return true;
    } catch (const sdbus::Error&) { return false; }
}
#endif
