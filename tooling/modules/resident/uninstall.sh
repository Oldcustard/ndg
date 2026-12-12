#!/bin/sh
# MENU-HIDE: 1   (installed as /rw_data/ndg/uninstall.sh)
# Remove resident NDG completely: the drop-in, then /rw_data/ndg. A running session is ended by the next reboot.
DROPIN=/etc/systemd/system/ApplicationLauncher.service.d/40-ndg-resident.conf
RW=0
if ! touch /etc/.ndg-resident-uninstall.$$ 2>/dev/null; then mount -o remount,rw / && RW=1; else rm -f /etc/.ndg-resident-uninstall.$$; fi
rm -f "$DROPIN"; sync
[ "$RW" = 1 ] && mount -o remount,ro / || true
systemctl daemon-reload 2>/dev/null || true
cd / && rm -rf /rw_data/ndg; sync
echo "resident NDG removed (reboot to end the running session)"
