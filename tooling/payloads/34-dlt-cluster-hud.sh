#!/bin/sh
# MENU-TITLE: Logs: what the built-in nav sends to the cluster / HUD
# MENU-DESC: READ-ONLY. Saves the head unit's own log (DLT) lines in which the navigation app talks to the instrument cluster or the head-up display. Tap right AFTER a drive in which the CAR'S OWN navigation was guiding, then bring the stick back.
# Why: the D-Bus tap (hu_can_tx.log) only sees the two MICOM methods. The navigation app logs every cluster / HUD send by
# function name, so this is the complete list of what it does on a real route - and whether any of it targets the HUD.
D=$(cd "$(dirname "$0")" && pwd)
echo "### DLT: navigation -> cluster / HUD   uptime $(cut -d' ' -f1 /proc/uptime 2>/dev/null) s"
echo "### newest first; lines that name a cluster/HUD send, the cluster frame builder, or the HUD"
N=0
for f in $(ls -t /log_data/dltlog/* 2>/dev/null | head -n 6); do
  N=$((N+1)); echo; echo "== [$N] $f ($(date -r "$f" '+%Y-%m-%d %H:%M:%S' 2>/dev/null))"
  if command -v dlt-convert >/dev/null 2>&1; then
    dlt-convert -a "$f" 2>/dev/null | grep -a -E 'sendCluster|sendHUD|HUD|FrameCluster|ClusterUpdate|sendNaviNomal|sendClusterTurn|TBTList|LaneInfoData' \
      | grep -a -v -E 'CCANProvider|ProcessHUData' | sed 's/^\(.\{0,220\}\).*/\1/' | uniq -c | tail -n 120
  else
    echo "(no dlt-convert on this unit: raw strings)"
    strings "$f" 2>/dev/null | grep -a -E 'sendCluster|sendHUD|HUD|FrameCluster|ClusterUpdate|sendNaviNomal|TBTList|LaneInfoData' \
      | grep -a -v -E 'CCANProvider|ProcessHUData' | sed 's/^\(.\{0,220\}\).*/\1/' | sort | uniq -c | sort -rn | head -n 120
  fi
done
echo; echo "### done: $N file(s)"
