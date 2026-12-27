#!/bin/sh
# Safe setup for USBGuard + usbguard-dbus on Arch Linux:
# generates an allowlist from currently plugged hardware (plus USB hubs) before starting the daemon.
set -eu

if [ "$(id -u)" -ne 0 ]; then
    echo "usbguard-setup.sh: run as root (sudo make -C system install-usbguard)" >&2
    exit 1
fi
if ! command -v usbguard >/dev/null 2>&1 || ! command -v usbguard-daemon >/dev/null 2>&1; then
    echo "usbguard is not installed. On Arch Linux: sudo pacman -S usbguard" >&2
    exit 1
fi

RULES=/etc/usbguard/rules.conf
CONF=/etc/usbguard/usbguard-daemon.conf
mkdir -p /etc/usbguard

if [ ! -s "$RULES" ]; then
    usbguard generate-policy > "$RULES"
    chmod 0600 "$RULES"
fi

if ! grep -q '09:\*:\*' "$RULES" 2>/dev/null && ! grep -q '09:00:' "$RULES" 2>/dev/null; then
    printf '\n# Allow USB hubs so connected peripherals enumerate normally\nallow with-interface one-of { 09:*:* }\n' >> "$RULES"
fi

if [ ! -s "$RULES" ]; then
    echo "Refusing to start usbguard with an empty $RULES (would block keyboard/mouse)." >&2
    exit 1
fi

set_kv() {
    key="$1"
    val="$2"
    if [ -f "$CONF" ] && grep -Eq "^#?[[:space:]]*${key}=" "$CONF"; then
        sed -i -E "s|^#?[[:space:]]*${key}=.*|${key}=${val}|" "$CONF"
    else
        printf '%s=%s\n' "$key" "$val" >> "$CONF"
    fi
}

set_kv PresentDevicePolicy apply-policy
set_kv ImplicitPolicyTarget block
set_kv IPCAllowedGroups wheel

systemctl enable --now usbguard.service usbguard-dbus.service
echo "usbguard active (rules: $RULES)."
