#!/bin/sh
# NDG plug-in session (payload.sh): run by SINON from the USB stick at start-up / plug-in.
# NON-PERSISTENT: everything is /tmp, RAM, bind mounts or the USB stick. Nothing in /rw_data; nothing survives a reboot.
# The USB stick is the KILL-SWITCH: unplug it and the watchdog tears everything down.
# MODULAR (tooling/modules/MODULES.conf): every module-specific part sits between "# >>> mod:NAME" and "# <<< mod:NAME";
# tooling/builds/ndgbuild.py deletes the blocks of modules a build does not include, so a build carries only its own code.
# Order = deadline first: startup notice -> hub bind -> car identity -> CAN decoder -> Android Auto arming -> runner.
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
set +e
HERE=$(pwd); CODE=$HERE
# RAM RUNTIME (the maintainer: "stop treating USB removal as kill switch"): after the start-up notice bind, this build
# (scripts, binaries, pages) is copied to RAM (/tmp/.ndg_rt) and payload.sh re-executes itself from there (NDG_RT=1).
# CODE = where scripts and binaries run from (RAM); HERE = this build's folder ON THE STICK (settings, private config, logs/*
# results). Pulling the stick only stops logging (and CAN transmit, which must log every frame to the stick); everything else
# keeps running. A head-unit reboot without the stick is the failsafe: nothing of ours survives it.
[ "${NDG_RT:-0}" = 1 ] && [ -d "${NDG_STICK:-/nonexistent}" ] && HERE=$NDG_STICK
# STICK_MNT = the stick's real mount point (HERE may be a sub-folder, e.g. NDG-release/ after a build switch: on-car
# the unplug watchdogs grepped /proc/mounts for " $HERE ", never found it and tore the session down ~60 s after plug).
# Computed ONCE: after an unplug a leftover mount dir would df to the parent filesystem.
STICK_MNT=$(df -P "$HERE" 2>/dev/null | tail -n 1 | sed 's/.* //'); [ -n "$STICK_MNT" ] || STICK_MNT="$HERE"
# BUILD SWITCH (core): a stick can carry several builds. The one in the root runs unless <root>/ndg-switch.conf
# says BUILD=<id> and <root>/NDG-<id>/payload.sh exists: then that build runs instead, from its own folder (its own settings,
# logs/* results). Switched from the hub (NDG Settings › Build, tap 47) or by editing the file; takes effect at the next plug.
if [ "${NDG_RT:-0}" != 1 ] && [ "${NDG_SWITCHED:-0}" != 1 ] && [ -f "$HERE/ndg-switch.conf" ]; then
  _sw=$(sed -n 's/^BUILD=\([a-z0-9-]*\).*$/\1/p' "$HERE/ndg-switch.conf" 2>/dev/null | head -n 1)
  _me=$(sed -n 's/^NDG_BUILD=\([a-z0-9-]*\).*$/\1/p' "$HERE/ndg-build.conf" 2>/dev/null | head -n 1)
  if [ -n "$_sw" ] && [ "$_sw" != "$_me" ] && [ -f "$HERE/NDG-$_sw/payload.sh" ]; then
    export NDG_SWITCHED=1 NDG_STICK_ROOT="$HERE"; cd "$HERE/NDG-$_sw" && exec sh ./payload.sh
  fi
fi
# >>> mod:resident
# RESIDENT NDG (installed in /rw_data/ndg, started at boot by modules/resident/boot.sh): never two NDGs at once.
# A stick run first CLAIMS (/tmp/.ndg_stick_claim), then looks for a live resident session. If there is one, the stick
# ATTACHES: the resident session's RAM logs are copied onto the stick (logs/resident-<ts>/), no second NDG starts, and
# the claim is dropped. The resident start waits 1 s after announcing itself and stands down if a claim is still there.
if [ "${NDG_RESIDENT:-0}" != 1 ] && [ "${NDG_RT:-0}" != 1 ] && [ "${NDG_RECON_ONLY:-0}" != 1 ]; then
  echo $$ > /tmp/.ndg_stick_claim
  _rp=$(cat /tmp/.ndg_resident 2>/dev/null)
  if [ -n "$_rp" ] && kill -0 "$_rp" 2>/dev/null; then
    rm -f /tmp/.ndg_stick_claim
    _a="$HERE/logs/resident-$(date +%Y%m%d-%H%M%S 2>/dev/null || cut -d. -f1 /proc/uptime)"; mkdir -p "$_a/nolog"
    echo "resident NDG is running (pid $_rp): stick attached, its RAM logs are copied here (again every 30 s while anything changed, until the stick is pulled or the session ends); no second NDG started" > "$_a/ATTACH.txt"
    # copy now, then keep the stick copy current while it stays mounted (the session keeps logging after the plug)
    _rs(){ cp -a /tmp/.ndg_home/logs/. "$_a"/ 2>/dev/null; cp -a /tmp/.ndg_nolog/. "$_a/nolog"/ 2>/dev/null; touch /tmp/.ndg_attach_mark; sync; }
    _rs
    ( trap '' HUP; while sleep 30; do
        grep -q " $HERE " /proc/mounts 2>/dev/null && [ -d "$_a" ] || exit 0
        kill -0 "$_rp" 2>/dev/null || { _rs; echo "resident session ended (last copy $(date +%H:%M:%S 2>/dev/null))" >> "$_a/ATTACH.txt"; sync; exit 0; }
        [ -n "$(find /tmp/.ndg_home/logs /tmp/.ndg_nolog -type f -newer /tmp/.ndg_attach_mark 2>/dev/null | head -n 1)" ] && _rs
      done ) </dev/null >/dev/null 2>&1 &
    echo $! > /tmp/.ndg_attach_sync
    exit 0
  fi
fi
# <<< mod:resident
ts(){ date +%H:%M:%S 2>/dev/null || cut -d. -f1 /proc/uptime; }
if [ "${NDG_RT:-0}" = 1 ]; then   # second stage (from RAM): same session, same folder, nothing re-created
  TS=$NDG_TS; SUBRUN=0; W=/tmp/.ndg; OUT="$HERE/logs/$TS"; L="$OUT/session.log"; SYNCPID=${NDG_SYNCPID:-}
else
TS=$(date +%Y%m%d-%H%M%S 2>/dev/null); case "$TS" in 19700101*|"") TS="up$(cut -d. -f1 /proc/uptime 2>/dev/null)s";; esac
SUBRUN=0      # 1 = a module re-runs this script for its own section only (no hub, no decoder, no Android Auto)
# >>> mod:recon
# RECON-ONLY (Tools > Debug > "Full recon"): run only the recon sections into their own logs/<ts>_recon folder.
SUBRUN="${NDG_RECON_ONLY:-0}"; [ "$SUBRUN" = 1 ] && TS="${TS}_recon"
# <<< mod:recon
# OUTPUT LAYOUT (the maintainer: "tidy up the logs output into a single log folder"), in this build's folder:
#   logs/<ts>/                  one folder per plug: session.log, runner.log, module logs; button runs as <module>-<hhmmss>/
#   recordings/can/<ts>/        CAN recording (can_all.log + rotated parts)
#   recordings/screen/<ts>/     screen video / snapshots
# (Before : NET_<ts>/ and RESULT_<module>_<ts>/ in the stick root.)
# : the clock is often not set yet at an early boot -> "up5s", which the NEXT early boot would reuse
# (mixing two sessions' logs). Never reuse a folder: boot<N>_ prefix for clockless names, _<N> suffix otherwise.
case "$TS" in up*) _n=1; while [ -e "$HERE/logs/boot${_n}_$TS" ] || ls -d "$HERE"/logs/boot${_n}_* >/dev/null 2>&1; do _n=$((_n+1)); done; TS="boot${_n}_$TS";;
  *) [ -e "$HERE/logs/$TS" ] && { _n=2; while [ -e "$HERE/logs/${TS}_$_n" ]; do _n=$((_n+1)); done; TS="${TS}_$_n"; };; esac
W=/tmp/.ndg; [ "$SUBRUN" = 1 ] && W=/tmp/.ndg_sub   # never wipe the boot run's staged binaries
[ "${NDG_RT:-0}" = 1 ] || rm -rf "$W"; mkdir -p "$W"
OUT="$HERE/logs/$TS"; mkdir -p "$OUT"; L="$OUT/session.log"
echo "NDG SESSION $TS  id=$(id 2>/dev/null)  start=$(ts)  uptime=$(cut -d' ' -f1 /proc/uptime 2>/dev/null)s" >"$L"
fi
# TIMELINE: "@ <uptime s> <label>" lines (tooling/analysis/payload_timeline.py turns them into a table)
stamp(){ echo "@ $(cut -d' ' -f1 /proc/uptime 2>/dev/null) $*" >>"$L"; }
if [ "${NDG_RT:-0}" = 1 ]; then stamp "payload continues from RAM ($CODE)"
else
stamp "payload start (SINON exec)"
( while :; do sleep 5; sync 2>/dev/null; done ) & SYNCPID=$!   # flush USB every 5s so a pulled stick loses <=5s of output
# a new plug: the stick is back (logging on again); where modules find the stick and how to tell it is still there
rm -f /tmp/.ndg_nousb; echo "$HERE" > /tmp/.ndg_stick_dir; echo "$STICK_MNT" > /tmp/.ndg_stick_mnt
# >>> mod:resident
# resident session: HERE is the RAM stand-in (/tmp/.ndg_home), not a stick -> modules see "no stick" for the whole session
# (recordings, recon and hand CAN tests refuse; logs stay in RAM; the AA follower is the one transmit exception)
[ "${NDG_RESIDENT:-0}" = 1 ] && { touch /tmp/.ndg_nousb; stamp "resident mode (no stick: recordings and hand CAN tests off; only the AA turn-by-turn follower may transmit, frame log in RAM)"; }
# <<< mod:resident
fi
# The car's busybox has NO `timeout` applet -> a no-op fallback would make EVERY T call un-capped, so one
# blocking command (e.g. dbus-send --print-reply to a non-answering dest) stalls the whole payload. Shell watchdog instead.
if command -v timeout >/dev/null 2>&1; then T(){ _t=$1; shift; timeout "$_t" "$@"; }
else T(){ _t=$1; shift; "$@" & _tp=$!; ( sleep "$_t"; kill -9 "$_tp" 2>/dev/null ) >/dev/null 2>&1 & _tw=$!; wait "$_tp" 2>/dev/null; _tr=$?; kill "$_tw" 2>/dev/null; return "$_tr"; }; fi
sec(){ echo "" >>"$L"; echo "===== $1  [$(ts) up=$(cut -d' ' -f1 /proc/uptime 2>/dev/null)] =====" >>"$L"; sync 2>/dev/null; }   # sync = flush USB each section so an unplug can't truncate the log/outputs
run(){ _t=$1; shift; echo "+ $*" >>"$L"; T "$_t" "$@" >>"$L" 2>&1; echo "  rc=$? [$(ts)]" >>"$L"; }

# ---- BUILD IDENTITY (ndg-build.conf, written by tooling/builds/ndgbuild.py; parsed, never executed) ----
# NDG_FEATURES = the MODULES.conf modules in this build. A stick without the file (older deploy) = everything.
NDG_BUILD_DEFAULT=full
BCF="$CODE/ndg-build.conf"
NDG_BUILD=$(sed -n 's/^NDG_BUILD=\([a-z0-9]*\)$/\1/p' "$BCF" 2>/dev/null | head -n 1); NDG_BUILD=${NDG_BUILD:-$NDG_BUILD_DEFAULT}
NDG_NAME=$(sed -n 's/^NDG_NAME=\([A-Za-z0-9 ._-]*\)$/\1/p' "$BCF" 2>/dev/null | head -n 1)
NDG_VER=$(sed -n 's/^NDG_VER=\([0-9A-Za-z.:_-]*\)$/\1/p' "$BCF" 2>/dev/null | head -n 1)
NDG_DEBUG=$(sed -n 's/^NDG_DEBUG=\([01]\)$/\1/p' "$BCF" 2>/dev/null | head -n 1); NDG_DEBUG=${NDG_DEBUG:-1}
NDG_FEATURES=$(sed -n 's/^NDG_FEATURES=\([a-z0-9 -]*\)$/\1/p' "$BCF" 2>/dev/null | head -n 1); [ -n "$NDG_FEATURES" ] || NDG_FEATURES=all
feat(){ case " $NDG_FEATURES " in *" $1 "*|*" all "*) return 0;; esac; return 1; }
echo "build: ${NDG_NAME:-?} ($NDG_BUILD) ver=${NDG_VER:-?} debug_labels=$NDG_DEBUG modules: $NDG_FEATURES" >>"$L"

# USER SETTINGS: <stick>/ndg-settings.conf, edited from the hub. Created from ndg-settings.default.conf (generated per
# build) on first plug. KEY=digits only (never sourced). Copy in /tmp/.ndg_settings.conf.
SETC="$HERE/ndg-settings.conf"; [ -f "$SETC" ] || cp "$CODE/ndg-settings.default.conf" "$SETC" 2>/dev/null
grep -E '^[A-Z][A-Z0-9_]{1,40}=[0-9]+' "$SETC" 2>/dev/null | sed 's/[^A-Z_0-9=].*//' > /tmp/.ndg_settings.conf
# keys the stick's file does not have yet (a newer NDG) take this build's default, so a later save from the hub never
# picks an arbitrary value for them.
grep -E '^[A-Z][A-Z0-9_]{1,40}=[0-9]+' "$CODE/ndg-settings.default.conf" 2>/dev/null | sed 's/[^A-Z_0-9=].*//' | while IFS='=' read -r _k _v; do
  grep -q "^$_k=" /tmp/.ndg_settings.conf 2>/dev/null || echo "$_k=$_v" >> /tmp/.ndg_settings.conf; done
setv(){ sed -n "s/^$1=\([0-9]*\).*/\1/p" /tmp/.ndg_settings.conf 2>/dev/null | head -n 1; }
# DEVELOPER TOOLS (one build): modules marked `debug = 1` in MODULES.conf ship in the build but stay hidden in the
# hub and skip their plug-time actions unless DEBUG_TOOLS=1 (NDG Settings › Developer tools).
NDG_DEBUG_MODULES=$(sed -n 's/^NDG_DEBUG_MODULES=\([a-z0-9 -]*\)$/\1/p' "$BCF" 2>/dev/null | head -n 1)
DBG=$(setv DEBUG_TOOLS); DBG=${DBG:-0}; dbg(){ [ "$DBG" = 1 ]; }
echo "developer tools: $(dbg && echo ON || echo off) (${NDG_DEBUG_MODULES:-none})" >>"$L"
# the hub's choices ("KEY=v  # [0,1] ..." / "[120-320/10]" in the defaults file) -> "KEY spec" lines, for the tap channel
sed -n 's/^\([A-Z][A-Z0-9_]*\)=[0-9]* *# \[\([0-9,/-]*\)\].*/\1 \2/p' "$CODE/ndg-settings.default.conf" 2>/dev/null > /tmp/.ndg_choices

