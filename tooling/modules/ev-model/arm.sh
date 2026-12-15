#!/bin/sh
# MENU-TITLE: AA: EV range in Google Maps
# MENU-DESC: Tap BEFORE plugging in or connecting the phone. Loads into the running Android Auto app (no restart); Maps then plans charge stops.
# ACTIVE + RAM-only + reboot-reversible. Loads ev_aa_model.so (v2) INTO THE ALREADY-RUNNING AppProjection with
# ndg_inject (guarded ptrace dlopen, the same injector 76 uses). Nothing is restarted. Covers wired USB and
# wireless AA (one projection process). Passive data: SoC from session D-Bus /PhevInterface. never transmits, no MICOM.
#
# What the shim does once loaded (all validated against libreceiver-lib sha256 124796e1...; see ev_aa_model_shim.c):
#   swaps 5 pointers, each checked against its original value first, original kept, restorable:
#     GOT SensorType_IsValid (accept type 23) | GOT handleSensorRequest (reply SUCCESS to type 23)
#     SensorSource vtable addDiscoveryInfo (add 23 to the sensor set right before discovery is built)
#     SensorSource vtable D0/D1 (forget the object before it is freed)
#   then, while the sensor channel is open, sends a VehicleEnergyModel (SensorBatch field 23) every 5 s.
#
# TIMING: Android Auto advertises sensors ONCE per connection (service discovery). Load this BEFORE the phone
# connects and the first connection carries sensor 23. If a phone is already projecting when it loads, that session
# cannot learn it: unplug/replug (wired) or toggle Android Auto / Bluetooth (wireless) once.
#
# Revert: NDG_REVERT=1 -> 'disarm' in place (all 5 pointers restored, sender stops, no restart). The .so stays
#   mapped but inert. EV_AA_REVERT_RESTART=1 additionally restarts AppProjection to unmap it. Reboot also reverts.
# Re-run while loaded -> just re-arms (ndg_inject refuses a second load by design).
# Tunables: EV_AA_CAPACITY_WH (environment, else the same key in ndg-settings.conf, e.g. EV_AA_CAPACITY_WH=77400;
#   default: the car BMS value from CAN 0x56D when ndg_canrx has it, else 49000 = the Inster. Cars without 0x56D,
#   e.g. E-GMP, have no capacity signal the head unit knows, so set it there)
#   EV_AA_CURVE (auto = the charging curve only on an Inster, 1 always, 0 never; no curve = Maps shows charge time unknown)  EV_AA_SOC (0..100 bench override)  EV_AA_OUTSIDE_TEMP  EV_AA_ROAD_A
#   EV_AA_FUEL_FIX (1: add FuelType ELECTRIC if missing)  EV_AA_CONNECTORS ("2,5"=Type2+CCS2, only if none advertised)
#   EV_AA_WAIT (s to wait for AppProjection to appear, default 60; boot use: 240)
#   EV_AA_WATCH (s to keep copying the shim log to the stick in the background, default 900; 0 = off)
. "$(dirname "$0")/../_common.sh"

BIN="$NDG_CODE/bin"
EXP_RCV=124796e1c62220f62471d4ea8fb0372fdf90049aca698cd2284c594d26541718,0d71cefcd2b091c00cf6bc027c71b03552151ffa652bfef6d484534b94e5c563
SO=ev_aa_model.so
CONF=/tmp/ev_aa_model.conf
FIFO=/tmp/ev_aa_model.cmd
SLOG=/tmp/ev_aa_model.log
pidof1(){ for p in $(pidof "$1" 2>/dev/null); do echo "$p"; return; done; }
mark(){ echo "### $*" >>"$L"; }
loaded(){ [ -n "$1" ] && grep -q "$SO" "/proc/$1/maps" 2>/dev/null; }
fifo_send(){ [ -p "$FIFO" ] || return 1; T 3 sh -c "echo '$1' > $FIFO"; }       # T: a FIFO without a reader would block
S0=0   # wait_log only looks at shim-log lines written after line $S0 (this run)
wait_log(){ i=0; while [ $i -lt "$2" ]; do tail -n +$((S0+1)) "$SLOG" 2>/dev/null | grep -qE "$1" && return 0; sleep 1; i=$((i+1)); done; return 1; }
grab(){ cp "$SLOG" "$OUT/ev_aa_model.log" 2>/dev/null; sync; }

