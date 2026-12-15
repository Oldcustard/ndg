#!/bin/sh
# MENU-HIDE: 1   (driven from the NDG hub pages; still runnable by hand)
# MENU-TITLE: Wireless AA: native receiver self-test (no phone)
# MENU-DESC: Loads our helper into AppProjection and checks the car's own AA server opens :5288. ~1 min, no Wi-Fi change.
# Native wireless Android Auto through the FACTORY receiver (MurzzZ design; our 260128 == their Appendix A).
# RAM-ONLY: process memory + /run tmpfs + iptables + a tmpfs wpa_supplicant AP. Nothing on disk. No CAN, no MICOM.
#
#   NDG_AA_MODE=selftest (default, this menu row)  : S0-S3 + selftest (PTY plays the phone; 127.0.0.1:5288)
#   NDG_AA_MODE=full     (77-… menu row)           : parked + phone BT-paired with the car:
#      S4 5 GHz AP (wpa_supplicant mode=2 + udhcpd, from 75)   S5 firewall: :5288 only from 10.10.0.0/24
#      S6 native 'start' (WifiInfo = our AP: ip 10.10.0.1:5288, SSID/PSK/BSSID)   S7 inject+arm the vbtd SPP bridge
#      S8 vendor ListenSPP(AA UUID)   S9 wait for: SPP_CONNECTED -> RX/TX first bytes -> TCP_LISTENING ->
#      PHONE_TCP_CONNECTED -> NATIVE_CONNECTED_DEVICE=1 ; then HOLD the session in the background
#      (PJ_HOLD s, default 3600) so the menu is free; unplug = teardown.
# NDG_AA_MODE=wired: S0-S3 only = the helper in AppProjection for the USB cable: AA size (DPI),
#      first-use notice skip, auto-open. No hotspot, no vbtd, no Bluetooth bridge, no vbtd-51 fingerprint (head units without
#      Wi-Fi run vbtd-63). Used at plug / after a settings change when wireless AA is off or the unit has no Wi-Fi chip.
#   NDG_REVERT=1 : teardown everything we started + restart AppProjection (unmaps the helper). The vbtd bridge stays
#                  mapped but DISARMED (vendor handler pointer restored) - vbtd is never restarted by us.
# Options: PJ_SSID PJ_PSK PJ_CH(149) PJ_WAIT(180) PJ_HOLD(3600) PJ_PHONE(bdaddr pin, optional) AA_VER16=1 AA_FORCE=1
# AA first-use notice / auto-open (late, the maintainer): LOGGING always; the two workarounds are OFF by default,
#   separately toggleable, "TBD whether needed":
#   AA_NOTICE_SKIP=1  RAM-only 1-byte patch: a stored "1" no longer requests the first-use notice (stored value untouched)
#   AA_AUTO_OPEN=1    once per phone connection, queue the factory slot onCBVideoChange(true) if AA is not in front
#                     AA_OPEN_DELAY s (4) after it is enabled and the start-up Confirm is done
#   Evidence: android-auto/_aa_notice_probe.sh reads the stored flag from /Data READ-ONLY at each stage (NOTICE_PROBE lines ->
#   aa_notice_probe.log), aastate/aawatch in native.log, AA_IDENTITY lines, dlt_aa_notice.txt (car's DLT, timestamps).
. "$(dirname "$0")/../_common.sh"
sv(){ sed -n "s/^$1=\([0-9]*\).*/\1/p" /tmp/.ndg_settings.conf 2>/dev/null | head -n 1; }
# AP options: AA_AP_HIDDEN=1 -> no SSID in beacons (ignore_broadcast_ssid=1; UNTESTED on car: the phone
#   must then actively probe for it).
# >>> mod:ssh
# AA_AP_SSH=1 (full build) -> dropbear on 10.10.0.1:22 while the AP is up, key-only (SSH_PUBKEY from <stick>/ndg-private.conf),
#   :22 only from 10.10.0.0/24, torn down with the AP.
APS=$(sv AA_AP_SSH); APS=${AA_AP_SSH:-${APS:-0}}; [ "$(sv DEBUG_TOOLS)" = 1 ] || [ -n "${AA_AP_SSH:-}" ] || APS=0 # developer tool
APH=$(sv AA_AP_HIDDEN); APH=${AA_AP_HIDDEN:-${APH:-0}}; APS=0
ap_extra_down(){ :; }   # no-op unless the ssh module is in this build
SSHD=/run/.ndg_aa_ssh   # set to the exec-capable tmpfs in S1 (before the unplug watchdog forks)
ap_extra_down(){
  [ -f "$SSHD/pid" ] && kill "$(cat "$SSHD/pid")" 2>/dev/null
  for p in /proc/[0-9]*; do case "$(tr '\0' ' ' <"$p/cmdline" 2>/dev/null)" in *"$SSHD/dropbear"*) kill "${p#/proc/}" 2>/dev/null;; esac; done
  while iptables -D INPUT -i "$W0" -s 10.10.0.0/24 -d "$IP" -p tcp --dport 22 -j ACCEPT 2>/dev/null; do :; done
  grep -q " /etc/shells " /proc/mounts 2>/dev/null && [ -f "$SSHD/shells.bound" ] && umount /etc/shells 2>/dev/null
  rm -rf "$SSHD"; }
# <<< mod:ssh
# NDG_AA_PROBE=0 (the at-plug auto start): no notice evidence. Its first call per boot greps all of /Data, which took
# 80 s while the IONIQ 6 was still booting (wireless start at uptime 18 s -> phone could connect only at ~157 s).
probe(){ [ "${NDG_AA_PROBE:-1}" = 0 ] && return 0; [ -f "$(dirname "$0")/_aa_notice_probe.sh" ] && sh "$(dirname "$0")/_aa_notice_probe.sh" "$1" >>"$L" 2>&1
  cp /tmp/.ndg_aa_notice.log "$OUT/aa_notice_probe.log" 2>/dev/null; }
