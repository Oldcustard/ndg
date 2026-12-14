#!/bin/sh
# MENU-HIDE: 1
# wifi-mode.sh status|ssh|aa
#
# Hand wlan0 between the two roles this head unit uses, without a reboot:
#
#   ssh       the Android Auto hotspot stops (clean NDG stop: AP, cluster TBT, SDP) and the
#             home-Wi-Fi client takes wlan0 back: cmdagent's wifi-connect.service
#             (wpa_supplicant + udhcpc + the INPUT rule for our dropbear), so our persistent
#             SSH (port 2222) is reachable again at the address the router hands out.
#             Your laptop never leaves the home network - only Android Auto pauses.
#   aa        the reverse: home-Wi-Fi client down, then the module's own full wireless start
#             (wireless-start.sh: AP + native receiver + SPP bridge + ListenSPP, ~30-40 s), with the
#             stick's PSK so the phone sees the same network. `ssh` tears the session down completely,
#             so raising only the hotspot would advertise a network with no AA server behind it.
#   status    what wlan0 is doing right now, and what each side would need.
#
# Why this exists: the AA module kills every wpa_supplicant, which includes the home-Wi-Fi
# client, and its teardown only restarts supplicantmanager.path (inactive on UNECE cars).
# Nothing restarts our own wifi-connect.service, so the home Wi-Fi only came back at the
# next boot. That is the reboot this removes.
#
# RAM-ONLY: writes /tmp/.ndg_wifi_mode*, and wifi-connect.sh keeps writing its own log in
# /rw_data/cmdagent as it always does. No settings, no /rw_data edits, no vendor files.
# Reboot = full reset, like every NDG module.

W0=wlan0; APIP=10.10.0.1; AAPORT=5288; AACH=149; AAFREQ=$((5000 + AACH * 5))
APCONF=/tmp/.ndg_ap_wpa.conf; APWPA_PID=/tmp/.ndg_ap_wpa.pid; APDHCP_PID=/tmp/.ndg_ap_udhcpd.pid
LOGF=/tmp/.ndg_wifi_mode.log; STATEF=/tmp/.ndg_wifi_mode; STOPF=/tmp/.ndg_aa_stop
AACMD=/run/ndg_aa/cmd; AAVCMD=/run/ndg_aa/vbtd_cmd
AAUUID="4DE17A00-52CB-11E6-BDF4-0800200C9A66"
SA="$(dirname "$0")"                                            # this module dir (usually the /tmp/.ndg_rt copy)
# STICK ROOT: payload.sh copies the build to /tmp/.ndg_rt and exports NDG_STICK=<real stick root>. Only the
# per-stick PSK lives there; everything else runs from the RAM copy. Fall back to the mount if we were not
# started by payload.sh at all (a hand-run over SSH).
STICK="${NDG_STICK:-}"
if [ -z "$STICK" ] || [ ! -d "$STICK" ]; then
  STICK=$(cd "$SA/../../.." 2>/dev/null && pwd)
  [ -f "$STICK/ndg-build.conf" ] || for d in /media/usb/*/* /mnt/usb/*/* /media/*/*; do
    [ -f "$d/ndg-build.conf" ] && { STICK=$d; break; }; done
fi

say(){ printf '%s %s\n' "$(cut -d' ' -f1 /proc/uptime 2>/dev/null)" "$*" >>"$LOGF" 2>/dev/null; echo "$*"; }
sv(){ sed -n "s/^$1=\([0-9]*\).*/\1/p" /tmp/.ndg_settings.conf 2>/dev/null | head -n 1; }
# The hotspot PSK: the stick keeps one (.ndg_aa_psk), so a restarted hotspot is the network the phone
# already knows. If it cannot be read, the last resort is the PSK the current session used.
stick_psk(){
  for d in "$STICK" /media/usb/*/* /mnt/usb/*/*; do
    [ -n "$d" ] && [ -f "$d/.ndg_aa_psk" ] || continue
    _p=$(tr -cd 'A-Za-z0-9' 2>/dev/null < "$d/.ndg_aa_psk" | head -c 32)
    [ ${#_p} -ge 12 ] && { printf '%s\n' "$_p"; return 0; }
  done
  [ -s "$APCONF" ] && sed -n 's/^[[:space:]]*psk="\(.*\)"[[:space:]]*$/\1/p' "$APCONF" | head -n 1
}

IPT=""; for p in /usr/sbin/iptables /sbin/iptables /usr/bin/iptables; do [ -x "$p" ] && { IPT="$p"; break; }; done
type_of(){ iw dev "$W0" info 2>/dev/null | sed -n 's/.*type \([A-Za-z_]*\).*/\1/p'; }
wlan_ip(){ ip -4 -o addr show dev "$W0" 2>/dev/null | sed -n 's/.*inet \([0-9.]*\)\/[0-9]*.*/\1/p' | head -n 1; }
pid_alive(){ [ -n "$1" ] && [ -d "/proc/$1" ]; }
ap_pid(){ cat "$APWPA_PID" 2>/dev/null; }
hold_pid(){ cat /tmp/.ndg_aa76.pid 2>/dev/null; }
aa_running(){ _h=$(hold_pid); pid_alive "$_h" || return 1; _c=$(cmdline_of "$_h") || return 1
  case "$_c" in *android-auto/wireless.sh*) return 0;; *) return 1;; esac; }
