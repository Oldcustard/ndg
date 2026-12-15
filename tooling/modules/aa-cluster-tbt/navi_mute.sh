#!/bin/sh
# MENU-HIDE: 1   (started by payload.sh at plug when AA_NAVI_MUTE=1 and AA_CLUSTER_TBT=1)
# MENU-TITLE: AA turn-by-turn: mute the factory navigation's cluster frames
# MENU-DESC: Loads navi_mute.so into the running factory navigation (AppNavi, no restart). While Android Auto guidance is on the cluster, AppNavi's own no-route frames (compass, lanes, distances) are dropped instead of overwriting ours. RAM-only.
# ACTIVE + RAM-only + reboot-reversible. Approved by the maintainer 2026-12-15 ("do it now": the AppNavi hook against the
# cluster flicker). 3D-High (IONIQ 6 firmware 260319) only.
#   bin/navi_mute.so -> the RUNNING AppNavi via ndg_inject. It swaps ONE import slot (QDBusAbstractInterface::call, used by
#   CNaviCanComm::SetCANMicomRecv / SetCANTPSENDMsg) and, ONLY while CANService nav-follow keeps /tmp/.ndg_navi_mute fresh
#   (= it is showing Android Auto guidance, AA_NAVI_MUTE=1), answers AppNavi's 0x4CC 0x640 0x4E8 0x63E 0x642 0x680 0x681
#   0x6E7 and its "no route" 0x0C7 with an empty reply instead of sending them. Every other frame (speed cameras, ISLA,
#   ADAS map data, battery conditioning ...) is untouched. It sends nothing itself. Landmarks: AppNavi build-id f872477e..,
#   symbol addresses, call sites, PLT and slot contents - any mismatch = nothing hooked.
# Revert: NDG_REVERT=1 -> slot restored in place. CANService stopping, or AA_NAVI_MUTE=0, lets AppNavi's frames through
#   within 3 s. Reboot (or an AppNavi restart) removes it.
# Tunables: NAVI_MUTE_WAIT (s to wait for AppNavi, default 60; plug: 240)  NAVI_MUTE_WATCH (s to copy the log, default 7200)
. "$(dirname "$0")/../_common.sh"
BIN="$NDG_CODE/bin"; SO=navi_mute.so
SLOG=/tmp/navi_mute.log; FIFO=/tmp/navi_mute.cmd
pidof1(){ for p in $(pidof "$1" 2>/dev/null); do echo "$p"; return; done; }
mark(){ echo "### $*" >>"$L"; printf '%s %s\n' "$(ts)" "$*" > /tmp/.ndg_navi_mute_status 2>/dev/null; }
loaded(){ [ -n "$1" ] && grep -q "$SO" "/proc/$1/maps" 2>/dev/null; }
fifo_send(){ [ -p "$FIFO" ] || return 1; T 3 sh -c "echo '$1' > $FIFO"; }
S0=0; wait_log(){ i=0; while [ $i -lt "$2" ]; do tail -n +$((S0+1)) "$SLOG" 2>/dev/null | grep -qE "$1" && return 0; sleep 1; i=$((i+1)); done; return 1; }
cpk(){ cp "$1" "$2.new" 2>/dev/null && [ -s "$2.new" ] && mv -f "$2.new" "$2" || rm -f "$2.new" 2>/dev/null; }
grab(){ cpk "$SLOG" "$OUT/navi_mute.log"; sync; }
P=$(pidof1 AppNavi)

if [ "${NDG_REVERT:-0}" = 1 ]; then
  sec "REVERT navi-mute (slot restored, no restart)"
  rm -f /tmp/.ndg_navi_mute
  if loaded "$P"; then : >>"$SLOG"; S0=$(wc -l <"$SLOG"); fifo_send disarm || mark "WARN: $FIFO missing"; wait_log "HOOK REMOVED|disarm" 5
       tail -n +$((S0+1)) "$SLOG" >>"$L"; mark "REVERTED: AppNavi pid $P sends all its frames again"
  else mark "nothing to revert (navi_mute.so not loaded, AppNavi pid ${P:-none})"; fi
  grab; finish 0
fi

sec "S0 guards"
grep -q '^AA_NAVI_MUTE=1' /tmp/.ndg_settings.conf 2>/dev/null || { mark "REFUSED: AA_NAVI_MUTE is not 1"; finish 2; }
grep -q '^AA_CLUSTER_TBT=1' /tmp/.ndg_settings.conf 2>/dev/null || { mark "REFUSED: AA_CLUSTER_TBT is not 1 (nothing of ours to protect)"; finish 2; }
for f in ndg_inject "$SO"; do [ -f "$BIN/$f" ] || { mark "REFUSED: missing $BIN/$f"; finish 3; }; done
W=${NAVI_MUTE_WAIT:-60}; i=0
while [ -z "$P" ] && [ $i -lt "$W" ]; do sleep 1; i=$((i+1)); P=$(pidof1 AppNavi); done
[ -n "$P" ] || { mark "REFUSED: AppNavi not running (waited ${W}s)"; finish 3; }
# a freshly started AppNavi: wait until the same pid has lived 10 s (it restarts during boot on some starts)
sleep 10; [ "$(pidof1 AppNavi)" = "$P" ] || { P=$(pidof1 AppNavi); sleep 10; }
[ -n "$P" ] && [ "$(pidof1 AppNavi)" = "$P" ] || { mark "REFUSED: AppNavi keeps restarting"; finish 3; }
echo "  AppNavi pid=$P exe=$(readlink /proc/$P/exe 2>/dev/null) smack=$(cat /proc/$P/attr/current 2>/dev/null)" >>"$L"