dltgrab(){   # the car's own DLT lines about the notice / resets / video focus / device identity, with timestamps
  PAT='handleSystemDefaultSet|onNotifySystemDefaultSet|NotifySystemDefaultSet|slotFactoryResetAll|FactoryReset|ResetAll|onNotifyFactoryReset|INITPOPUP|init poup|init popup|InitPopup|handleSystemPopupResponse|onCBServiceDiscoveryRequest|callbackServiceDiscoveryRequest|updateDevName|DevName|setBTConnectInfo|onCBVideoChange|pending. IsAgreed|requestScreenTransition|updatePendingVideoFocus|onStandbyStatus|IsAgreed|Let.s Start Android Auto|Connected  AndroidAuto|Enabled  AndroidAuto'
  { echo "### $1 $(ts) uptime $(cut -d' ' -f1 /proc/uptime)"
    for f in $(ls -t /log_data/dltlog/* 2>/dev/null | head -n 4); do echo "== $f"
      if command -v dlt-convert >/dev/null 2>&1; then dlt-convert -a "$f" 2>/dev/null | grep -E "$PAT" | tail -n 200
      else strings "$f" 2>/dev/null | grep -E "$PAT" | tail -n 150; fi; done; } >> "$OUT/dlt_aa_notice.txt" 2>&1; }
MODE="${NDG_AA_MODE:-selftest}"
BIN="$NDG_CODE/bin"
EXP_APP=8f0096bcc0734d4c9766c15bac54c42f302ed7057182c2573b5ac543913960e3,726c69ce627e9183771d11bdfac9acf9d92286a9b6c1a0d88bfbd6b5ac5a7d50
EXP_LHU=11048155923138422fa3028017172761d6b40810d344d697e87669336ec95267,59c31ae0359a8720e75afc3ee3037c3c18f15ffba71347fb46dd5d9691726865
EXP_VBT=55e21d077082e97f56fb113a1d3b216c0f2e63aa02fc4cd754a6593bc6cec9e0,e3347501b573d90e533ee915268d9cbe0a00931d8063d082e427c2af3061a387
EXP_RCV=124796e1c62220f62471d4ea8fb0372fdf90049aca698cd2284c594d26541718,0d71cefcd2b091c00cf6bc027c71b03552151ffa652bfef6d484534b94e5c563
D=/run/ndg_aa; CMD=$D/cmd; VCMD=$D/vbtd_cmd; NLOG=$D/native.log; VLOG=$D/vbtd.log
PJ_SSID="${PJ_SSID:-InsterAA}"; [ -n "$PJ_PSK" ] || PJ_PSK=$(tr -dc 'A-Za-z0-9' </dev/urandom 2>/dev/null | head -c 16)   # random fallback: the phone gets the key over BT (WifiInfo) each connection; payload.sh exports a per-stick one
[ ${#PJ_PSK} -ge 8 ] || PJ_PSK="ndg$(cat /proc/sys/kernel/random/uuid 2>/dev/null | tr -d '-' | head -c 13)"; CH="${PJ_CH:-149}"; FREQ=$((5000 + CH * 5))
PJ_WAIT="${PJ_WAIT:-300}"; PJ_HOLD="${PJ_HOLD:-86400}"; # : hold = until unplug / STOP (was 1 h, cut long drives)
IP=10.10.0.1; W0=wlan0
# ONE instance (on-car: a tapped 77 + the auto-start 77 ran together; the 2nd one rebuilt the hotspot and
# re-armed the bridge under the live session -> AA dropped after ~1 min). Revert mode is never blocked.
LOCKP=/tmp/.ndg_aa76.pid
if [ "${NDG_REVERT:-0}" != 1 ]; then
  _op=$(cat "$LOCKP" 2>/dev/null)
  if [ -n "$_op" ] && [ "$_op" != $$ ] && tr '\0' ' ' < "/proc/$_op/cmdline" 2>/dev/null | grep -q "android-auto/wireless.sh"; then
    echo "wireless AA is already running (pid $_op) - not starting a second copy. Stop it first (81)."; exit 0; fi
  echo $$ > "$LOCKP"
fi
STOPF=/tmp/.ndg_aa_stop; [ "${NDG_REVERT:-0}" = 1 ] || rm -f "$STOPF"   # android-auto/wireless-stop.sh creates it -> clean teardown
AAUUID="4DE17A00-52CB-11E6-BDF4-0800200C9A66"
FORCE=""; [ "${AA_FORCE:-0}" = 1 ] && FORCE=" force"
pidof1(){ for p in $(pidof "$1" 2>/dev/null); do echo "$p"; return; done; }
send(){ [ -p "$1" ] && { echo "$2" > "$1"; return 0; }; echo "  (no command FIFO $1)" >>"$L"; return 1; }
wait_log(){ i=0; while [ $i -lt "$3" ]; do grep -qE "$2" "$1" 2>/dev/null && return 0; sleep 1; i=$((i+1)); done; return 1; }
mark(){ echo "### $*" >>"$L"; printf '%s %s\n' "$(ts)" "$*" > /tmp/.ndg_aa_status 2>/dev/null; }
# AppProjection: the app manager starts it during the boot storm and can restart it under us, and a PTRACE_ATTACH into
# a process that is exiting answers "Operation not permitted" (not ESRCH). At plug (AA_WAIT_APP>0) we therefore
# require the SAME pid twice, AA_APP_STABLE s apart; a tapped start after boot skips the extra window.
# Sets P; returns 0 when a stable pid was found, 1 on timeout.
wait_app(){ _lim=${1:-0}; _w=0; _prev=""; _stab=0; [ "$_lim" -gt 0 ] 2>/dev/null && _stab=${AA_APP_STABLE:-4}
  while :; do
    P=$(pidof1 AppProjection)
    # the AP may already be up (S4 runs before this wait in full mode): tear it down, or it outlives us until a reboot
    [ -f "$STOPF" ] && { mark "stop requested while waiting for AppProjection"; [ "$MODE" = full ] && teardown stop-while-waiting; finish 0; }
    if [ -n "$P" ] && [ "$P" = "$_prev" ]; then [ "$_w" -gt 0 ] && mark "AppProjection stable at pid $P after ${_w}s"; return 0; fi
    _prev="$P"
    if [ -z "$P" ] && [ "$_w" -ge "$_lim" ]; then mark "REFUSED: AppProjection not running (waited ${_w}s)"; return 1; fi
    sleep "$_stab"; _w=$((_w+_stab))
  done; }
# The AP owns wlan0: our cmdagent home-Wi-Fi client (/rw_data/cmdagent/wifi-connect.service) may still start after us
# during boot and take wlan0 back. Cheap to re-check, so it runs after the AP is up and again before ListenSPP.
ap_guard(){ [ -f /tmp/.ndg_ap_wpa.pid ] || return 0
  if systemctl is-active wifi-connect.service >/dev/null 2>&1; then
    T 10 systemctl stop wifi-connect.service >>"$L" 2>&1; mark "S4 stopped wifi-connect.service (home-Wi-Fi client would fight the AP)"; fi
  ip -4 addr show "$W0" 2>/dev/null | grep -q " $IP/" || { ip addr add "$IP/24" dev "$W0" 2>/dev/null; mark "S4 re-added $IP on $W0 (another client flushed it)"; }; }

# ---------------------------------------------------------------- teardown (idempotent; used by revert/unplug/timeout)
teardown(){
  echo "== teardown ($1) $(ts) ==" >>"$L"
  send "$VCMD" disarm 2>/dev/null; send "$CMD" stop 2>/dev/null
  send "$CMD" aastate 2>/dev/null; send "$CMD" "autoopen off" 2>/dev/null; send "$CMD" "notice factory" 2>/dev/null; sleep 2
  probe "76-before-teardown($1)"; dltgrab "teardown"
  T 6 dbus-send --session --type=method_call --print-reply --dest=org.bluez.Adapter.Adapter.v2_0_lge1 /lge1 \
    org.bluez.Adapter.Adapter.v2_0.StopListenSPP string:"$AAUUID" string:"Android Auto" >>"$L" 2>&1
  while iptables -D INPUT -i "$W0" -p tcp --dport 5288 -s 10.10.0.0/24 -j ACCEPT 2>/dev/null; do :; done
  while iptables -D INPUT -p tcp --dport 5288 -j DROP 2>/dev/null; do :; done
  while iptables -D INPUT -i "$W0" -p udp --dport 67 -j ACCEPT 2>/dev/null; do :; done
  ap_extra_down
  if [ -f /tmp/.ndg_ap_wpa.pid ]; then
    kill "$(cat /tmp/.ndg_ap_udhcpd.pid 2>/dev/null)" "$(cat /tmp/.ndg_ap_wpa.pid 2>/dev/null)" 2>/dev/null
    for p in /proc/[0-9]*; do case "$(tr '\0' ' ' <"$p/cmdline" 2>/dev/null)" in *udhcpd*ndg_ap_udhcpd*) kill "${p#/proc/}" 2>/dev/null;; esac; done; sleep 1
    ip addr flush dev "$W0" 2>/dev/null; ip link set "$W0" down 2>/dev/null; iw dev "$W0" set type managed 2>/dev/null; ip link set "$W0" up 2>/dev/null
    T 6 connmanctl enable wifi >>"$L" 2>&1; T 6 systemctl start supplicantmanager.path >>"$L" 2>&1
    rm -f /tmp/.ndg_ap_wpa.pid /tmp/.ndg_ap_udhcpd.pid /tmp/.ndg_ap_wpa.conf /tmp/.ndg_ap_udhcpd.conf; rm -rf /tmp/.ndg_ap_ctrl
    echo "  AP down, $W0 back to managed" >>"$L"
  fi
  cp "$NLOG" "$OUT/native.log" 2>/dev/null; cp "$VLOG" "$OUT/vbtd.log" 2>/dev/null; sync
}

if [ "${NDG_REVERT:-0}" = 1 ]; then
  sec "REVERT 76"; teardown revert
  P=$(pidof1 AppProjection); [ -n "$P" ] && grep -q ndg_aa_native.so /proc/$P/maps 2>/dev/null && { kill "$P"; echo "restarted AppProjection (pid $P) to unmap the helper" >>"$L"; }
  sleep 6; echo "AppProjection now pid=$(pidof1 AppProjection)" >>"$L"; finish 0
fi

sec "S0 guards (mode=$MODE)"
case "$MODE" in selftest|full|wired) ;; *) mark "REFUSED: unknown NDG_AA_MODE=$MODE"; finish 2;; esac
# no Wi-Fi chip (pcb_version 11/12, payload.sh WIFI_HW=0 -> core/_support.sh AA_WIRELESS_OK=0): wireless AA cannot work; wired can
if [ "$MODE" = full ] && grep -q '^AA_WIRELESS_OK=0' /tmp/.ndg_car.conf 2>/dev/null; then
  mark "REFUSED: this head unit has no Wi-Fi chip (pcb_version $(sed -n 's/^PCB=//p' /tmp/.ndg_car.conf)) - wireless Android Auto is not possible; the USB-cable features still work"; finish 2; fi
probe "76-start(before-native-helper)"   # READ-ONLY, before we inject/patch anything in this module
ok=1; _vb="/app/bin/vbtd-51 $EXP_VBT"; [ "$MODE" = wired ] && _vb=""   # wired: vbtd is never touched
for pair in "/app/bin/AppProjection $EXP_APP" "/app/lib/liblinux-head-unit.so $EXP_LHU" $([ -n "$_vb" ] && echo "VB") "/app/lib/libreceiver-lib.so $EXP_RCV"; do
  [ "$pair" = VB ] && pair=$_vb
  f=${pair% *}; want=${pair#* }; got=$(sha256sum "$f" 2>/dev/null | cut -c1-64)
  case ",$want," in *",${got:-none},"*) true;; *) false;; esac && echo "  fingerprint OK  $f" >>"$L" || { echo "  fingerprint MISMATCH $f got=$got" >>"$L"; ok=0; }
done
[ $ok = 1 ] || { mark "REFUSED: firmware differs from the validated build"; finish 2; }
# AppProjection (pid P) is waited for AFTER the AP/firewall, right before S2: the AP needs no projection app, and at
# plug the app manager needs ~30 s to hold a stable one, so the Wi-Fi bring-up overlaps that wait.
mkdir -p "$D"; chmod 777 "$D"
command -v chsmack >/dev/null 2>&1 && chsmack -a '*' "$D" >>"$L" 2>&1
echo "  $D smack=$(cat /proc/self/attr/current 2>/dev/null)->dir $(ls -Zd "$D" 2>/dev/null | awk '{print $1}')" >>"$L"

sec "S1 stage binaries on an exec-capable tmpfs (USB is noexec)"
STG=""; for c in /run /tmp; do
  # NOT awk -v (crashes on the car's busybox, on-car); shell parse; require a RAM-only tmpfs, not noexec
  fs=""; o=""; while read -r _d mp t opts _r; do [ "$mp" = "$c" ] && { fs="$t"; o="$opts"; }; done < /proc/mounts
  [ "$fs" = tmpfs ] || { echo "  $c is not tmpfs ($fs)" >>"$L"; continue; }
  case ",$o," in *,noexec,*) echo "  $c is noexec" >>"$L";; *) STG="$c/.ndg_aa_bin"; break;; esac
done
[ -n "$STG" ] || { mark "REFUSED: no exec-capable tmpfs"; finish 4; }
# copy-then-rename: never overwrite a file a running process may have mapped (cp truncates in place -> SIGBUS in
# AppProjection/vbtd when the helper is already loaded and the tap is re-run). rename gives a NEW inode.
stage_cp(){ _src=$1; _dst=$2; cp "$_src" "$_dst.ndgnew" && mv -f "$_dst.ndgnew" "$_dst"; }
mkdir -p "$STG"; chmod 755 "$STG"
# >>> mod:ssh
SSHD="${STG%/*}/.ndg_aa_ssh"
# <<< mod:ssh
_stage="ndg_inject ndg_aa_native.so ndg_vbtd_bridge.so"; [ "$MODE" = wired ] && _stage="ndg_inject ndg_aa_native.so"
for _f in $_stage; do stage_cp "$BIN/$_f" "$STG/$_f" || { mark "REFUSED: copy failed"; finish 4; }; done
[ -f "$BIN/ndg_busybox" ] && stage_cp "$BIN/ndg_busybox" "$STG/busybox" && chmod 755 "$STG/busybox" # static busybox: the car has NO DHCP server (on-car: phone stuck "Obtaining IP address")
chmod 755 "$STG/ndg_inject"; chmod 644 "$STG"/*.so
command -v chsmack >/dev/null 2>&1 && chsmack -a '*' "$STG" "$STG"/*.so >>"$L" 2>&1
sha256sum "$STG"/* >>"$L" 2>&1

# AA session type for the hub (contract in android-auto/_aa_session_watch.sh: /tmp/.ndg_aa_session = "<wired|wireless|none> <since> <updated>")
[ -f "$NDG_MODS/android-auto/_aa_session_watch.sh" ] && ( sh "$NDG_MODS/android-auto/_aa_session_watch.sh" "$USB_ROOT" ) </dev/null >/dev/null 2>&1 &
# (the maintainer): pulling the stick is no longer a kill switch (only logging stops); Stop (81), "Revert features" or a
# head-unit reboot without the stick end it.

# ---------------------------------------------------------------- S4/S5 FIRST (full mode): AP + firewall
# Neither needs AppProjection or the helper, and the AP is what the phone waits for, so it runs BEFORE the AppProjection
# wait and overlaps the app manager's slow boot. It also used to cost ~22 s on its own: a /proc/[0-9]* scan with one
# `tr` per process (12 s on 2 cores) killed wpa_supplicant, and a blind `sleep 10` waited for AP-ENABLED.
if [ "$MODE" = full ]; then
mark "S4 start @ $(cut -d' ' -f1 /proc/uptime)"
sec "S4 5 GHz AP: $PJ_SSID ch$CH ($FREQ MHz) $IP (wpa_supplicant mode=2, from 75)"
# connmanctl: on 260319 "tether wifi off" answers 'Method "SetProperty" ... doesn't exist' and then hangs until the
# timeout (2 x 6 s lost at every start). Both run at once with 2 s; wpa_supplicant is killed just below anyway.
( T 2 connmanctl tether wifi off >>"$L" 2>&1 ) & _cm1=$!; ( T 2 connmanctl disable wifi >>"$L" 2>&1 ) & _cm2=$!; wait $_cm1 $_cm2 2>/dev/null
mark "S4 connman released @ $(cut -d' ' -f1 /proc/uptime)"
T 6 systemctl stop supplicantmanager.path supplicantmanager.service >>"$L" 2>&1
mark "S4 supplicantmanager stopped @ $(cut -d' ' -f1 /proc/uptime)"
# pidof (fast), not a /proc scan with a `tr` per pid; the scan is only a fallback if pidof finds nothing.
_wp=$(pidof wpa_supplicant 2>/dev/null)
[ -n "$_wp" ] && kill -9 $_wp 2>/dev/null
[ -n "$_wp" ] || for p in /proc/[0-9]*; do tr '\0' ' ' <"$p/cmdline" 2>/dev/null | grep -q '^wpa_supplicant\|/wpa_supplicant ' && kill -9 "${p#/proc/}" 2>/dev/null; done
sleep 1
mark "S4 wpa_supplicant cleared @ $(cut -d' ' -f1 /proc/uptime)"
[ -d "/sys/class/net/$W0" ] || { grep -qi bcmdhd /proc/modules 2>/dev/null || run 15 modprobe bcmdhd; _w=0
  while [ ! -d "/sys/class/net/$W0" ] && [ $_w -lt 30 ]; do sleep 1; _w=$((_w+1)); done; mark "S4 $W0 present after ${_w}s (early boot)"; }
run 5 ip link set "$W0" down
# Regulatory country for the AP radio: AA_AP_COUNTRY=<2 letters> in ndg-settings.conf (e.g. AU, GB, DE); PT is the
# upstream default and stays the default. Channel 149 must be allowed in that country.
APC=$(sed -n 's/^AA_AP_COUNTRY=\([A-Za-z][A-Za-z]\)[^A-Za-z]*$/\1/p;s/^AA_AP_COUNTRY=\([A-Za-z][A-Za-z]\)[[:space:]]*#.*$/\1/p' /tmp/.ndg_settings.conf 2>/dev/null | head -n 1 | tr 'a-z' 'A-Z')
APC=${AA_AP_COUNTRY:-${APC:-PT}}; case "$APC" in [A-Z][A-Z]) ;; *) APC=PT;; esac
command -v wl >/dev/null 2>&1 && { run 4 wl -i "$W0" country "$APC"; run 4 wl -i "$W0" chanspec "${CH}/20"; }
run 4 iw dev "$W0" set type __ap; run 4 ip link set "$W0" up
ip addr flush dev "$W0" 2>/dev/null; run 4 ip addr add "$IP/24" dev "$W0"
BSSID=$(tr 'A-F' 'a-f' < /sys/class/net/$W0/address 2>/dev/null)
mkdir -p /tmp/.ndg_ap_ctrl; cat > /tmp/.ndg_ap_wpa.conf <<EOF
ctrl_interface=/tmp/.ndg_ap_ctrl
ap_scan=2
max_num_sta=2
network={
	ssid="$PJ_SSID"
	mode=2
	frequency=$FREQ
	key_mgmt=WPA-PSK
	proto=RSN
	pairwise=CCMP
	group=CCMP
	psk="$PJ_PSK"
	ignore_broadcast_ssid=$([ "$APH" = 1 ] && echo 1 || echo 0)
}
EOF
chmod 600 /tmp/.ndg_ap_wpa.conf
# poll for AP-ENABLED (usually 2-4 s) instead of a blind sleep 10
S=$(wc -l <"$L"); nohup wpa_supplicant -Dnl80211 -i"$W0" -c/tmp/.ndg_ap_wpa.conf >>"$L" 2>&1 & echo $! > /tmp/.ndg_ap_wpa.pid
_i=0; while [ $_i -lt 30 ]; do tail -n +$((S+1)) "$L" | grep -q AP-ENABLED && break; sleep 1; _i=$((_i+1)); done
tail -n +$((S+1)) "$L" | grep -q AP-ENABLED && mark "S4 AP-ENABLED $PJ_SSID bssid=$BSSID hidden=$APH (after ${_i}s)" || mark "S4 WARN no AP-ENABLED after ${_i}s (see supplicant lines)"
printf 'start 10.10.0.10\nend 10.10.0.50\ninterface %s\nlease_file /tmp/.ndg_ap_udhcpd.leases\nopt router %s\nopt dns %s\nopt subnet 255.255.255.0\nopt lease 3600\n' "$W0" "$IP" "$IP" > /tmp/.ndg_ap_udhcpd.conf
DH=""; if [ -x "$STG/busybox" ]; then DH="$STG/busybox udhcpd"; elif command -v udhcpd >/dev/null 2>&1; then DH=udhcpd; fi
[ -z "$DH" ] && mark "S4 WARN no DHCP server available (phone needs static IP 10.10.0.x/24 gw $IP)"
nohup $DH -f /tmp/.ndg_ap_udhcpd.conf >>"$L" 2>&1 & echo $! > /tmp/.ndg_ap_udhcpd.pid

sec "S5 firewall: :5288 only from the AP subnet; DHCP on $W0"
iptables -I INPUT 1 -p tcp --dport 5288 -j DROP
iptables -I INPUT 1 -i "$W0" -p tcp --dport 5288 -s 10.10.0.0/24 -j ACCEPT
iptables -I INPUT 1 -i "$W0" -p udp --dport 67 -j ACCEPT
iptables -S INPUT 2>/dev/null | head -5 >>"$L"
ap_guard
fi

# At-plug start (payload.sh early launch): the head unit may still be booting -> wait for a STABLE AppProjection pid.
# No AppProjection: in full mode the hotspot, firewall and stopped home Wi-Fi from S4/S5 must not outlive this exit
# (since S4 moved ahead of this wait, a timeout here left them up until the next reboot).
wait_app "${AA_WAIT_APP:-0}" || { [ "$MODE" = full ] && teardown no-appprojection; finish 3; }
echo "  AppProjection pid=$P smack=$(cat /proc/$P/attr/current 2>/dev/null) TracerPid=$(sed -n 's/^TracerPid:[[:space:]]*//p' /proc/$P/status)" >>"$L"

sec "S2 inject helper into AppProjection"
if grep -q ndg_aa_native.so /proc/$P/maps 2>/dev/null; then echo "  helper already loaded in pid $P" >>"$L"
else
  # At plug the app manager can restart AppProjection while we attach; a PTRACE_ATTACH into an exiting process answers
  # "Operation not permitted" and this used to abort the whole start (boot 20261213-020326: AA only came up when the
  # hub row was tapped by hand at uptime 227 s). Retry on a fresh, stable pid instead.
  _try=0; _max="${AA_INJECT_TRIES:-10}"
  while :; do
    _try=$((_try+1))
    run 30 "$STG/ndg_inject" "$P" "$STG/ndg_aa_native.so"; sleep 1
    grep -q ndg_aa_native.so /proc/$P/maps 2>/dev/null && break
    mark "S2 inject attempt $_try/$_max failed (pid $P alive=$([ -d /proc/$P ] && echo yes || echo NO) $(sed -n 's/^State:[[:space:]]*//p' /proc/$P/status 2>/dev/null | head -c 1))"
    [ "$_try" -ge "$_max" ] && { mark "STOP: inject into AppProjection failed after $_try attempts"; teardown inject-fail; finish 5; }
    sleep 3; wait_app "${AA_WAIT_APP:-0}" || { mark "STOP: AppProjection went away"; teardown inject-fail; finish 5; }
  done
fi
mark "S2 INJECTED native helper (pid $P)"
wait_log "$NLOG" "worker: ready" 5 || mark "WARN: no helper log - SMACK may block AppProjection writing $D"
grep -E "landmarks|RESOLVE|LANDMARK" "$NLOG" >>"$L" 2>/dev/null
grep -q "landmarks VALIDATED" "$NLOG" || { mark "STOP: native landmarks not validated"; teardown landmarks; finish 6; }

sec "S3 status + coldstart"
send "$CMD" status; wait_log "$NLOG" "DeviceManager=0x" 6 || sleep 1   # poll instead of a blind sleep 4
[ "$MODE" = wired ] || send "$CMD" coldstart; [ "$MODE" = wired ] || wait_log "$NLOG" "coldstart: (NATIVE_COLD_START_READY|not needed|interface=|REFUSED)" 15
grep -q "DeviceManager=0x" "$NLOG" && mark "S3 AA native ready (DeviceManager present)" || mark "S3 WARN DeviceManager not seen yet"
[ "${AA_VER16:-0}" = 1 ] && { send "$CMD" "ver16 on"; sleep 1; }
# AA size (DPI): taps 78/79/80 store the choice in /tmp/.ndg_aa_dpi (tmpfs); applied here, before the phone connects
_dpi=$(tr -cd '0-9' < /tmp/.ndg_aa_dpi 2>/dev/null); [ -n "$_dpi" ] && { send "$CMD" "density $_dpi"; sleep 1; grep "density:" "$NLOG" 2>/dev/null | tail -n 1 >>"$L"; }
# AA start-up behaviour (first-use notice + bring AA to the front). aastate logs the STORED notice flag before any phone
# session (evidence: "1" = the car's own store says show it) and starts a 2 Hz state watch (aawatch lines in native.log).
sv(){ sed -n "s/^$1=\([0-9]*\).*/\1/p" /tmp/.ndg_settings.conf 2>/dev/null | head -n 1; }
AAO=$(sv AA_AUTO_OPEN); AAO=${AA_AUTO_OPEN:-${AAO:-0}}; ANS=$(sv AA_NOTICE_SKIP); ANS=${AA_NOTICE_SKIP:-${ANS:-0}}
send "$CMD" aastate; sleep 1; probe "76-after-native-helper"
if [ "$MODE" != selftest ] && [ "$ANS" = 1 ]; then send "$CMD" "notice skip"; else send "$CMD" "notice factory"; fi
if [ "$MODE" != selftest ] && [ "$AAO" = 1 ]; then send "$CMD" "autoopen on ${AA_OPEN_DELAY:-4}"; else send "$CMD" "autoopen off"; fi
sleep 1; grep -E "AA start-up landmarks|^.{15}aastate:|notice: |autoopen: " "$NLOG" 2>/dev/null | tail -n 5 >>"$L"
grep -q "stored APP_PROJECTION_AA_INITPOPUP_SHOW" "$NLOG" 2>/dev/null && mark "S3 AA_NOTICE_SKIP=$ANS AA_AUTO_OPEN=$AAO; notice flag (PCL read in AppProjection): $(sed -n 's/.*stored APP_PROJECTION_AA_INITPOPUP_SHOW = \(.*\) ; notice patch.*/\1/p' "$NLOG" | tail -n 1)" \
  || mark "S3 AA_NOTICE_SKIP=$ANS AA_AUTO_OPEN=$AAO (helper without the start-up controls - AppProjection still has an older helper loaded?)"

if [ "$MODE" = wired ]; then
  mark "WIRED helper ready in AppProjection (pid $P): size $(cat /tmp/.ndg_aa_dpi 2>/dev/null || echo 240) dpi, notice skip $ANS, auto-open $AAO - plug the phone in"
  cp "$NLOG" "$OUT/native.log" 2>/dev/null; rm -f "$LOCKP"; finish 0
fi
if [ "$MODE" != full ]; then
  sec "S3b selftest (PTY as RFCOMM; we answer VersionResponse; expect the factory TcpServer on 127.0.0.1:5288)"
  send "$CMD" "selftest$FORCE"; wait_log "$NLOG" "selftest: RESULT|selftest: NO frame|REFUSED" 25; sleep 2
  grep -q "selftest: RESULT native TcpServer IS LISTENING" "$NLOG" && mark "VERDICT: PASS - factory AA TcpServer opened :5288 under our control" \
    || mark "VERDICT: selftest did not reach :5288 - first REFUSED/FAIL in native.log is the stop point"
  cp "$NLOG" "$OUT/native.log"; cat "$NLOG" >>"$L"
  finish 0
fi

# ================================================================ FULL MODE
# S4/S5 (the AP and its firewall) were moved UP: see the block after S1.

# ---------------------------------------------------------------- S2b: arm the AA in-process shims BEFORE the phone can connect
# The phone reads the Android Auto service list ONCE per projection session (the factory sensor discovery is built
# once per AppProjection process), so the navigation service (aa-cluster-tbt) and sensor 23 = the Maps battery
# percentage (ev-model) must already be hooked when it connects; a session that starts without them has neither for
# the whole drive, and only a replug / an Android Auto toggle cures it. S8 ListenSPP is the hard gate: the phone
# learns the AP credentials from that Bluetooth exchange. Since the at-plug early start brought the AP up at ~45 s,
# the phone now connects BEFORE payload.sh's arming block (it runs after the hub + car detection, ~70 s): boot
# 20261213-080218 phone 08:03:16 vs shims 08:03:31 / 08:03:35 -> no navigation service, no sensor 23. payload.sh
# skips its own launch when /tmp/.ndg_aa_shims_early reports success for this same AppProjection pid.
AA_SHIM_WAIT=${AA_SHIM_WAIT:-40}          # s to hold ListenSPP for the shims (the phone then joins in 4-6 s)
AA_SHIM_APP_WAIT=${AA_SHIM_APP_WAIT:-20}  # s each arm.sh may wait for AppProjection (ours is up: S2 just injected)
shim_arm(){ AA_NAV_WAIT=$AA_SHIM_APP_WAIT EV_AA_WAIT=$AA_SHIM_APP_WAIT sh "$NDG_MODS/$1/arm.sh" >/dev/null 2>&1
  _r=$?; echo "$1 rc=$_r" >> /tmp/.ndg_aa_shim.rc; return $_r; }
SHIMBG=""; SHIMWANT=0
_tbt=$(sv AA_CLUSTER_TBT); _pc=$(sv AA_PRECOND); _ev=$(sv AA_EV_MODEL)
_do_tbt=0; if [ "$_tbt" = 1 ] || [ "$_pc" = 1 ] || [ "$_pc" = 2 ]; then _do_tbt=1; fi
_do_ev=0
if [ "$_ev" = 1 ]; then
  _i=0; while [ $_i -lt 8 ] && [ ! -f /tmp/.ndg_car.conf ]; do sleep 1; _i=$((_i+1)); done   # support tier: EV model = EV car
  _evok=$(sed -n 's/^EV_MODEL_OK=\([01]\)$/\1/p' /tmp/.ndg_car.conf 2>/dev/null | tail -n 1)
  [ "$_evok" = 1 ] && _do_ev=1
fi
if [ "$_do_tbt" = 1 ] || [ "$_do_ev" = 1 ]; then
  : > /tmp/.ndg_aa_shim.rc; rm -f /tmp/.ndg_aa_shims_early; SHIMWANT=$((_do_tbt + _do_ev))
  sec "S2b arm the AA shims before the phone's service discovery (cluster TBT=$_do_tbt, sensor 23=$_do_ev)"
  mark "S2b arming before ListenSPP: cluster TBT=$_do_tbt sensor23=$_do_ev (without them: no cluster turn-by-turn and no Maps battery % for the whole drive)"
  ( [ "$_do_tbt" = 1 ] && shim_arm aa-cluster-tbt
    [ "$_do_ev" = 1 ] && shim_arm ev-model
    _ok=$(grep -c ' rc=0$' /tmp/.ndg_aa_shim.rc 2>/dev/null)
    [ "$_ok" = "$SHIMWANT" ] && printf 'ok pid=%s %s\n' "$P" "$(tr '\n' ' ' < /tmp/.ndg_aa_shim.rc)" > /tmp/.ndg_aa_shims_early ) \
    </dev/null >/dev/null 2>&1 &
  SHIMBG=$!
fi

# >>> mod:ssh
# ---- optional SSH on the AA hotspot (AA_AP_SSH=1). Same patched dropbear + key-only auth as payload.sh's home SSH. ----
if [ "$APS" = 1 ]; then
  sec "S5b SSH on the AA hotspot ($IP:22, key-only, AP subnet only)"
  PRIV="$USB_ROOT/ndg-private.conf"; KEY=$(sed -n 's/^SSH_PUBKEY=//p' "$PRIV" 2>/dev/null | head -n 1 | tr -d '"\\\r')
  if [ ! -f "$BIN/dropbear" ] || [ ! -f "$BIN/dropbearkey" ]; then mark "S5b SSH SKIPPED: no dropbear on this stick (full build only)"
  elif [ -z "$KEY" ]; then mark "S5b SSH SKIPPED: no SSH_PUBKEY in ndg-private.conf (we never ship a key)"
  else
    ap_extra_down; mkdir -p "$SSHD/.ssh"; chmod 700 "$SSHD" "$SSHD/.ssh"
    stage_cp "$BIN/dropbear" "$SSHD/dropbear"; stage_cp "$BIN/dropbearkey" "$SSHD/dropbearkey"; chmod 755 "$SSHD/dropbear" "$SSHD/dropbearkey"
    echo "$KEY" > "$SSHD/.ssh/authorized_keys"; chmod 600 "$SSHD/.ssh/authorized_keys"
    run 15 "$SSHD/dropbearkey" -t ed25519 -f "$SSHD/hostkey"
    # dropbear rejects root unless root's shell is listed in /etc/shells: RAM-only bind of a copy that lists it
    RSH=$(grep '^root:' /etc/passwd 2>/dev/null | cut -d: -f7)
    if [ -n "$RSH" ] && [ -f /etc/shells ] && ! grep -qx "$RSH" /etc/shells 2>/dev/null; then
      cp /etc/shells "$SSHD/shells"; echo "$RSH" >> "$SSHD/shells"
      mount --bind "$SSHD/shells" /etc/shells 2>>"$L" && : > "$SSHD/shells.bound" && echo "  /etc/shells bound (+$RSH, RAM-only)" >>"$L"; fi
    iptables -I INPUT 1 -i "$W0" -s 10.10.0.0/24 -d "$IP" -p tcp --dport 22 -j ACCEPT
    "$SSHD/dropbear" -D "$SSHD/.ssh" -r "$SSHD/hostkey" -p "$IP:22" -s -g -P "$SSHD/pid" >>"$L" 2>&1; sleep 1
    [ -f "$SSHD/pid" ] && [ -d "/proc/$(cat "$SSHD/pid")" ] && mark "S5b SSH UP on $IP:22 (key-only; from the hotspot only) host key $("$SSHD/dropbearkey" -y -f "$SSHD/hostkey" 2>/dev/null | sed -n 's/^Fingerprint: //p')" \
      || { mark "S5b SSH FAILED to start (see dropbear lines)"; ap_extra_down; }
  fi
fi
# <<< mod:ssh

sec "S6 native session armed (WifiInfo = our AP) - waits for the SPP bridge"
echo "$FREQ" > "$D/chan_mhz" 2>/dev/null; chmod 644 "$D/chan_mhz" 2>/dev/null   # AP channel for the WPP version request (fixes phone status -8)
send "$CMD" "start $IP 5288 $PJ_SSID $PJ_PSK $BSSID$FORCE"; sleep 1
wait_log "$NLOG" "bridge: waiting for the SPP bridge" 5 && mark "S6 native listening on $D/spp.sock" || { mark "STOP: native start failed"; teardown native-start; finish 7; }

sec "S7 inject + arm the vbtd SPP bridge (no vbtd restart)"
V=$(pidof1 vbtd-51); [ -n "$V" ] || V=$(for p in /proc/[0-9]*; do [ "$(readlink $p/exe 2>/dev/null)" = /app/bin/vbtd-51 ] && echo ${p#/proc/}; done | head -1)
[ -n "$V" ] || { mark "STOP: vbtd-51 not running"; teardown no-vbtd; finish 8; }
echo "  vbtd-51 pid=$V smack=$(cat /proc/$V/attr/current 2>/dev/null)" >>"$L"
if ! grep -q ndg_vbtd_bridge.so /proc/$V/maps 2>/dev/null; then run 30 "$STG/ndg_inject" "$V" "$STG/ndg_vbtd_bridge.so"; sleep 1; fi
grep -q ndg_vbtd_bridge.so /proc/$V/maps 2>/dev/null || { mark "STOP: vbtd inject failed (vbtd alive=$([ -d /proc/$V ] && echo yes || echo NO))"; teardown vbtd-inject; finish 9; }
wait_log "$VLOG" "landmarks VALIDATED" 5 || { mark "STOP: vbtd bridge landmarks not validated (or no log: SMACK?)"; cat "$VLOG" >>"$L" 2>/dev/null; teardown vbtd-landmarks; finish 10; }
send "$VCMD" "arm ${PJ_PHONE:-}"; wait_log "$VLOG" "arm: (HOOKED|already|REFUSED)" 5
grep -q "arm: HOOKED\|arm: already" "$VLOG" && mark "S7 vbtd bridge ARMED" || { mark "STOP: arm refused"; cat "$VLOG" >>"$L"; teardown arm; finish 11; }

sec "S8 vendor ListenSPP (Android Auto UUID) - phone: open Android Auto / reconnect BT now"
# S2b: hold ListenSPP until the shims are hooked. The phone gets the AP credentials from this exchange and can be
# connected ~5 s later, so this is the point that decides whether the coming AA session has the nav service and
# sensor 23 at all. Never blocks longer than AA_SHIM_WAIT (a late shim is worse than a slow start, not fatal).
if [ -n "$SHIMBG" ]; then
  _s=0; while [ $_s -lt "$AA_SHIM_WAIT" ] && kill -0 "$SHIMBG" 2>/dev/null; do sleep 1; _s=$((_s+1)); done
  _r=$(tr '\n' ' ' < /tmp/.ndg_aa_shim.rc 2>/dev/null)
  mark "S2b shims before ListenSPP (held ${_s}s): ${_r:-no result}"
fi
ap_guard   # the AP may have been up for a while by now: make sure it is still ours
T 8 dbus-send --session --type=method_call --print-reply --dest=org.bluez.Adapter.Adapter.v2_0_lge1 /lge1 \
  org.bluez.Adapter.Adapter.v2_0.ListenSPP string:"$AAUUID" string:"Android Auto" >>"$L" 2>&1

sec "S9 waiting up to ${PJ_WAIT}s for the phone"
i=0; got=""
while [ $i -lt "$PJ_WAIT" ]; do
  # b markers: WifiStartRequest/WifiInfoResponse/WifiStartResponse (full WPP frame log in native.log),
  # HOLDING = phone closed BT and the session is kept up for it, AP-STA-CONNECTED / "sending ACK" = it joined our AP
  for m in SPP_CONNECTED "RX first bytes" "TX first bytes" WifiStartRequest WifiInfoResponse WifiStartResponse "HOLDING the session" \
           AP-STA-CONNECTED "sending ACK" TCP_LISTENING PHONE_TCP_CONNECTED "NATIVE_CONNECTED_DEVICE=1"; do
    case "$got" in *"[$m]"*) continue;; esac
    if grep -q "$m" "$VLOG" "$NLOG" "$L" 2>/dev/null; then got="$got[$m]"; mark "S9 $m  (+${i}s)"; fi
  done
  case "$got" in *PHONE_TCP_CONNECTED*) break;; esac
  [ -f "$STOPF" ] && { mark "STOP requested (81)"; break; }
  sleep 2; i=$((i+2))
done
echo "-- AP stations --" >>"$L"; T 4 iw dev "$W0" station dump 2>/dev/null | grep -iE '^Station|signal:' >>"$L"
cp "$NLOG" "$OUT/native.log"; cp "$VLOG" "$OUT/vbtd.log"
case "$got" in
  *PHONE_TCP_CONNECTED*)
    mark "VERDICT: PHONE CONNECTED over Wi-Fi to the native AA server - holding for ${PJ_HOLD}s (unplug = stop)"
    # 20 s later: what the factory did with this session (notice / IsAgreed / pending video focus / AA in front)
    # + the car's own DLT lines about the notice (who set the stored flag to 1: handleSystemDefaultSet = a "default set"
    #   D-Bus broadcast, onNotifyFactoryReset = factory reset; and what AppProjection did: init popup / video focus)
    _bt=$(sed -n "s/.*in_use opened=1 bd=\([0-9a-f:]*\).*<- AA.*/\1/p" "$VLOG" 2>/dev/null | tail -n 1)
    mark "AA_IDENTITY bt=${_bt:-?} $(grep 'AA_IDENTITY wpp' "$NLOG" 2>/dev/null | tail -n 1 | sed 's/.*AA_IDENTITY wpp //') ap=$PJ_SSID/$BSSID (fixed SSID, per-stick PSK, BSSID = wlan0 MAC, hidden=$APH)"
    ( sleep 20; send "$CMD" aastate; sleep 2; grep -E "aawatch|autoopen|aastate|AA_IDENTITY" "$NLOG" 2>/dev/null | tail -n 14 >>"$L"; cp "$NLOG" "$OUT/native.log" 2>/dev/null
      probe "76-phone-connected+20s"; dltgrab "phone connected +20s"; sync ) </dev/null >/dev/null 2>&1 &
    # >>> mod:aa-cluster-tbt
    # AA turn-by-turn -> cluster: (re)start the follower if the setting is on and it is not running (81 stops it)
    grep -q '^AA_CLUSTER_TBT=1' /tmp/.ndg_settings.conf 2>/dev/null && [ -f "$NDG_MODS/aa-cluster-tbt/follow.sh" ] && sh "$NDG_MODS/aa-cluster-tbt/follow.sh" start >>"$L" 2>&1
    # <<< mod:aa-cluster-tbt
    ( read -r _me _x < /proc/self/stat; echo "$_me" > "$LOCKP"   # the hold process now owns the one-instance lock
      s=0; while [ $s -lt "$PJ_HOLD" ]; do sleep 10; s=$((s+10)) # : no longer ends on unplug (Stop / reboot do)
        _na=$(grep -c "NOTICE_ANSWERED" "$NLOG" 2>/dev/null); [ "${_na:-0}" -gt "${_nb:-0}" ] && { _nb=$_na; sleep 2; probe "76-notice-answered#$_na"; cp "$NLOG" "$OUT/native.log" 2>/dev/null; dltgrab "notice answered"; }
        grep -q "bridge: closed\|ending native session" "$NLOG" 2>/dev/null && break; [ -f "$STOPF" ] && break; done
      teardown "hold ended after ${s}s"; mark "session ended" ) >/dev/null 2>&1 </dev/null &
    finish 0;;
  *) mark "VERDICT: not connected within ${PJ_WAIT}s - reached: ${got:-nothing} (next missing marker = stop point)"
     teardown "no phone"; finish 1;;
esac
