# Shared helper (sourced; not a menu entry) for 58 = the AA turn-by-turn follower (CANService nav-follow: cluster frames
# while AA_CLUSTER_TBT=1 and live AA guidance, Maps preconditioning while AA_PRECOND=1/2) and, in the full build with the hand-test
# page, its hand-test taps. Deliberately does NOT source _common.sh:
# STOP must run instantly (no session-bus probing, no RESULT_ dir). RAM-only: the binary is staged to an exec tmpfs.
# The ONLY transmitter is bin/CANService (hard-coded ID allowlist + parked interlock + rate limit inside the binary).
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
NDG_DIR="${NDG_DIR:-$(cd "$(dirname "$0")" && pwd)}"; NDG_CODE="$(cd "$NDG_DIR/../.." && pwd)" # code (RAM copy since)
USB_ROOT="${USB_ROOT:-$(cat /tmp/.ndg_stick_dir 2>/dev/null)}"; [ -n "$USB_ROOT" ] || USB_ROOT="$NDG_CODE"   # the stick (the frame log)
EXP_CANSERVICE=df869056cec7c7b5dc2d8384a0ff6b0c68f9f1cfa7b1b5abe247e348d118ca19   # rewritten by build_cantx.sh
PARAMDIR=/tmp/.ndg_tap/cantx          # page -> tap parameters (atime channel; inside the strictatime tap tmpfs)
HOLDPID=/tmp/.ndg_cantx.hold.pid; WATCHPID=/tmp/.ndg_cantx.watch.pid
ts(){ date +%H:%M:%S 2>/dev/null || cut -d. -f1 /proc/uptime; }
# one log per plug session, INSIDE that plug's session folder: <USB>/logs/<ts>/CANTX_<ts>.log. payload.sh writes the
# folder to /tmp/.ndg_session_dir at plug time (and clears .ndg_cantx.logpath, so every plug starts a new log).
# Fallback (no payload.sh session on this stick, e.g. a tap run by hand): <USB>/CANTX_<ts>.log as before.
SESS=$(cat /tmp/.ndg_session_dir 2>/dev/null)
case "$SESS" in "$USB_ROOT"/logs/*) [ -d "$SESS" ] || SESS="";; *) SESS="";; esac
LOGDIR="${SESS:-$USB_ROOT}"
LOG=$(cat /tmp/.ndg_cantx.logpath 2>/dev/null)
case "$LOG" in "$LOGDIR"/CANTX_*.log) [ -f "$LOG" ] || LOG="";; *) LOG="";; esac
if [ -z "$LOG" ]; then
  _t=$(date +%Y%m%d-%H%M%S 2>/dev/null); case "$_t" in 19700101*|"") _t="up$(cut -d. -f1 /proc/uptime)s";; esac
  LOG="$LOGDIR/CANTX_$_t.log"; : >> "$LOG"; echo "$LOG" > /tmp/.ndg_cantx.logpath
fi
note(){ echo "$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null) [$(basename "$0")] $*" >> "$LOG"; echo "$*"; }
# stage bin/CANService to an exec-capable tmpfs (the stick is noexec). The file MUST be named CANService.
stage(){
  # CAN transmit logs every frame to the stick (dev/AGENTS.md): no new transmit once it has been pulled; the stop / clear
  # taps (52, 54, 57) still run
  # Exception (owner's choice, resident mode): the AA follower (follow.sh = CANService nav-follow, all its interlocks
  # unchanged) may run in a RESIDENT session with no stick. Its frame log then lives in RAM (/tmp/.ndg_home/logs/<ts>/,
  # trimmed by resident/start.sh) and is copied to any stick that attaches. Hand tests still need the stick.
  _res=0; [ "$(basename "$0")" = follow.sh ] && [ -f /tmp/.ndg_resident ] && kill -0 "$(cat /tmp/.ndg_resident 2>/dev/null)" 2>/dev/null && _res=1
  case "$(basename "$0")" in 52-*|54-*|57-*) ;; *) [ -f /tmp/.ndg_nousb ] && [ $_res = 0 ] && { echo "REFUSED: the stick has been removed - CAN transmit needs it for its frame log"; exit 5; };; esac
  [ $_res = 1 ] && note "58: resident session (no stick): follower allowed, frame log in RAM ($LOG)"
  CSD=""
  # NOT awk -v: busybox awk -v crashes on 260128 (free(): invalid pointer) -> empty -> wrongly accepted /run.
  # Plain shell parse of /proc/mounts; require a TMPFS (RAM-only) that is not noexec.
  [ -n "$NDG_CANTX_STAGE_TEST" ] && CSD="$NDG_CANTX_STAGE_TEST/.ndg_cantx_bin"   # host test harness only (host /run,/tmp aren't tmpfs)
  [ -n "$CSD" ] || for c in /run /tmp; do
    fs=""; o=""
    while read -r _d mp t opts _r; do [ "$mp" = "$c" ] && { fs="$t"; o="$opts"; }; done < /proc/mounts
    [ "$fs" = tmpfs ] || continue
    case ",$o," in *,noexec,*) ;; *) CSD="$c/.ndg_cantx_bin"; break;; esac
  done
  [ -n "$CSD" ] || { note "REFUSED: no exec-capable tmpfs"; exit 4; }
  CS_BIN="$CSD/CANService"
  if [ "$(sha256sum "$CS_BIN" 2>/dev/null | cut -c1-64)" != "$EXP_CANSERVICE" ]; then
    mkdir -p "$CSD" && chmod 700 "$CSD" && cp "$NDG_CODE/bin/CANService" "$CS_BIN" && chmod 700 "$CS_BIN" || { note "REFUSED: cannot stage CANService"; exit 4; }
    got=$(sha256sum "$CS_BIN" 2>/dev/null | cut -c1-64)
    [ "$got" = "$EXP_CANSERVICE" ] || { rm -f "$CS_BIN"; note "REFUSED: CANService sha256 $got != expected $EXP_CANSERVICE"; exit 4; }
  fi
}
CS(){ "$CS_BIN" --log "$LOG" "$@"; }
# >>> mod:can-tx
# stop a running display hold: SIGTERM -> it sends the CLEAR itself (if still parked) and exits; wait <= 4 s
kill_hold(){
  p=$(cat "$HOLDPID" 2>/dev/null); [ -n "$p" ] || return 0
  case "$(tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null)" in *CANService*) ;; *) rm -f "$HOLDPID"; return 0;; esac
  note "stopping running hold pid $p (it sends CLEAR on exit)"; kill -TERM "$p" 2>/dev/null
  i=0; while [ $i -lt 40 ] && [ -d /proc/$p ]; do if sleep 0.1 2>/dev/null; then i=$((i+1)); else sleep 1; i=$((i+10)); fi; done
  [ -d /proc/$p ] && { note "hold pid $p did not exit, SIGKILL"; kill -9 "$p" 2>/dev/null; }
  rm -f "$HOLDPID"; }
# <<< mod:can-tx
# stop the AA turn-by-turn follower (CANService nav-follow): SIGTERM -> it sends the 0x115 CLEAR itself and exits; wait <= 4 s
FOLLOWPID=/tmp/.ndg_cantx.follow.pid
follow_pid(){ p=$(cat "$FOLLOWPID" 2>/dev/null); [ -n "$p" ] || return 1
  case "$(tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null)" in *CANService*nav-follow*) echo "$p"; return 0;; esac; rm -f "$FOLLOWPID"; return 1; }
kill_follow(){
  p=$(follow_pid) || return 0
  note "stopping the AA turn-by-turn follower pid $p (it clears the cluster on exit)"; kill -TERM "$p" 2>/dev/null
  i=0; while [ $i -lt 40 ] && [ -d /proc/$p ]; do if sleep 0.1 2>/dev/null; then i=$((i+1)); else sleep 1; i=$((i+10)); fi; done
  [ -d /proc/$p ] && { note "follower pid $p did not exit, SIGKILL"; kill -9 "$p" 2>/dev/null; }
  rm -f "$FOLLOWPID"; }
# >>> mod:can-tx
# the running preconditioning START (CANService precond-params), if any; 53 hands it an UPDATE token instead of killing it
PCUPD=/tmp/.ndg_cantx.pc_update
precond_pid(){ p=$(cat "$HOLDPID" 2>/dev/null); [ -n "$p" ] || return 1
  case "$(tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null)" in *CANService*precond-params*) echo "$p"; return 0;; esac; return 1; }
# background a hold so the runner (synchronous) stays free and STOP-ALL can still be tapped
bg_hold(){ kill_hold; ( "$CS_BIN" --log "$LOG" "$@" </dev/null >>"$LOG.out" 2>&1 & ); sleep 1; note "started in background: CANService $*"; }
bg_watch(){
  p=$(cat "$WATCHPID" 2>/dev/null); [ -n "$p" ] && case "$(tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null)" in *CANService*watch*) kill "$p" 2>/dev/null;; esac
  ( "$CS_BIN" --log "$LOG" watch "$1" </dev/null >/dev/null 2>&1 & echo $! > "$WATCHPID" ); note "feedback watch running for $1 s (log only, no TX)"; }
# parameter files the hub page "reads" to pick values (newest atime per group wins; see ndg_cantx.c cluster-params)
mk_params(){
  grep -q " /tmp/.ndg_tap " /proc/mounts 2>/dev/null || { note "NOTE: /tmp/.ndg_tap is not the strictatime tap tmpfs (menu not started?)"; }
  # : ~260 parameter files x 4 KiB pages overflowed the old 1 MiB tap tmpfs -> "ready" never got written.
  # Grow it in place (RAM-only, keeps the files and strictatime) if this plug mounted the small one.
  grep -q " /tmp/.ndg_tap tmpfs .*size=1024k" /proc/mounts 2>/dev/null && mount -o remount,size=8m,nr_inodes=4096 /tmp/.ndg_tap 2>/dev/null && note "tap tmpfs grown to 8 MiB"
  mkdir -p "$PARAMDIR" || return 1
  for g in v3 v2 v1 v0 t; do for k in 0 1 2 3 4 5 6 7 8 9; do [ -f "$PARAMDIR/${g}_$k" ] || echo p > "$PARAMDIR/${g}_$k"; done; done
  for k in 0 1 2 3 4; do [ -f "$PARAMDIR/u_$k" ] || echo p > "$PARAMDIR/u_$k"; done
  for k in 0 1 2 3 4 F; do [ -f "$PARAMDIR/f_$k" ] || echo p > "$PARAMDIR/f_$k"; done
  # Inster nav: nm_ maneuver 0-9, nd3..nd0 metres, ns_ street preset 0-3, ne_ destination/ETA preset 0-4 (0 = off),
  # nk2..nk0 destination km, nn_ destination-name preset 0-2, nh_ seconds. Inster precond: ps_ status 1|2, pc_ connector
  # 0-3, pk3..pk0 km, pt3..pt0 min, pp_ 0x558 period s, pd_ duration min, pr_ status re-send s (0 = vendor: once).
  for g in nd3 nd2 nd1 nd0 nk2 nk1 nk0 pk3 pk2 pk1 pk0 pt3 pt2 pt1 pt0; do for k in 0 1 2 3 4 5 6 7 8 9; do [ -f "$PARAMDIR/${g}_$k" ] || echo p > "$PARAMDIR/${g}_$k"; done; done
  for k in 0 1 2 3 4 5 6 7 8 9; do [ -f "$PARAMDIR/nm_$k" ] || echo p > "$PARAMDIR/nm_$k"; done
  for k in 0 1 2 3; do [ -f "$PARAMDIR/ns_$k" ] || echo p > "$PARAMDIR/ns_$k"; [ -f "$PARAMDIR/pc_$k" ] || echo p > "$PARAMDIR/pc_$k"; done
  for k in 0 1 2 3 4; do [ -f "$PARAMDIR/ne_$k" ] || echo p > "$PARAMDIR/ne_$k"; done
  for k in 0 1 2; do [ -f "$PARAMDIR/nn_$k" ] || echo p > "$PARAMDIR/nn_$k"; done
  for k in 5 10 30 60; do [ -f "$PARAMDIR/nh_$k" ] || echo p > "$PARAMDIR/nh_$k"; done
  for k in 1 2; do [ -f "$PARAMDIR/ps_$k" ] || echo p > "$PARAMDIR/ps_$k"; done
  for k in 1 2 5 10; do [ -f "$PARAMDIR/pp_$k" ] || echo p > "$PARAMDIR/pp_$k"; done
  for k in 1 2 5 10 20; do [ -f "$PARAMDIR/pd_$k" ] || echo p > "$PARAMDIR/pd_$k"; done
  for k in 0 5 30; do [ -f "$PARAMDIR/pr_$k" ] || echo p > "$PARAMDIR/pr_$k"; done
  # defaults = newest atime per group (the page's own picks overwrite them by reading other files later)
  sleep 1; for f in nm_7 nd3_0 nd2_3 nd1_0 nd0_0 ns_1 ne_0 nk2_0 nk1_0 nk0_8 nn_0 nh_10 ps_2 pc_2 pk3_0 pk2_0 pk1_2 pk0_5 pt3_0 pt2_0 pt1_1 pt0_8 pp_5 pd_10 pr_0; do
    cat "$PARAMDIR/$f" >/dev/null 2>&1; done
  for g in nm ns ne nn nh ps pc pp pd pr; do ls "$PARAMDIR"/${g}_* >/dev/null 2>&1 || { note "ERROR: parameter group $g missing (tap tmpfs full?)"; return 1; }; done
  echo ready > "$PARAMDIR/ready" || { note "ERROR: cannot write $PARAMDIR/ready (tap tmpfs full?)"; return 1; }; }
# <<< mod:can-tx