# Reading /proc/<pid>/cmdline races against processes exiting; the SHELL (not the command) reports a
# failed redirect, so the 2>/dev/null must sit on the compound command. Without this, every tap logged
# a burst of "No such file or directory" lines into the session log.
cmdline_of(){ [ -r "/proc/$1/cmdline" ] || return 1; { tr '\0' ' ' <"/proc/$1/cmdline"; } 2>/dev/null; }
kill_matching(){ # $1 = cmdline substring; kills every process whose cmdline contains it
  for p in /proc/[0-9]*; do
    _pid=${p#/proc/}
    case "$_pid" in "$$"|"$PPID") continue;; esac   # never match ourselves (a caller may pass a pattern from its own argv)
    _c=$(cmdline_of "$_pid") || continue
    case "$_c" in *"$1"*) kill "$_pid" 2>/dev/null;; esac
  done; }
kill_wpa_wlan0(){ # any wpa_supplicant bound to wlan0, whichever way it was invoked (-B -i wlan0, -Dnl80211 -iwlan0, ...)
  for p in /proc/[0-9]*; do
    _pid=${p#/proc/}
    case "$_pid" in "$$"|"$PPID") continue;; esac
    _c=$(cmdline_of "$_pid") || continue
    case "$_c" in *wpa_supplicant*) case "$_c" in *wlan0*) kill "${p#/proc/}" 2>/dev/null;; esac;; esac
  done; }

# ---------------------------------------------------------------- AP identity
# The AA module writes /tmp/.ndg_ap_wpa.conf when it starts the hotspot. Reusing it is what
# lets the phone rejoin by itself: same SSID, same PSK, same channel, same BSSID.
ap_conf_load(){
  [ -s "$APCONF" ] || return 1
  SSID=$(sed -n 's/^[[:space:]]*ssid="\(.*\)"[[:space:]]*$/\1/p' "$APCONF" | head -n 1)
  PSK=$(sed -n 's/^[[:space:]]*psk="\(.*\)"[[:space:]]*$/\1/p' "$APCONF" | head -n 1)
  FREQ=$(sed -n 's/^[[:space:]]*frequency=\([0-9]*\).*/\1/p' "$APCONF" | head -n 1)
  [ -n "$SSID" ] && [ -n "$PSK" ]
}
# Fallback helper removed: a bare hotspot is useless without the AA receiver, so `aa` always goes
# through the module's full start (see the main case).