# processes our modules may leave running (killed on replug and on unplug)
KILLP="ndg_runner NotifySpeedValueEvent"
# >>> mod:can-tx
KILLP="$KILLP CANService"
# <<< mod:can-tx
# >>> mod:can-explorer
KILLP="$KILLP SetCANMicomRecv micom.audio',eavesdrop"
# <<< mod:can-explorer
# >>> mod:screen
KILLP="$KILLP modules/screen/record.sh"
# <<< mod:screen
# >>> mod:precond
KILLP="$KILLP CANService"                              # SIGTERM -> a running preconditioning timer sends the factory cancel
# <<< mod:precond
# >>> mod:n-sound
KILLP="$KILLP modules/n-sound/ .ndg_nsound_bin/ndg_nsound"   # the n-sound supervisors + the synth (aplay then ends on EOF)
KILLP="$KILLP AppTestAgent"                           # N Sound audio overlay: SIGTERM -> it closes the mixing channel
# <<< mod:n-sound
killp(){ for p in /proc/[0-9]*; do c=$(tr '\0' ' ' <"$p/cmdline" 2>/dev/null); for k in "$@"; do case "$c" in *"$k"*) kill "${p#/proc/}" 2>/dev/null; break;; esac; done; done; }
BIN="$CODE/bin"; [ -d "$BIN" ] || BIN="$CODE"

# >>> mod:startup-confirm
# ============================================================ 0. STARTUP NOTICE (deadline: before the notice is first drawn) - FIRST
# press the start-up safety notice's Confirm as soon as the car enables it. The app compiles that screen when it first
# shows it, so the overlay must be bound before then (AppStandbyClock starts ~6 s after boot; SINON starts us ~5.8 s).
# : was behind the AA probe -> bound at ~14 s = always too late. Default ON.
if [ "${NDG_RESIDENT:-0}" = 1 ] && [ -s /tmp/.ndg_sbc/binds ]; then
  echo "startup-confirm: armed by the resident boot hook before the launcher started ($(wc -l < /tmp/.ndg_sbc/binds) screen file(s))" >>"$L"; stamp "startup notice pre-armed (boot hook)"
elif [ "$SUBRUN" != 1 ] && [ "${NDG_RT:-0}" != 1 ] && [ "$(setv STARTUP_CONFIRM)" != 0 ]; then
  NDG_LOG="$L" sh "$CODE/modules/startup-confirm/arm.sh" </dev/null; stamp "startup notice auto-press armed"
fi
# <<< mod:startup-confirm

# ============================================================ 0b. COPY THE BUILD TO RAM (after the deadline-critical bind)
# Runs in the background while the AA notice probe reads; the switch to RAM happens right after it. Into a NEW folder, then a
# rename: a previous plug's processes keep their open files. Not enough RAM / copy failed = keep running from the stick (logged).
RT=/tmp/.ndg_rt; RTCP=""
if [ "$SUBRUN" != 1 ] && [ "${NDG_RT:-0}" != 1 ] && [ "${NDG_NO_RT:-0}" != 1 ] && [ -f "$HERE/payload.sh" ]; then
  _need=$(cd "$HERE" && du -sk payload.sh ndg_runner.sh modules payloads bin homescreen-pages 2>/dev/null | awk '{k+=$1} END{print k+0}')
  _free=$(df -Pk /tmp 2>/dev/null | tail -n 1 | sed 's/  */ /g' | cut -d' ' -f4)
  if [ "${_free:-0}" -gt $(( ${_need:-0} * 3 + 8192 )) ] 2>/dev/null; then
    ( rm -rf "$RT.new"; mkdir -p "$RT.new" && cd "$HERE" && \
      mkdir -p payloads && cp -a payload.sh ndg_runner.sh modules payloads bin homescreen-pages "$RT.new"/ && \
      for _c in ndg-build.conf ndg-settings.default.conf ndg-support.conf; do [ -f "$_c" ] && cp "$_c" "$RT.new"/; done && \
      echo "$_need" > "$RT.new/.complete" ) </dev/null >/dev/null 2>&1 & RTCP=$!
    stamp "copy to RAM started (${_need} KB, /tmp free ${_free} KB)"
  else echo "RAM runtime: NOT copied (/tmp free ${_free:-?} KB, need ${_need:-?} KB x3) - running from the stick; pulling it will break taps" >>"$L"; fi
fi

# >>> mod:android-auto
# ============================================================ 0. AA NOTICE PROBE (read-only; before any bind/inject)
# reads the Android Auto first-use-notice state as the car left it, before anything of ours runs (capped at 5 s: the
# startup notice bind ran just before it; the probe reads AA state only). Log /tmp/.ndg_aa_notice.log, copied into this plug's folder at the end.
if [ "$SUBRUN" != 1 ] && [ "${NDG_RT:-0}" != 1 ] && [ -f "$CODE/modules/android-auto/_aa_notice_probe.sh" ]; then
  T 5 sh "$CODE/modules/android-auto/_aa_notice_probe.sh" plug </dev/null >/dev/null 2>&1; stamp "AA notice probe done"
fi
# <<< mod:android-auto
if [ -n "$RTCP" ]; then
  wait "$RTCP" 2>/dev/null
  if [ -f "$RT.new/.complete" ]; then
    rm -rf "$RT.old"; [ -d "$RT" ] && mv "$RT" "$RT.old"; mv "$RT.new" "$RT" && { rm -rf "$RT.old" & }
    stamp "build copied to RAM ($RT): continuing from there"
    export NDG_RT=1 NDG_STICK="$HERE" NDG_TS="$TS" NDG_SYNCPID="$SYNCPID"
    cd "$RT" && exec sh "$RT/payload.sh"
    echo "RAM runtime: exec FAILED - continuing from the stick" >>"$L"
  else echo "RAM runtime: copy incomplete - continuing from the stick" >>"$L"; rm -rf "$RT.new"; fi
fi
# >>> mod:android-auto
_d=$(setv AA_DPI); case "$_d" in ''|*[!0-9]*) _d=240;; esac   # 120-320 (AA page); 240 = factory, no patch
if [ "$_d" -ge 100 ] && [ "$_d" -le 400 ] && [ "$_d" != 240 ]; then echo "$_d" > /tmp/.ndg_aa_dpi; else rm -f /tmp/.ndg_aa_dpi; fi
# Wireless Android Auto EARLY (AA_WIRELESS_AUTO=1): started here, before the hub / car detection / CAN decoder, so the
# phone can connect ~1 min sooner (on the IONIQ 6 it was ready only at uptime ~120 s when started after them).
# Only the Wi-Fi chip check is needed first; a head unit with no wlan0 and pcb_version 11/12 is left to the later block.
_AAW_EARLY=0
if [ "$SUBRUN" != 1 ] && [ "$(setv AA_WIRELESS_AUTO)" = 1 ] && [ -f "$CODE/modules/android-auto/wireless-start.sh" ]; then
  _pcb0=$(tr -cd '0-9' < /sys/module/micom/parameters/pcb_version 2>/dev/null | head -c 4)
  if [ -d /sys/class/net/wlan0 ] || { [ "$_pcb0" != 11 ] && [ "$_pcb0" != 12 ]; }; then
    _pf="$HERE/.ndg_aa_psk"; _psk=$(tr -cd 'A-Za-z0-9' 2>/dev/null < "$_pf" | head -c 32)
    if [ ${#_psk} -lt 12 ]; then _psk=$(tr -dc 'A-Za-z0-9' < /dev/urandom 2>/dev/null | head -c 16); [ ${#_psk} -ge 12 ] && printf '%s\n' "$_psk" > "$_pf"; fi
    [ ${#_psk} -ge 12 ] && export PJ_PSK="$_psk"
    [ -f "$CODE/modules/android-auto/_aa_session_watch.sh" ] && { ( sh "$CODE/modules/android-auto/_aa_session_watch.sh" "$HERE" ) </dev/null >/dev/null 2>&1 & }
    ( NDG_AA_PROBE=0 PJ_WAIT=86400 AA_WAIT_APP=180 sh "$CODE/modules/android-auto/wireless-start.sh" ) >/dev/null 2>&1 </dev/null &
    _AAW_EARLY=1
    echo "AA_WIRELESS_AUTO=1: wireless Android Auto started EARLY (before the hub; waits for the projection app + the phone)" >>"$L"
    stamp "wireless AA launched early (background)"
  fi
fi
# <<< mod:android-auto

# ============================================================ 2. HUB (deadline: before Settings is first opened)
# AppHomeScreen pages hub: ONE vendor file (Settings category grid) gets a small tile+Loader; the pages load from $HSD.
# RE-ENTRANT (on-car bug): a stick replug re-runs payload.sh while the previous run's binds are live; tear
# them down first, rebuild from the pristine /app file, never rm a live bind.
MSTATE=/tmp/.ndg_menu.state        # mountpoints WE created (one per line) - any run/watchdog can undo them
is_mnt(){ grep -q " $1 " /proc/mounts 2>/dev/null; }   # NOT `mountpoint` (may be absent on the car busybox)
HSQ=/app/share/AppHomeScreen/qml_new2.0/HomeScreen/Screen_HomeScreen_Submenu_Setup.qml; HSD=/tmp/.ndg_hs
HUB=0
# >>> mod:hub
menu_down(){   # idempotent; safe to call when nothing is up. NOT ndg_canrx: the CAN block owns it
  killp $KILLP
  [ -f /tmp/.ndg_spdmon.pid ] && { kill "$(cat /tmp/.ndg_spdmon.pid)" 2>/dev/null; rm -f /tmp/.ndg_spdmon.pid; }
  i=0; while is_mnt "$HSQ" && [ $i -lt 4 ]; do umount "$HSQ" 2>/dev/null || umount -l "$HSQ" 2>/dev/null; i=$((i+1)); done
  [ -f "$MSTATE" ] && while read -r m; do [ -n "$m" ] && { umount "$m" 2>/dev/null || umount -l "$m" 2>/dev/null; }; done < "$MSTATE"
  rm -f "$MSTATE"
}
[ "$SUBRUN" != 1 ] && HUB=1
if [ "$HUB" = 1 ]; then
  sec "HUB (Settings tile + pages; re-entrant)"
  [ -f "$MSTATE" ] && echo "previous hub still bound (earlier run / stick replug) -> tearing it down first" >>"$L"
  menu_down
  # Lives in AppHomeScreen so pages can bind the vendor's live models (AppPHEVModel etc.).
  # SAFETY: only a ~25-line tile+Loader block is added to the vendor file, before its root's closing brace;
  # pages load from $HSD via Loader (a broken page = Loader error, not a broken home screen). RAM-only bind.
  stamp "hub bind start"
  # Which QML tree does this car's home screen use? AppHomeScreen's own launch args say: -gui:1 = qml_new2.0 (Inster and
  # the other NEW GUI EVs), -gui:3 = qml_eco3.0 (Ioniq 5/6, EV6), -gui:2 = qml_genesis. All three carry the same
  # Settings-grid file (same root, same closing brace). Not running yet (very early start) = patch every tree present:
  # a bind over a tree the car does not use changes nothing. Only qml_new2.0 is tested (Inster); the others are untested.
  HSGUI=$(for _p in $(pidof AppHomeScreen 2>/dev/null); do tr '\0' '\n' < /proc/$_p/cmdline 2>/dev/null | sed -n 's/^-gui:\([0-9]\)$/\1/p'; done | head -n 1)
  case "$HSGUI" in 1) HSTREES=qml_new2.0;; 2) HSTREES=qml_genesis;; 3) HSTREES=qml_eco3.0;; *) HSTREES="qml_new2.0 qml_eco3.0 qml_genesis";; esac
  echo "  home screen GUI type: ${HSGUI:-unknown (AppHomeScreen not running yet)} -> tree(s): $HSTREES" >>"$L"
  if [ -f "$CODE/homescreen-pages/hs_tile_inject.qml" ] && [ -f "$CODE/homescreen-pages/NdgHub.qml" ]; then
    rm -rf "$HSD"; mkdir -p "$HSD"; cp "$CODE"/homescreen-pages/Ndg*.qml "$CODE"/homescreen-pages/*.js "$CODE"/homescreen-pages/*.json "$HSD"/ 2>/dev/null
    cp "$CODE/homescreen-pages/hs_tile_inject.qml" /tmp/.ndg_hstile.qml   # literal path below: busybox awk fails on getline < variable
    for _t in $HSTREES; do
      _q=/app/share/AppHomeScreen/$_t/HomeScreen/Screen_HomeScreen_Submenu_Setup.qml; _c="$HSD/grid_$_t.qml"
      if [ ! -f "$_q" ] || is_mnt "$_q" || grep -q ndgHubTile "$_q" 2>/dev/null; then echo "  skip $_t: grid file missing / still bound / already patched" >>"$L"; continue; fi
      awk '/^}$/&&!d{while((getline l < "/tmp/.ndg_hstile.qml")>0)print l; close("/tmp/.ndg_hstile.qml"); d=1}{print}' "$_q" > "$_c"
      HSN=$(grep -c ndgHubTile "$_c"); HSL=$(wc -l < "$_c"); HSO=$(wc -l < "$_q")
      if [ "$HSN" -ge 1 ] && [ "$HSL" -gt "$HSO" ] && [ "$(tail -n1 "$_c")" = "}" ]; then
        if mount --bind "$_c" "$_q" 2>>"$L"; then echo "$_q" >> "$MSTATE"
          echo "  bound hub tile into the $_t Settings grid ($HSO -> $HSL lines)" >>"$L"
        else echo "  WARN: bind of the $_t hub tile failed - that home screen left stock" >>"$L"; fi
      else echo "  ABORT $_t: injected grid file looks wrong (tile=$HSN lines $HSO->$HSL) - left stock" >>"$L"; fi
    done
    echo "  pages in $HSD: $(ls "$HSD" | tr '\n' ' ')" >>"$L"
    echo "  Open Settings -> 'NDG >' (top-right) -> pages. (AppHomeScreen NOT restarted; grid re-reads its QML when Settings opens.)" >>"$L"
    stamp "hub bound"
  else echo "  skip: hub pages not on the stick" >>"$L"; fi
# >>> mod:power-widget
  if dbg; then   # developer tool (DEBUG_TOOLS=1)
  # Live kW graph in the COMPASS split-screen slot (dev widget), bound at plug: AppHomeScreen caches the compass screen
  # once shown, so a later bind is invisible until a restart (on-car).
  CQ=/app/plugins/CompassWidget/qml/QHMI_CompassWidget_ScreenMain_AW_NEW2_0.qml; CP="$CODE/modules/power-widget/roll_our_own_aw_panel.qml"
  if [ -f "$CQ" ] && [ -f "$CP" ] && ! is_mnt "$CQ"; then
    cp "$CP" /tmp/.ndg_aw_panel.qml
    if mount --bind /tmp/.ndg_aw_panel.qml "$CQ" 2>>"$L"; then echo "$CQ" >> "$MSTATE"
      echo "  compass split-screen -> our live kW graph (Settings > Theme/Layout > Split screen > Compass)" >>"$L"
      stamp "split-screen widget bound"
    else echo "  WARN: compass bind failed" >>"$L"; fi
  else echo "  compass graph: skip (target/panel missing or already bound)" >>"$L"; fi
  else echo "  compass graph: off (developer tools off)" >>"$L"; fi
# <<< mod:power-widget
fi
# <<< mod:hub

if [ "$SUBRUN" != 1 ]; then
# ============================================================ 3. CAR IDENTITY + BUILD JSON
# MICOM boot lines (dmesg; on-car): "Car Type : AX" (Inster) ... "optCanDB : Generation2". dmesg can have
# wrapped on a long uptime -> sysfs optCanDBGen first, and a replug in the same boot keeps the earlier detection.
stamp "car detection start"
_cdb=$(cat /sys/module/micom/parameters/optCanDBGen 2>/dev/null | head -c 24); _csrc=""; [ -n "$_cdb" ] && _csrc="sysfs"
_dm=$(dmesg 2>/dev/null | grep -i -e 'car type' -e 'optCanDB' | tail -n 4)
_ct=$(printf '%s\n' "$_dm" | sed -n 's/.*[Cc]ar [Tt]ype : \([A-Za-z0-9]*\).*/\1/p; s/.*CAR TYPE : \([A-Za-z0-9]*\).*/\1/p' | tail -n 1)
_eco=$(printf '%s\n' "$_dm" | sed -n 's/.*ECO Type : \([A-Za-z]*\).*/\1/p' | tail -n 1)
[ -z "$_cdb" ] && { _cdb=$(printf '%s\n' "$_dm" | sed -n 's/.*optCanDB : \([A-Za-z0-9]*\).*/\1/p' | tail -n 1); [ -n "$_cdb" ] && _csrc="dmesg"; }
_ctsrc="dmesg"
# AppHomeScreen's launch args (the launcher's per-car table, AppLauncher): -pvv:<vehicle code> -gui:<GUI type>. Present
# whatever the uptime (dmesg wraps), so the second source for the car type and the only one for the GUI type.
_ahs=$(for _p in $(pidof AppHomeScreen 2>/dev/null); do tr '\0' ' ' < /proc/$_p/cmdline 2>/dev/null; done | head -c 2000)
_pvv=$(printf '%s' "$_ahs" | sed -n 's/.* -pvv:\(0x[0-9A-Fa-f]*\).*/\1/p' | tr 'A-F' 'a-f')
_gui=$(printf '%s' "$_ahs" | sed -n 's/.* -gui:\([0-9]\).*/\1/p')
# vehicle codes (hidden-widgets/MODEL-SEGMENTATION.md, the launcher table of fw 260820/260128)
case "$_pvv" in 0x55) _pc=AX;; 0x26) _pc=NE;; 0x37) _pc=CE;; 0x1d) _pc=CV;; 0x0d) _pc=OS;; 0x24) _pc=OSPE;; 0x09) _pc=AEPE;;
  0x1c) _pc=SG2;; 0x56) _pc=SG2MY25;; 0x40) _pc=SK3;; 0x30) _pc=DE;; *) _pc="";; esac
