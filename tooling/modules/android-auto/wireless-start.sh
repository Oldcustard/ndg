#!/bin/sh
# MENU-TITLE: Wireless Android Auto (native, phone)
# MENU-DESC: Parked, phone BT-paired (for EV range in Maps tap 85 FIRST). Hotspot + factory AA server; phone connects itself. Unplug = stop.
# Thin wrapper: runs 76 in full mode (AP + firewall + native session + vbtd SPP bridge + ListenSPP).
#
# DEFAULT: the home-network link is kept alongside the hotspot (concurrent AP+STA, validated on the IONIQ 6:
# wlan0 = AP, wlan1 = client of the home network, two channels). So SSH over home Wi-Fi keeps working while
# Android Auto runs. The supervisor exits with the hotspot; set WIFI_DUAL=0 in ndg-settings.conf to turn it off.
_d=$(dirname "$0")
if [ "$(sed -n 's/^WIFI_DUAL=//p' /tmp/.ndg_settings.conf 2>/dev/null | head -n 1)" != 0 ]; then
    ( sh "$_d/wifi-dual.sh" watch ) </dev/null >/dev/null 2>&1 &
fi
exec env NDG_AA_MODE=full sh "$_d/wireless.sh" "$@"
