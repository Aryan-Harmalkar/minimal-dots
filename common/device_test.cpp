// Unit tests for common/devices.hpp: make -C common test
#include "devices.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

static void write_f(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p);
    f << s << "\n";
}

int main() {
    std::string d = runtime_dir() + "/devtest";
    setenv("XDG_RUNTIME_DIR", d.c_str(), 1);
    fs::remove_all(d);
    fs::create_directories(d);

    std::string cat;
    bool st = false;
    assert(classify_usb("00", {"08:06:50"}, &cat, &st) == USB_STORAGE && st && cat == "Mass Storage");
    assert(classify_usb("00", {"03:01:01"}, &cat, &st) == USB_HID && !st);
    assert(classify_usb("00", {"03:01:01", "08:06:50"}, &cat, &st) == USB_SUSPICIOUS && st && cat == "Composite HID (BadUSB)");
    assert(classify_usb("00", {"03:01:01", "02:02:00"}, &cat, &st) == USB_SUSPICIOUS && !st);
    assert(classify_usb("e0", {"e0:01:03"}, &cat, &st) == USB_SUSPICIOUS && cat == "USB Network / RNDIS");
    assert(classify_usb("e0", {"e0:01:01"}, &cat, &st) == USB_OTHER && cat == "Bluetooth");
    assert(classify_usb("09", {"09:00:00"}, &cat, &st) == USB_HUB);
    assert(classify_usb("ff", {"ff:00:00"}, &cat, &st) == USB_SUSPICIOUS);

    // Gating matrix across modes
    assert(!should_gate_usb("all", true, true, USB_STORAGE, true));       // internal fixed ignored
    assert(!should_gate_usb("all", true, false, USB_HUB, false));        // hubs ignored
    assert(should_gate_usb("storage", false, false, USB_STORAGE, true));
    assert(should_gate_usb("storage", false, false, USB_SUSPICIOUS, true));   // composite HID+Storage
    assert(!should_gate_usb("storage", false, false, USB_HID, false));
    assert(should_gate_usb("suspicious", false, false, USB_SUSPICIOUS, false));
    assert(!should_gate_usb("suspicious", false, false, USB_HID, false));
    assert(should_gate_usb("suspicious", true, false, USB_HID, false));  // strict HID
    assert(should_gate_usb("all", false, false, USB_AUDIO, false));

    // USBGuard rule parsing
    UsbRuleSpec sp = parse_usbguard_rule("block id 0781:5580 serial \"AA01\" name \"SanDisk Ultra\" hash \"abc\" parent-hash \"def\" via-port \"2-1\" with-interface { 08:06:50 03:00:00 }");
    assert(sp.valid && sp.target == "block" && sp.vid_pid == "0781:5580" && sp.serial == "AA01" &&
           sp.name == "SanDisk Ultra" && sp.via_port == "2-1" && sp.ifaces.size() == 2 && sp.ifaces[0] == "08:06:50");
    UsbRuleSpec sp2 = parse_usbguard_rule("allow id 1d6b:0002 with-interface equals { 09:00:00 }");
    assert(sp2.valid && sp2.target == "allow" && sp2.ifaces.size() == 1 && sp2.ifaces[0] == "09:00:00");

    // Mock sysfs USB tree
    fs::path u = fs::path(d) / "usb";
    write_f(u / "usb1/idVendor", "1d6b");
    write_f(u / "1-4/idVendor", "3277");
    write_f(u / "1-4/idProduct", "0029");
    write_f(u / "1-4/removable", "fixed");
    write_f(u / "1-4/product", "Webcam");
    write_f(u / "1-4/1-4:1.0/bInterfaceClass", "0e");
    write_f(u / "2-1/idVendor", "0781");
    write_f(u / "2-1/idProduct", "5580");
    write_f(u / "2-1/removable", "removable");
    write_f(u / "2-1/authorized", "0");
    write_f(u / "2-1/speed", "5000");
    write_f(u / "2-1/bMaxPower", "300mA");
    write_f(u / "2-1/product", "Flash Drive");
    write_f(u / "2-1/manufacturer", "SanDisk");
    write_f(u / "2-1/2-1:1.0/bInterfaceClass", "08");
    write_f(u / "2-1/2-1:1.0/bInterfaceSubClass", "06");
    write_f(u / "2-1/2-1:1.0/bInterfaceProtocol", "50");

    auto devs = read_usb_devices(u, false);
    assert(devs.size() == 1 && devs[0].sysname == "2-1" && !devs[0].authorized && devs[0].cls == USB_STORAGE &&
           devs[0].speed == "5 Gbps" && devs[0].vendor == "SanDisk");
    assert(read_usb_devices(u, true).size() == 2);

    // Mock block & thunderbolt trees
    fs::path b = fs::path(d) / "block";
    write_f(b / "nvme0n1/removable", "0");
    write_f(b / "nvme0n1/size", "1000000");
    write_f(b / "sdb/removable", "1");
    write_f(b / "sdb/size", "125000000");
    write_f(b / "sdb/device/vendor", "SanDisk");
    write_f(b / "sdb/device/model", "Ultra");
    write_f(b / "mmcblk0/removable", "0");
    write_f(b / "mmcblk0/size", "62500000");
    auto drives = read_external_drives(b);
    assert(drives.size() == 2 && drives[0].dev_name == "mmcblk0" && drives[0].mmc && drives[1].dev_name == "sdb" && drives[1].removable);

    fs::path tb = fs::path(d) / "tb";
    write_f(tb / "domain0/authorized", "1");
    write_f(tb / "0-1/authorized", "1");
    write_f(tb / "0-1/device_name", "CalDigit TS4");
    write_f(tb / "0-1/vendor_name", "CalDigit");
    auto tbs = read_thunderbolt_devices(tb);
    assert(tbs.size() == 1 && tbs[0].name == "CalDigit TS4" && tbs[0].authorized);

    // Gate event ring log
    log_gate_event({100, "Flash Drive", "Mass Storage · 0781:5580", "reject"});
    log_gate_event({200, "Keyboard", "HID · 2a7a:9005", "allow"});
    auto evs = read_gate_events();
    assert(evs.size() == 2 && evs[0].action == "allow" && evs[1].action == "reject" && evs[1].name == "Flash Drive");

    assert(format_dev_bytes(64ULL << 30) == "64.0 GB" && format_usb_speed("480") == "480 Mbps");
    fs::remove_all(d);
    puts("device selftest ok");
    return 0;
}