[ -z "$_ct" ] && [ -n "$_pc" ] && { _ct=$_pc; _ctsrc="AppHomeScreen -pvv:$_pvv"; }
[ -z "$_ct" ] && { _ct=$(sed -n 's/^CARTYPE=\([A-Za-z0-9]*\)$/\1/p' /tmp/.ndg_car.conf 2>/dev/null | head -n 1); _ctsrc="earlier plug this boot"; }
[ -z "$_gui" ] && _gui=$(sed -n 's/^GUI=\([0-9]\)$/\1/p' /tmp/.ndg_car.conf 2>/dev/null | head -n 1)
_fw=$(head -n 1 /etc/version.txt 2>/dev/null | tr -cd 'A-Za-z0-9._-' | head -c 40)
# Inster = AX. 1 = Inster, 0 = another car (Inster-only parts refuse/hide), -1 = unknown.
case "$_ct" in AX) INSTER=1;; '') INSTER=-1; _ctsrc="not found";; *) INSTER=0;; esac
# WI-FI HARDWARE: head units with MICOM pcb_version 11 or 12 have a Bluetooth-only chip (BCM20703A1 /
# BCM20702A1, vbtd-63) and NO Wi-Fi chip; the firmware's own /etc/setup_bt_patchram.sh picks the BT firmware + daemon by it
# (anything else = BCM4349B1 Wi-Fi/BT combo + vbtd-51). Seen in the wild on an i30 N (pcb 12: PCI bus 01 empty, no
# 14e4:43ef, the HMI hides Wi-Fi). Signals, strongest first: the Wi-Fi chip on PCI (14e4:43ef) = Wi-Fi; pcb_version 11/12 =
# none (what the firmware itself goes by); a wlan0 = Wi-Fi; the vbtd-63 daemon / a BCM2070x BT patchram = none. WIFI_HW 1 / 0 / -1 unknown.
_pcb=$(tr -cd '0-9' < /sys/module/micom/parameters/pcb_version 2>/dev/null | head -c 4)
_vbtd=$(basename "$(readlink -f /tmp/vbtd 2>/dev/null)" 2>/dev/null); _hcd=$(basename "$(readlink -f /tmp/bt_patchram.hcd 2>/dev/null)" 2>/dev/null)
_wpci=0; for _d in /sys/bus/pci/devices/*; do [ "$(cat "$_d/vendor" 2>/dev/null)" = 0x14e4 ] && [ "$(cat "$_d/device" 2>/dev/null)" = 0x43ef ] && _wpci=1; done
WIFI_HW=-1; _wsrc="no signal"
if [ "$_wpci" = 1 ]; then WIFI_HW=1; _wsrc="PCI 14e4:43ef"
else case "$_pcb" in 11|12) WIFI_HW=0; _wsrc="pcb_version $_pcb";; esac
  [ "$WIFI_HW" = -1 ] && [ -d /sys/class/net/wlan0 ] && { WIFI_HW=1; _wsrc="wlan0"; }
  [ "$WIFI_HW" = -1 ] && case "$_vbtd$_hcd" in *vbtd-63*|*BCM2070*) WIFI_HW=0; _wsrc="BT-only chip ($_hcd, $_vbtd)";; *vbtd-51*|*BCM4349*) WIFI_HW=1; _wsrc="Wi-Fi/BT combo firmware ($_hcd) but no wlan0 yet";; esac; fi
# JAILBREAK: SINON installs /etc/systemd/system/sinon.service + /app/share/sinon/sinon (its own installer); the
# sinon-entry tweak (its row in Software information) only means something there. Our run_stuff.sh (SCOURGE) and the usb2root
# launcher set NDG_LAUNCHER; else SINON if installed, else unknown.
SINON_HW=0; { [ -f /etc/systemd/system/sinon.service ] || [ -f /app/share/sinon/sinon ]; } && SINON_HW=1
LAUNCHER=${NDG_LAUNCHER:-}; [ -n "$LAUNCHER" ] || { [ "$SINON_HW" = 1 ] && LAUNCHER=sinon || LAUNCHER=unknown; }
printf 'CARTYPE=%s\nOPTCANDB=%s\nECO=%s\nCARSRC=%s\nINSTER=%s\nPVV=%s\nGUI=%s\nFW=%s\nWIFI_HW=%s\nPCB=%s\nBTCHIP=%s\nSINON=%s\nLAUNCHER=%s\n' "$_ct" "$_cdb" "$_eco" "${_csrc:-none} cartype:$_ctsrc" "$INSTER" "$_pvv" "$_gui" "$_fw" "$WIFI_HW" "$_pcb" "${_hcd%%_*}" "$SINON_HW" "$LAUNCHER" > /tmp/.ndg_car.conf
echo "launcher: $LAUNCHER (SINON installed: $SINON_HW)" >>"$L"
echo "car: type=${_ct:-?} ($_ctsrc) pvv=${_pvv:-?} gui=${_gui:-?} fw=${_fw:-?} optCanDB=${_cdb:-?} (${_csrc:-not found}) eco=${_eco:-?} inster=$INSTER -> /tmp/.ndg_car.conf" >>"$L"
echo "wi-fi: WIFI_HW=$WIFI_HW ($_wsrc) pcb_version=${_pcb:-?} bt=${_hcd:-?} vbtd=${_vbtd:-?} pci14e4:43ef=$_wpci" >>"$L"
# Support tiers (ndg-support.conf, generated from MODULES.conf `support =` lines): tested / expected / untested / locked
# per car class. Untested features stay VISIBLE (the hub shows a warning first; TRY_UNTESTED=1 lets them run), locked ones
# (CAN transmit on anything but an Inster) are shown but refused. -> /tmp/.ndg_support.json + EV_MODEL_OK in ndg_car.conf.
sh "$CODE/modules/core/_support.sh" >>"$L" 2>&1
_drop=""          # modules whose pages/cards the hub hides on this car (none now: see the support tiers)
# >>> mod:ev-model
EVOK=$(sed -n 's/^EV_MODEL_OK=\([01]\)$/\1/p' /tmp/.ndg_car.conf 2>/dev/null | tail -n 1); EVOK=${EVOK:-0}
# <<< mod:ev-model
# /tmp/.ndg_build.json: the hub hides what this build/car does not have (format: tooling/modules/MODULES.conf header)
_fj=""; for _f in $NDG_FEATURES; do case " $_drop " in *" $_f "*) continue;; esac; _fj="${_fj:+$_fj,}\"$_f\""; done
_dj=""; for _f in $NDG_DEBUG_MODULES; do _dj="${_dj:+$_dj,}\"$_f\""; done
printf '{"build":"%s","name":"%s","ver":"%s","debug":%s,"features":[%s],"dbgmods":[%s],"car":"%s","inster":%s}\n' "$NDG_BUILD" "$NDG_NAME" "$NDG_VER" "$NDG_DEBUG" "$_fj" "$_dj" "$_ct" "$INSTER" > /tmp/.ndg_build.json.tmp && mv -f /tmp/.ndg_build.json.tmp /tmp/.ndg_build.json
stamp "car identity + build json written"
[ -f "$CODE/modules/core/switch-build.sh" ] && sh "$CODE/modules/core/switch-build.sh" status >>"$L" 2>&1   # builds on this stick -> /tmp/.ndg_builds.json
echo "$OUT" > /tmp/.ndg_session_dir          # this plug's folder (module logs that are not per-run)
echo "$TS" > /tmp/.ndg_session_ts; echo "$HERE/recordings" > /tmp/.ndg_rec_dir   # recordings/can|screen/<ts>/

# >>> mod:can-rx
# ============================================================ 4. CAN DECODER (receive-only; never transmits, never touches link state)
# Same frames AppHomeScreen's QCANControllerListener reads. Listens on EVERY /sys/class/net/canN; decodes live values into
# /tmp/.ndg_can.json (dash pages) + /tmp/.ndg_fast.json, and - CAN_RECORD=1 - records every frame of every bus to
# $OUT/can_all.log from plug until unplug (rotates at 50 MB). Killed on unplug by the watchdog.
killp ndg_canrx   # replug: old instance
cp "$BIN/ndg_canrx" "$W/ndg_canrx" 2>/dev/null && chmod 0755 "$W/ndg_canrx"   # the stick is noexec: run it from tmpfs
rm -f /tmp/.ndg_canrec.pause
# can1 sources are permanent. Read by ndg_canrx + runner.
printf 'CLIM_SRC=can1\nSPD_SRC=can1\nDTE_SRC=can0\nODO_SRC=can0\nSOC_SRC=can0\nKW_SRC=can0\n' > /tmp/.ndg_src.conf
# CAN recording = a developer tool: only with DEBUG_TOOLS=1 AND CAN_RECORD=1; into recordings/can/<ts>/
CANREC=$(setv CAN_RECORD); case "$CANREC" in 0|1) ;; *) CANREC=0;; esac; dbg || CANREC=0; [ -f /tmp/.ndg_nousb ] && CANREC=0
CANRECF="$HERE/recordings/can/$TS/can_all.log"
if [ "$CANREC" = 1 ]; then mkdir -p "${CANRECF%/*}"; printf '%s\n' "$CANRECF" > /tmp/.ndg_canrec.tmp && mv -f /tmp/.ndg_canrec.tmp /tmp/.ndg_canrec
else rm -f /tmp/.ndg_canrec; fi
if [ -x "$W/ndg_canrx" ]; then
  "$W/ndg_canrx" /tmp/.ndg_can.json - 0 >>"$OUT/canrx.log" 2>&1 </dev/null &
  echo "CAN decoder (receive-only) pid=$! (all canN -> /tmp/.ndg_can.json); recording $([ "$CANREC" = 1 ] && echo "ON -> $CANRECF" || echo "off (needs Developer tools + CAN_RECORD=1)")" >>"$L"
  if [ "$CANREC" = 1 ]; then _fk=$(df -Pk "$HERE" 2>/dev/null | tail -n 1 | sed 's/  */ /g' | cut -d' ' -f4)
    # estimate from the parked capture: 1.20 MB in 90 s = 13.0 KB/s ~ 48 MB/h (98 % of it is can1)
    echo "  recording: expect ~48 MB/h; stick free ${_fk:-?} KB -> ~$(( ${_fk:-0} / 1024 / 48 )) h; ndg_canrx logs the measured rate to canrx.log every 10 min" >>"$L"; fi
  stamp "CAN decoder started"
else echo "CAN decoder: bin/ndg_canrx missing" >>"$L"; fi
# <<< mod:can-rx
# >>> mod:can-tx
# every plug: a new CAN TX log in this plug's folder - unless the wireless helper already started the follower
# (wireless.sh S2b, before ListenSPP): that one owns this plug's log, and clearing the marker would split it if it
# is ever restarted by a tap.
_fp=$(cat /tmp/.ndg_cantx.follow.pid 2>/dev/null)
case "$(tr '\0' ' ' < /proc/$_fp/cmdline 2>/dev/null)" in *CANService*nav-follow*) :;; *) rm -f /tmp/.ndg_cantx.logpath;; esac
# <<< mod:can-tx

# ============================================================ 5. ANDROID AUTO ARMING (deadline: before the phone connects)
# The phone reads services / density once per connection, so the AppProjection patches go in as early as possible.
# The wireless helper may already have armed them before ListenSPP (wireless.sh S2b, the only point guaranteed to
# beat the phone since the at-plug early AA start): /tmp/.ndg_aa_shims_early = "ok pid=<AppProjection> <module> rc=0".
# Same pid = still the same process, so launching again would only re-arm and log "a phone is ALREADY projecting".
_aa_early(){ sed -n "s/^ok pid=\([0-9]*\) .*/\1/p" /tmp/.ndg_aa_shims_early 2>/dev/null | head -n 1; }
_aa_early_ok(){ _e=$(_aa_early); [ -n "$_e" ] && [ "$_e" = "$(pidof AppProjection 2>/dev/null | head -n 1)" ] && grep -q "$1 rc=0" /tmp/.ndg_aa_shims_early 2>/dev/null; }
# >>> mod:ev-model
if [ "$(setv AA_EV_MODEL)" = 1 ]; then
  if [ "$EVOK" = 1 ]; then
    if _aa_early_ok ev-model; then
      echo "EV model: already armed before the phone connected by the wireless helper (S2b, AppProjection pid $(_aa_early)) - not launching again" >>"$L"; stamp "EV model already armed (S2b)"
    else
    ( EV_AA_WAIT=240 EV_AA_WATCH=900 sh "$CODE/modules/ev-model/arm.sh" ) >/dev/null 2>&1 </dev/null &
    echo "EV model: launched in background (waits <=240 s for AppProjection)" >>"$L"; stamp "EV model launched (background)"
    fi
  else echo "EV model: REFUSED - car is $([ "$INSTER" = 0 ] && echo "not an Inster (type $_ct)" || echo "of unknown type (start the car with the stick in)"); its range model is the Inster's" >>"$L"; fi
