#!/bin/sh
# MENU-TITLE: Wi-Fi: status (which role has wlan0)
# MENU-DESC: Read-only. Shows whether wlan0 is the AA hotspot or the home-Wi-Fi client, its address, the AA session/hotspot pids, wifi-connect.service and the SSH dropbear. Tap before switching.
# User payload (payloads/), so it shows on the hub's Payloads page and in Settings > NDG.
D=$(cd "$(dirname "$0")" && pwd)
exec sh "$D/../modules/android-auto/wifi-mode.sh" status
