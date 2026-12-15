# Battery Preconditioning (module precond, BOTH builds): shared helper for taps 45 (start / re-target) and 46 (stop). Sourced.
# The ONLY transmitter is bin/CANService, mode precond-timer: 0x227 + 0x558 only, Inster (CARFAM 2D) only, fresh CAN data,
# may run while driving (the maintainer). It tells the car "an ultra-fast charger is N km / N min ahead", exactly as the
# factory navigation does for a charger on the route, then counts both down to 0 over the chosen time and sends the vendor
# cancel (also on Stop and on unplug). RAM-only: the binary is staged to an exec tmpfs (the stick is noexec).
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
PC_DIR="$(cd "$(dirname "$0")" && pwd)"; PC_USB="$(cd "$PC_DIR/../.." && pwd)"
EXP_CANSERVICE=cc9ad030eb418e39387c154fca8c9b850420fa94678a5788ac07642a8742252d   # rewritten by the CANService build script
PT_REQ=/tmp/.ndg_ptimer.req; PT_PID=/tmp/.ndg_ptimer.pid; PT_STF=/tmp/.ndg_ptimer_status; PT_JSON=/tmp/.ndg_ptimer.json
pst(){ echo "$(date +%H:%M:%S 2>/dev/null) $*" > "$PT_STF"; }
PC_SESS=$(cat /tmp/.ndg_session_dir 2>/dev/null); [ -d "$PC_SESS" ] || PC_SESS="$(cat /tmp/.ndg_stick_dir 2>/dev/null)"; [ -d "$PC_SESS" ] || PC_SESS="$PC_USB"
PC_LOG=$(cat /tmp/.ndg_ptimer.logpath 2>/dev/null)
case "$PC_LOG" in "$PC_SESS"/PRECOND_*.log) ;; *) _t=$(date +%Y%m%d-%H%M%S 2>/dev/null); case "$_t" in 19700101*|"") _t="up$(cut -d. -f1 /proc/uptime)s";; esac
  PC_LOG="$PC_SESS/PRECOND_$_t.log"; : >> "$PC_LOG"; echo "$PC_LOG" > /tmp/.ndg_ptimer.logpath;; esac
pnote(){ echo "$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null) [$(basename "$0")] $*" >> "$PC_LOG"; echo "$*"; }
# the running timer (CANService precond-timer), if any
pt_running(){ p=$(cat "$PT_PID" 2>/dev/null); [ -n "$p" ] || return 1
  case "$(tr '\0' ' ' 2>/dev/null < /proc/$p/cmdline)" in *CANService*precond-timer*) echo "$p"; return 0;; esac; return 1; }
# stage bin/CANService (must be a real file named CANService) on a RAM tmpfs that is not noexec; check its sha256
pc_stage(){
  # CAN transmit logs every frame to the stick (dev/AGENTS.md): no start once it has been pulled
  [ -f /tmp/.ndg_nousb ] && { pst "error: the stick has been removed - CAN transmit needs it for its frame log; plug it back in"; return 5; }
  CSD=""; for c in /run /tmp; do fs=""; o=""
    while read -r _d mp t opts _r; do [ "$mp" = "$c" ] && { fs="$t"; o="$opts"; }; done < /proc/mounts
    [ "$fs" = tmpfs ] || continue; case ",$o," in *,noexec,*) ;; *) CSD="$c/.ndg_canservice_bin"; break;; esac; done
  [ -n "${NDG_PC_STAGE_TEST:-}" ] && CSD="$NDG_PC_STAGE_TEST"
  [ -n "$CSD" ] || { pst "error: no exec-capable tmpfs"; pnote "REFUSED: no exec-capable tmpfs"; return 4; }
  CS_BIN="$CSD/CANService"
  if [ "$(sha256sum "$CS_BIN" 2>/dev/null | cut -c1-64)" != "$EXP_CANSERVICE" ]; then
    mkdir -p "$CSD" && chmod 700 "$CSD" && cp "$PC_USB/bin/CANService" "$CS_BIN" && chmod 700 "$CS_BIN" || { pst "error: cannot stage the sender"; return 4; }
    got=$(sha256sum "$CS_BIN" 2>/dev/null | cut -c1-64)
    [ "$got" = "$EXP_CANSERVICE" ] || { rm -f "$CS_BIN"; pst "error: sender checksum mismatch"; pnote "REFUSED: CANService sha256 $got != $EXP_CANSERVICE"; return 4; }
  fi; return 0; }
# a hub pick: newest atime among /tmp/.ndg_tap/aa/<KEY>_<v> (the page reads the file it picked), else the saved setting
pc_pick(){ _b=-1; _v=""; for f in /tmp/.ndg_tap/aa/"$1"_*; do [ -f "$f" ] || continue; _a=$(stat -c %X "$f" 2>/dev/null || echo 0)
    [ "$_a" -gt "$_b" ] 2>/dev/null && { _b=$_a; _v=${f##*/$1_}; }; done
  _v=$(printf '%s' "$_v" | tr -cd '0-9'); [ -n "$_v" ] || _v=$(sed -n "s/^$1=\([0-9]*\).*/\1/p" /tmp/.ndg_settings.conf 2>/dev/null | head -n 1)
  printf '%s' "${_v:-$2}"; }
