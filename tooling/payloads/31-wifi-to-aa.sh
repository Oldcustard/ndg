#!/bin/sh
# MENU-TITLE: Wi-Fi: Android Auto hotspot again (starts wireless AA)
# MENU-DESC: No reboot. Drops the home-Wi-Fi client and runs the normal wireless AA start (AP + receiver + bridge), ~30-40 s. The phone then reconnects as it does from the hub row.
# User payload (payloads/), so it shows on the hub's Payloads page and in Settings > NDG.
# Deliberately the module's full start: after the SSH switch the AA session is gone, so raising only the
# hotspot would give the phone a network with no AA behind it.
D=$(cd "$(dirname "$0")" && pwd)
exec sh "$D/../modules/android-auto/wifi-mode.sh" aa
