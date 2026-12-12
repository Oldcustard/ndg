#!/bin/sh
# MENU-HIDE: 1   (started by boot.sh as the transient unit ndg-resident)
# Resident NDG session: run this build without a stick.
# - A 32 MB tmpfs (/tmp/.ndg_home) stands in for the stick: the build is copied there, logs stay there (RAM, capped).
# - ndg-settings.conf there is a link to /rw_data/ndg/ndg-settings.conf, so hub choices survive reboots.
# - /tmp/.ndg_nousb is set for the whole session: modules treat it as "no stick" (CAN transmit, CAN/screen recording and
#   recon refuse; logs go to RAM). A stick plugged later attaches as the log store (payload.sh, attach mode).
# - This process stays alive: systemd stops a transient unit's leftover processes when its main process exits.
D=/rw_data/ndg; H=/tmp/.ndg_home; NL=/tmp/.ndg_nolog
up(){ cut -d' ' -f1 /proc/uptime; }
is_mnt(){ grep -q " $1 " /proc/mounts 2>/dev/null; }
mkdir -p "$H" "$NL"
is_mnt "$H"  || mount -t tmpfs -o size=32m,mode=0755 ndghome "$H"
is_mnt "$NL" || mount -t tmpfs -o size=4m,mode=0755 ndgnolog "$NL"
mkdir -p "$H/logs"; RL="$H/logs/resident.log"
log(){ echo "@ $(up) $*" >> "$RL"; }
log "resident start pid=$$ ver=$(sed -n 's/^VER=//p' "$D/installed.conf" 2>/dev/null) boot#=$(cat "$D/bootcount" 2>/dev/null)"
echo $$ > /tmp/.ndg_resident
# never two NDGs: a stick NDG that claimed first (or already ran this boot) wins; we stand down (not a fault)
sleep 1
_c=$(cat /tmp/.ndg_stick_claim 2>/dev/null)
if { [ -n "$_c" ] && kill -0 "$_c" 2>/dev/null; } || [ -f /tmp/.ndg_stick_dir ]; then
  rm -f /tmp/.ndg_resident; log "a stick NDG is running this boot - resident stands down"
  echo 0 > "$D/bootcount.tmp" && mv -f "$D/bootcount.tmp" "$D/bootcount"; sync
  while :; do sleep 3600; done
fi
touch /tmp/.ndg_nousb
# stage the build in RAM (8 MB); never run from /rw_data
( cd "$D/build" && cp -a . "$H"/ ) || { log "copy of the build FAILED - not starting"; while :; do sleep 3600; done; }
rm -f "$H/ndg-settings.conf"; ln -s "$D/ndg-settings.conf" "$H/ndg-settings.conf"
log "build staged in $H"
( cd "$H" && NDG_RESIDENT=1 NDG_NO_RT=1 exec sh ./payload.sh ) </dev/null >>"$RL" 2>&1
log "payload.sh returned rc=$?"
# health: Home reached and the session got as far as the runner, by 120 s uptime -> reset the crash-loop counter
while [ "$(up | cut -d. -f1)" -lt 120 ]; do sleep 5; done
# start-up notice evidence (the boot hook armed it): the overlay READS its mark files, so a changed atime = it ran
for m in loaded pressed; do
  t0=$(cat /tmp/.ndg_sbc/mark_$m.t0 2>/dev/null); t1=$(stat -c %x /tmp/.ndg_sbc/mark_$m 2>/dev/null)
  [ -n "$t0" ] && { [ "$t0" != "$t1" ] && log "startup notice overlay $m: YES ($t1)" || log "startup notice overlay $m: NO"; }
done
S=$(ls -td "$H"/logs/*/ 2>/dev/null | head -n 1)
if pidof AppHomeScreen >/dev/null 2>&1 && grep -q "runner started" "${S}session.log" 2>/dev/null; then
  echo 0 > "$D/bootcount.tmp" && mv -f "$D/bootcount.tmp" "$D/bootcount"; sync; log "healthy: boot counter reset"
else log "NOT healthy at 120 s (AppHomeScreen=$(pidof AppHomeScreen) session=${S:-none}): boot counter kept at $(cat "$D/bootcount" 2>/dev/null)"; fi
# stay alive (systemd stops the unit's processes when this exits) and keep the RAM logs bounded: the turn-by-turn frame
# log (CANTX_*.log + its .out) grows a few MB per hour of guidance; any session log file above 4 MB keeps its newest 1 MB.
while :; do
  sleep 60
  for f in "$H"/logs/*/*.log "$H"/logs/*/*.log.out; do
    [ -f "$f" ] || continue; sz=$(wc -c < "$f" 2>/dev/null); [ "${sz:-0}" -gt 4194304 ] || continue
    { echo "### trimmed by resident start.sh at $(date '+%H:%M:%S' 2>/dev/null): kept the newest 1 MB of $sz bytes"; tail -c 1048576 "$f"; } > "$f.new" 2>/dev/null \
      && cat "$f.new" > "$f"; rm -f "$f.new"; log "trimmed $f ($sz bytes -> 1 MB)"
  done
done
