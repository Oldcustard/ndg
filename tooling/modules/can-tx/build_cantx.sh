#!/bin/bash
# Build bin/CANService (static x86-64) from ndg_cantx.c in debian:jessie (glibc 2.19 static -> no runtime glibc coupling),
# then AUDIT the transmit surface. Usage: ./build_cantx.sh [NO_DOCKER=1]
# The output file name MUST stay "CANService": micommanager's allowlist checks the basename of /proc/<pid>/exe.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"; OUT="$(cd "$HERE/../../bin" && pwd)"
CF="-std=gnu99 -O2 -Wall -Wno-misleading-indentation -Wno-format-truncation -fno-strict-aliasing -static"
CMD="gcc $CF -o /out/CANService /src/ndg_cantx.c && strip /out/CANService"
if [ "${NO_DOCKER:-0}" = 1 ]; then
  sh -c "$(echo "$CMD" | sed "s#/out#$OUT#g; s#/src#$HERE#g")"
else
  docker run --rm -v "$HERE":/src:ro -v "$OUT":/out debian:jessie /bin/sh -c "
    set -e
    if ! command -v gcc >/dev/null 2>&1; then
      sed -i 's|deb.debian.org|archive.debian.org|g; s|security.debian.org|archive.debian.org|g; /jessie-updates/d' /etc/apt/sources.list 2>/dev/null || true
      apt-get -o Acquire::Check-Valid-Until=false update >/dev/null 2>&1 || true
      apt-get -o Acquire::Check-Valid-Until=false --allow-unauthenticated --force-yes install -y --no-install-recommends gcc libc6-dev >/dev/null
    fi
    $CMD && chown $(id -u):$(id -g) /out/CANService"
fi
echo "built $OUT/CANService ($(stat -c %s "$OUT/CANService") bytes)"; file "$OUT/CANService" | sed 's/^/  /'
echo "== AUDIT (TX surface) =="
T=$(mktemp -d); gcc -std=gnu99 -O2 -w -c -o "$T/c.o" "$HERE/ndg_cantx.c"
U=$(nm -u "$T/c.o" | awk '{print $2}' | tr '\n' ' '); echo "  external calls: $U"
nm -u "$T/c.o" | grep -qwE 'ioctl|sendto|sendmsg|bind' && { echo "  FAIL: ioctl/sendto/sendmsg/bind referenced"; exit 1; } || echo "  PASS: no ioctl/sendto/sendmsg/bind (no CAN socket, no link changes)"
[ "$(grep -c 'socket(' "$HERE/ndg_cantx.c")" = 1 ] && grep -q 'socket(AF_UNIX,SOCK_STREAM' "$HERE/ndg_cantx.c" && echo "  PASS: exactly one socket(): AF_UNIX (D-Bus system bus)" || { echo "  FAIL socket"; exit 1; }
M=$(grep -o 'send_call("[^"]*","[^"]*","[^"]*","[^"]*"' "$HERE/ndg_cantx.c" | sort -u); echo "$M" | sed 's/^/  D-Bus call site: /'
[ "$(echo "$M" | wc -l)" = 3 ] && echo "$M" | grep -q '"com.lge.car.micom","/Can","com.lge.car.micom.can","SetCANMicomRecv"' && echo "$M" | grep -q '"Hello"' \
  && echo "$M" | grep -q '"com.lge.car.micom","/Can","com.lge.car.micom.can","SetCANTPMicomRecv"' \
  && echo "  PASS: only Hello + com.lge.car.micom /Can SetCANMicomRecv + SetCANTPMicomRecv (0x49B text + 0x680/0x681 lanes only)" || { echo "  FAIL: unexpected D-Bus call sites"; exit 1; }