# ---------------------------------------------------------------- the AA side, down
aa_down(){
  # Clean stop first (the module's own teardown owns the AP pids, firewall, bridge, cluster TBT).
  if [ -f "$SA/../aa-cluster-tbt/follow.sh" ]; then sh "$SA/../aa-cluster-tbt/follow.sh" stop >/dev/null 2>&1; fi
  if aa_running || [ -f "$APWPA_PID" ]; then
    : > "$STOPF"; say "asked wireless AA to stop (clean teardown)"
    i=0; while [ $i -lt 25 ] && [ -f "$APWPA_PID" ]; do sleep 1; i=$((i+1)); done
    [ -f "$APWPA_PID" ] && {
      say "AP still up after ${i}s: stopping it by hand"
      kill_matching "ndg_ap_wpa.conf"; kill_matching "ndg_ap_udhcpd.conf"
      if [ -n "$IPT" ]; then
        while "$IPT" -D INPUT -i "$W0" -p tcp --dport "$AAPORT" -s 10.10.0.0/24 -j ACCEPT 2>/dev/null; do :; done
        while "$IPT" -D INPUT -p tcp --dport "$AAPORT" -j DROP 2>/dev/null; do :; done
        while "$IPT" -D INPUT -i "$W0" -p udp --dport 67 -j ACCEPT 2>/dev/null; do :; done
      fi
      ip addr flush dev "$W0" 2>/dev/null
      ip link set "$W0" down 2>/dev/null; iw dev "$W0" set type managed 2>/dev/null; ip link set "$W0" up 2>/dev/null
      rm -f "$APWPA_PID" "$APDHCP_PID"
    }
  fi
  # whatever is left on wlan0 (stale AP supplicant, the boot-time udhcpc lease holder)
  kill_wpa_wlan0
  kill_matching "udhcpc -i wlan0"
  # the second (home) interface is only needed while the hotspot is up; wlan0 takes that job now
  [ -d /sys/class/net/wlan1 ] && [ -f "$SA/wifi-dual.sh" ] && sh "$SA/wifi-dual.sh" down >>"$LOGF" 2>&1
  sleep 1; [ "$(type_of)" = managed ] || { ip link set "$W0" down 2>/dev/null; iw dev "$W0" set type managed 2>/dev/null; ip link set "$W0" up 2>/dev/null; }
}

# ---------------------------------------------------------------- the home-Wi-Fi client, up
home_up(){
  if [ -f /etc/systemd/system/wifi-connect.service ] && command -v systemctl >/dev/null 2>&1; then
    systemctl restart wifi-connect.service >>"$LOGF" 2>&1
    say "wifi-connect.service restarted (wpa_supplicant + udhcpc)"
  elif [ -x /rw_data/cmdagent/wifi-connect.sh ]; then
    sh /rw_data/cmdagent/wifi-connect.sh >>"$LOGF" 2>&1
    say "ran /rw_data/cmdagent/wifi-connect.sh directly (no unit)"
  else
    say "REFUSED: this unit has no home-Wi-Fi client (no wifi-connect.service, no /rw_data/cmdagent/wifi-connect.sh)"
    return 1
  fi
  i=0; a=""
  while [ $i -lt 60 ]; do a=$(wlan_ip); [ -n "$a" ] && break; sleep 1; i=$((i+1)); done
  if [ -n "$a" ]; then say "home Wi-Fi up: $W0 $a (SSH on port $(cat /rw_data/cmdagent/port 2>/dev/null || echo 2222))"; return 0; fi
  say "no IPv4 on $W0 after 60 s: check /rw_data/cmdagent/wifi-connect.log (SSID/PSK in wifi.conf, signal, router)"
  return 1
}

# ---------------------------------------------------------------- the AA side, back up
# `aa` delegates to wireless-start.sh. Restoring only wlan0 as an AP is not enough: `ssh` stops the
# AA session (receiver, vbtd bridge, SDP), so the hotspot would be a network advertising nothing.