fi
# <<< mod:ev-model
# >>> mod:aa-cluster-tbt
# AA turn-by-turn -> cluster (AA_CLUSTER_TBT=1) and Maps -> preconditioning (AA_PRECOND=1/2): 86 injects the nav receiver
# into AppProjection BEFORE the phone connects and starts the follower (CANService nav-follow, idle = no TX).
# Unplug: the watchdog SIGTERMs CANService -> it clears the cluster and exits.
_pc=$(setv AA_PRECOND)
if [ "$(setv AA_CLUSTER_TBT)" = 1 ] || [ "$_pc" = 1 ] || [ "$_pc" = 2 ]; then
  if _aa_early_ok aa-cluster-tbt; then
    echo "AA_CLUSTER_TBT=$(setv AA_CLUSTER_TBT) AA_PRECOND=${_pc:-0}: already armed before the phone connected by the wireless helper (S2b, AppProjection pid $(_aa_early)) - not launching again" >>"$L"
  else
  ( AA_NAV_WAIT=240 sh "$CODE/modules/aa-cluster-tbt/arm.sh" ) >/dev/null 2>&1 </dev/null &
  echo "AA_CLUSTER_TBT=$(setv AA_CLUSTER_TBT) AA_PRECOND=${_pc:-0}: launched in background (nav receiver -> AppProjection, CANService follower)" >>"$L"
  fi
fi
# AA_NAVI_MUTE=1 (3D-High): navi_mute.so -> AppNavi, so the factory nav's no-route frames stop overwriting ours while AA
# guides (muting only while nav-follow keeps /tmp/.ndg_navi_mute fresh). The shim refuses any AppNavi but 260319's.
if [ "$(setv AA_NAVI_MUTE)" = 1 ] && [ "$(setv AA_CLUSTER_TBT)" = 1 ]; then
  ( NAVI_MUTE_WAIT=240 sh "$CODE/modules/aa-cluster-tbt/navi_mute.sh" ) >/dev/null 2>&1 </dev/null &
  echo "AA_NAVI_MUTE=1: launched in background (navi_mute.so -> AppNavi)" >>"$L"
fi
# <<< mod:aa-cluster-tbt
# >>> mod:android-auto
# Wireless AA hotspot password: per stick, random, kept on the stick (.ndg_aa_psk). The phone gets it over Bluetooth at
# every connection, so it never has to be typed. Exported, so every later start (hub taps via the runner) uses it.
if [ "${_AAW_EARLY:-0}" != 1 ]; then
_pf="$HERE/.ndg_aa_psk"; _psk=$(tr -cd 'A-Za-z0-9' 2>/dev/null < "$_pf" | head -c 32)
if [ ${#_psk} -lt 12 ]; then _psk=$(tr -dc 'A-Za-z0-9' < /dev/urandom 2>/dev/null | head -c 16); [ ${#_psk} -ge 12 ] && printf '%s\n' "$_psk" > "$_pf"; fi
[ ${#_psk} -ge 12 ] && export PJ_PSK="$_psk"
# session watcher (wired / wireless / none -> /tmp/.ndg_aa_session) for the Android Auto page and re-arming
[ -f "$CODE/modules/android-auto/_aa_session_watch.sh" ] && { ( sh "$CODE/modules/android-auto/_aa_session_watch.sh" "$HERE" ) </dev/null >/dev/null 2>&1 & }
fi   # not started early
# wireless Android Auto at plug (AA_WIRELESS_AUTO=1). 77 waits for AppProjection itself and keeps ONE instance.
AAEARLY=0; [ "$(setv AA_WIRELESS_AUTO)" = 1 ] && AAEARLY=1
if [ "$AAEARLY" = 1 ] && [ "$WIFI_HW" = 0 ]; then AAEARLY=0; echo "AA_WIRELESS_AUTO=1 ignored: this head unit has no Wi-Fi chip (pcb_version ${_pcb:-?})" >>"$L"; fi
# The early start can still die (it used to give up outright when AppProjection was restarting). Do not trust the flag:
# check that its process is alive, else start it here instead - a late AA is better than none.
_aa_early_alive(){ _p=$(cat /tmp/.ndg_aa76.pid 2>/dev/null); [ -n "$_p" ] && [ -d "/proc/$_p" ] \
  && tr '\0' ' ' <"/proc/$_p/cmdline" 2>/dev/null | grep -q 'android-auto/wireless'; }
if [ "$AAEARLY" = 1 ] && [ "${_AAW_EARLY:-0}" = 1 ] && _aa_early_alive; then
  echo "AA_WIRELESS_AUTO=1: already started early (pid $(cat /tmp/.ndg_aa76.pid 2>/dev/null), WIFI_HW=$WIFI_HW)" >>"$L"
elif [ "$AAEARLY" = 1 ]; then
  [ "${_AAW_EARLY:-0}" = 1 ] && echo "AA_WIRELESS_AUTO=1: the early start is gone - starting wireless Android Auto here instead" >>"$L"
  ( NDG_AA_PROBE=0 PJ_WAIT=86400 AA_WAIT_APP=180 sh "$CODE/modules/android-auto/wireless-start.sh" ) >/dev/null 2>&1 </dev/null &
  echo "AA_WIRELESS_AUTO=1: wireless Android Auto started at plug (waits for the projection app + the phone; Stop / Revert / reboot = stop)" >>"$L"
  stamp "wireless AA launched (background)"
else
  # the USB cable: the helper in AppProjection for a size / notice / auto-open choice (76 wired mode; no hotspot, no vbtd)
  _d=$(setv AA_DPI); if { [ -n "$_d" ] && [ "$_d" != 240 ]; } || [ "$(setv AA_NOTICE_SKIP)" = 1 ] || [ "$(setv AA_AUTO_OPEN)" = 1 ]; then
    ( NDG_AA_MODE=wired AA_WAIT_APP=180 sh "$CODE/modules/android-auto/wireless.sh" ) >/dev/null 2>&1 </dev/null &
    echo "Android Auto helper for the USB cable started at plug (AA_DPI=${_d:-240} AA_NOTICE_SKIP=$(setv AA_NOTICE_SKIP) AA_AUTO_OPEN=$(setv AA_AUTO_OPEN))" >>"$L"
    stamp "wired AA helper launched (background)"; fi
fi
# <<< mod:android-auto
# >>> mod:n-sound
# N Sound (virtual engine through the media audio): at plug ONLY with NSOUND_AUTO=1 (default 0). 87 waits up to 120 s for the
# audio stack (mediamanager + sound card) and follows the CAN decoder's fast feed; silent while there is no data. Unplug = stop.
if [ "$(setv NSOUND_AUTO)" = 1 ] && [ -f "$CODE/modules/n-sound/start.sh" ]; then
  ( NS_WAIT=120 sh "$CODE/modules/n-sound/start.sh" ) >/dev/null 2>&1 </dev/null &
  echo "NSOUND_AUTO=1: N Sound (virtual engine) started at plug; waits for the audio stack; Stop on its page / unplug = stop" >>"$L"
  stamp "N Sound launched (background)"
fi
# <<< mod:n-sound
fi   # SUBRUN != 1

# >>> mod:hub
# ============================================================ 6. TAP CHANNEL + RUNNER (hub actions)
# TAP CHANNEL (hub -> runner), NO writes by AppHomeScreen: each script gets a file in our OWN strictatime tmpfs; a tap =
# the page READS that file via async XHR (file://), which bumps its atime; the runner polls `stat -c %X`.
# Tap names: "<module>.<action>" = modules/<module>/<action>.sh (helpers _*.sh have none); the user's own
# scripts in payloads/*.sh get "u_<file>" from the runner itself.
if [ "$HUB" = 1 ]; then
  TAPDIR=/tmp/.ndg_tap; mkdir -p "$TAPDIR"
  if ! is_mnt "$TAPDIR"; then mount -t tmpfs -o strictatime,size=8m,nr_inodes=4096,mode=0755 ndgtap "$TAPDIR" 2>>"$L" && echo "$TAPDIR" >> "$MSTATE"; fi
  for f in "$TAPDIR"/*; do [ -f "$f" ] && case "$(basename "$f")" in *.sh) case "$(basename "$f")" in u_*) ;; *) rm -f "$f";; esac;; esac; done # pre- tap names
  for f in "$CODE"/modules/*/*.sh; do _a=$(basename "$f" .sh); case "$_a" in _*) continue;; esac
    _m=$(basename "$(dirname "$f")"); echo tap > "$TAPDIR/$_m.$_a"; done
  # settings choices: the page READS $TAPDIR/aa/<KEY>_<value>; the settings-apply tap saves the newest per key.
  # Keys + values = this build's defaults file ("# [0,1]" / "# [120-320/10]"). Seed so the newest atime = the current value.
  mkdir -p "$TAPDIR/aa"
  while read -r k ch; do case "$ch" in
      *-*/*) v=${ch%%-*}; r=${ch#*-}; hi=${r%/*}; st=${r#*/}; while [ "$v" -le "$hi" ]; do echo p > "$TAPDIR/aa/${k}_$v"; v=$((v+st)); done;;
      *) for v in $(echo "$ch" | tr ',' ' '); do echo p > "$TAPDIR/aa/${k}_$v"; done;; esac; done < /tmp/.ndg_choices
  sleep 1; while read -r k ch; do v=$(setv $k); [ -f "$TAPDIR/aa/${k}_$v" ] && cat "$TAPDIR/aa/${k}_$v" >/dev/null; done < /tmp/.ndg_choices
  echo "tap channel: $TAPDIR ($(grep " $TAPDIR " /proc/mounts | cut -d' ' -f4)) files=$(ls "$TAPDIR" | wc -l) choices=$(ls "$TAPDIR/aa" | wc -l)" >>"$L"
  : > /tmp/.ndg_ui.json
  JSON=/tmp/.ndg_ui.json PAYDIR="$CODE/payloads" MODDIR="$CODE/modules" TAPDIR="$TAPDIR" RUNLOGDIR="$OUT" sh "$CODE/ndg_runner.sh" >>"$OUT/runner.log" 2>&1 </dev/null &
  echo "runner pid=$! (log -> $OUT/runner.log)" >>"$L"; stamp "runner started"
fi
# <<< mod:hub
# STICK PULLED (the maintainer: the stick is no longer a kill switch; a reboot without it is the failsafe): everything keeps
# running from RAM. Only what needs the stick stops: (1) logging: the eavesdrop captures, CAN recording, the sync loop; every
# later log goes to /tmp/.ndg_nolog, a 4 MB tmpfs (a re-created mount dir can never fill RAM); /tmp/.ndg_nousb tells modules
# and the runner. (2) CAN transmit: dev/AGENTS.md requires every frame to be logged to the stick, so CANService gets its normal
# SIGTERM (it sends the vendor cancel / clears the cluster). A new plug runs payload.sh again (logging back on).
if [ "$SUBRUN" != 1 ]; then
  ( while grep -q " $STICK_MNT " /proc/mounts 2>/dev/null; do sleep 2; done
    touch /tmp/.ndg_nousb; mkdir -p /tmp/.ndg_nolog; is_mnt /tmp/.ndg_nolog || mount -t tmpfs -o size=4m,mode=0755 ndgnolog /tmp/.ndg_nolog
    mkdir -p "/tmp/.ndg_nolog/logs/$TS"; echo "/tmp/.ndg_nolog/logs/$TS" > /tmp/.ndg_session_dir; echo /tmp/.ndg_nolog/recordings > /tmp/.ndg_rec_dir
    kill "$SYNCPID" 2>/dev/null
    killp SetCANMicomRecv "micom.audio',eavesdrop" CANService
    [ -f /tmp/.ndg_canrec ] && : > /tmp/.ndg_canrec.pause
    echo "$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null) uptime $(cut -d' ' -f1 /proc/uptime): stick removed - logging stopped, CAN transmit stopped, everything else keeps running (reboot without the stick = factory)" > /tmp/.ndg_nolog/unplugged.txt
  ) >/dev/null 2>&1 </dev/null &
  echo "unplug watcher pid=$! (stick pulled => logging + CAN transmit stop; the rest keeps running from RAM)" >>"$L"
cat > "$OUT/INDEX.txt" <<NDGIDX
NDG plug session $TS  (${NDG_NAME:-NDG}, build $NDG_BUILD; one folder per plug in logs/; recordings in ../../recordings/)
  session.log               payload.sh main log (sections, car identity, "@ <uptime>" timeline stamps)
  INDEX.txt                 this file
# >>> mod:can-rx
  canrx.log                 CAN decoder (receive-only) messages: buses found, rate
  ../../recordings/can/$TS/can_all.log[.1 .2 ...]   CAN recording (Developer tools + CAN_RECORD=1): every CAN frame,
                            plug to unplug ("<t_ms> canN <ID> <dlc> <bytes>", '#' = comments). 50 MB per part. Replay: ndg_canrx --replay
# <<< mod:can-rx
  runner.log, <script>.log  hub buttons + their output
# >>> mod:startup-confirm
  startup/                  what the start-up notice waited for (copied ~100 s after start)
# <<< mod:startup-confirm
  <module>-<hhmmss>/        single runs of a module that has its own log (hub buttons)
  ../../recordings/screen/$TS/   screen video / snapshots (Developer tools › Screen)
car identity: type=${_ct:-?} optCanDB=${_cdb:-?} inster=$INSTER
NDGIDX
stamp "INDEX written"
fi

# >>> mod:can-explorer
# ============================================================ 7. HU CAN-TX EAVESDROP (listen-only)
if [ "$SUBRUN" != 1 ]; then
# HU CAN-TX CAPTURE (c, LISTEN-ONLY): every SetCANMicomRecv call ANY app makes = exactly the frames the head unit
# asks MICOM to put on CAN (AppNavi nav-to-cluster + preconditioning 0x227/0x558, AppSetup settings, ...). These frames are
# NOT mirrored onto can0/can1/can2 (none of the nav or preconditioning frames in 14 recordings), so this is the only way to see them.
# WHY IT ONLY EVER LOGGED NameAcquired (fixed night): the car runs dbus 1.8.20 (no BecomeMonitor, which came in
# 1.9.10) and its stock /etc/dbus-1/system.conf has NO eavesdrop="true" rule, so the bus silently drops every eavesdropped
# copy: (a) the monitor's own receive rules skip allow-rules without eavesdrop="true" (bus/policy.c:1097), (b) the SENDER's
# send rules are checked against the monitor too, and the root rule <allow send_destination="com.lge.car.micom"/> does not
# match a monitor that does not own that name -> default <deny send_type="method_call"/> (policy.c:990-1030). Even our own
# CANService calls (1269 frames on) never showed up. AppNavi does use the SYSTEM bus (QDBusConnection::systemBus,
# CNaviCanComm::SetCANMicomRecv file 0x2ba0f50), same as CANService.
# FIX (RAM-only, listen-only; verified in the VM on a test bus running the car's own system.conf + dbus 1.8.20): load ONE
# extra root-only policy: root may also deliver the members in NDG_DBM to an eavesdropper, and root may eavesdrop
# exactly those members. How: bind a /tmp copy of system.conf (+ that policy) over the RO file, ReloadConfig (as
# dbus.service's ExecReload; SIGHUP fallback), unmount at once. The loaded policy stays until reboot or the next reload; nothing persists,
# no other user/member is widened, nothing is ever sent by us. Skipped (and logged) if anything looks wrong.
# (precond): also SetCANFixedMicomRecv / SetBCANMicomRecv / SetCCANMicomRecv (AppSetup's charge/conditioning
# settings likely use them). Same rule shape per member: root-only send-to-eavesdropper + root-only eavesdrop.
NDG_DBM="SetCANMicomRecv SetCANTPMicomRecv SetCANFixedMicomRecv SetBCANMicomRecv SetCCANMicomRecv"
NDG_DBC=/etc/dbus-1/system.conf; NDG_DBT=/tmp/.ndg_dbus; NDG_DBPOL='<policy user="root">'
for m in $NDG_DBM; do NDG_DBPOL="$NDG_DBPOL<allow send_type=\"method_call\" send_interface=\"com.lge.car.micom.can\" send_member=\"$m\"/><allow receive_type=\"method_call\" receive_interface=\"com.lge.car.micom.can\" receive_member=\"$m\" eavesdrop=\"true\"/>"; done
# (N Sound "over any source" only audible once Android Auto music played): also listen to the head unit's AUDIO channel
# calls (com.lge.car.micom.audio: SetAudioMixingCHChange / SetAudioMainCHChange / ... and their Notify* replies), so a real nav
# prompt over the radio shows which calls open the speakers. Same root-only shape, the whole interface; still listen-only.
NDG_DBPOL="$NDG_DBPOL<allow send_type=\"method_call\" send_interface=\"com.lge.car.micom.audio\"/><allow receive_type=\"method_call\" receive_interface=\"com.lge.car.micom.audio\" eavesdrop=\"true\"/>"
NDG_DBPOL="$NDG_DBPOL</policy>"
NDG_DBP=""; for p in /proc/[0-9]*; do case "$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)" in *dbus-daemon*--system*) NDG_DBP=${p#/proc/}; break;; esac; done   # systemd: --nopidfile
if grep -q 'eavesdrop="true"' "$NDG_DBC" 2>/dev/null; then echo "hu_can_tx: system.conf already allows eavesdropping" >>"$L"
elif [ -z "$NDG_DBP" ]; then echo "hu_can_tx: system dbus-daemon pid not found - eavesdrop policy NOT loaded (capture will stay empty)" >>"$L"
else mkdir -p "$NDG_DBT" && sed "s#</busconfig>#<!-- NDG hu_can_tx (RAM-only, listen-only) -->$NDG_DBPOL</busconfig>#" "$NDG_DBC" > "$NDG_DBT/system.conf" 2>/dev/null
  if grep -q 'NDG hu_can_tx' "$NDG_DBT/system.conf" 2>/dev/null && [ "$(grep -c '' "$NDG_DBT/system.conf")" = "$(grep -c '' "$NDG_DBC")" ] && mount --bind "$NDG_DBT/system.conf" "$NDG_DBC" 2>>"$L"; then
    # reload exactly as dbus.service's ExecReload does (a bus call, no signal); SIGHUP only as a fallback
    NDG_DBR=SIGHUP; dbus-send --system --print-reply --reply-timeout=3000 --type=method_call --dest=org.freedesktop.DBus / org.freedesktop.DBus.ReloadConfig >/dev/null 2>>"$L" && NDG_DBR=ReloadConfig || kill -HUP "$NDG_DBP" 2>/dev/null
    sleep 1; umount "$NDG_DBC" 2>>"$L" || umount -l "$NDG_DBC" 2>>"$L"
    grep -q 'NDG hu_can_tx' "$NDG_DBC" && echo "hu_can_tx: WARNING system.conf still shadowed" >>"$L"
    echo "hu_can_tx: eavesdrop policy loaded into the system bus (pid $NDG_DBP, $NDG_DBR; bind removed again; RAM-only until reboot)" >>"$L"
  else echo "hu_can_tx: could not prepare/bind the policy copy - eavesdrop policy NOT loaded" >>"$L"; fi
  rm -rf "$NDG_DBT"
fi
for p in /proc/[0-9]*; do c=$(tr '\0' ' ' <"$p/cmdline" 2>/dev/null); case "$c" in *SetCANMicomRecv*|*"micom.audio',eavesdrop"*) kill "${p#/proc/}" 2>/dev/null;; esac; done
( dbus-monitor --system "type='method_call',interface='com.lge.car.micom.audio',eavesdrop='true'" "type='signal',interface='com.lge.car.micom.audio'" 2>&1 |
  while IFS= read -r l; do read -r _up _r < /proc/uptime; printf '%s %s\n' "$_up" "$l"; done >> "$OUT/hu_audio.log" ) </dev/null &
