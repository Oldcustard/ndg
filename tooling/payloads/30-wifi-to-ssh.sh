#!/bin/sh
# MENU-TITLE: Wi-Fi: back to home Wi-Fi + SSH (ends wireless Android Auto)
# MENU-DESC: No reboot. Stops the AA hotspot cleanly, then restarts our wifi-connect.service (wpa_supplicant + udhcpc), so the unit is back on the home network and SSH :2222 answers. AA pauses; your laptop never leaves the home Wi-Fi.
# User payload (payloads/), so it shows on the hub's Payloads page and in Settings > NDG.
# The engine lives in the framework: modules/android-auto/wifi-mode.sh
D=$(cd "$(dirname "$0")" && pwd)
exec sh "$D/../modules/android-auto/wifi-mode.sh" ssh