# v1 leftovers: the old LD_PRELOAD line in the app-manager env file (never honoured by the launcher). Remove it.
v1_cleanup(){
  E=/tmp/session_appmgr.env
  if [ -f "$E.ndg-ev.bak" ]; then cp "$E.ndg-ev.bak" "$E" && rm -f "$E.ndg-ev.bak" && echo "  v1 cleanup: restored $E from .ndg-ev.bak" >>"$L"
  elif [ -f "$E" ] && grep -q '^LD_PRELOAD=.*ev_aa_model' "$E"; then
    grep -v '^LD_PRELOAD=.*ev_aa_model' "$E" > "$E.tmp" 2>/dev/null && mv "$E.tmp" "$E" && echo "  v1 cleanup: stripped LD_PRELOAD from $E" >>"$L"
  fi
}

# Is a projection session live right now? (wired: phone in AOA accessory mode 18d1:2d0x; wireless: :5288 established)
session_active(){
  for d in /sys/bus/usb/devices/*; do
    [ "$(cat "$d/idVendor" 2>/dev/null)" = 18d1 ] && case "$(cat "$d/idProduct" 2>/dev/null)" in 2d0[0-5]) echo "wired(AOA $(basename "$d"))"; return 0;; esac
  done
  awk 'NR>1 && $2 ~ /:14A8$/ && $4=="01"{f=1} END{exit !f}' /proc/net/tcp /proc/net/tcp6 2>/dev/null && { echo "wireless(:5288)"; return 0; }
  return 1
}

P=$(pidof1 AppProjection)

# ------------------------------------------------------------------------------------------------ REVERT
if [ "${NDG_REVERT:-0}" = 1 ]; then
  sec "REVERT aa-ev-model (in place, no restart)"
  v1_cleanup
  if loaded "$P"; then
    : >>"$SLOG"; S=$(wc -l <"$SLOG" 2>/dev/null)
    fifo_send disarm || mark "WARN: control FIFO $FIFO missing - cannot disarm in place"
    i=0; while [ $i -lt 5 ]; do tail -n +$((S+1)) "$SLOG" | grep -q 'disarm (' && break; sleep 1; i=$((i+1)); done
    tail -n +$((S+1)) "$SLOG" >>"$L"
    tail -n +$((S+1)) "$SLOG" | grep -q 'hooks=00000' && mark "REVERTED: all hooks removed in AppProjection pid $P (shim stays mapped, inert)" \
      || mark "WARN: disarm not confirmed in the shim log"
    if [ "${EV_AA_REVERT_RESTART:-0}" = 1 ]; then kill "$P" 2>/dev/null; mark "EV_AA_REVERT_RESTART=1: killed AppProjection pid $P (app manager respawns it without the shim)"; fi
  else
    mark "shim not loaded in AppProjection (pid ${P:-none}) - nothing to revert"
  fi
  grab; finish 0
fi

sec "S0 guards"
# AA first-use notice evidence (aa-wireless/_aa_notice_probe.sh, READ-ONLY /Data read): stored flag before/after our shim
nprobe(){ [ -f "$(dirname "$0")/../android-auto/_aa_notice_probe.sh" ] && sh "$(dirname "$0")/../android-auto/_aa_notice_probe.sh" "$1" >>"$L" 2>&1
  cp /tmp/.ndg_aa_notice.log "$OUT/aa_notice_probe.log" 2>/dev/null; }
nprobe "85-before-ev-inject"
v1_cleanup
got=$(sha256sum /app/lib/libreceiver-lib.so 2>/dev/null | cut -c1-64)
case ",$EXP_RCV," in *",${got:-none},"*) true;; *) false;; esac && echo "  fingerprint OK  /app/lib/libreceiver-lib.so" >>"$L" || { mark "REFUSED: libreceiver-lib.so differs from the validated 260128/260319 builds (got $got)"; finish 2; }
for f in ndg_inject "$SO"; do [ -f "$BIN/$f" ] || { mark "REFUSED: missing $BIN/$f"; finish 3; }; done
W=${EV_AA_WAIT:-60}; i=0
# 0.5 s polls: a wired phone can connect seconds after AppProjection starts; arm before that
while [ -z "$P" ] && [ $i -lt $((W*2)) ]; do sleep 0.5 2>/dev/null || { sleep 1; i=$((i+1)); }; i=$((i+1)); P=$(pidof1 AppProjection); done; i=$((i/2))
[ -n "$P" ] || { mark "REFUSED: AppProjection not running (waited ${W}s)"; finish 3; }
echo "  AppProjection pid=$P smack=$(cat /proc/$P/attr/current 2>/dev/null) TracerPid=$(sed -n 's/^TracerPid:[[:space:]]*//p' /proc/$P/status)" >>"$L"

sec "S1 config + control files (tmpfs only)"
# EV_AA_CAPACITY_WH: environment first, else the stick setting (KEY=digits, copied to /tmp/.ndg_settings.conf at plug)
[ -n "${EV_AA_CAPACITY_WH:-}" ] || EV_AA_CAPACITY_WH=$(sed -n 's/^EV_AA_CAPACITY_WH=\([0-9]*\).*/\1/p' /tmp/.ndg_settings.conf 2>/dev/null | head -n 1)
[ "${EV_AA_CAPACITY_WH:-0}" -gt 1000 ] 2>/dev/null || EV_AA_CAPACITY_WH=
DS=$(command -v dbus-send 2>/dev/null)
{
  [ -n "${EV_AA_CAPACITY_WH:-}" ] && echo "EV_AA_CAPACITY_WH=$EV_AA_CAPACITY_WH"
  [ -n "${EV_AA_CURVE:-}" ]        && echo "EV_AA_CURVE=$EV_AA_CURVE"
  [ -n "${EV_AA_SOC:-}" ]          && echo "EV_AA_SOC=$EV_AA_SOC"
  [ -n "${EV_AA_OUTSIDE_TEMP:-}" ] && echo "EV_AA_OUTSIDE_TEMP=$EV_AA_OUTSIDE_TEMP"
  [ -n "${EV_AA_ROAD_A:-}" ]       && echo "EV_AA_ROAD_A=$EV_AA_ROAD_A"
  [ -n "${EV_AA_FUEL_FIX:-}" ]     && echo "EV_AA_FUEL_FIX=$EV_AA_FUEL_FIX"
  [ -n "${EV_AA_CONNECTORS:-}" ]   && echo "EV_AA_CONNECTORS=$EV_AA_CONNECTORS"
  [ -n "$DBUS_SESSION_BUS_ADDRESS" ] && echo "EV_AA_DBUS_ADDR=$DBUS_SESSION_BUS_ADDRESS"
  [ -n "$DS" ] && echo "EV_AA_DBUS_SEND=$DS"
} > "$CONF"
: >>"$SLOG"; [ -p "$FIFO" ] || { rm -f "$FIFO"; mkfifo "$FIFO"; }
chmod 666 "$CONF" "$SLOG" "$FIFO" 2>/dev/null
command -v chsmack >/dev/null 2>&1 && chsmack -a '*' "$CONF" "$SLOG" "$FIFO" >>"$L" 2>&1
sed 's/^\(EV_AA_DBUS_ADDR=\).*/\1(verified session bus)/' "$CONF" >>"$L"
echo "  SoC probe (what the shim will read): $(T 4 dbus-send --session --print-reply --reply-timeout=2000 --dest=com.lge.hkmc.avn.appfunc.appphev /PhevInterface com.lge.hkmc.avn.appfunc.appphev.phevinterface.get_bat_state 2>&1 | tr -s ' \n' ' ' | cut -c1-200)" >>"$L"

: >>"$SLOG"; S0=$(wc -l <"$SLOG")
if loaded "$P"; then
  sec "S2 shim already loaded in pid $P -> re-arm via control FIFO"
  fifo_send arm || { mark "STOP: shim mapped but $FIFO missing"; finish 5; }
  wait_log "arm: already armed|ARMED:|arm: REFUSED" 5
else
  sec "S2 stage on an exec-capable tmpfs (USB is noexec) + inject into AppProjection (no restart)"
  STG=""; for c in /run /tmp; do
    # NOT awk -v (crashes on the car's busybox, on-car); shell parse; require a RAM-only tmpfs, not noexec
    fs=""; o=""; while read -r _d mp t opts _r; do [ "$mp" = "$c" ] && { fs="$t"; o="$opts"; }; done < /proc/mounts
    [ "$fs" = tmpfs ] || { echo "  $c is not tmpfs ($fs)" >>"$L"; continue; }
    case ",$o," in *,noexec,*) echo "  $c is noexec" >>"$L";; *) STG="$c/.ndg_ev_bin"; break;; esac
  done
  [ -n "$STG" ] || { mark "REFUSED: no exec-capable tmpfs"; finish 4; }
  mkdir -p "$STG"; chmod 755 "$STG"
  stage_cp(){ cp "$1" "$2.ndgnew" && mv -f "$2.ndgnew" "$2"; }   # never overwrite a possibly-mapped .so in place (SIGBUS)
  stage_cp "$BIN/ndg_inject" "$STG/ndg_inject" && stage_cp "$BIN/$SO" "$STG/$SO" || { mark "REFUSED: copy failed"; finish 4; }
  chmod 755 "$STG/ndg_inject"; chmod 644 "$STG/$SO"
  command -v chsmack >/dev/null 2>&1 && chsmack -a '*' "$STG" "$STG/$SO" >>"$L" 2>&1
  sha256sum "$STG/ndg_inject" "$STG/$SO" >>"$L" 2>&1
  run 30 "$STG/ndg_inject" "$P" "$STG/$SO"; sleep 1
  loaded "$P" || { mark "STOP: inject failed (AppProjection alive=$([ -d /proc/$P ] && echo yes || echo NO))"; finish 5; }
  mark "LOADED: $SO mapped into AppProjection pid $P (no restart)"
  wait_log "ARMED:|NOT validated|arm: REFUSED|arm: FAILED" 6