set --; for m in $NDG_DBM; do set -- "$@" "type='method_call',interface='com.lge.car.micom.can',member='$m',eavesdrop='true'"; done
# + the last 0x115 / 0x123 / 0x1E7 (3D-High: 0x4CC / 0x640 / 0x4E8, + route state 0x0C7) payload ANY app asked MICOM to send -> /tmp/.ndg_hu_<id> (8 hex bytes, RAM).
#   AppNavi keeps sending its own no-route 0x115 (type 08, compass) and 0x1E7 while Android Auto guides, which overwrites
# our arrow until our next frame (on-car: up to 25 s blank). CANService nav-follow reads these files and re-sends its
#   current frame when another app's differs. Listen-only like the rest of this capture.
#   The uptime stamp comes from the `read` builtin: `cut` was a fork per line (60-100 ms each on the car, three lines
#   per frame), which delayed every captured frame by ~300 ms. The follower re-asserts ours within ~50 ms of these files.
( dbus-monitor --system "$@" 2>&1 |
  while IFS= read -r l; do read -r _up _r < /proc/uptime; printf '%s %s\n' "$_up" "$l" >> "$OUT/hu_can_tx.log"
    case "$l" in *member=SetCANMicomRecv*|*member=SetCANTPMicomRecv*) _nx=1; continue;; "method "*|"signal "*|"error "*) _nx=0; continue;; esac
    [ "${_nx:-0}" = 1 ] || continue
    set -- $l
    case "$1 $2 $3" in "01 15 08"|"01 23 08"|"01 e7 08"|"04 cc 08"|"06 40 08"|"04 e8 08"|"00 c7 08") _nx=0
      printf '%s %s %s %s %s %s %s %s\n' "$4" "$5" "$6" "$7" "$8" "$9" "${10}" "${11}" > "/tmp/.ndg_hu_$2.tmp" && mv -f "/tmp/.ndg_hu_$2.tmp" "/tmp/.ndg_hu_$2";;
    "06 80 51") _nx=0   # 3D-High lane picture (TP 0x680): its first 8 bytes, for nav-follow's lane re-assert (AA_TBT_LANES)
      printf '%s %s %s %s %s %s %s %s\n' "$4" "$5" "$6" "$7" "$8" "$9" "${10}" "${11}" > "/tmp/.ndg_hu_80.tmp" && mv -f "/tmp/.ndg_hu_80.tmp" "/tmp/.ndg_hu_80";;
    [0-9a-f][0-9a-f]\ [0-9a-f][0-9a-f]\ [0-9a-f][0-9a-f]) _nx=0;;
    esac
  done ) </dev/null &
( : > "$OUT/hu_can_tx.senders"
  while grep -q " $STICK_MNT " /proc/mounts 2>/dev/null; do
    for u in $(grep -o 'sender=:[0-9.]*' "$OUT/hu_can_tx.log" 2>/dev/null | sort -u | cut -d= -f2); do
      grep -q "^$u " "$OUT/hu_can_tx.senders" 2>/dev/null && continue
      pid=$(dbus-send --system --print-reply --reply-timeout=2000 --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.GetConnectionUnixProcessID string:"$u" 2>/dev/null | sed -n 's/.*uint32 //p')
      [ -n "$pid" ] && echo "$u pid=$pid exe=$(readlink /proc/$pid/exe 2>/dev/null) cmd=$(tr '\0' ' ' </proc/$pid/cmdline 2>/dev/null | cut -c1-80)" >> "$OUT/hu_can_tx.senders"
    done; sleep 30; done ) </dev/null >/dev/null 2>&1 &
echo "HU CAN-TX capture (listen-only eavesdrop on $NDG_DBM) -> $OUT/hu_can_tx.log (+ .senders); audio channel calls -> $OUT/hu_audio.log" >>"$L"; stamp "HU CAN-TX eavesdrop started"
fi
# <<< mod:can-explorer

# >>> mod:ssh

# PRIVATE CONFIG: the maintainer's home Wi-Fi networks, LAN addresses and SSH key live ONLY in <stick>/ndg-private.conf
# (template: tooling/private/ndg-private.conf; never copied by any build). KEY=value lines, read with sed, NEVER sourced.
PRIV="$HERE/ndg-private.conf"
pv(){ sed -n "s/^$1=//p" "$PRIV" 2>/dev/null | head -n 1 | tr -d '"\\\r'; }
SSID0=$(pv WIFI0_SSID); PSK0=$(pv WIFI0_PSK); IP0=$(pv WIFI0_IP); GW0=$(pv WIFI0_GW)        # preferred AP, fixed address
SSID=$(pv WIFI1_SSID);  PSK=$(pv WIFI1_PSK);  IP1=$(pv WIFI1_IP); GW=$(pv WIFI1_GW)          # home AP direct, fixed address
SSID2=$(pv WIFI2_SSID); PSK2=$(pv WIFI2_PSK)                                                 # phone hotspot (DHCP / probe)
IP="${IP1%/*}"; CIDR="${IP1#*/}"; [ "$CIDR" = "$IP1" ] && CIDR=24
HOME_PEERS=$(pv HOME_PEERS)                                    # egress + ping allowed to these when on the home subnet
STATIC_IP=$(pv STATIC_IP); STATIC_GW=$(pv STATIC_GW)           # unknown SSID -> this address
PUBKEY=$(pv SSH_PUBKEY)
EGRESS=$(pv EGRESS); [ "$EGRESS" = OPEN ] || EGRESS=LOCKED     # LOCKED = egress only to allowed peers ; OPEN = full internet
FREQ24="freq_list=2412 2417 2422 2427 2432 2437 2442 2447 2452 2457 2462"   # force 2.4GHz (bcmdhd sticks SCANNING on 5GHz)
UIDFILE_GUESS="/rw_data/app_data/common/ccu_uid.dat"   # getUIDFromFile() target; the kill-switch un-shadows it if bound
mkdir -p "$W/home/.ssh"
for b in dropbear dropbearkey; do cp "$BIN/$b" "$W/$b" 2>/dev/null && chmod 0755 "$W/$b"; done
# >>> mod:pcap
cp "$BIN/tcpdump" "$W/tcpdump" 2>/dev/null && chmod 0755 "$W/tcpdump"
# <<< mod:pcap
echo "private config: $([ -f "$PRIV" ] && echo "present ($(grep -c '^[A-Z]' "$PRIV") keys)" || echo "ABSENT -> home Wi-Fi/SSH skipped") ; dropbear=$([ -x "$W/dropbear" ] && echo ok || echo MISSING)" >>"$L"
# <<< mod:ssh

# ---- single instance for the REST (the slow sections below). A stick replug starts a 2nd payload.sh while the 1st is
# still running; the hub above is re-entrant, but two concurrent slow passes just fight. Wait, then go.
PIDF=/tmp/.ndg_payload.pid; OLD=$(cat "$PIDF" 2>/dev/null)
if [ -n "$OLD" ] && [ "$OLD" != $$ ] && [ -d "/proc/$OLD" ] && tr '\0' ' ' <"/proc/$OLD/cmdline" 2>/dev/null | grep -q payload.sh; then
  echo "another payload.sh (pid=$OLD) still running - waiting up to 150s" >>"$L"
  i=0; while [ -d "/proc/$OLD" ] && [ $i -lt 150 ]; do sleep 1; i=$((i+1)); done
  [ -d "/proc/$OLD" ] && { echo "still running after 150s - skipping the slow sections in this run (hub is up)" >>"$L"; exit 0; }
fi
echo $$ > "$PIDF"

# >>> mod:recon
# ============================================================ 1. FAST RECON
sec "PROVISIONING (can the car even flush to Hyundai?)"
for f in /app/data/TmsVcrmApp/sysLogStatus.dat /app/data/TmsVcrmApp/errLogStatus.dat \
         /rw_data/app_data/provisionFlag.txt /rw_data/app_data/provisionInformation.dat \
         /rw_data/app_data/provisionInformation.dat.bak /rw_data/app_data/provisionTable.dat \
         /rw_data/app_data/provActivationCode.dat; do
  [ -e "$f" ] && { echo "--- $f ($(wc -c <"$f" 2>/dev/null)B) ---" >>"$L"; od -An -c "$f" 2>/dev/null | head -6 >>"$L"; cp -a "$f" "$OUT/" 2>/dev/null; }
done
ls -la /app/data/TmsVcrmApp/ >>"$L" 2>&1
[ -e /rw_data/app_data/provision.db ] && cp -a /rw_data/app_data/provision.db "$OUT/" 2>/dev/null

# <<< mod:recon

# >>> mod:ssh
sec "SMACK + IPTABLES state (vendor rules saved; we will NOT flush)"
echo "onlycap=[$(cat /sys/fs/smackfs/onlycap 2>/dev/null)] attr=[$(cat /proc/self/attr/current 2>/dev/null)]" >>"$L"
iptables-save > "$OUT/iptables.before" 2>>"$L" && echo "vendor iptables saved ($(wc -l <"$OUT/iptables.before") lines)" >>"$L"

# ============================================================ 2. WIFI (driver + free the vendor supplicant)
# : with AA_WIRELESS_AUTO=1 the AA hotspot owns wlan0 for this plug. Start it NOW (was: at the very end, ~3 min
# after plug) and skip the home-Wi-Fi/SSH section entirely (it pkills wpa_supplicant and re-assigns wlan0 = would kill the
# AP). 76 keeps one instance only; the menu and 76 have their own unplug teardown.
# : SSH never starts by default: it needs DEBUG_TOOLS=1 AND SSH_AUTO=1 (NDG Settings / Wi-Fi page) + ndg-private.conf.
if [ "$AAEARLY" = 1 ] || [ "$SUBRUN" = 1 ] || [ "$WIFI_HW" = 0 ] || [ -z "$SSID0$SSID$SSID2" ] || ! dbg || [ "$(setv SSH_AUTO)" != 1 ]; then
  sec "WIFI: home Wi-Fi + SSH SKIPPED this run ($( [ "$SUBRUN" = 1 ] && echo "recon-only run" || { [ "$WIFI_HW" = 0 ] && echo "no Wi-Fi chip on this head unit (pcb_version ${_pcb:-?})"; } || { [ "$AAEARLY" = 1 ] && echo "AA_WIRELESS_AUTO=1: the Android Auto hotspot owns wlan0"; } || { ! dbg && echo "developer tools off"; } || { [ "$(setv SSH_AUTO)" != 1 ] && echo "SSH_AUTO=0 (off by default)"; } || echo "no networks in ndg-private.conf"))"
