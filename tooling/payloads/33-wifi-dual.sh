#!/bin/sh
# MENU-TITLE: Wi-Fi: second link (AA + SSH at once) - EXPERIMENT
# MENU-DESC: Adds wlan1 as a home-network client while the AA hotspot keeps wlan0, so SSH works over home Wi-Fi during Android Auto. Tap again to remove it. Needs the AA hotspot up first.
# Prototype for concurrent AP+STA: the driver advertises AP<=2 / managed<=2 / total<=4 / 2 channels.
# RAM-only. If the driver refuses, it says so and nothing changes.
D=$(cd "$(dirname "$0")" && pwd)
exec sh "$D/../modules/android-auto/wifi-dual.sh" toggle
