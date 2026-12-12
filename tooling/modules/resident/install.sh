#!/bin/sh
# MENU-HIDE: 1   (not a hub button yet: run by hand, after the owner has approved the install)
# Install THIS build as resident NDG: it then starts from /rw_data/ndg at every boot, without a stick.
# PERSISTENT WRITE: /rw_data/ndg/* and one systemd drop-in in /etc (the root filesystem is remounted rw for that one file).
# Updating = running this again from a newer build (the previous build is kept as build.old).
# Turn off: touch /rw_data/ndg/disabled (next boot).   Remove: sh /rw_data/ndg/uninstall.sh
set -u
SRC=$(cd "$(dirname "$0")/../.." && pwd)          # the build root (stick folder or the RAM copy)
D=/rw_data/ndg
DROPIN_DIR=/etc/systemd/system/ApplicationLauncher.service.d; DROPIN=$DROPIN_DIR/40-ndg-resident.conf
say(){ echo "resident install: $*"; }
die(){ say "FAILED: $*"; exit 1; }
put(){ cat > "$1.new.$$" && sync && mv -f "$1.new.$$" "$1" && sync; }
[ "$(id -u)" = 0 ] || die "needs root"
[ -f "$SRC/payload.sh" ] && [ -f "$SRC/modules/resident/boot.sh" ] || die "not a build with the resident module: $SRC"
FW=$(head -n 1 /etc/version.txt 2>/dev/null | tr -cd 'A-Za-z0-9._-' | head -c 40); [ -n "$FW" ] || die "no /etc/version.txt"
VER=$(sed -n 's/^NDG_VER=\([0-9A-Za-z.:_-]*\)$/\1/p' "$SRC/ndg-build.conf" 2>/dev/null | head -n 1)
_need=$(cd "$SRC" && du -sk payload.sh ndg_runner.sh modules payloads bin homescreen-pages 2>/dev/null | awk '{k+=$1} END{print k+0}')
_free=$(df -Pk /rw_data 2>/dev/null | tail -n 1 | sed 's/  */ /g' | cut -d' ' -f4)
[ "${_free:-0}" -gt $(( _need * 3 + 4096 )) ] 2>/dev/null || die "/rw_data free ${_free:-?} KB, need about $(( _need * 3 )) KB"
say "build $SRC (NDG ${VER:-?}, ${_need} KB) on firmware $FW"

mkdir -p "$D" || die "mkdir $D"
rm -rf "$D/build.new"; mkdir -p "$D/build.new" || die "mkdir build.new"
( cd "$SRC" && mkdir -p payloads && cp -a payload.sh ndg_runner.sh modules payloads bin homescreen-pages "$D/build.new"/ ) || die "copy failed"
for c in ndg-build.conf ndg-settings.default.conf ndg-support.conf; do [ -f "$SRC/$c" ] && cp "$SRC/$c" "$D/build.new"/; done
sync
rm -rf "$D/build.old"; [ -d "$D/build" ] && mv "$D/build" "$D/build.old"; mv "$D/build.new" "$D/build" || die "rename failed"
sync
cp "$D/build/modules/resident/boot.sh" "$D/boot.sh.new" && mv -f "$D/boot.sh.new" "$D/boot.sh" && chmod 755 "$D/boot.sh"
cp "$D/build/modules/resident/uninstall.sh" "$D/uninstall.sh.new" && mv -f "$D/uninstall.sh.new" "$D/uninstall.sh" && chmod 755 "$D/uninstall.sh"
# settings: keep the car's own; first install seeds them from the stick's (or the defaults)
if [ ! -f "$D/ndg-settings.conf" ]; then
  if [ -f "$SRC/ndg-settings.conf" ]; then cp "$SRC/ndg-settings.conf" "$D/ndg-settings.conf"; else cp "$D/build/ndg-settings.default.conf" "$D/ndg-settings.conf"; fi
fi
printf 'FW=%s\nVER=%s\nDATE=%s\nSRC=%s\n' "$FW" "${VER:-?}" "$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null)" "$SRC" | put "$D/installed.conf"
echo 0 | put "$D/bootcount"
rm -f "$D/disabled"
sh -n "$D/boot.sh" && sh -n "$D/build/modules/resident/start.sh" && sh -n "$D/build/payload.sh" || die "syntax check failed (drop-in NOT written)"

RW=0
if ! touch /etc/.ndg-resident.$$ 2>/dev/null; then mount -o remount,rw / || die "remount rw failed"; RW=1; else rm -f /etc/.ndg-resident.$$; fi
mkdir -p "$DROPIN_DIR"
printf '[Service]\nExecStartPre=-/rw_data/ndg/boot.sh\n' | put "$DROPIN"; chmod 644 "$DROPIN"
[ "$RW" = 1 ] && mount -o remount,ro / || true
systemctl daemon-reload 2>/dev/null || true
systemctl show ApplicationLauncher.service -p ExecStartPre 2>/dev/null | grep -q /rw_data/ndg/boot.sh && say "drop-in active" || say "WARNING: drop-in not visible in systemctl show"
grep -q ' / ext4 ro' /proc/mounts && say "root filesystem is read-only again" || grep ' / ' /proc/mounts
say "installed; resident NDG starts at the next boot. Off: touch $D/disabled   Remove: sh $D/uninstall.sh"