else
sec "WIFI radio + modules + interface"
grep -qi cfg80211 /proc/modules 2>/dev/null || run 10 modprobe cfg80211
grep -qi bcmdhd   /proc/modules 2>/dev/null || run 15 modprobe bcmdhd    # the actual Broadcom chip driver
run 8 systemctl mask --runtime supplicantmanager.path supplicantmanager.service
pkill wpa_supplicant 2>/dev/null; sleep 1
for r in /sys/class/rfkill/rfkill*; do [ -e "$r/type" ] && grep -qi wlan "$r/type" 2>/dev/null && echo 0 > "$r/soft" 2>/dev/null; done
WIFI=""; i=0
while [ $i -lt 15 ]; do
  for n in /sys/class/net/*; do d=$(basename "$n"); { [ -e "$n/wireless" ] || [ -e "$n/phy80211" ]; } && { WIFI="$d"; break; }; done
  [ -n "$WIFI" ] && break; sleep 1; i=$((i+1))
done
echo "wifi interface = ${WIFI:-NONE} (after bcmdhd; waited ${i}s)" >>"$L"

if [ -n "$WIFI" ]; then
  # ---- custom-chain firewall: clean, non-persistent, removed wholesale on teardown ----
  iptables -N NETDIAG_OUT 2>/dev/null; iptables -F NETDIAG_OUT
  iptables -N NETDIAG_IN  2>/dev/null; iptables -F NETDIAG_IN
  iptables -I OUTPUT 1 -o "$WIFI" -j NETDIAG_OUT
  iptables -I INPUT  1 -i "$WIFI" -j NETDIAG_IN
  # lockdown active DURING association (DHCP + established BOTH ways so connman can actually lease; nothing else phones home)
  iptables -A NETDIAG_OUT -m state --state ESTABLISHED,RELATED -j ACCEPT
  iptables -A NETDIAG_OUT -p udp --dport 67:68 -j ACCEPT              # DHCP request out
# >>> mod:pcap
  # NFLOG only -> goes to OUR tcpdump/pcap on the USB; deliberately NO -j LOG (that writes to the
  # kernel ring buffer / dmesg, which could land in the car's diagnostic log tier). Nothing to car logs.
  iptables -A NETDIAG_OUT -j NFLOG --nflog-group 5 --nflog-prefix WLANDIAG
# <<< mod:pcap
  [ "$EGRESS" = "LOCKED" ] && iptables -A NETDIAG_OUT -j DROP
  # INBOUND: the vendor default INPUT policy is DROP, so the DHCP reply + established return
  # traffic get eaten unless we accept them here (this is why the last run got carrier but NO IPv4).
  iptables -A NETDIAG_IN -p udp --sport 67 --dport 68 -j ACCEPT      # DHCP offer/ack in
  iptables -A NETDIAG_IN -m state --state ESTABLISHED,RELATED -j ACCEPT
  iptables -A NETDIAG_IN -p tcp --dport 22 -j ACCEPT                 # SSH in from ANY source on WLAN (no IP filter) - dropbear is pubkey-only anyway
  iptables -A NETDIAG_IN -p icmp --icmp-type echo-request -j ACCEPT  # respond to pings from ANY source (discovery)
  echo "firewall chains armed on $WIFI (SSH :22 + ping open to all; egress LOCKED)" >>"$L"

  TCPDUMP_PID=""; TCPDUMP2_PID=""
# >>> mod:pcap
  sec "TCPDUMP -> USB (allowed flows + BLOCKED phone-home attempts)"
  # NOT the wireless-AA session: on-car its video (tcp 5288) made this pcap 945 MB in 48 min. Also skip the
  # AA hotspot subnet and cap each packet at 256 B (headers are what the phone-home check needs).
  if [ -x "$W/tcpdump" ]; then
  "$W/tcpdump" -i "$WIFI" -n -U -s 256 -w "$OUT/wlan_capture.pcap" "not port 22 and not port 5288 and not net 10.10.0.0/24" >>"$L" 2>&1 &
  TCPDUMP_PID=$!
  "$W/tcpdump" -i nflog:5 -n -U -s 0 -w "$OUT/blocked_attempts.pcap" >>"$L" 2>&1 &
  TCPDUMP2_PID=$!
  echo "tcpdump pids: wlan=$TCPDUMP_PID nflog=$TCPDUMP2_PID" >>"$L"
  fi
# <<< mod:pcap

  run 5 ip link set "$WIFI" up
  pkill wpa_supplicant 2>/dev/null; sleep 1
  { printf 'ctrl_interface=%s/wpa_ctrl\nupdate_config=0\n' "$W"
    [ -n "$SSID0" ] && printf 'network={\n\tssid="%s"\n\tpsk="%s"\n\tpriority=20\n\t%s\n}\n' "$SSID0" "$PSK0" "$FREQ24"
    [ -n "$SSID" ]  && printf 'network={\n\tssid="%s"\n\tpsk="%s"\n\tpriority=10\n\t%s\n}\n' "$SSID"  "$PSK"  "$FREQ24"
    [ -n "$SSID2" ] && printf 'network={\n\tssid="%s"\n\tpsk="%s"\n\tpriority=1\n\t%s\n}\n'  "$SSID2" "$PSK2" "$FREQ24"
  } > "$W/wpa.conf"; chmod 600 "$W/wpa.conf"
  run 10 wpa_supplicant -B -i "$WIFI" -c "$W/wpa.conf"

  sec "WLAN scan (weak-vs-absent for '$SSID') — iw-based, independent of wpa_supplicant ctrl socket"
  # NOTE: last run's wpa_cli could NOT reach the ctrl socket (wlan0 ctrl='N/A'), so its empty scan
  # was OUR TOOL failing, not proof the AP is absent. iw reads the radio directly via nl80211.
  HAVE_IW=no; command -v iw >/dev/null 2>&1 && HAVE_IW=yes
  WCTL="$W/wpa_ctrl"
  echo "-- visible APs (signal dBm: >-67 strong, -70..-80 usable, <-80 too weak) --" >>"$L"
  if [ "$HAVE_IW" = yes ]; then
    T 12 iw dev "$WIFI" scan 2>/dev/null | awk '
      /^BSS /{b=$2}
      /[ \t]signal:/{s=$2}
      /[ \t]SSID:/{sub(/^[ \t]*SSID: /,""); printf "   %-8s dBm  %-20s  %s\n", s, b, "\""$0"\""}' >>"$L" || true
    echo "-- '$SSID' seen? --" >>"$L"
    T 12 iw dev "$WIFI" scan 2>/dev/null | grep -F "SSID: $SSID" >>"$L" || echo "   '$SSID' NOT in iw scan from where the car is parked" >>"$L"
  else
    echo "   (iw absent; falling back to wpa_cli -p $WCTL)" >>"$L"
    sleep 6; T 6 wpa_cli -p "$WCTL" -i "$WIFI" scan >/dev/null 2>&1; sleep 6
    T 6 wpa_cli -p "$WCTL" -i "$WIFI" scan_results 2>/dev/null >>"$L"
    T 6 wpa_cli -p "$WCTL" -i "$WIFI" scan_results 2>/dev/null | grep -F "$SSID" >>"$L" || echo "   '$SSID' NOT in wpa_cli scan" >>"$L"
  fi

  sec "WLAN associate — wait for carrier, then ACTIVELY DHCP (udhcpc); connman won't lease an assoc it didn't make"
  PEERS=""; CARIP=""; CGW=""; MASK=24; CUR=""; DHCPIP=""
  # 1) wait for the radio to actually associate (iw link is socket-independent)
  i=0
  while [ $i -lt 45 ]; do
    if [ "$HAVE_IW" = yes ]; then T 4 iw dev "$WIFI" link 2>/dev/null | grep -q "Connected to" && break
    else T 3 wpa_cli -p "$WCTL" -i "$WIFI" status 2>/dev/null | grep -q "wpa_state=COMPLETED" && break; fi
    sleep 1; i=$((i+1))
  done
  if [ "$HAVE_IW" = yes ]; then CUR=$(T 4 iw dev "$WIFI" link 2>/dev/null | sed -n 's/^[ \t]*SSID: //p' | head -1)
  else CUR=$(T 3 wpa_cli -p "$WCTL" -i "$WIFI" status 2>/dev/null | sed -n 's/^ssid=//p' | head -1); fi
  echo "after ${i}s: associated SSID=[$CUR]" >>"$L"; [ "$HAVE_IW" = yes ] && T 4 iw dev "$WIFI" link >>"$L" 2>&1
  # FAST PATH: static IP PER-NETWORK (busybox has no udhcpc). Pick by which SSID we actually joined (addresses from
  # ndg-private.conf: WIFI0_IP/GW for the preferred AP, WIFI1_IP/GW for home direct, STATIC_IP/GW for anything else).
  SIP=""; SGW=""
  case "$CUR" in
    "$SSID0") SIP="$IP0";            SGW="$GW0";          MODE=esp ;;      # preferred AP (repeater)
    "$SSID")  SIP="$IP/$CIDR";       SGW="$GW";           MODE=home ;;     # home direct
    "$SSID2") SIP="";                SGW="";              MODE=hotspot ;;  # phone hotspot -> DHCP/probe below
    *)        SIP="$STATIC_IP";      SGW="$STATIC_GW";    MODE=static ;;   # unknown -> configured default
  esac
  if [ -n "$CUR" ] && [ -n "$SIP" ] && [ -n "$SGW" ]; then
    ip addr flush dev "$WIFI" 2>/dev/null; run 5 ip addr add "$SIP" dev "$WIFI"; run 5 ip route add default via "$SGW" dev "$WIFI"
    CARIP="${SIP%/*}"; MASK="${SIP#*/}"; CGW="$SGW"
    PEERS="$(echo "$CARIP" | cut -d. -f1-3).0/$MASK"
    echo "static ip=$SIP gw=$SGW mode=$MODE peers=$PEERS" >>"$L"
  fi
  # 2) else actively request a DHCP lease ourselves (works for ANY subnet the AP hands out - no guessing)
  if [ -n "$CUR" ] && [ -z "$CARIP" ]; then
    cat > "$W/udhcpc.script" <<'EOS'
#!/bin/sh
case "$1" in
  bound|renew)
    ip addr flush dev "$interface" 2>/dev/null
    p=24; [ -n "$subnet" ] && { p=0; for o in $(echo "$subnet" | tr . ' '); do case $o in 255)p=$((p+8));;254)p=$((p+7));;252)p=$((p+6));;248)p=$((p+5));;240)p=$((p+4));;224)p=$((p+3));;192)p=$((p+2));;128)p=$((p+1));;esac; done; }
    ip addr add "$ip/$p" dev "$interface" 2>/dev/null || ifconfig "$interface" "$ip" netmask "${subnet:-255.255.255.0}" 2>/dev/null
    [ -n "$router" ] && ip route add default via "$router" dev "$interface" 2>/dev/null
    ;;