fi
tail -n +$((S0+1)) "$SLOG" >>"$L" 2>/dev/null
NEW=$(tail -n +$((S0+1)) "$SLOG" 2>/dev/null)
if echo "$NEW" | grep -q "ARMED:\|arm: already armed"; then
  mark "HOOKS INSTALLED (5/5, addresses validated - see HOOK INSTALLED lines above)"; nprobe "85-after-ev-inject"
elif [ -z "$NEW" ]; then
  mark "WARN: shim wrote nothing to $SLOG (SMACK blocking AppProjection writes? see /run/ndg_ev/ev_aa_model.log)"
  cp /run/ndg_ev/ev_aa_model.log "$OUT/" 2>/dev/null; tail -20 /run/ndg_ev/ev_aa_model.log >>"$L" 2>/dev/null
else
  mark "STOP: shim loaded but NOT armed (landmark/slot validation refused - nothing was hooked)"; grab; finish 6
fi

A=$(session_active)
if [ -n "$A" ]; then
  mark "NOTE: a phone is ALREADY projecting ($A). This session was discovered without sensor 23 -> unplug/replug the cable (wired) or toggle Android Auto/Bluetooth on the phone (wireless) ONCE."
else
  mark "READY: no projection session active -> connect the phone now; the FIRST connection will advertise sensor 23"