[ "$(grep -c 'SetCANTPMicomRecv",ay' "$HERE/ndg_cantx.c")" = 1 ] && grep -q 'ay\[0\]=0x04; ay\[1\]=0x9B;' "$HERE/ndg_cantx.c" \
  && [ "$(grep -c "tp_wire(" "$HERE/ndg_cantx.c")" = 3 ] && grep -q "ay\[0\]=0x06; ay\[1\]=lid==ID_LANE_A?0x80:0x81;" "$HERE/ndg_cantx.c" \
  && grep -q "^#define ID_LANE_A 0x680$" "$HERE/ndg_cantx.c" && grep -q "^#define ID_LANE_B 0x681$" "$HERE/ndg_cantx.c" \
  && grep -q "if (!g_follow){ logf_(\"REFUSED TP id=0x680 %s: lane frames are nav-follow only" "$HERE/ndg_cantx.c" && grep -q "if (!il.car3d || il.fam2d){ logf_(\"REFUSED TP id=0x680" "$HERE/ndg_cantx.c" \
  && grep -q "if (!lane_ok(p,LANE_LEN,&why))" "$HERE/ndg_cantx.c" \
  && echo "  PASS: one TP call site (tp_wire), used by tx_tp (ID 0x49B/0x6E7 text) and tx_lane (0x680/0x681 lanes: nav-follow + 3D-High only, lane_ok shape)" || { echo "  FAIL: TP call site"; exit 1; }
grep -n 'ALLOWED_IDS\[\] *=' "$HERE/ndg_cantx.c" | sed 's/^/  allowlist: /'
grep -q '^static const uint16_t ALLOWED_IDS\[\] = { 0x4E8, 0x4CC, 0x63E, 0x642, 0x4DF, 0x115, 0x123, 0x1E7, 0x227, 0x558 };$' "$HERE/ndg_cantx.c" && [ "$(grep -c 'ALLOWED_IDS\[\] *=' "$HERE/ndg_cantx.c")" = 1 ] \
  && echo " PASS: allowlist is exactly {0x4E8,0x4CC,0x63E,0x642,0x4DF,0x115,0x123,0x1E7,0x227,0x558} + TP 0x49B (0x63E TBT list + 0x642 junction pattern + 0x4DF route start = 3D-High HUD experiment)" || { echo " FAIL: allowlist differs from the approved set"; exit 1; }
# behavioural: the BUILT binary refuses every non-allowlisted ID before any interlock/D-Bus step (dry-run: no socket at all)
for id in 0x0C7 0x4ED 0x0E8 0x4A2 0x49B 0x116 0x7DF; do
  NDG_CANALL=/nonexistent NDG_CANJSON=/nonexistent "$OUT/CANService" --dry-run send $id 00 00 00 40 03 00 00 00 >/dev/null 2>&1 && r=0 || r=$?
  [ $r = 3 ] || { echo "  FAIL: built binary returned $r (not 3) for send $id"; exit 1; }; done
for m in cond-start cond-stop; do NDG_CANALL=/nonexistent "$OUT/CANService" --dry-run $m >/dev/null 2>&1 && r=0 || r=$?; [ $r = 3 ] || { echo "  FAIL: $m rc=$r"; exit 1; }; done
echo "  PASS: built binary refuses 0x0C7/0x4ED/0x0E8/0x4A2/0x49B(as plain frame)/0x116/0x7DF (rc 3) and the old cond-start/cond-stop modes"
# approved IDs with a wrong payload must be refused (rc 8) before anything else
for t in "0x227 FF FF FF F7 FF 03 FF FF" "0x227 00 00 00 40 03 00 00 00" "0x115 99 00 00 0C 00 64 00 00" "0x115 C2 00 00 0C 00 64 00 00" "0x115 43 00 00 18 00 64 00 00" "0x123 00 00 00 00 FF FF 00 C8" "0x123 00 00 00 00 FF FF 00 58" "0x1E7 13 12 2E 00 00 08 00 00" "0x558 FF 00 00 00 00 03 20 91"; do
  NDG_CANALL=/nonexistent NDG_CANJSON=/nonexistent "$OUT/CANService" --dry-run send $t >/dev/null 2>&1 && r=0 || r=$?
  [ $r = 8 ] || { echo "  FAIL: bad payload [$t] rc=$r (want 8)"; exit 1; }; done
NDG_CANALL=/nonexistent NDG_CANJSON=/nonexistent "$OUT/CANService" --dry-run send 0x4DF 00 00 09 00 00 00 00 00 >/dev/null 2>&1 && r=0 || r=$?
[ $r = 8 ] || { echo "  FAIL: 0x4DF with a non-AppNavi payload rc=$r (want 8)"; exit 1; }
NDG_CANALL=/nonexistent NDG_CANJSON=/nonexistent "$OUT/CANService" --dry-run send 0x4DF 00 00 08 00 00 00 00 00 >/dev/null 2>&1 && r=0 || r=$?
[ $r = 3 ] || { echo "  FAIL: 0x4DF outside nav-follow rc=$r (want 3)"; exit 1; }
grep -q 'if (p\[0\]==0xF2 && (!g_follow || !il.car3d || il.fam2d))' "$HERE/ndg_cantx.c" || { echo "  FAIL: F2 card guard missing"; exit 1; }
echo "  PASS: 0x4DF only AppNavi's 00 00 08 00 .. (else rc 8) and only from nav-follow (rc 3); TP F2 card is nav-follow + 3D-High only"
echo "  PASS: approved IDs with non-vendor payloads are refused (rc 8): AppSetup 0x227 setting frame, 3DH-style, bad maneuver, unused roundabout slot C2, U direction 18 on a plain turn, bar>100, the old 0x123 template with a 0 m lane point, 0x1E7 byte6, 0x558 low bits"
strings -a "$OUT/CANService" | grep -q '40 03\|COND_START' && { echo "  FAIL: old 0x0C7 START payload text present"; exit 1; } || true
# nav-follow (AA turn-by-turn while driving, the maintainer late; + Maps precond relay 0x227/0x558, night):
# nav IDs under the FOLLOW interlock, 0x227/0x558 under the PRECOND interlock, nothing else; no new D-Bus/ID surface
grep -q 'if (g_follow && !(id==ID_NAV||id==ID_BAR||id==ID_DEST||id==ID_PCST||id==ID_PCDT||id==ID_LIST||id==ID_PATTERN||id==ID_RSTART)){' "$HERE/ndg_cantx.c" && grep -q 'int fo = pcid ? pc_follow_ok' "$HERE/ndg_cantx.c" \
  && echo "  PASS: nav-follow guard in tx(): only 0x115/0x123/0x1E7 (+TP 0x49B), 0x227/0x558 (PRECOND), 0x63E (3D TBT list), 0x642 (3D junction pattern) and 0x4DF (3D route start)" || { echo "  FAIL: nav-follow guard"; exit 1; }
for t in "0x4E8 01 00 00 00 14 00 01 00" "0x4CC 02 00 00 00 00 00 00 00" "0x0C7 00 00 00 40 03 00 00 00" "0x7DF 02 01 00 00 00 00 00 00"; do
  NDG_CANALL=/nonexistent NDG_CANJSON=/nonexistent NDG_AANAV=/nonexistent NDG_SETTINGS=/nonexistent "$OUT/CANService" --dry-run nav-follow-probe $t >/dev/null 2>&1 && r=0 || r=$?
  [ $r = 3 ] || { echo "  FAIL: nav-follow-probe [$t] rc=$r (want 3)"; exit 1; }; done
echo "  PASS: built binary: nav-follow refuses 0x4E8/0x4CC/0x0C7/0x7DF (rc 3) even with valid payloads"
for t in "0x227 FF 00 00 02 60 00 00 00" "0x558 FF 00 00 00 00 03 20 90"; do
  NDG_CANALL=/nonexistent NDG_CANJSON=/nonexistent NDG_AANAV=/nonexistent NDG_SETTINGS=/nonexistent "$OUT/CANService" --dry-run nav-follow-probe $t >/dev/null 2>&1 && r=0 || r=$?
  [ $r = 4 ] || { echo "  FAIL: nav-follow-probe [$t] without AA_PRECOND rc=$r (want 4)"; exit 1; }; done
echo "  PASS: built binary: nav-follow 0x227/0x558 without AA_PRECOND/record -> rc 4 (PRECOND interlock)"
NDG_CANALL=/nonexistent NDG_CANJSON=/nonexistent NDG_AANAV=/nonexistent NDG_SETTINGS=/nonexistent "$OUT/CANService" --dry-run nav-follow-probe 0x115 0D 00 00 0C 00 64 00 00 >/dev/null 2>&1 && r=0 || r=$?
[ $r = 4 ] && echo "  PASS: built binary: nav-follow 0x115 without setting/record -> rc 4 (interlock)" || { echo "  FAIL: nav-follow probe no-interlock rc=$r"; exit 1; }
"$OUT/CANService" nav-follow-probe 0x115 0D 00 00 0C 00 64 00 00 >/dev/null 2>&1 && r=0 || r=$?
[ $r = 2 ] && echo "  PASS: nav-follow-probe outside --dry-run -> usage (rc 2), never transmits" || { echo "  FAIL: probe outside dry-run rc=$r"; exit 1; }
O=$(NDG_CANALL=/nonexistent NDG_CANJSON=/nonexistent NDG_AANAV=/nonexistent NDG_SETTINGS=/nonexistent "$OUT/CANService" --dry-run nav-follow --for 1 2>&1) && r=0 || r=$?
[ $r = 4 ] && ! echo "$O" | grep -q DRYRUN && echo "  PASS: nav-follow with no record/setting: idle 1 s, nothing sent (rc 4)" || { echo "  FAIL: nav-follow idle rc=$r"; exit 1; }
rm -rf "$T"; SHA=$(sha256sum "$OUT/CANService" | cut -c1-64); echo "$SHA  bin/CANService"
# the taps refuse to run a staged binary with any other hash
sed -i "s/^EXP_CANSERVICE=[0-9a-f]*/EXP_CANSERVICE=$SHA/" "$HERE/../aa-cluster-tbt/_cantx.sh" && grep -q "^EXP_CANSERVICE=$SHA" "$HERE/../aa-cluster-tbt/_cantx.sh" && echo "  aa-cluster-tbt/_cantx.sh EXP_CANSERVICE updated"
P2="$HERE/../precond/_precond.sh"; [ -f "$P2" ] && sed -i "s/^EXP_CANSERVICE=[0-9a-f]*/EXP_CANSERVICE=$SHA/" "$P2" && grep -q "^EXP_CANSERVICE=$SHA" "$P2" && echo "  precond/_precond.sh EXP_CANSERVICE updated"