esac
EOS
    chmod +x "$W/udhcpc.script"
    DHC=""; command -v udhcpc >/dev/null 2>&1 && DHC="udhcpc"
    [ -z "$DHC" ] && command -v busybox >/dev/null 2>&1 && DHC="busybox udhcpc"
    if [ -n "$DHC" ]; then
      echo "DHCP client: $DHC" >>"$L"
      T 30 $DHC -i "$WIFI" -s "$W/udhcpc.script" -t 8 -T 2 -A 2 -n -q -f >>"$L" 2>&1
    else echo "no udhcpc/busybox DHCP client present -> static fallback" >>"$L"; fi
  fi
  DHCPIP=$(ip -4 addr show "$WIFI" 2>/dev/null | sed -n 's#.*inet \([0-9.]*/[0-9]*\).*#\1#p' | head -1)
  echo "post-DHCP ip=[${DHCPIP:-none}]" >>"$L"

  # ---- choose IP: forced static already set? skip. else prefer DHCP lease; else static fallback by SSID ----
  if [ -n "$CARIP" ]; then echo "ip already set: $CARIP ($MODE)" >>"$L"
  elif [ -n "$DHCPIP" ]; then
    CARIP="${DHCPIP%/*}"; MASK="${DHCPIP#*/}"; CGW=$(ip route 2>/dev/null | grep "^default" | grep "$WIFI" | sed -n 's/.* via \([0-9.]*\).*/\1/p' | head -1)   # not awk -v (crashes on the car)
    SUB=$(echo "$CARIP" | cut -d. -f1-3)
    if [ -n "$IP" ] && [ "$SUB" = "$(echo "$IP" | cut -d. -f1-3)" ]; then MODE=home; PEERS="$HOME_PEERS"
    else MODE="dhcp:$SUB.x"; PEERS="$SUB.0/$MASK"; fi
    echo "using DHCP lease ip=$CARIP/$MASK gw=${CGW:-?} mode=$MODE peers=$PEERS" >>"$L"
  elif [ "$CUR" = "$SSID" ]; then
    MODE=home; CARIP="$IP"; MASK="$CIDR"; CGW="$GW"; PEERS="$HOME_PEERS"
    ip addr flush dev "$WIFI" 2>/dev/null; run 5 ip addr add "$CARIP/$MASK" dev "$WIFI"; run 5 ip route add default via "$CGW" dev "$WIFI"
    echo "no DHCP; static home ip=$CARIP" >>"$L"
  elif [ "$CUR" = "$SSID2" ]; then
    MODE=hotspot
    for cand in "192.168.2.251 24 192.168.2.1" "10.240.8.251 24 10.240.8.1" "192.168.43.251 24 192.168.43.1" "172.20.10.12 28 172.20.10.1"; do
      set -- $cand; ip addr flush dev "$WIFI" 2>/dev/null; ip addr add "$1/$2" dev "$WIFI" 2>/dev/null
      if T 4 ping -c1 -W2 "$3" >/dev/null 2>&1; then CARIP="$1"; MASK="$2"; CGW="$3"; break; fi
    done
    [ -z "$CARIP" ] && ip addr flush dev "$WIFI" 2>/dev/null   # don't leave a stale guessed IP on the iface
    [ -n "$CGW" ] && run 5 ip route add default via "$CGW" dev "$WIFI"
    PEERS="$(echo "${CARIP:-10.240.8.251}" | cut -d. -f1-3).0/$MASK"
    echo "no DHCP; hotspot static ip=${CARIP:-none}" >>"$L"
  else
    echo "NO IPv4 and SSID unknown after ${i}s — see scan above for whether '$SSID' is even visible. carrier flags:" >>"$L"
    ip link show "$WIFI" | sed -n 's/.*<\(.*\)>.*/   \1/p' >>"$L"
  fi
  echo "MODE=${MODE:-none} CARIP=${CARIP:-none} gw=${CGW:-none} peers=$PEERS" >>"$L"; T 3 ip addr show "$WIFI" >>"$L" 2>&1

  # ---- dropbear comes up whenever we have ANY IP; peer rules just add egress+icmp (SSH :22 is already open to all) ----
  if [ -n "$CARIP" ] && [ -n "$PUBKEY" ]; then
    for p in $PEERS; do
      iptables -I NETDIAG_OUT 1 -d "$p" -j ACCEPT    # let the car reach peers (SSH replies already go via ESTABLISHED)
      iptables -I NETDIAG_IN  1 -p icmp -s "$p" -j ACCEPT
    done
    echo "firewall: inbound :22 open to ALL on $WIFI; egress=$EGRESS; peers(egress+icmp)=${PEERS:-none}" >>"$L"

    sec "SSH (dropbear v2026.94, PATCHED to skip the authorized_keys perm check -> -D on our own /tmp key dir just works)"
    # Our dropbear build neuters checkpubkeyperms(), so -D accepts our key regardless of the key dir's
    # parent perms (the car has NO clean-parent tmpfs). We write the key only to our own tmpfs; no change
    # to the car's fs, passwd, or home. KEYDIR/MNT/HOMEBOUND/PWEDIT left empty (teardown no-ops on them).
    KEYDIR=""; MNT=""; HOMEBOUND=""; PWEDIT=""
    echo "$PUBKEY" > "$W/home/.ssh/authorized_keys"; chmod 700 "$W/home" "$W/home/.ssh"; chmod 600 "$W/home/.ssh/authorized_keys"; chown -R 0:0 "$W/home" 2>/dev/null
    run 10 "$W/dropbearkey" -t ed25519 -f "$W/hostkey"
    # --- SSH RECON: log what is actually serving :22 + why root auth might fail ---
    echo "-- SSH recon: existing dropbear/sshd procs, :22 listeners, root shell --" >>"$L"
    for dp in $(pidof dropbear sshd 2>/dev/null); do echo "  proc pid=$dp exe=$(readlink /proc/$dp/exe 2>/dev/null) cmd=$(tr '\0' ' ' </proc/$dp/cmdline 2>/dev/null)" >>"$L"; done
    { command -v ss >/dev/null 2>&1 && ss -lntp 2>/dev/null | grep ':22 '; } >>"$L" 2>&1
    # SSH-TRANSPORT recon: a wireless-AA run seizes wlan0, yet SSH survived on-car => the live
    # SSH session is NOT on wlan0 (out-of-band: USB-gadget NCM/serial, wired, or the ESP path). Log the
    # ESTABLISHED :22 peer + the interfaces so we can SEE which link carries it (and stop guessing).
    echo "  ESTABLISHED :22 (your live SSH session's transport):" >>"$L"
    { command -v ss >/dev/null 2>&1 && ss -tnp 2>/dev/null | grep ':22 ' | grep -iE 'estab' || netstat -tnp 2>/dev/null | grep ':22 ' | grep -iE 'estab'; } >>"$L" 2>&1
    echo "  interfaces w/ IPv4 (which one holds the :22 peer's subnet = your SSH link):" >>"$L"; ip -4 -br addr 2>/dev/null >>"$L"
    PW=$(readlink -f /etc/passwd 2>/dev/null); [ -z "$PW" ] && PW=/etc/passwd
    RSHELL=$(grep '^root:' "$PW" 2>/dev/null | cut -d: -f7)
    echo "  /etc/passwd->$PW ; root shell=$RSHELL ; /etc/shells=$([ -f /etc/shells ] && echo "present{$(tr '\n' ',' </etc/shells 2>/dev/null)}" || echo ABSENT)" >>"$L"
    # --- FIX 'User root has invalid shell, rejected'. When /etc/shells EXISTS, dropbear accepts ONLY shells
    #     LISTED IN IT (so our earlier /bin/sh still failed — /bin/sh wasn't listed). So set root's shell to a
    #     shell that IS in /etc/shells. /etc/passwd->/tmp/passwd (tmpfs) => RAM-only, reverts on reboot. ---
    VALIDSH=$(grep -m1 -E '^/[^#]*sh$' /etc/shells 2>/dev/null); [ -z "$VALIDSH" ] && VALIDSH=$(grep -m1 -E '^/' /etc/shells 2>/dev/null); [ -z "$VALIDSH" ] && VALIDSH=/bin/sh
    if [ "$RSHELL" != "$VALIDSH" ] && grep -q '^root:' "$PW" 2>/dev/null && [ -w "$PW" ]; then
      cp "$PW" /tmp/.ndg_passwd.bak 2>/dev/null
      sed -i "s#^\(root\(:[^:]*\)\{5\}:\)[^:]*#\1$VALIDSH#" "$PW"
      echo "  FIXED root shell: $RSHELL -> $(grep '^root:' "$PW"|cut -d: -f7) (a shell from /etc/shells; dropbear accepts; RAM-only)" >>"$L"
    elif [ ! -w "$PW" ]; then echo "  WARN: $PW not writable; cannot fix shell" >>"$L"; fi
    # belt+braces: if we fell back to /bin/sh and it's not listed, add it to /etc/shells (writable or tmpfs-bind)
    if [ "$VALIDSH" = /bin/sh ] && [ -f /etc/shells ] && ! grep -qx /bin/sh /etc/shells 2>/dev/null; then
      if [ -w /etc/shells ]; then echo /bin/sh >> /etc/shells; echo "  added /bin/sh to /etc/shells (writable)" >>"$L"
      else cp /etc/shells /tmp/.ndg_shells 2>/dev/null; echo /bin/sh >> /tmp/.ndg_shells; mount --bind /tmp/.ndg_shells /etc/shells 2>/dev/null && echo "  bind-mounted /etc/shells (+/bin/sh) tmpfs" >>"$L"; fi
    fi
    # CRITICAL: kill any STALE dropbear already holding :22 (e.g. a previous plug that used -t two-factor).
    # Otherwise our new single-auth dropbear can't bind, the client hits the old 2FA listener, and auth
    # ends in SSH_AUTH_PARTIAL / "extra auth required" / a root-password prompt. We pass NO -t here.
    for dp in $(pidof dropbear 2>/dev/null); do kill "$dp" 2>/dev/null; done
    command -v fuser >/dev/null 2>&1 && fuser -k 22/tcp >/dev/null 2>&1
    sleep 1
    "$W/dropbear" -D "$W/home/.ssh" -r "$W/hostkey" -p 0.0.0.0:22 -E -P "$W/ssh.pid" >>"$L" 2>&1 &
    sleep 1
    DBPIDS=$(pidof dropbear 2>/dev/null)
    if grep -qiE 'address already in use|error binding|Early exit' "$L" 2>/dev/null; then echo "WARN: dropbear bind FAILED (stale listener on :22?) — pids=$DBPIDS" >>"$L"; fi
    echo "dropbear up on $CARIP:22 ($MODE) pid(s)=$DBPIDS; key via -D; NO -t (single-factor pubkey)" >>"$L"
  fi

  # ---- STICK PULLED (no longer a kill switch): only the captures that write to the stick stop. SSH / Wi-Fi keep
  # running; "Revert features" or a reboot without the stick end them. The old teardown below is kept for reference, unused.
  ( while grep -q " $STICK_MNT " /proc/mounts 2>/dev/null; do sleep 2; done
    kill $TCPDUMP_PID $TCPDUMP2_PID 2>/dev/null
    for p in /proc/[0-9]*; do c=$(tr '\0' ' ' <"$p/cmdline" 2>/dev/null); case "$c" in *"$W/tcp"dump*) kill "${p#/proc/}" 2>/dev/null;; esac; done
    exit 0
    sync 2>/dev/null; kill $TCPDUMP_PID $TCPDUMP2_PID "$SYNCPID" 2>/dev/null
    [ -f "$W/ssh.pid" ] && kill "$(cat "$W/ssh.pid" 2>/dev/null)" 2>/dev/null
    for p in /proc/[0-9]*; do c=$(tr '\0' ' ' <"$p/cmdline" 2>/dev/null); case "$c" in *"$W/dropbear"*|*"$W/tcp"dump*|*wpa_supplicant*) kill "${p#/proc/}" 2>/dev/null;; esac; done
    [ -n "$CARIP" ] && { ip addr del "$CARIP/$MASK" dev "$WIFI" 2>/dev/null; }
    wpa_cli -i "$WIFI" terminate 2>/dev/null
    iptables -D OUTPUT -o "$WIFI" -j NETDIAG_OUT 2>/dev/null; iptables -D INPUT -i "$WIFI" -j NETDIAG_IN 2>/dev/null
    iptables -F NETDIAG_OUT 2>/dev/null; iptables -X NETDIAG_OUT 2>/dev/null
    iptables -F NETDIAG_IN 2>/dev/null; iptables -X NETDIAG_IN 2>/dev/null
    [ -n "$KEYDIR" ] && rm -rf "$KEYDIR" 2>/dev/null   # remove the tmpfs key dir (-D)
    [ -n "$MNT" ] && { umount "$MNT" 2>/dev/null; rm -rf "$MNT" 2>/dev/null; }   # our fresh -D tmpfs
    [ -n "$HOMEBOUND" ] && umount "$HOMEBOUND" 2>/dev/null   # un-bind root home (fallback)
    [ -n "$PWEDIT" ] && [ -f "$W/passwd.bak" ] && cat "$W/passwd.bak" >"$PWEDIT" 2>/dev/null   # restore root's original pw_dir
    killp $KILLP ndg_canrx
    [ -n "$UIDFILE_GUESS" ] && umount "$UIDFILE_GUESS" 2>/dev/null   # un-shadow the getUIDFromFile path
    [ -f /tmp/.ndg_menu.state ] && { while read -r m; do [ -n "$m" ] && { umount "$m" 2>/dev/null || umount -l "$m" 2>/dev/null; }; done < /tmp/.ndg_menu.state; rm -f /tmp/.ndg_menu.state; }   # unmount our tap tmpfs etc.
    systemctl unmask --runtime supplicantmanager.path supplicantmanager.service 2>/dev/null
    systemctl start supplicantmanager.path 2>/dev/null ) &
  echo "unplug watcher pid=$! (stick pulled => packet captures stop; SSH / Wi-Fi keep running)" >>"$L"
  stamp "home Wi-Fi + SSH done (watchdog armed)"
else
  echo "NO WIFI INTERFACE even after bcmdhd — skipping net; continuing read-only recon" >>"$L"
fi
fi   # AAEARLY
# <<< mod:ssh

# >>> mod:recon
# ---- HEAVY RECON (sections 6-8): no longer on the boot path (~90 s of blocking probes delayed everything).
# Runs with RECON_AUTO=1 in ndg-settings.conf, or on demand: tap 69 "Full recon" (recon-only run, own logs/<ts>_recon folder).
# find the app/session D-Bus address (CryptoService, appphev, vbtd live there). /tmp/session_appmgr*
# is often absent in our context, so fall back to reading it from a running session-bus app's /proc environ.
# Does the CURRENT $DBUS_SESSION_BUS_ADDRESS actually connect? (ListNames is a cheap round-trip.)
sbus_ok(){ T 4 dbus-send --session --print-reply --reply-timeout=2000 --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ListNames >/dev/null 2>&1; }
# Collect candidate session-bus addresses (file + every live session-bus app's environ) and pick the
# FIRST THAT ACTUALLY CONNECTS. : /tmp/session_appmgr held a STALE address — it was 'found'
# (printed in the log) but connect() failed ("Failed to open connection to session bus"), silently
# killing appphev/CryptoService/EV-live-data. So verify, and fall through to a live app's environ.
find_sbus(){
  _cf=/tmp/.ndg_sbus_cands; : > "$_cf" 2>/dev/null
  [ -n "$DBUS_SESSION_BUS_ADDRESS" ] && echo "preset|$DBUS_SESSION_BUS_ADDRESS" >>"$_cf"
  [ -f /tmp/session_appmgr.env ] && { a=$(. /tmp/session_appmgr.env 2>/dev/null; printf '%s' "$DBUS_SESSION_BUS_ADDRESS"); [ -n "$a" ] && echo "session_appmgr.env|$a" >>"$_cf"; }
  [ -f /tmp/session_appmgr ] && { a=$(cat /tmp/session_appmgr 2>/dev/null); [ -n "$a" ] && echo "session_appmgr|$a" >>"$_cf"; }
  for pn in AppHomeScreen AppSetup ApplicationManager AppLauncher mediamanager AppProjection appphev CryptoService; do
    for pid in $(pidof "$pn" 2>/dev/null); do
      a=$(tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null | sed -n 's/^DBUS_SESSION_BUS_ADDRESS=//p' | head -1)
      [ -n "$a" ] && echo "$pn($pid)environ|$a" >>"$_cf"
    done
  done
  SBUS_SRC=""; DBUS_SESSION_BUS_ADDRESS=""
  while IFS='|' read -r _src _addr; do
    [ -z "$_addr" ] && continue
    export DBUS_SESSION_BUS_ADDRESS="$_addr"
    if sbus_ok; then SBUS_SRC="$_src (verified)"; return 0; fi
  done < "$_cf"
  # none connected: keep the last address but flag it so the log makes the failure obvious
  SBUS_SRC="UNVERIFIED — no candidate connected (ListNames failed on all $(wc -l <"$_cf" 2>/dev/null))"
}
RECON_RUN=0; { { dbg && [ "$(setv RECON_AUTO)" = 1 ]; } || [ "$SUBRUN" = 1 ]; } && RECON_RUN=1
if [ "$RECON_RUN" = 1 ]; then
# ============================================================ 6. USB-SERIAL RECON (non-destructive)
sec "USB-SERIAL feasibility (read + core modules only; does NOT switch the port / touch CarPlay)"
grep -iE 'dwc3|udc|gadget|usb_f|g_iap2|g_serial|extcon|composite' /proc/modules >>"$L" 2>&1
ls -la /sys/class/udc >>"$L" 2>&1
for m in dwc3_pci dwc3 udc-core libcomposite; do run 8 modprobe "$m"; done
ls -la /sys/class/udc >>"$L" 2>&1
for e in /sys/class/extcon/*/name /sys/class/extcon/*/state; do [ -e "$e" ] && echo "$e=$(cat "$e" 2>/dev/null)" >>"$L"; done
echo "-- the DESTRUCTIVE switch (rmmod g_iap2 + extcon flip) is NOT run here; do it over SSH, where a reboot can recover it --" >>"$L"