fi
echo "Success markers in $SLOG (copied to $OUT/ev_aa_model.log): 'SENSOR 23 ADVERTISED' -> 'PHONE REQUESTED sensor 23' -> 'ENERGY MODEL SENT'" >>"$L"
echo "Live: tail -f $SLOG | status: echo status > $FIFO | revert: NDG_REVERT=1 $(basename "$0")" >>"$L"
grab

# background: keep copying the shim log to the stick + note milestones (stops on unplug / timeout / first model + 60 s)
WATCH=${EV_AA_WATCH:-900}
if [ "$WATCH" -gt 0 ] 2>/dev/null; then
  ( s=0; seen=""; done_at=0
    while [ $s -lt "$WATCH" ] && grep -q " $USB_MNT " /proc/mounts 2>/dev/null; do
      for m in "SENSOR 23 ADVERTISED" "PHONE REQUESTED sensor 23" "ENERGY MODEL SENT" "destroyed (session ended)"; do
        case "$seen" in *"[$m]"*) continue;; esac
        grep -q "$m" "$SLOG" 2>/dev/null && { seen="$seen[$m]"; echo "### WATCH +${s}s: $m" >>"$L"; }
      done
      grab
      case "$seen" in *"[ENERGY MODEL SENT]"*) [ $done_at = 0 ] && done_at=$((s+60)); [ $s -ge $done_at ] && break;; esac
      sleep 10; s=$((s+10))
    done
    grab; echo "### WATCH ended after ${s}s (milestones: ${seen:-none})" >>"$L"; sync ) >/dev/null 2>&1 </dev/null &
  echo "watcher: copying the shim log to the stick for up to ${WATCH}s (unplug stops it)" >>"$L"
fi
finish 0