status(){
  _ip=$(wlan_ip); _t=$(type_of); _h=$(hold_pid); _a=""
  case "$_t" in
    AP) _a="AP (Android Auto hotspot)" ;;
    managed) _a="managed, $( [ -n "$_ip" ] && echo "on $_ip (home Wi-Fi)" || echo "no address")" ;;
    "") _a="absent (no wlan0 / driver not loaded)" ;;
    *) _a="$_t" ;;
  esac
  echo "wlan0        : $_a"
  echo "AA session   : $(aa_running && echo "running (pid $_h)" || echo "not running")"
  echo "AA hotspot   : $( [ -f "$APWPA_PID" ] && echo "wpa pid $(ap_pid)" || echo "down")$(ap_conf_load 2>/dev/null && echo "  saved: $SSID ${FREQ}MHz" || echo "  (no saved config)")"
  echo "home client  : $( [ -f /etc/systemd/system/wifi-connect.service ] && echo "wifi-connect.service $(systemctl is-active wifi-connect.service 2>/dev/null)" || echo "no unit")"
  _d=$(cat /rw_data/cmdagent/dropbear.pid 2>/dev/null)
  echo "SSH dropbear : $( { pid_alive "$_d" && echo "pid $_d on :$(cat /rw_data/cmdagent/port 2>/dev/null || echo 2222)"; } || echo "not running")"
  echo "route        : $(ip route 2>/dev/null | sed -n 's/^default .*via \([0-9.]*\).*dev \([^ ]*\).*/\1 via \2/p' | head -n 1)"
  echo "next step    : $( [ "$_t" = AP ] && echo 'wifi-to-ssh.sh  ->  home Wi-Fi + SSH' || echo 'wifi-to-aa.sh   ->  AA hotspot back (same SSID/PSK)' )"
}

# ---------------------------------------------------------------- main
[ "${WIFI_MODE_LIB:-0}" = 1 ] && return 0   # sourced by the off-car tests: functions only, no side effects
case "${1:-status}" in
  status) status ;;
  ssh)
    if [ "$(type_of)" = managed ] && [ -n "$(wlan_ip)" ] && ! aa_running && [ ! -f "$APWPA_PID" ]; then
      say "already on home Wi-Fi ($(wlan_ip)); nothing to do"; exit 0; fi
    aa_down; home_up || exit 1
    printf 'ssh %s %s\n' "$(wlan_ip)" "$(cut -d' ' -f1 /proc/uptime)" > "$STATEF" ;;
  aa)
    # Run over SSH this command pulls the rug out from under its own session (wlan0 leaves the home
    # network), so the shell would be killed mid-switch. Re-exec detached once and let it finish.
    if [ -n "${SSH_CONNECTION:-}" ] && [ "${WIFI_MODE_DETACHED:-0}" != 1 ]; then
      echo "detaching: this SSH session will drop when wlan0 becomes the hotspot."
      echo "log: $LOGF   (the car screen's status row shows the result)"
      WIFI_MODE_DETACHED=1 nohup sh "$SA/wifi-mode.sh" "$@" >>"$LOGF" 2>&1 </dev/null &
      exit 0
    fi
    if [ "$(type_of)" = AP ] && [ -f "$APWPA_PID" ] && aa_running; then
      ap_conf_load; say "wireless AA is already running (${SSID:-AP}); nothing to do"; exit 0; fi
    # The AA session is gone after `ssh` (receiver, vbtd bridge and SDP are torn down), so a bare
    # hotspot would advertise a network with no AA server behind it. Use the module's own full start,
    # the same path the hub row uses, and keep the stick's PSK so the phone sees the same network.
    if [ -z "${PJ_PSK:-}" ]; then
      _psk=$(stick_psk)
      [ ${#_psk} -ge 12 ] && PJ_PSK=$_psk
    fi
    export PJ_PSK
    say "starting wireless Android Auto, full path (AP + receiver + SPP bridge + ListenSPP, ~30-40 s)"
    kill_matching "udhcpc -i wlan0"; kill_wpa_wlan0
    printf 'aa starting %s\n' "$(cut -d' ' -f1 /proc/uptime)" > "$STATEF"
    # wireless-start.sh starts the dual-link supervisor itself (default mode), so nothing to chain here.
    exec env NDG_AA_MODE=full NDG_AA_PROBE=0 PJ_WAIT="${PJ_WAIT:-86400}" AA_WAIT_APP="${AA_WAIT_APP:-180}" \
      sh "$SA/wireless-start.sh" ;;
  *) echo "usage: wifi-mode.sh status|ssh|aa"; exit 2 ;;
esac