sec "S1 RAM files (tmpfs only)"
: >>"$SLOG"; [ -p "$FIFO" ] || { rm -f "$FIFO"; mkfifo "$FIFO"; }
chmod 666 "$SLOG" "$FIFO" 2>/dev/null
command -v chsmack >/dev/null 2>&1 && chsmack -a '*' "$SLOG" "$FIFO" >>"$L" 2>&1

inject(){   # $1 = pid
  STG=""; for c in /run /tmp; do
    fs=""; o=""; while read -r _d mp t opts _r; do [ "$mp" = "$c" ] && { fs="$t"; o="$opts"; }; done < /proc/mounts
    [ "$fs" = tmpfs ] || continue; case ",$o," in *,noexec,*) ;; *) STG="$c/.ndg_navimute_bin"; break;; esac; done
  [ -n "$STG" ] || { mark "REFUSED: no exec-capable tmpfs"; return 4; }
  mkdir -p "$STG"; chmod 755 "$STG"
  stage_cp(){ cp "$1" "$2.ndgnew" && mv -f "$2.ndgnew" "$2"; }   # never overwrite a possibly-mapped .so in place
  stage_cp "$BIN/ndg_inject" "$STG/ndg_inject" && stage_cp "$BIN/$SO" "$STG/$SO" || { mark "REFUSED: copy failed"; return 4; }
  chmod 755 "$STG/ndg_inject"; chmod 644 "$STG/$SO"
  command -v chsmack >/dev/null 2>&1 && chsmack -a '*' "$STG" "$STG/$SO" >>"$L" 2>&1
  sha256sum "$STG/$SO" >>"$L" 2>&1
  i=0; while [ $i -lt 30 ] && [ "$(sed -n 's/^TracerPid:[[:space:]]*//p' /proc/$1/status 2>/dev/null)" != 0 ]; do sleep 1; i=$((i+1)); done
  run 30 "$STG/ndg_inject" "$1" "$STG/$SO"; sleep 1
  if ! loaded "$1"; then sleep 5; run 30 "$STG/ndg_inject" "$1" "$STG/$SO"; sleep 1; fi
  loaded "$1" || { mark "STOP: inject failed (AppNavi alive=$([ -d /proc/$1 ] && echo yes || echo NO))"; return 5; }
  return 0; }

: >>"$SLOG"; S0=$(wc -l <"$SLOG")
if loaded "$P"; then
  sec "S2 already loaded in AppNavi pid $P -> re-arm"
  fifo_send arm || { mark "STOP: loaded but $FIFO missing"; finish 5; }
  wait_log "already|ARMED:|arm: REFUSED" 5
else
  sec "S2 stage + inject navi_mute.so into AppNavi (no restart)"
  inject "$P"; rc=$?; [ $rc = 0 ] || { grab; finish $rc; }
  wait_log "ARMED:|NOT validated|arm: REFUSED|arm: FAILED" 6
fi
NEW=$(tail -n +$((S0+1)) "$SLOG" 2>/dev/null); echo "$NEW" >>"$L"
if echo "$NEW" | grep -q "ARMED:\|already"; then mark "ARMED in AppNavi pid $P (muting only while nav-follow guides)"
elif [ -z "$NEW" ]; then mark "WARN: the shim wrote nothing to $SLOG (SMACK? see /run/ndg_navimute/navi_mute.log)"; tail -20 /run/ndg_navimute/navi_mute.log >>"$L" 2>/dev/null
else mark "STOP: loaded but NOT armed (landmark validation refused - nothing hooked; other firmware?)"; grab; finish 6; fi
grab

# watcher: log to the stick; if AppNavi restarts (new pid, shim gone) load it again, at most 3 times
WATCH=${NAVI_MUTE_WATCH:-7200}
if [ "$WATCH" -gt 0 ] 2>/dev/null; then
  ( s=0; re=0
    while [ $s -lt "$WATCH" ] && grep -q " $USB_MNT " /proc/mounts 2>/dev/null; do
      sleep 10; s=$((s+10)); grab
      Q=$(pidof1 AppNavi)
      if [ -n "$Q" ] && [ "$Q" != "$P" ] && ! loaded "$Q" && [ $re -lt 3 ] && grep -q '^AA_NAVI_MUTE=1' /tmp/.ndg_settings.conf 2>/dev/null; then
        sleep 10; [ "$(pidof1 AppNavi)" = "$Q" ] || continue
        re=$((re+1)); echo "### WATCH +${s}s: AppNavi restarted (pid $P -> $Q) - loading again ($re/3)" >>"$L"
        inject "$Q" && P=$Q
      fi
    done; grab; echo "### WATCH ended after ${s}s" >>"$L"; sync ) >/dev/null 2>&1 </dev/null &
  echo "watcher: copying $SLOG to the stick for up to ${WATCH}s (unplug stops it)" >>"$L"
fi
finish 0
