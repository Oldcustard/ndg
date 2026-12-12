#!/bin/sh
# MENU-HIDE: 1   (installed to /rw_data/ndg/boot.sh; run by systemd as ApplicationLauncher's ExecStartPre)
# Resident NDG boot hook. MUST return at once: ApplicationLauncher waits for it.
# It only checks the off-switches and hands over to a transient unit; it never waits for anything.
# Off-switches: /rw_data/ndg/disabled (any reason), firmware changed since install, 3 unhealthy boots in a row.
D=/rw_data/ndg
[ -f "$D/disabled" ] && exit 0
[ -f "$D/build/payload.sh" ] || exit 0
off(){ echo "$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null) $*" > "$D/disabled.tmp" 2>/dev/null && mv -f "$D/disabled.tmp" "$D/disabled"; sync; exit 0; }
want=$(sed -n 's/^FW=//p' "$D/installed.conf" 2>/dev/null | head -n 1)
got=$(head -n 1 /etc/version.txt 2>/dev/null | tr -cd 'A-Za-z0-9._-' | head -c 40)
[ -n "$want" ] && [ "$want" = "$got" ] || off "firmware changed (installed on ${want:-?}, now ${got:-?})"
n=$(cat "$D/bootcount" 2>/dev/null | tr -cd 0-9); n=${n:-0}
[ "$n" -ge 3 ] && off "3 boots in a row without a healthy session (crash-loop guard)"
echo $((n+1)) > "$D/bootcount.tmp" && mv -f "$D/bootcount.tmp" "$D/bootcount"
# Start-up notice: bind its overlay HERE, before the launcher starts any app (a few ms: sed + bind mounts). From the
# session it would be too late (AppStandbyClock starts ~3 s, the build is staged ~4 s). payload.sh sees the binds and skips.
SC=$(sed -n 's/^STARTUP_CONFIRM=\([0-9]*\).*/\1/p' "$D/ndg-settings.conf" 2>/dev/null | head -n 1)
[ "${SC:-1}" != 0 ] && [ -f "$D/build/modules/startup-confirm/arm.sh" ] && NDG_LOG=/dev/null sh "$D/build/modules/startup-confirm/arm.sh" </dev/null >/dev/null 2>&1
systemd-run --no-block --quiet --unit=ndg-resident /bin/sh "$D/build/modules/resident/start.sh" </dev/null >/dev/null 2>&1
exit 0