# ============================================================ 6b. MICOM / CRASH FORENSICS (did anything crash ~ the key-fob glitch?)
sec "MICOM + CRASH FORENSICS (looking for a crash/reset/activity-gap that could explain the key dropout)"
MD="$OUT/forensics"; mkdir -p "$MD"
cp -a /log_data/micommanager_userspace "$MD/micommanager_userspace" 2>/dev/null
echo "-- process crash cores (/var/core, /rw_data/var/core) with times --" >>"$L"
ls -lat /var/core /rw_data/var/core 2>/dev/null >>"$L"; ls -lat /var/core/*.gz /rw_data/var/core/*.gz 2>/dev/null | head >>"$L"
cp -a /rw_data/var/core "$MD/var_core" 2>/dev/null
cp -a /log_data/MOFManager_backtrace.log "$MD/" 2>/dev/null; cp -a /log_data/backtrace "$MD/backtrace" 2>/dev/null
echo "-- ramoops (KERNEL crash/panic; any presence = a kernel oops happened) --" >>"$L"; ls -la /log_data/ramoops /sys/fs/pstore 2>/dev/null >>"$L"
cp -a /log_data/ramoops "$MD/ramoops" 2>/dev/null
T 10 dmesg 2>/dev/null > "$MD/dmesg.full"
grep -inE "micom|didn.t sent SPI|spi.*(err|timeout|fail)|lge_lcd|reset|watchdog|panic|oops|segfault|BUG:|SMK|smart.?key|immobil|wakeup|went to sleep|resume" "$MD/dmesg.full" 2>/dev/null | tail -150 > "$MD/dmesg.micom_crash.txt"
ls -t /log_data/kernel/* 2>/dev/null | head -2 | while read f; do cp -a "$f" "$MD/" 2>/dev/null; done
echo "micom/crash forensics -> $MD (review dmesg.micom_crash.txt + core/backtrace times vs the key-fob minutes)" >>"$L"

# ============================================================ 6c. CAN bus inventory (READ-ONLY; socketcan is unconfigured - real buses are MICOM-bridged over SPI)
sec "CAN bus inventory (read-only; smart-key/CAN NOT touched)"
echo "-- socketcan ifaces + bittiming (clock 0 / no bitrate = Linux does NOT drive these; MICOM owns the real M/B/I-CAN over SPI) --" >>"$L"
ip -br link 2>/dev/null | grep -i can >>"$L"; T 5 ip -d link show type can 2>/dev/null >>"$L"
for i in /sys/class/net/can*; do [ -e "$i" ] || continue; n=$(basename "$i"); echo "  $n: oper=$(cat $i/operstate 2>/dev/null) bitrate=$(cat $i/can_bittiming/bitrate 2>/dev/null || echo UNSET) clock=$(cat $i/can_clock/freq 2>/dev/null || echo 0)" >>"$L"; done
echo "-- /proc/net/can (registered protocols/ports) --" >>"$L"; cat /proc/net/can/* 2>/dev/null >>"$L"; ls -la /proc/net/can 2>/dev/null >>"$L"
echo "-- CAN tools/modules --" >>"$L"; for t in candump cansend procan; do echo "  $t: $(command -v $t 2>/dev/null || echo absent)" >>"$L"; done
grep -iE '^(can|vcan|can_raw|can_bcm|can_dev|slcan|peak|kvaser)' /proc/modules >>"$L" 2>&1
echo "(not brought up; nothing sent)" >>"$L"

# ============================================================ 7a. DBUS INTROSPECTION (both buses: system + app/session)
sec "DBUS introspection (names + method/signal maps; system AND session bus)"
find_sbus; echo "session bus = ${DBUS_SESSION_BUS_ADDRESS:-NOT FOUND} (src: ${SBUS_SRC:-none})" >>"$L"
# --reply-timeout is dbus-send's OWN per-call cap (ms) — works even if the car has no `timeout` binary
# (in which case the T wrapper is a no-op and an un-capped dbus-send --print-reply blocks the whole payload,
# which is exactly what stalled a prior run before the MENU section). Belt-and-braces with T.
T 8 dbus-send --reply-timeout=2000 --system --print-reply --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ListNames 2>/dev/null | tr -d '" ' | grep '\.' | sort -u > "$OUT/dbus_names.txt"
echo "--- activatable ---" >> "$OUT/dbus_names.txt"
T 8 dbus-send --reply-timeout=2000 --system --print-reply --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ListActivatableNames 2>/dev/null | tr -d '" ' | grep '\.' | sort -u >> "$OUT/dbus_names.txt"
# try system bus first, fall back to the app/session bus (appphev, CryptoService live there)
intro(){ x=$(T 4 dbus-send --reply-timeout=1500 --system --print-reply --dest="$1" "$2" org.freedesktop.DBus.Introspectable.Introspect 2>/dev/null); [ -z "$x" ] && x=$(T 4 dbus-send --reply-timeout=1500 --session --print-reply --dest="$1" "$2" org.freedesktop.DBus.Introspectable.Introspect 2>/dev/null); printf '%s' "$x"; }
for s in com.lge.car.micom com.lge.car.credman com.lge.car.automount com.lge.hkmc.avn.appfunc.appphev com.lge.hkmc.avn.appfunc.appInterface com.lge.hkmc.avn.locationmanager com.lge.hkmc.tms.vcrmapp net.connman org.ofono; do
  of="$OUT/introspect.$s.txt"; echo "### $s ###" > "$of"
  for o in / /Ihu /Can /Eng /Hdr /Radio /Tmc /Tmu /Audio /PhevInterface /CryptoService /com/lge/car/credman /com/lge/car/credman/service; do
    x=$(intro "$s" "$o"); [ -n "$x" ] && printf '\n== OBJ %s ==\n%s\n' "$o" "$x" >>"$of"
  done
done
echo "introspection (system+session) -> $OUT/introspect.*.txt ; names -> dbus_names.txt" >>"$L"

# ============================================================ 7b. SESSION BUS + MICOM LIVE DATA (PASSIVE; NO CAN TX; smart-key untouched)
sec "MICOM live data + app/session bus (PASSIVE; nothing transmitted on CAN)"
# The APP/SESSION bus (CryptoService, appphev, vbtd, mof...) is separate from --system.
find_sbus; echo "session bus = ${DBUS_SESSION_BUS_ADDRESS:-NOT FOUND} (src: ${SBUS_SRC:-none})" >>"$L"
( T 22 dbus-monitor --system "type='signal',interface='com.lge.car.micom.ihu'" "type='signal',interface='com.lge.car.micom.can'" > "$OUT/micom_monitor.txt" 2>&1 ) & MON=$!
# EAVESDROP (still listen-only, nothing sent): MICOM delivers CAN frames to AppHomeScreen as signals ADDRESSED to it
# (NotifyM/I/BCANEachMsg); the plain monitor above only sees broadcasts -> it saw no power frames. This is
# where AppHomeScreen's live kW/climate/etc come from; capture the raw frames so we can decode them ourselves.
( T 25 dbus-monitor --system "type='signal',interface='com.lge.car.micom.can',eavesdrop='true'" "type='method_call',interface='com.lge.car.micom.can',eavesdrop='true'" > "$OUT/micom_can_eavesdrop.txt" 2>&1 ) & MON3=$!
( T 22 dbus-monitor --session "type='signal',interface='com.lge.hkmc.avn.appfunc.appphev.phevinterface'" > "$OUT/appphev_signals.txt" 2>&1 ) & MON2=$!
# MICOM READ-ONLY queries (approved). micommanager only answers callers whose /proc/<pid>/exe basename is
# on its allowlist (plain dbus-send -> "Dose not listed in binary_list" -> NoReply). So run them from a real COPY of
# dbus-send named AppEngineerMode (a symlink would NOT pass). ONLY no-argument Ask* methods, from the car's own
# introspection; EXCLUDED: all of /Can (AskDTCClearRequest clears fault codes; AskDTCReadRequest; the CAN-request
# "fire" calls), /Tmu + /Tmc (telematics), and anything taking arguments. Never any Set*/Request*.
MQ="$W/mq/AppEngineerMode"; mkdir -p "$W/mq"; cp /usr/bin/dbus-send "$MQ" 2>/dev/null && chmod 755 "$MQ"
{ [ -x "$MQ" ] || echo "!! could not stage dbus-send copy; queries will be refused"
  for q in \
    Ihu:ihu:AskSysVersion Ihu:ihu:AskSysBootinfo Ihu:ihu:AskValetMode Ihu:ihu:AskHDRVersion Ihu:ihu:AskExternalSPDIFAMPVersion \
    Ihu:ihu:AskPartNumberInfo Ihu:ihu:AskLCDSetInfoValue Ihu:ihu:AskNaviOutermostRegion Ihu:ihu:AskLanguageInfoValue \
    Ihu:ihu:AskSettingInfoValue Ihu:ihu:AskBTMACAddr Ihu:ihu:AskCPUBIOSCountInfo Ihu:ihu:AskTuningVersion \
    Ihu:ihu:AskVolumeTuneKeySwap Ihu:ihu:AskCPUECALLSTATUS Ihu:ihu:AskCameraBrightness Ihu:ihu:AskSocLevel \
    Ihu:ihu:AskRearMonitorStatus Ihu:ihu:AskSecureMode Ihu:ihu:AskTraceDate Ihu:ihu:AskEtcAdmSettingValue Ihu:ihu:AskDMBCASID \
    Ihu:ihu:AskSysUpmID Ihu:ihu:AskFactoryModeInfo Ihu:ihu:AskETCEcallStatus Ihu:ihu:AskVehicleTypeAndEnergySource \
    Ihu:ihu:AskUSMMessageTimeout Ihu:ihu:AskVariantCoding Ihu:ihu:AskHUDAbsentStatus Ihu:ihu:AskSerialNumber \
    Ihu:ihu:AskEtcCarInformationRead Ihu:ihu:AskDebuggingMode Ihu:ihu:AskMicomCRC Ihu:ihu:AskRxswinInfo \
    Eng:eng:AskMPModeInfo Hdr:hdr:AskHDRSetValue Hdr:hdr:AskHDRCurStatus Hdr:hdr:AskHWRTCInfo \
    Radio:radio:AskSeekStopLevel Radio:radio:AskRadioOffMode; do
    o=${q%%:*}; r=${q#*:}; i=${r%%:*}; m=${r#*:}
    case "$m" in Ask*) ;; *) continue;; esac; case "$m" in *DTC*) continue;; esac   # belt-and-braces
    echo "== [system] /$o .$m =="; T 5 "$MQ" --system --print-reply --reply-timeout=4000 --dest=com.lge.car.micom "/$o" "com.lge.car.micom.$i.$m" 2>&1; done
  echo "== [session] appphev get_bat_state ==";        T 5 dbus-send --session --print-reply --reply-timeout=4000 --dest=com.lge.hkmc.avn.appfunc.appphev /PhevInterface com.lge.hkmc.avn.appfunc.appphev.phevinterface.get_bat_state 2>&1
  echo "== [session] appphev get_distance_to_empty =="; T 5 dbus-send --session --print-reply --reply-timeout=4000 --dest=com.lge.hkmc.avn.appfunc.appphev /PhevInterface com.lge.hkmc.avn.appfunc.appphev.phevinterface.get_distance_to_empty 2>&1
} > "$OUT/micom_getters.txt" 2>&1
wait $MON 2>/dev/null; wait $MON2 2>/dev/null; sync 2>/dev/null
echo "micom: monitor($(wc -l <"$OUT/micom_monitor.txt" 2>/dev/null) lines) + appphev($(wc -l <"$OUT/appphev_signals.txt" 2>/dev/null) lines) + getters -> $OUT/{micom_*,appphev_signals}.txt" >>"$L"
# DO NOT CALL (these make MICOM TRANSMIT on CAN): Set*InitialRequest, SetCANFixedMicomRecv, SetDTCRequest, AskDTCReadRequest, .tmu/.tmc

# ============================================================ 7c. (private, optional) owner's own recon additions
# Not part of NDG: if the owner put <stick>/private-recon.sh on their own stick, it is sourced here (full recon only).
[ -f "$HERE/private-recon.sh" ] && . "$HERE/private-recon.sh"

# ============================================================ 7d. PROJECTION READINESS (READ-ONLY: which vbtd, 5GHz/ch149, connman tether, AppSetup nop byte)
sec "PROJECTION readiness (read-only; nothing enabled - just confirms the wireless CP/AA preconditions)"
echo "pcb_version = $(cat /sys/module/micom/parameters/pcb_version 2>/dev/null) (11/12 => vbtd-63, else vbtd-51)" >>"$L"
echo "active vbtd = $(readlink -f /tmp/vbtd 2>/dev/null)" >>"$L"
echo "-- iw reg (is 5GHz ch149/5745MHz allowed for SoftAP?) --" >>"$L"; T 4 iw reg get 2>/dev/null | grep -iE 'country|57[0-9]{2}|53[0-9]{2}|DFS|5[0-9]{3} MHz' | head >>"$L"
echo "-- connman technologies (wifi present/powered/tethering) --" >>"$L"; T 5 connmanctl technologies 2>/dev/null >>"$L"
echo "-- AppSetup wifi-off-on-tether nop site: expect 'e8 50 c0 48 00' at base+0x3B021B (MurzzZ original) --" >>"$L"
AP=$(pidof AppSetup 2>/dev/null | tr ' ' '\n' | head -1)
if [ -n "$AP" ]; then
  base=$(grep -m1 '/app/bin/AppSetup' /proc/$AP/maps 2>/dev/null | cut -d- -f1)
  echo "AppSetup pid=$AP base=0x${base:-?}" >>"$L"
  [ -n "$base" ] && { va=$((0x$base + 0x3B021B)); echo -n "  bytes@0x$(printf %x $va): " >>"$L"; dd if=/proc/$AP/mem bs=1 skip=$va count=5 2>/dev/null | od -An -tx1 >>"$L"; }
else echo "AppSetup not running (HMI up?)" >>"$L"; fi
echo "-- projection services + libs present --" >>"$L"
for f in /app/bin/AppProjection /app/bin/iAP2Service-2.0 /app/bin/mdnsd /app/lib/liblinux-head-unit.so /app/lib/libCarPlayAppFramework.so; do echo "  $f: $([ -e "$f" ] && echo present || echo MISSING)" >>"$L"; done
echo "-- UI-bridge readiness (for the QML runner/power menus) --" >>"$L"
echo "  qml plugins: folderlistmodel=$([ -e /usr/lib/qt5/qml/Qt/labs/folderlistmodel/qmldir ] && echo y || echo n) localstorage=$([ -e /usr/lib/qt5/qml/QtQuick/LocalStorage/qmldir ] && echo y || echo n)" >>"$L"
echo "  LocalStorage DB dirs (where the runner trigger lands):" >>"$L"; find /rw_data /home -path '*OfflineStorage*' 2>/dev/null | head >>"$L"
command -v strace >/dev/null 2>&1 && echo "  strace present -> can trace getUIDFromFile() path" >>"$L" || echo "  no strace (confirm getUIDFromFile path via Ghidra)" >>"$L"

# ============================================================ 8. POST-SESSION TELEMETRY SNAPSHOT (LAST data step)
sec "POST-SESSION TELEMETRY SNAPSHOT (did any step above leave a trace?)"
TD="$OUT/telemetry_after"; mkdir -p "$TD"
find /log_data -type f -mmin -6 2>/dev/null > "$TD/recently_modified.txt"
echo "recently-modified /log_data files: $(wc -l <"$TD/recently_modified.txt" 2>/dev/null)" >>"$L"
tail -c 300000 /log_data/audit/audit.log 2>/dev/null > "$TD/audit.log.tail"
T 10 dmesg 2>/dev/null | tail -500 > "$TD/dmesg.tail"
echo "WLAN-PHONEHOME blocked attempts this session: $(grep -c WLAN-PHONEHOME "$TD/dmesg.tail" 2>/dev/null)" >>"$L"
ls -t /log_data/dltlog/* 2>/dev/null | head -3 | while read f; do tail -c 200000 "$f" > "$TD/$(basename "$f").tail" 2>/dev/null; done
ls -laR /log_data/vcrm /log_data/mof /log_data/backtrace 2>/dev/null > "$TD/spool_listing.txt"
sync; echo "telemetry snapshot -> $TD" >>"$L"

else echo "heavy recon skipped (RECON_AUTO=0) - tap 69 'Full recon' to run it" >>"$L"
fi   # RECON_RUN

# ============================================================ 8b. TELEMETRY CHECK (read-only; hub Telemetry page)
# Counts mentions of SINON/NDG/our tools in every log the car can upload (DLT -> Standard_Log.zip, VCRM spool, crash, audit).
# Starts 60 s after the payload, in the background, so it never competes with start-up / AA (it is cached, niced,
# time-limited to 150 s and single-instance itself).
[ "$SUBRUN" != 1 ] && dbg && { ( sleep 60; sh "$CODE/modules/recon/telemetry-scan.sh" ) >/dev/null 2>&1 </dev/null & echo "telemetry scan scheduled in 60 s -> /tmp/.ndg_telemetry.json" >>"$L"; }
# <<< mod:recon

# ============================================================ STATUS
stamp "all sections done"
sec "STATUS  end=$(ts)"
# >>> mod:ssh
[ -n "$CARIP" ] && echo "SSH: ssh root@$CARIP  (mode=$MODE; egress=$EGRESS)" >>"$L"
# <<< mod:ssh
# >>> mod:android-auto
[ -f /tmp/.ndg_aa_notice.log ] && cp /tmp/.ndg_aa_notice.log "$OUT/aa_notice.log" 2>/dev/null
# <<< mod:android-auto
echo "UNPLUG STICK = full teardown." >>"$L"
sync; kill "$SYNCPID" 2>/dev/null
echo "SESSION DONE. Results in $OUT . Unplug to tear down."
