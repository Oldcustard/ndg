#!/bin/bash
# HOST tests for bin/CANService. Everything runs with --dry-run: no D-Bus socket is opened, nothing is sent anywhere.
# Interlock inputs are REAL: the on-car capture (parked, EPB on, READY) replayed through bin/ndg_canrx,
# then mutated per test case. Usage: ./test_cantx.sh   (exit 0 = all pass)
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"; BIN="$HERE/../../bin"; S="$BIN/CANService"
CAP="${CAP:-$HERE/../../../../extras/test-captures/parked.can_capture.txt}"
T=$(mktemp -d /tmp/cantx_test.XXXX); trap 'rm -rf "$T"' EXIT
pass=0; fail=0
ok(){ pass=$((pass+1)); echo "  PASS  $*"; }; ko(){ fail=$((fail+1)); echo "  FAIL  $*"; }
NDG_CANALL=$T/base_all.json NDG_CANDB=$T/db.json NDG_SRCCONF=/nonexistent "$BIN/ndg_canrx" --replay "$CAP" "$T/base_can.json" || { echo "replay failed"; exit 1; }
# mk <name> <python mutation of a (canall) and j (can.json)>  -> $T/<name>_all.json + _can.json, mtimes = now
mk(){ python3 -I - "$T" "$1" "$2" <<'EOF'
import json,sys
T,name,mut=sys.argv[1:4]
a=json.load(open(T+'/base_all.json')); j=json.load(open(T+'/base_can.json'))
j['CARCODE']='AX'   # the capture is the Inster's; payload.sh supplies the car type on the car (ndg_canrx reads it)
def setrow(bus,id,hexs=None,age=None,drop=False):
    for r in list(a['R']):
        if r[0]==bus and r[1]==id:
            if drop: a['R'].remove(r); return
            if hexs is not None: r[6]=hexs
            if age is not None: r[5]=age
exec(mut)
json.dump(a,open(T+'/'+name+'_all.json','w'),separators=(',',':')); json.dump(j,open(T+'/'+name+'_can.json','w'),separators=(',',':'))
j['CARFAM']='3DH'; j['CARCODE']='NE'   # <name>_i5: the same data on a non-Inster car (the Ioniq 5 test IDs 0x4E8/0x4CC are refused on a 2D car)
json.dump(a,open(T+'/'+name+'_i5_all.json','w'),separators=(',',':')); json.dump(j,open(T+'/'+name+'_i5_can.json','w'),separators=(',',':'))
EOF
}
printf 'TRY_UNTESTED=1\nTRY_3D_CAN=1\n' > "$T/3d.conf" # the *_i5 (3D-High) cases: both opt-ins unless a test sets NDG_SETTINGS
run(){ c=$1; shift; [ "$c" != stale ] && [ "$c" != stale_i5 ] && touch "$T/${c}_all.json" "$T/${c}_can.json"
  _ns=${NDG_SETTINGS:-}; case "$c" in *_i5) [ -z "$_ns" ] && _ns=$T/3d.conf;; esac
  NDG_SETTINGS=${_ns:-/nonexistent} NDG_CANALL=$T/${c}_all.json NDG_CANJSON=$T/${c}_can.json "$S" --dry-run "$@" > "$T/out" 2>&1; echo $?; }
mk parked   "pass"
mk moving   "setrow(1,'4F1','27140800F1000000'); setrow(1,'386','2001200120012001')"
mk crawl    "setrow(1,'386','0100000000000000')"
mk epboff   "setrow(1,'490','01000820000000F3'); setrow(1,'394','00C00000FF831898')"
mk tcsonly  "setrow(1,'394','00C00000FF831898')"
mk nocan1   "setrow(1,'490',drop=True)"
mk agedrow  "setrow(1,'4F1',age=2500)"
mk spd56e   "setrow(0,'56E','000607D900001E00')"
mk lowsoc   "j['SOC']=15.0"
mk warm     "j['AMB']=24"
mk notemp   "j['AMB_OK']=0"
mk stale    "pass"; touch -d '-5 seconds' "$T/stale_all.json" "$T/stale_can.json" "$T/stale_i5_all.json" "$T/stale_i5_can.json"

echo "== 1. allowlist (hard-coded; widened evening: +0x115 0x123 0x1E7 0x227 0x558, TP 0x49B) =="
mk not2d "j['CARFAM']='3DH'"
for id in 0x4A2 0x7DF 0x100 0x0E8 0x14E8 0x4E9 0x4ED 0x116 0x49B; do
  rc=$(run parked send $id 00 00 00 00 00 00 00 00); [ "$rc" = 3 ] && grep -q "REFUSED" "$T/out" && ! grep -q DRYRUN "$T/out" && ok "send $id refused (rc 3)" || ko "send $id rc=$rc $(cat "$T/out")"; done
for pl in "00 00 00 40 03 00 00 00" "00 00 00 E0 07 00 00 00" "00 00 00 00 00 00 00 00" "FF 00 00 40 03 00 00 00"; do
  rc=$(run parked send 0x0C7 $pl); [ "$rc" = 3 ] && grep -q 'NOT IN HARD-CODED ALLOWLIST' "$T/out" && ! grep -q DRYRUN "$T/out" \
    && ok "0x0C7 [$pl] REFUSED (rc 3, not in allowlist; was the Fidel10 START/IDLE/STOP set)" || ko "0x0C7 [$pl] rc=$rc $(cat "$T/out")"; done
for m in cond-start cond-stop; do rc=$(run parked $m); [ "$rc" = 3 ] && ! grep -q DRYRUN "$T/out" && ok "old mode '$m' refused (rc 3), nothing sent" || ko "$m rc=$rc $(cat "$T/out")"; done
rc=$(run parked send 0x4CC 01 00 00 00 00 00 00 00); [ "$rc" = 8 ] && ok "0x4CC payload != 02.. refused (rc 8)" || ko "0x4CC payload rc=$rc"
rc=$(run parked send 0x4E8 05 00 00 00 00 00 00 00); [ "$rc" = 8 ] && ok "0x4E8 unit 5 refused (rc 8)" || ko "0x4E8 unit rc=$rc"
rc=$(run parked_i5 send 0x4E8 01 00 00 00 14 00 01 00); [ "$rc" = 0 ] && grep -q 'ay=\[04 E8 08 01 00 00 00 14 00 01 00\]' "$T/out" && ok "send 0x4E8 accepted when parked (non-Inster car)" || ko "send 0x4E8 rc=$rc $(cat "$T/out")"
for t in "0x4E8 01 00 00 00 14 00 01 00" "0x4CC 02 00 00 00 00 00 00 00"; do
  rc=$(run parked send $t); [ "$rc" = 3 ] && ! grep -q DRYRUN "$T/out" && grep -q 'Ioniq 5 test ID on an Inster (CARFAM 2D)' "$T/out" && ok "Inster (2D): Ioniq 5 test frame [$t] refused (rc 3; 0x4E8 is the Inster's radio-text ID)" || ko "2D block [$t] rc=$rc $(cat "$T/out")"; done
rc=$(run parked cluster-clear); [ "$rc" = 3 ] && ! grep -q DRYRUN "$T/out" && ok "Inster (2D): cluster-clear (0x4E8) refused too" || ko "2D clear rc=$rc"

echo "== 2. parked interlock (real capture, mutated) =="
for c in tcsonly nocan1; do # : EPB applied alone, or standstill+pbrake alone, now counts as parked (wheels+Vanz still 0)
  rc=$(run ${c}_i5 send 0x4E8 01 00 00 00 14 00 01 00); [ "$rc" = 0 ] && ok "$c -> allowed (one parking-brake source is enough, wheels/speed 0)" || ko "$c rc=$rc $(cat "$T/out")"; done
mk nobrake "setrow(1,'490','01000820000000F3'); setrow(1,'394','00000000FF831898')"
for c in moving crawl epboff nobrake agedrow spd56e stale; do
  rc=$(run ${c}_i5 send 0x4E8 01 00 00 00 14 00 01 00); [ "$rc" = 4 ] && ! grep -q DRYRUN "$T/out" && ok "$c -> refused: $(grep -o 'NOT PARKED.*' "$T/out" | cut -c1-150)" || ko "$c rc=$rc $(cat "$T/out")"; done
rc=$(NDG_CANALL=/nonexistent NDG_CANJSON=/nonexistent "$S" --dry-run cluster-clear >"$T/out" 2>&1; echo $?); [ "$rc" = 4 ] && grep -q NO-DATA "$T/out" && ok "no ndg_canrx data -> refused" || ko "nodata rc=$rc"
rc=$(run parked check); [ "$rc" = 0 ] && grep -q "PARKED" "$T/out" && ok "check on the real parked capture: $(sed -n 2p "$T/out" | cut -c1-160)" || ko "check rc=$rc $(cat "$T/out")"
# env override is ignored without --dry-run: point it at a parked fixture and run check (sends nothing) -> it must read /tmp/.ndg_can*.json instead
rc=$(NDG_CANALL=$T/parked_all.json NDG_CANJSON=$T/parked_can.json "$S" check >"$T/out" 2>&1; echo $?)
grep -q "/tmp/.ndg_can" "$T/out" && ok "NDG_CAN* override ignored outside --dry-run (reads /tmp paths)" || { [ -f /tmp/.ndg_can.json ] && echo "  SKIP  override test (host has /tmp/.ndg_can.json)" || ko "override honoured outside dry-run: $(cat "$T/out")"; }

echo "== 4. exact dry-run bytes =="
rc=$(run parked_i5 cluster-clear); [ "$(grep -c 'ay=\[04 E8 08 00 00 00 00 00 00 0F 00\]' "$T/out")" = 2 ] && ok "cluster-clear = 2x 04 E8 08 00 00 00 00 00 00 0F 00" || ko "clear $(cat "$T/out")"
rc=$(run parked_i5 cluster 235 5 1 1 --hold 1); grep -o 'ay=\[[0-9A-F ]*\]' "$T/out" | sort | uniq -c > "$T/b"
grep -q 'ay=\[04 E8 08 51 00 00 00 EB 00 01 00\]' "$T/b" && grep -q 'ay=\[04 CC 08 02 00 00 00 00 00 00 00\]' "$T/b" && grep -q '2 ay=\[04 E8 08 00 00 00 00 00 00 0F 00\]' "$T/b" \
  && ok "cluster 235.5 km flag1: 04 E8 08 51 00 00 00 EB 00 01 00 + 04 CC 08 02 00.. then 2x clear" || ko "cluster $(cat "$T/b")"
rc=$(run parked stop-all); [ "$rc" = 0 ] && [ "$(grep -c 'ay=\[01 15 08 08 00 00 00 00 00 00 F0\]' "$T/out")" = 2 ] && ! grep -q 'ay=\[02 27\|ay=\[00 C7' "$T/out" \
  && ok "stop-all on the Inster (2D) = 2x 0x115 nav CLEAR (+bar 0), never a precond cancel" || ko "stop-all $(cat "$T/out")"
rc=$(run not2d stop-all); [ "$rc" = 0 ] && ! grep -q DRYRUN "$T/out" && ok "stop-all on a 3D car without opt-ins sends nothing" || ko "stop-all not2d $(cat "$T/out")"
rc=$(run parked_i5 stop-all); [ "$rc" = 0 ] && [ "$(grep -c 'ay=\[04 E8 08 00 00 00 00 00 00 0F 00\]' "$T/out")" -ge 2 ] && ok "stop-all on an opted-in 3D-High car clears 0x4E8" || ko "stop-all i5 rc=$rc $(grep -E 'DRYRUN|REFUSED' "$T/out")"

echo "== 4b. Inster nav -> cluster (MurzzZ encoder) =="
rc=$(run parked send 0x115 0D 00 00 0C 00 64 00 00); [ "$rc" = 0 ] && grep -q 'ay=\[01 15 08 0D 00 00 0C 00 64 00 00\]' "$T/out" && ok "MurzzZ example 'right turn 100 m near' 0D 00 00 0C 00 64 00 00 accepted" || ko "115 example rc=$rc $(cat "$T/out")"
rc=$(run parked send 0x1E7 13 12 2E 00 00 08 09 00); [ "$rc" = 0 ] && ok "MurzzZ example 0x1E7 8.3 km 12:34 accepted" || ko "1E7 rc=$rc $(cat "$T/out")"
rc=$(run not2d send 0x115 0D 00 00 0C 00 64 00 00); [ "$rc" = 3 ] && grep -q 'CARFAM 2D' "$T/out" && ! grep -q DRYRUN "$T/out" && ok "0x115 refused when the car is not 2D (rc 3)" || ko "115 not2d rc=$rc $(cat "$T/out")"
mk kona2d "j['CARCODE']='OS'"; mk nocode "j['CARCODE']=''"
rc=$(run kona2d send 0x115 0D 00 00 0C 00 64 00 00); [ "$rc" = 3 ] && grep -q 'CARCODE AX' "$T/out" && ! grep -q DRYRUN "$T/out" && ok "0x115 refused on a 2D car that is not an Inster (Kona OS, rc 3)" || ko "115 kona2d rc=$rc $(cat "$T/out")"
echo "TRY_UNTESTED=1" > "$T/tryonly.conf"
rc=$(NDG_SETTINGS=$T/tryonly.conf run parked_i5 send 0x115 0D 00 00 0C 00 64 00 00); [ "$rc" = 3 ] && ! grep -q DRYRUN "$T/out" && ok "3D-High + TRY_UNTESTED only (no TRY_3D_CAN): 0x115 refused (rc 3)" || ko "3d tryonly rc=$rc $(cat "$T/out")"
rc=$(run parked_i5 send 0x1E7 13 12 2E 00 00 08 09 00); grep -q 'DRYRUN.*ay=\[04 E8 08 31 12 2E FF 08 00 60 00\]' "$T/out" && grep -q '3D-THEORY 0x1E7 -> 0x4E8' "$T/out" && ok "3D-High + both opt-ins: 0x1E7 translated to 0x4E8 (nibbles swapped, distance LE, d6 mirrored, d3 = last icon, FF before any)" || ko "3d 1E7 rc=$rc $(grep -E 'DRYRUN|REFUSED|THEORY' "$T/out")"
rc=$(run parked_i5 send 0x115 0D 00 00 0C 00 64 00 00); grep -q 'DRYRUN.*ay=\[04 CC 08 0D 00 00 0C 64 00 00 00\]' "$T/out" && grep -q '3D-THEORY 0x115 -> 0x4CC' "$T/out" && ok "3D-High: 0x115 near right 100 m -> 0x4CC LE (64 00)" || ko "3d 115 near rc=$rc $(grep -E 'DRYRUN|REFUSED|THEORY' "$T/out")"
rc=$(run parked_i5 send 0x115 43 00 00 0C 02 58 00 00); grep -q 'DRYRUN.*ay=\[04 CC 08 43 00 00 FF 58 02 F0 00\]' "$T/out" && ok "3D-High: 0x115 far right 600 m -> 0x4CC LE + d3=FF + d6=F0" || ko "3d 115 farm rc=$rc $(grep -E 'DRYRUN|REFUSED|THEORY' "$T/out")"
rc=$(run parked_i5 send 0x115 46 00 00 24 00 01 10 05); grep -q 'DRYRUN.*ay=\[04 CC 08 46 00 00 FF 01 00 F1 50\]' "$T/out" && ok "3D-High: 0x115 far left 1.5 km -> 0x4CC LE + d6 F1 (car-checked) + tenth 50" || ko "3d 115 km rc=$rc $(grep -E 'DRYRUN|REFUSED|THEORY' "$T/out")"
rc=$(run parked_i5 send 0x115 08 00 00 00 00 00 00 F0); grep -q 'DRYRUN.*ay=\[04 CC 08 08 00 00 00 00 00 00 00\]' "$T/out" && ok "3D-High: 0x115 clear -> 0x4CC 08 00 00 00 00 00 00 00" || ko "3d 115 clr rc=$rc $(grep -E 'DRYRUN|REFUSED|THEORY' "$T/out")"
rc=$(run parked_i5 send 0x123 FF FF FF 00 FF FF 00 19); grep -q 'DRYRUN.*ay=\[06 40 08 FF FF FF 00 FF FF FF 19\]' "$T/out" && ok "3D-High: 0x123 bar 25 % -> 0x640 FF FF FF 00 FF FF FF 19 (d6 FF, car-checked)" || ko "3d 123 rc=$rc $(grep -E 'DRYRUN|REFUSED|THEORY' "$T/out")"
rc=$(run parked_i5 send 0x123 FF FF FF C0 FF FF FF 00); grep -q 'DRYRUN.*ay=\[06 40 08 FF FF FF 00 FF FF FF 00\]' "$T/out" && ok "3D-High: 0x123 idle -> 0x640 FF FF FF 00 FF FF FF 00 (AppNavi's own idle)" || ko "3d 123 idle rc=$rc $(grep -E 'DRYRUN|REFUSED|THEORY' "$T/out")"
echo "TRY_UNTESTED=1" > "$T/try.conf"
rc=$(NDG_SETTINGS=$T/try.conf run kona2d send 0x115 0D 00 00 0C 00 64 00 00); [ "$rc" = 0 ] && grep -q 'DRYRUN.*0x115' "$T/out" && grep -q 'UNTESTED 2D/3DL car' "$T/out" && ok "Kona (2D) + TRY_UNTESTED=1: 0x115 allowed, logged as an untested 2D car" || ko "115 kona2d try rc=$rc $(cat "$T/out")"
rc=$(NDG_SETTINGS=$T/try.conf run not2d send 0x115 0D 00 00 0C 00 64 00 00); [ "$rc" = 3 ] && ! grep -q DRYRUN "$T/out" && ok "3D-High car + TRY_UNTESTED=1: still refused (rc 3)" || ko "115 not2d try rc=$rc $(cat "$T/out")"
rc=$(run nocode send 0x1E7 13 12 2E 00 00 08 09 00); [ "$rc" = 3 ] && ! grep -q DRYRUN "$T/out" && ok "0x1E7 refused when the car type is unknown (rc 3)" || ko "1E7 nocode rc=$rc $(cat "$T/out")"
rc=$(run moving send 0x115 0D 00 00 0C 00 64 00 00); [ "$rc" = 4 ] && ! grep -q DRYRUN "$T/out" && ok "0x115 refused while moving (rc 4)" || ko "115 moving rc=$rc"
rc=$(run parked nav 7 100 0 0 0 0 --hold 1); grep -q 'ay=\[01 15 08 0D 00 00 0C 00 64 00 00\]' "$T/out" && grep -q 'ay=\[01 23 08 FF FF FF 00 FF FF 00 19\]' "$T/out" && grep -q 'ay=\[01 15 08 08 00 00 00 00 00 00 F0\]' "$T/out" \
  && ok "nav right 100 m: 0x115 0D..0C 00 64, bar 25 %, then CLEAR" || ko "nav100 $(cat "$T/out")"
rc=$(run parked nav 2 1500 0 0 0 0 --hold 1); grep -q 'ay=\[01 15 08 46 00 00 24 00 01 10 05\]' "$T/out" && grep -q 'ay=\[01 23 08 FF FF FF 00 FF FF 00 00\]' "$T/out" \
  && ok "nav left 1.5 km: far type 46, dir 24, 1 km unit + tenth 5, bar off" || ko "nav1500 $(grep DRYRUN "$T/out" | head -3)"
rc=$(run parked nav 7 100 1 0 0 0 --hold 1); grep -q 'SetCANTPMicomRecv ay=\[04 9B 13 F0 4E 00 44 00 47 00 20 00 74 00 65 00 73 00 74 00 00 00 \]' "$T/out" && ok "street text 'NDG test' via SetCANTPMicomRecv 0x49B F0 + UTF-16LE + 00 00" || ko "tp $(grep TP "$T/out"; grep SetCANTP "$T/out")"

echo "== 4c. Inster preconditioning (vendor AppNavi frames) =="
rc=$(run parked send 0x227 FF 00 00 02 60 00 00 00); [ "$rc" = 0 ] && ok "0x227 station on route ultra-fast (vendor) accepted" || ko "227 rc=$rc"
rc=$(run parked send 0x227 FF FF FF F7 FF 03 FF FF); [ "$rc" = 8 ] && ok "0x227 AppSetup SETTING frame refused (rc 8: the mode setting is never touched)" || ko "227 setting rc=$rc"
rc=$(run parked send 0x227 FF 00 00 01 60 00 00 00); [ "$rc" = 8 ] && ok "0x227 status 1 with a connector refused" || ko "227 st1c3 rc=$rc"
rc=$(run parked send 0x558 FF 00 00 00 00 03 20 90); [ "$rc" = 0 ] && ok "0x558 25 km / 18 min (vendor example 03 20 90) accepted" || ko "558 rc=$rc"
rc=$(run parked precond-stop); grep -q 'ay=\[02 27 08 FF 00 00 00 00 00 00 00\]' "$T/out" && grep -q 'ay=\[05 58 08 FF 00 00 00 00 FF FF F8\]' "$T/out" && ok "precond-stop = 0x227 cancel 0/0 + 0x558 invalid" || ko "pcstop $(cat "$T/out")"
( for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24; do touch "$T/parked_all.json" "$T/parked_can.json"; sleep 0.5; done ) & TP=$!
rc=$(run parked precond 2 2 25 18 2 10); kill $TP 2>/dev/null
[ "$(grep -c 'ay=\[02 27 08 FF 00 00 02 40 00 00 00\]' "$T/out")" = 1 ] && [ "$(grep -c 'ay=\[05 58 08 FF 00 00 00 00 03 20 90\]' "$T/out")" -ge 4 ] && grep -q 'ay=\[02 27 08 FF 00 00 00 00 00 00 00\]' "$T/out" \
  && ok "precond 10 s: ONE 0x227 (station DC), 0x558 every 2 s ($(grep -c 'ay=\[05 58 08 FF 00 00 00 00 03 20 90\]' "$T/out")x), then vendor CANCEL" || ko "precond run $(grep -c DRYRUN "$T/out") $(tail -3 "$T/out")"

echo "== 4d. Inster preconditioning LIVE update (precond-params re-reads the page's picks; START again = UPDATE token) =="
PD=$T/pcparams; mkdir -p "$PD"
for g in pk3 pk2 pk1 pk0 pt3 pt2 pt1 pt0; do for k in 0 1 2 3 4 5 6 7 8 9; do echo p > "$PD/${g}_$k"; done; done
for k in 0 1 2 3; do echo p > "$PD/pc_$k"; done; for k in 1 2; do echo p > "$PD/ps_$k"; done
for k in 1 2 5 10; do echo p > "$PD/pp_$k"; done; for k in 1 2 5 10 20; do echo p > "$PD/pd_$k"; done; for k in 0 5 30; do echo p > "$PD/pr_$k"; done
pk(){ for f in "$@"; do cat "$PD/$f" >/dev/null; sleep 0.02; done; }     # what the page does: READ = pick (atime)
if mount | grep -q " $(df -P "$PD" | awk 'NR==2{print $6}') .*noatime"; then echo "  SKIP  live update (host fs is noatime)"; else
sleep 0.05; pk ps_2 pc_2 pk3_0 pk2_0 pk1_2 pk0_5 pt3_0 pt2_0 pt1_1 pt0_8 pp_1 pd_1 pr_0
UPD=$T/pc_update; rm -f "$UPD"
( for i in $(seq 1 40); do touch "$T/parked_all.json" "$T/parked_can.json"; sleep 0.3; done ) & TP=$!
NDG_CANALL=$T/parked_all.json NDG_CANJSON=$T/parked_can.json NDG_PCUPD=$UPD "$S" --dry-run precond-params "$PD" > "$T/out" 2>&1 & CP=$!
sleep 2.6; pk pk1_0 pk0_8 pt1_0 pt0_8                       # km 25 -> 8, min 18 -> 8 (page +/- taps while running)
sleep 2.0; pk pc_3                                          # connector DC -> ultra
sleep 1.6; pk ps_1 pc_3; echo tokBAD > "$UPD"               # invalid combination (status 1 + connector) + START again -> ignored
sleep 1.6; pk pd_2 pc_0; echo tok42 > "$UPD"                # valid now (status 1 / none) + START again -> UPDATE, timer restarted
sleep 2.0; kill -TERM $CP; wait $CP; kill $TP 2>/dev/null
o=$T/out; st(){ grep -o 'ay=\[02 27 08 FF 00 00 0. .0' "$o" | sed 's/ay=\[02 27 08 FF 00 00 //' | tr '\n' ',' ; }
[ "$(st)" = "02 40,02 60,01 00,00 00," ] && ok "live: 0x227 only on start / connector change / status change, then the cancel on STOP: $(st)" || ko "live 0x227 sequence $(st)"
[ "$(grep -c 'ay=\[02 27 08 FF 00 00 00 00' "$o")" = 1 ] && ! awk '/ay=\[02 27 08 FF 00 00 00 00/{c=1} c && /ay=\[02 27 08 FF 00 00 0[12]/{exit 0} END{exit 1}' "$o" \
  && ok "live: no cancel before STOP (km/min/connector changes never send the vendor cancel)" || ko "live: cancel mid-run"
grep -q 'precond live: 0x558 now 8 km / 8 min (was 25 / 18)' "$o" && grep -q 'ay=\[05 58 08 FF 00 00 00 00 01 00 40\]' "$o" \
  && ! awk '/ay=\[05 58 08 FF 00 00 00 00 01 00 40/{c=1} c && /ay=\[05 58 08 FF 00 00 00 00 03 20 90/{exit 0} END{exit 1}' "$o" \
  && ok "live: km/min re-read -> next 0x558 = 8 km / 8 min (01 00 40), the old 25/18 is never sent again" || ko "live km/min $(grep -E 'live|05 58' "$o" | head)"
a=$(awk '/0x558 now 8 km/{f=1;next} f && /ay=\[05 58 08 FF 00 00 00 00 01 00 40/{print "x"; exit} f && /ay=\[02 27/{print "227"; exit}' "$o")
[ "$a" = x ] && ok "live: a km/min change sends a 0x558 (no 0x227 in between)" || ko "live: km/min change followed by $a"
grep -q 'precond live: UPDATE tokBAD ignored: parameter files out of range' "$o" && ok "live: invalid picks (status 1 + connector) + START again -> ignored, run keeps its values" || ko "live bad $(grep -E 'live' "$o")"
grep -q 'precond live: UPDATE tok42 (START again #1): status 1 conn 0 8 km / 8 min, 0x558 every 1 s, timer restarted: 120 s more' "$o" && ok "live: START again = UPDATE (re-read incl. duration 2 min, timer restarted), no cancel" || ko "live upd $(grep -E 'live' "$o")"
n1=$(awk '/ay=\[02 27 08 FF 00 00 01 00/{c=1} c && /ay=\[05 58/{n++} END{print n+0}' "$o")
[ "$(grep -c 'ay=\[05 58 08 FF 00 00 00 00 FF FF F8\]' "$o")" = 2 ] && [ "$n1" = 2 ] && ok "live: status 1 (no station) -> ONE 0x558 invalid, no periodic km/min; STOP adds the vendor invalid" || ko "live st1 n1=$n1 $(grep -c 'FF FF F8' "$o")"
grep -o 't+ *[0-9]*ms\] DRYRUN would send SetCANMicomRecv ay=\[0. .. ' "$o" | sed 's/t+ *\([0-9]*\)ms.*ay=\[\(0. ..\) /\1 \2/' > "$T/t"
python3 -I - "$T/t" <<'EOF' && ok "live: rate limits hold (0x558 >= 1000 ms, 0x227 >= 500 ms, any >= 40 ms apart)" || ko "live rate"
import sys
rows=[l.split(' ',1) for l in open(sys.argv[1]) if l.strip()]; t=[int(r[0]) for r in rows]; ids=[r[1].strip() for r in rows]
per={}
for ti,i in zip(t,ids): per.setdefault(i,[]).append(ti)
g=lambda v:min([b-a for a,b in zip(v,v[1:])] or [99999])
print("    frames",len(t),"min gap any",g(t),"0x558",g(per.get('05 58',[])),"0x227",g(per.get('02 27',[])))
sys.exit(0 if g(t)>=40 and g(per.get('05 58',[]))>=999 and g(per.get('02 27',[]))>=499 else 1)
EOF
fi
rc=$(run parked precond 1 2 5 5 1 10); [ "$rc" = 8 ] && ok "precond CLI: status 1 with a connector still refused (rc 8)" || ko "cli st1c2 rc=$rc"

echo "== 5. rate limiting (timestamps from the dry-run scheduler) =="
rc=$(run parked_i5 cluster-clear); grep -o 't+ *[0-9]*ms\] DRYRUN' "$T/out" | grep -o '[0-9]*' > "$T/t"
python3 -I - "$T/t" <<'EOF' && ok "cluster-clear: the 2 frames of 0x4E8 are >= 200 ms apart (per-ID 5 Hz cap): $(tr '\n' ' ' < "$T/t")" || ko "clear gaps $(tr '\n' ' ' < "$T/t")"
import sys; t=[int(x) for x in open(sys.argv[1])]; g=[b-a for a,b in zip(t,t[1:])]; print("    gaps",g); sys.exit(0 if len(t)==2 and min(g)>=200 and max(g)<260 else 1)
EOF
( for i in 1 2 3 4 5 6 7 8 9 10; do touch "$T/parked_i5_all.json" "$T/parked_i5_can.json"; sleep 0.5; done ) & TP=$!
rc=$(run parked_i5 --rate 9 cluster 7 0 1 F --hold 3); kill $TP 2>/dev/null; grep -o 't+ *[0-9]*ms\] DRYRUN would send SetCANMicomRecv ay=\[0. .. ' "$T/out" | sed 's/t+ *\([0-9]*\)ms.*ay=\[\(0. ..\) /\1 \2/' > "$T/t"
python3 -I - "$T/t" <<'EOF' && ok "hold at --rate 9 (clamped to 5 Hz): every frame >= 40 ms apart, 0x4E8/0x4CC each >= 200 ms apart" || ko "hold rate"
import sys
rows=[l.split(' ',1) for l in open(sys.argv[1]) if l.strip()]; t=[int(r[0]) for r in rows]; ids=[r[1].strip() for r in rows]
g=[b-a for a,b in zip(t,t[1:])]
per={}
for ti,i in zip(t,ids): per.setdefault(i,[]).append(ti)
pg={i:min(b-a for a,b in zip(v,v[1:])) for i,v in per.items() if len(v)>1}
print("    frames",len(t),"min gap any",min(g),"min gap per id",pg)
sys.exit(0 if min(g)>=40 and all(x>=199 for x in pg.values()) else 1)
EOF

echo "== 6. cluster-params (atime channel) =="
P=$T/params; mkdir -p "$P"; for g in v3 v2 v1 v0 t; do for k in 0 1 2 3 4 5 6 7 8 9; do echo p > "$P/${g}_$k"; done; done
for k in 0 1 2 3 4; do echo p > "$P/u_$k"; done; for k in 0 1 2 3 4 F; do echo p > "$P/f_$k"; done
sleep 0.05; for f in v3_0 v2_1 v1_2 v0_3 t_4 u_1 f_2; do cat "$P/$f" >/dev/null; done   # what the page does (read = atime)
mount | grep -q " $(df -P "$P" | awk 'NR==2{print $6}') .*noatime" && echo "  NOTE  host fs is noatime; skipping" || {
rc=$(run parked_i5 cluster-params "$P" --hold 1); grep -q 'value 123 tenths 4 unit 1 flag 2' "$T/out" && grep -q 'ay=\[04 E8 08 41 00 00 00 7B 00 02 00\]' "$T/out" \
  && ok "param files -> value 123.4 km flag 2 -> 04 E8 08 41 00 00 00 7B 00 02 00" || ko "params $(head -3 "$T/out")"; }

echo "== 7. nav-follow: AA turn-by-turn -> cluster WHILE DRIVING (the maintainer late) =="
# rec <file> <json-overrides> : write an aa_nav.so-style record with M = now (CLOCK_MONOTONIC ms); seq == end
rec(){ python3 -I - "$1" "$2" <<'PY'
import json, sys, time
r = {"seq": 7, "T": int(time.time()*1000), "M": int(time.clock_gettime(time.CLOCK_MONOTONIC)*1000), "src": "aa", "gen": 1, "link": 1,
     "active": 1, "mv": 8, "maneuver": "right", "turn_side": "R", "distance_m": 350, "step_s": 25, "road": "Ringstraße", "dest_m": -1,
     "eta_s": -1, "eta_hhmm": "", "dest_name": "", "fmt": 1, "ev": 4, "rich": -1, "msg_age_ms": 100, "n": [1, 1, 1, 0, 0], "bad": 0, "end": 7}
r.update(json.loads(sys.argv[2] or "{}"))
open(sys.argv[1] + ".tmp", "w").write(json.dumps(r, ensure_ascii=False, separators=(",", ":")) + "\n")
import os; os.replace(sys.argv[1] + ".tmp", sys.argv[1])
PY
}
# feeder: rewrite the record every 0.4 s (like the shim's heartbeat) + keep the CAN fixtures fresh; $2 = overrides file (re-read each time)
feed(){ ( while :; do rec "$1" "$(cat "$2" 2>/dev/null)"; touch "$T"/*_all.json "$T"/*_can.json 2>/dev/null; sleep 0.4; done ) >/dev/null 2>&1 & echo $!; }
NAV=$T/nav.json; OV=$T/ov.json; ST=$T/settings.conf
export NDG_CHARGERS=$T/chargers.conf NDG_CHARGERS_RAM=$T/chargers.ram   # dry-run only overrides
fol(){ c=$1; shift; touch "$T/${c}_all.json" "$T/${c}_can.json"; NDG_CANALL=$T/${c}_all.json NDG_CANJSON=$T/${c}_can.json NDG_AANAV=$NAV NDG_SETTINGS=$ST "$S" --dry-run "$@" > "$T/out" 2>&1; echo $?; }
nfr(){ grep -c "DRYRUN" "$T/out"; }
echo "AA_CLUSTER_TBT=0" > "$ST"; echo '{}' > "$OV"; FP=$(feed "$NAV" "$OV")
rc=$(fol moving nav-follow --for 2); [ "$rc" = 4 ] && [ "$(nfr)" = 0 ] && grep -q 'idle, nothing sent: setting AA_CLUSTER_TBT=0' "$T/out" && ok "setting AA_CLUSTER_TBT=0 -> idle, nothing sent (rc 4)" || ko "setting off rc=$rc $(cat "$T/out")"
printf '# x\nAA_CLUSTER_TBT=10\n' > "$ST"; rc=$(fol moving nav-follow --for 1); [ "$(nfr)" = 0 ] && ok "AA_CLUSTER_TBT=10 is not '1' -> nothing sent" || ko "setting=10 $(cat "$T/out")"
rm -f "$ST"; rc=$(fol moving nav-follow --for 1); [ "$(nfr)" = 0 ] && ok "no settings file -> nothing sent" || ko "no settings $(cat "$T/out")"
printf 'AA_EV_MODEL=1\nAA_CLUSTER_TBT=1\n' > "$ST"
rc=$(fol moving nav-follow --for 3); grep -o 'ay=\[[0-9A-F ]*\]' "$T/out" | sort | uniq -c > "$T/b"
grep -q 'ay=\[01 15 08 0D 00 00 0C 01 5E 00 00\]' "$T/b" && grep -q 'ay=\[01 23 08 FF FF FF 00 FF FF 00 58\]' "$T/b" && grep -q 'GO - setting AA_CLUSTER_TBT=1' "$T/out" \
  && ok "WHILE MOVING (real capture: Vanz>0, wheels turning) + setting + fresh active record -> right 350 m 0D..0C 01 5E + bar 88 %" || ko "moving follow $(head -5 "$T/out")"
grep -q 'ay=\[04 9B 17 F0 52 00 69 00 6E 00 67 00 73 00 74 00 72 00 61 00 DF 00 65 00 00 00 \]' "$T/out" && ok "street from the phone 'Ringstraße' -> TP F0 UTF-16LE (ß = DF 00)" || ko "street $(grep TP "$T/out")"
[ "$(grep -c 'ay=\[01 15 08 08 00 00 00 00 00 00 F0\]' "$T/out")" = 2 ] && grep -q 'time limit -> CLEAR' "$T/out" && ok "end of run -> 2x 0x115 CLEAR + bar 0" || ko "end clear $(tail -4 "$T/out")"
[ -z "$(grep -o 'SetCANMicomRecv ay=\[.. ..' "$T/out" | grep -v 'ay=\[01 15$\|ay=\[01 23$\|ay=\[01 E7$')" ] && [ -z "$(grep -o 'SetCANTPMicomRecv ay=\[.. ..' "$T/out" | grep -v 'ay=\[04 9B$')" ] \
  && ok "only 0x115/0x123/0x1E7 + TP 0x49B ever appear ($(grep -c DRYRUN "$T/out") frames)" || ko "foreign ID in $(grep -o 'Recv ay=\[.. ..' "$T/out" | sort -u | tr '\n' ' ')"
grep -o 't+ *[0-9]*ms\] DRYRUN would send SetCAN[A-Za-z]*Recv ay=\[0. .. ' "$T/out" | sed 's/t+ *\([0-9]*\)ms.*ay=\[\(0. ..\) /\1 \2/' > "$T/t"
python3 -I - "$T/t" <<'EOF' && ok "<= 2 Hz per ID: every ID's frames >= 500 ms apart; nothing changes -> 0x115 sent ONCE, no keep-alive (AppNavi: on change only)" || ko "rate $(tr '\n' ' ' < "$T/t")"
import sys
rows=[l.split(' ',1) for l in open(sys.argv[1]) if l.strip()]; per={}
for t,i in rows: per.setdefault(i.strip(),[]).append(int(t))
pg={i:min(b-a for a,b in zip(v,v[1:])) for i,v in per.items() if len(v)>1}
print("    frames per id", {i:len(v) for i,v in per.items()}, "min gap per id", pg)
n115=len(per.get("01 15",[]))
sys.exit(0 if pg and all(x>=499 for x in pg.values()) and n115==3 and len(per.get("01 23",[]))==2 else 1)   # 1 + the 2 end clears
EOF
echo '{"active":0}' > "$OV"; sleep 0.5
rc=$(fol moving nav-follow --for 1); [ "$(nfr)" = 0 ] && grep -q 'guidance inactive' "$T/out" && ok "record active=0 (guidance ended / AA channel closed) -> nothing sent" || ko "inactive $(cat "$T/out")"
echo '{}' > "$OV"; kill $FP 2>/dev/null; wait $FP 2>/dev/null
rec "$NAV" '{}'; python3 -I -c "import json,sys;p=sys.argv[1];j=json.load(open(p));j['M']-=5000;open(p,'w').write(json.dumps(j,separators=(',',':'))+'\n')" "$NAV"
rc=$(fol moving nav-follow --for 1); [ "$(nfr)" = 0 ] && grep -q 'nav record STALE' "$T/out" && ok "record 5 s old (shim dead / AppProjection hung) -> STALE, nothing sent" || ko "stale $(cat "$T/out")"
rec "$NAV" '{"end":8}'; rc=$(fol moving nav-follow --for 1); [ "$(nfr)" = 0 ] && grep -q 'MISSING/INCOMPLETE' "$T/out" && ok "torn record (seq != end) -> ignored, nothing sent" || ko "torn $(cat "$T/out")"
rec "$NAV" '{}'; mk not2dm "setrow(1,'4F1','27140800F1000000'); j['CARFAM']='3DH'"
rc=$(fol not2dm nav-follow --for 1); [ "$(nfr)" = 0 ] && grep -q 'car NOT an Inster' "$T/out" && ok "car not 2D -> nothing sent" || ko "not2d $(cat "$T/out")"
rm -f "$NAV"; rc=$(fol moving nav-follow --for 1); [ "$(nfr)" = 0 ] && ok "no record at all (shim not loaded) -> nothing sent" || ko "no record $(cat "$T/out")"
# stop paths: guidance shown, then (a) record goes stale mid-run, (b) active -> 0, (c) SIGTERM
echo '{}' > "$OV"; FP=$(feed "$NAV" "$OV"); sleep 0.5
( sleep 1.6; kill $FP ) & rc=$(fol moving nav-follow --for 6)
awk '/would send/ && /01 15 08 0D/{s=1} /STOP -> CLEAR/{if(s) c=1} END{exit !c}' "$T/out" && grep -q 'STALE' "$T/out" && [ "$(grep -c 'ay=\[01 15 08 08 00 00 00 00 00 00 F0\]' "$T/out")" = 2 ] \
  && ok "shim stops writing mid-guidance -> after 3 s STALE -> CLEAR x2, then idle" || ko "stale mid-run $(grep -E 'STOP|GO|idle' "$T/out")"
wait 2>/dev/null; echo '{}' > "$OV"; FP=$(feed "$NAV" "$OV"); sleep 0.5
( sleep 1.5; echo '{"active":0}' > "$OV" ) & rc=$(fol moving nav-follow --for 4)
grep -q 'STOP -> CLEAR: .*guidance inactive' "$T/out" && [ "$(grep -c 'ay=\[01 15 08 08 00 00 00 00 00 00 F0\]' "$T/out")" = 2 ] && ok "phone ends guidance (active=0) mid-run -> CLEAR x2" || ko "inactive mid-run $(grep -E 'STOP|GO' "$T/out")"
echo '{}' > "$OV"; sleep 0.5
( touch "$T/moving_all.json" "$T/moving_can.json"; NDG_CANALL=$T/moving_all.json NDG_CANJSON=$T/moving_can.json NDG_AANAV=$NAV NDG_SETTINGS=$ST "$S" --dry-run nav-follow > "$T/out" 2>&1 ) & SP=$!
sleep 1.5; pkill -TERM -f "CANService --dry-run nav-follow$" ; wait $SP 2>/dev/null
grep -q 'signal -> CLEAR' "$T/out" && [ "$(grep -c 'ay=\[01 15 08 08 00 00 00 00 00 00 F0\]' "$T/out")" = 2 ] && ok "SIGTERM (unplug watchdog / STOP) -> CLEAR x2, exit" || ko "sigterm $(tail -5 "$T/out")"
grep -q 'ay=\[01 23 08 FF FF FF C0 FF FF FF 00\]' "$T/out" && ! grep -q 'ay=\[01 23 08 00 00' "$T/out" && ok "0x123 (HU_CLU_PE_07): no lane point (FF FF FF) while following, AppNavi's idle frame FF FF FF C0 FF FF FF 00 on stop: no stray '0 m' box" || ko "0x123 idle $(grep -o 'ay=\[01 23[0-9A-F ]*\]' "$T/out" | sort -u | tr '\n' ' ')"
echo "AA_CLUSTER_TBT=0" > "$ST"; sleep 0.2
( sleep 1.2; echo "AA_CLUSTER_TBT=1" > "$ST" ) & ( sleep 2.6; echo "AA_CLUSTER_TBT=0" > "$ST" ) & rc=$(fol moving nav-follow --for 4); wait
grep -q 'idle, nothing sent: setting AA_CLUSTER_TBT=0' "$T/out" && grep -q 'GO - ' "$T/out" && grep -q 'STOP -> CLEAR: setting AA_CLUSTER_TBT=0' "$T/out" && ok "toggle off -> on -> off on the hub: idle, GO, CLEAR (no restart needed)" || ko "toggle $(grep -E 'idle|GO|STOP' "$T/out")"
echo "AA_CLUSTER_TBT=1" > "$ST"
# exact encoder cases (MurzzZ s7/s8): far left 1.5 km, 900 m (metres, far), 901 m (0.9 km), 400 m (far), 399 m, unsupported, rich with destination
cx(){ echo "$1" > "$OV"; sleep 0.5; fol moving nav-follow --for 1 >/dev/null; grep -q "ay=\[$2\]" "$T/out" && ok "$3" || ko "$3: $(grep -o 'ay=\[[0-9A-F ]*\]' "$T/out" | sort -u | tr '\n' ' ')"; }
cx '{"mv":7,"distance_m":1500}'   '01 15 08 46 00 00 24 00 01 10 05' "left 1.5 km -> far type 46, dir 24, 1 km + tenth 5"
cx '{"mv":8,"distance_m":900}'    '01 15 08 43 00 00 0C 03 84 00 00' "900 m -> metres (MurzzZ: km only ABOVE 900), far type 43"
cx '{"mv":8,"distance_m":901}'    '01 15 08 43 00 00 0C 00 00 10 09' "901 m -> 0.9 km"
cx '{"mv":5,"distance_m":400}'    '01 23 08 FF FF FF 00 FF FF 00 00' "400 m -> far (bar off)"
cx '{"mv":5,"distance_m":399}'    '01 15 08 0D 00 00 2A 01 8F 00 00' "399 m slight left -> near 0D dir 2A"
cx '{"mv":25,"distance_m":120}'   '01 15 08 19 00 00 24 00 78 00 00' "fork left 120 m -> 19 .. 24"
cx '{"mv":4,"distance_m":2000}'   '01 15 08 AD 00 00 0C 00 02 10 00' "keep right 2 km -> far fork AD .. 0C"
cx '{"mv":11,"distance_m":50}'    '01 15 08 1F 00 00 24 00 32 00 00' "U-turn left 50 m -> 1F .. 24"
cx '{"mv":36,"distance_m":3000}'  '01 15 08 41 00 00 00 00 03 10 00' "straight 3 km -> 41 .. 00"
cx '{"mv":32,"distance_m":200}'   '01 15 08 02 00 00 00 00 00 00 F0' "roundabout WITHOUT the phone's exit angle -> no arrow (route frame 02, never a substitute arrow)"
cx '{"mv":12,"distance_m":200}'   '01 15 08 02 00 00 00 00 00 00 F0' "right U-turn (MurzzZ rejects) -> no arrow (route frame 02)"
cx '{"mv":8,"distance_m":-1}'     '01 15 08 02 00 00 00 00 00 00 F0' "unknown distance -> no invented distance, no arrow (route frame 02)"
cx '{"mv":8,"distance_m":250,"dest_m":8300,"eta_hhmm":"12:34","dest_name":"Fast charger"}' '01 E7 08 13 0C 22 00 00 08 09 00' "destination 8.3 km ETA 12:34 -> MurzzZ example 13 12 2E 00 00 08 09 00"
grep -q 'SetCANTPMicomRecv ay=\[04 9B 1C F4 00 46 00 61 00 73 00 74 00' "$T/out" && ok "destination name -> TP F4 00 + UTF-16LE" || ko "dest name $(grep TP "$T/out")"
cx '{"mv":8,"distance_m":250,"dest_m":950,"eta_hhmm":"","eta_s":-1}' '01 15 08 0D 00 00 0C 00 FA 00 00' "destination without any ETA -> no 0x1E7 (no invented time)"
grep -q 'ay=\[01 E7 08 [0-9]' "$T/out" && ko "0x1E7 sent without ETA" || ok "  (no 0x1E7 with data in that run; only AppNavi's end-of-route invalid frame at the end)"
cx '{"mv":8,"distance_m":250,"road":"Ein sehr sehr langer Straßenname mit vielen Zeichen über 38"}' '01 15 08 0D 00 00 0C 00 FA 00 00' "long street name"
L49=$(grep -o 'SetCANTPMicomRecv ay=\[04 9B ..' "$T/out" | head -1 | awk '{print $NF}'); [ -n "$L49" ] && [ $((16#$L49)) -le 80 ] && ok "long street capped at $((16#$L49)) B (<= 80, still tp_ok)" || ko "TP length $L49"
kill $FP 2>/dev/null; wait $FP 2>/dev/null
# the parked hand-test modes are unchanged: still refused while moving
rc=$(run moving nav 7 100 0 0 0 0 --hold 1); [ "$rc" = 4 ] && ! grep -q DRYRUN "$T/out" && ok "hand-test 'nav' still PARKED-only (refused while moving, rc 4)" || ko "nav moving rc=$rc"
rc=$(run parked nav-follow-probe 0x4E8 01 00 00 00 14 00 01 00); [ "$rc" = 3 ] && ! grep -q DRYRUN "$T/out" && ok "nav-follow policy refuses non-nav 0x4E8 (rc 3)" || ko "probe 0x4E8 rc=$rc"
for t in "0x227 FF 00 00 02 60 00 00 00" "0x558 FF 00 00 00 00 03 20 90"; do
  rc=$(NDG_SETTINGS=/nonexistent run parked nav-follow-probe $t); [ "$rc" = 4 ] && ! grep -q DRYRUN "$T/out" && grep -q 'PRECOND-RELAY interlock: setting AA_PRECOND=0' "$T/out" && ok "nav-follow 0x227/0x558 need the PRECOND interlock: AA_PRECOND unset -> refused [$t] (rc 4)" || ko "probe [$t] rc=$rc $(cat "$T/out")"; done

echo "== 7b. Maps -> preconditioning relay WHILE DRIVING (the maintainer night; AA_PRECOND) =="
pcs(){ grep -c 'DRYRUN would send SetCANMicomRecv ay=\[02 27' "$T/out"; }; pcd(){ grep -c 'DRYRUN would send SetCANMicomRecv ay=\[05 58' "$T/out"; }
CHG='{"dest_m":42300,"eta_s":1500,"dest_name":"IONITY Testvale","dests":"IONITY Testvale","ndest":1,"dchg":"350/30000/-1"}'   # the phone marks it (destination field 2)
echo "$CHG" > "$OV"; FP=$(feed "$NAV" "$OV"); sleep 0.5
printf 'AA_CLUSTER_TBT=0\nAA_PRECOND=0\n' > "$ST"; rc=$(fol moving nav-follow --for 2); [ "$(nfr)" = 0 ] && ok "AA_PRECOND=0 (and TBT off) -> nothing sent while guiding to a charger" || ko "pc off $(cat "$T/out")"
printf 'AA_PRECOND=1\n' > "$ST"; rc=$(fol moving nav-follow --for 7)
grep -q 'ay=\[02 27 08 FF 00 00 02 60 00 00 00\]' "$T/out" && [ "$(pcs | head -1)" -ge 2 ] && grep -q "status 2 conn 3 (route to 'IONITY Testvale', 42 km / 25 min; the phone's charging-station field (350 kW))" "$T/out" \
  && ok "AA_PRECOND=1, MOVING, destination 'IONITY Testvale' -> 0x227 status 2 conn 3 once (+ the cancel at the end)" || ko "relay start $(grep -E 'precond|DRYRUN' "$T/out" | head)"
[ "$(grep -c 'ay=\[02 27 08 FF 00 00 02 60' "$T/out")" = 1 ] && ok "status frame sent ONCE per route (vendor), not repeated" || ko "status repeats $(grep -c '02 27 08 FF 00 00 02 60' "$T/out")"
python3 -I -c "
k,m=42,25; d=[0xFF,0,0,0,0,k>>3,((k&7)<<5)|((m>>5)&0x1F),(m&0x1F)<<3]; print(' '.join('%02X'%x for x in d))" > "$T/e"
grep -q "ay=\[05 58 08 $(cat "$T/e")\]" "$T/out" && [ "$(grep -c "ay=\[05 58 08 $(cat "$T/e")\]" "$T/out")" = 2 ] && ok "0x558 42 km / 25 min every 5.1 s (2 in 7 s) [$(cat "$T/e")]" || ko "0x558 $(grep 05\ 58 "$T/out")"
grep -q 'ay=\[02 27 08 FF 00 00 00 00 00 00 00\]' "$T/out" && grep -q 'ay=\[05 58 08 FF 00 00 00 00 FF FF F8\]' "$T/out" && grep -q 'precond-relay CANCEL.*time limit' "$T/out" && ok "end of run -> vendor CANCEL 0x227 0/0 + 0x558 invalid" || ko "end cancel $(tail -4 "$T/out")"
[ -z "$(grep -o 'SetCANMicomRecv ay=\[.. ..' "$T/out" | grep -v 'ay=\[02 27$\|ay=\[05 58$')" ] && [ "$(grep -c SetCANTPMicomRecv "$T/out")" = 0 ] && ok "TBT off -> ONLY 0x227/0x558 appear" || ko "foreign $(grep -o 'Recv ay=\[.. ..' "$T/out" | sort -u | tr '\n' ' ')"
echo '{"dest_m":12000,"eta_s":900,"dest_name":"Tesco Westville"}' > "$OV"; sleep 0.5; rc=$(fol moving nav-follow --for 2)
[ "$(nfr)" = 0 ] && grep -q "(not a charger)" "$T/out" && ok "AA_PRECOND=1, destination 'Tesco Westville' -> not a charger, nothing sent" || ko "non-charger $(cat "$T/out")"
printf 'AA_PRECOND=2\nAA_PRECOND_CONN=2\n' > "$ST"; rc=$(fol moving nav-follow --for 2)
grep -q 'ay=\[02 27 08 FF 00 00 02 40 00 00 00\]' "$T/out" && ok "AA_PRECOND=2 (any destination) + AA_PRECOND_CONN=2 -> status 2 conn 2 for 'Tesco Westville'" || ko "mode 2 $(grep -E 'precond' "$T/out" | head -3)"
echo '{"dest_m":-1,"eta_s":-1,"dest_name":""}' > "$OV"; sleep 0.5; rc=$(fol moving nav-follow --for 2)
[ "$(nfr)" = 0 ] && grep -q 'destination UNKNOWN' "$T/out" && ok "no destination distance/ETA from the phone -> nothing sent (no invented values)" || ko "no dest $(cat "$T/out")"
# stop paths: setting off -> immediate cancel; guidance ends -> cancel after the 10 s grace; SIGTERM -> cancel
printf 'AA_PRECOND=1\n' > "$ST"; echo "$CHG" > "$OV"; sleep 0.5
( sleep 1.5; echo 'AA_PRECOND=0' > "$ST" ) & rc=$(fol moving nav-follow --for 4); wait
awk '/02 27 08 FF 00 00 02 60/{s=NR} /02 27 08 FF 00 00 00 00 00 00 00/{if(s) c=NR} END{exit !c}' "$T/out" && grep -q 'CANCEL.*setting off' "$T/out" && ok "hub toggle off mid-route -> vendor CANCEL at once" || ko "toggle off $(grep -E 'precond' "$T/out")"
printf 'AA_PRECOND=1\n' > "$ST"; echo "$CHG" > "$OV"; sleep 0.5
( sleep 1.5; echo '{"active":0}' > "$OV" ) & rc=$(fol moving nav-follow --for 14); wait
c=$(grep -n 'CANCEL.*guidance ended' "$T/out" | head -1); [ -n "$c" ] && ok "guidance ends -> CANCEL after the 10 s grace (a phone hiccup does not cancel)" || ko "grace $(grep -E 'precond' "$T/out")"
python3 -I - "$T/out" <<'EOF' && ok "grace measured: cancel >= 10 s after guidance ended" || ko "grace timing"
import re,sys
L=open(sys.argv[1]).read().splitlines(); t=lambda l:int(re.search(r't\+ *(\d+)ms',l).group(1))
h=[t(l) for l in L if 'precond-relay: hold' in l and 'inactive' in l]; c=[t(l) for l in L if 'CANCEL' in l and 'guidance ended' in l]
sys.exit(0 if h and c and c[0]-h[0]>=9900 else 1)
EOF
echo "$CHG" > "$OV"; sleep 0.5
( touch "$T/moving_all.json" "$T/moving_can.json"; NDG_CANALL=$T/moving_all.json NDG_CANJSON=$T/moving_can.json NDG_AANAV=$NAV NDG_SETTINGS=$ST "$S" --dry-run nav-follow > "$T/out" 2>&1 ) & SP=$!
sleep 1.5; pkill -TERM -f "CANService --dry-run nav-follow$" ; wait $SP 2>/dev/null
grep -q 'CANCEL.*SIGTERM' "$T/out" && grep -q 'ay=\[02 27 08 FF 00 00 00 00 00 00 00\]' "$T/out" && ok "SIGTERM (unplug / stop) -> vendor CANCEL" || ko "sigterm $(tail -4 "$T/out")"
echo "$CHG" > "$OV"; printf 'AA_PRECOND=1\nAA_CLUSTER_TBT=1\n' > "$ST"; sleep 0.5
( sleep 2.5; echo '{"dest_m":61000,"eta_s":2400,"dest_name":"ESB Athlone","dests":"ESB Athlone","ndest":1,"dchg":"150/30000/-1"}' > "$OV" ) & rc=$(fol moving nav-follow --for 5); wait
grep -q "status 2 conn 3 (destination changed 'ESB Athlone'" "$T/out" && [ "$(grep -c 'ay=\[02 27 08 FF 00 00 02 60' "$T/out")" = 2 ] && grep -q 'ay=\[01 15' "$T/out" && ok "TBT + precond together; new charger destination -> ONE new status frame" || ko "both $(grep -E 'precond|GO' "$T/out" | head)"
# ---- 7b+ (precond spec PRECOND-NAV-CHARGERS + AA-CHARGER-SIGNALS): which stop is a charger, connector, cancel order
printf 'AA_PRECOND=1\n' > "$ST"
pc1(){ echo "$1" > "$OV"; sleep 0.5; fol moving nav-follow --for "${2:-2}" >/dev/null; }
printf 'Testvale Plaza, Testvale\n' > "$NDG_CHARGERS_RAM"     # what the page button (tap 87) writes: the phone's exact name
pc1 '{"dest_m":42300,"eta_s":1500,"dest_name":"Testvale Plaza, Testvale","dests":"Testvale Plaza, Testvale","ndest":1}'
grep -q 'ay=\[02 27 08 FF 00 00 02 60 00 00 00\]' "$T/out" && grep -q "marked by you as a charger" "$T/out" && ok "destination marked with the 'This destination is a charger' button -> armed, connector 3, rule logged" || ko "button list $(grep precond "$T/out" | head -3)"
pc1 '{"dest_m":42300,"eta_s":1500,"dest_name":"Testvale Plaza","dests":"Testvale Plaza","ndest":1}'
[ "$(pcs)" = 0 ] && ok "the button list matches the WHOLE name only ('Testvale Plaza' != 'Testvale Plaza, Testvale'): no substring matching" || ko "substring $(grep precond "$T/out" | head -2)"
: > "$NDG_CHARGERS_RAM"; printf 'Testvale Plaza, Testvale\n' > "$NDG_CHARGERS"
pc1 '{"dest_m":42300,"eta_s":1500,"dest_name":"Testvale Plaza, Testvale","dests":"Testvale Plaza, Testvale","ndest":1}'
grep -q 'ay=\[02 27 08 FF 00 00 02 60' "$T/out" && ok "  + a name marked on an earlier plug (the button also writes <stick>/ndg-chargers.conf) still counts" || ko "stick list $(grep precond "$T/out" | head -2)"
: > "$NDG_CHARGERS"
pc1 '{"dest_m":42000,"eta_s":2700,"eta_hhmm":"12:30","dest_name":"Home","dest_kind":"final","dests":"IONITY Testvale | Home","ndest":2,"dchg":"350/30000/-1|-","wps":"12000/hh:mm0;42000/hh:mm00"}'
grep -q "ay=\[05 58 08 FF 00 00 00 00 01 80 78\]" "$T/out" && grep -q "route to 'IONITY Testvale', 12 km / 15 min" "$T/out" && ok "2 stops 'IONITY Testvale | Home' -> the first stop is the charger: 0x558 uses ITS 12 km / 15 min, not the final 42 km" || ko "multi $(grep -E 'precond|05 58' "$T/out" | head -4)"
# no keyword / site-list guessing (the maintainer): a charger brand name alone, without the phone's field or the button, is NOT armed
for d in 'IONITY Testvale' 'ESB Athlone' 'Maynooth Services' 'Testvale Plaza'; do
  pc1 '{"dest_m":30000,"eta_s":1500,"dest_name":"'"$d"'","dests":"'"$d"'","ndest":1}'
  [ "$(pcs)" = 0 ] && grep -q "(not a charger)" "$T/out" && ok "'$d' without the phone's charging-station field or the button -> not armed (no keywords)" || ko "keyword '$d' $(grep precond "$T/out" | head -2)"; done
pc1 '{"dests":"Tesco Town | IONITY Testvale | Home","ndest":3,"dchg":"7/34999/-1|180/33744/-1|-","wps":"21000/hh:mm00","dest_m":21000,"eta_s":1200,"dest_name":"Tesco Town","dest_kind":"next stop"}'
[ "$(pcs)" = 0 ] && grep -q "the phone's charging-station field (7 kW)" "$T/out" && grep -q 'AC-only' "$T/out" && ok "AA field 2: first charger stop is AC 7 kW -> never armed (even though a DC stop follows)" || ko "field2 AC $(grep precond "$T/out" | head -3)"
pc1 '{"dests":"IONITY Testvale | Home","ndest":2,"dchg":"180/33744/-1|-","wps":"48000/hh:mm00","dest_m":48000,"eta_s":2700,"dest_name":"IONITY Testvale","dest_kind":"next stop"}'
python3 -I -c "
k,m=48,45; d=[0xFF,0,0,0,0,k>>3,((k&7)<<5)|((m>>5)&0x1F),(m&0x1F)<<3]; print(' '.join('%02X'%x for x in d))" > "$T/e"
grep -q 'ay=\[02 27 08 FF 00 00 02 60 00 00 00\]' "$T/out" && grep -q "ay=\[05 58 08 $(cat "$T/e")\]" "$T/out" && grep -q "the phone's charging-station field (180 kW)" "$T/out" && ok "AA field 2: DC 180 kW stop -> connector 3, 0x558 to that stop (48 km / 45 min)" || ko "field2 DC $(grep -E 'precond|05 58' "$T/out" | head -4)"
pc1 '{"dests":"Tesco Town","ndest":1,"dchg":"7/34999/-1","dest_m":9000,"eta_s":600,"dest_name":"Tesco Town"}'
[ "$(pcs)" = 0 ] && ok "AA field 2 on a keyword-less destination wins over the fallback rules (7 kW -> no arm)" || ko "field2 only $(grep precond "$T/out" | head -2)"
# cancel order (vendor, hu_can_tx): 0x558 invalid FIRST, then 0x227 0/0 ~160 ms later
pc1 "$CHG" 3
python3 -I - "$T/out" <<'PYEOF' && ok "cancel order like AppNavi: 0x558 invalid first, 0x227 0/0 >= 150 ms later" || ko "cancel order $(grep -E 'CANCEL|invalid' "$T/out")"
import re,sys
L=[l for l in open(sys.argv[1]) if 'would send' in l]; t=lambda l:int(re.search(r't\+ *(\d+)ms',l).group(1))
i=[t(l) for l in L if '05 58 08 FF 00 00 00 00 FF FF F8' in l]; c=[t(l) for l in L if '02 27 08 FF 00 00 00 00 00 00 00' in l]
sys.exit(0 if i and c and c[-1]-i[-1]>=150 else 1)
PYEOF
rc=$(run parked send 0x227 FF 00 00 02 20 00 00 00); [ "$rc" = 8 ] && grep -q 'connector 1 (AC) refused' "$T/out" && ok "0x227 status 2 + connector 1 (AC) is refused everywhere (rc 8), also from the CAN TX page" || ko "conn1 rc=$rc $(cat "$T/out")"
printf 'AA_PRECOND=1\nAA_CLUSTER_TBT=1\n' > "$ST"
kill $FP 2>/dev/null; wait $FP 2>/dev/null


echo "== 7c. nav-follow display model (fixes after the drive: roundabouts, Maps rounding, no repeats, grace, smoothing) =="
printf 'AA_CLUSTER_TBT=1\n' > "$ST"; echo '{}' > "$OV"; FP=$(feed "$NAV" "$OV"); sleep 0.5
RB='"turn_side":"L","road":"Sample Street"'
cx '{"mv":32,'"$RB"',"angle":90,"distance_m":50,"disp_e3":50000,"disp_unit":1}' '01 15 08 C9 00 00 24 00 32 00 00' "on-car roundabout (IE, clockwise) 1st exit 90 deg, 50 m -> AppNavi icon C9 (exit at 9 o'clock = left), dir 24"
grep -q 'ay=\[01 23 08 FF FF FF 00 FF FF 00 0D\]' "$T/out" && grep -q 'roundabout (clockwise) 90 deg -> left' "$T/out" && ok "  + bar 13 % and the log names it" || ko "rb bar $(grep -o 'ay=\[[0-9A-F ]*\]' "$T/out" | sort -u | tr '\n' ' ')"
grep -q 'SetCANTPMicomRecv ay=\[04 9B .. F0 53 00 61 00' "$T/out" && ok "  + street 'Sample Street' is sent with a roundabout arrow" || ko "rb street $(grep TP "$T/out")"
cx '{"mv":32,'"$RB"',"angle":180,"distance_m":120}' '01 15 08 C0 00 00 00 00 78 00 00' "roundabout 2nd exit 180 deg -> C0 straight on, dir 00"
cx '{"mv":32,'"$RB"',"angle":270,"distance_m":120}' '01 15 08 C3 00 00 0C 00 78 00 00' "roundabout 270 deg (clockwise) -> C3 right, dir 0C"
cx '{"mv":32,'"$RB"',"angle":360,"distance_m":120}' '01 15 08 C6 00 00 18 00 78 00 00' "roundabout 360 deg -> C6 back round (U), dir 18"
cx '{"mv":32,'"$RB"',"angle":135,"distance_m":120}' '01 15 08 CB 00 00 2A 00 78 00 00' "roundabout 135 deg (clockwise: 45 deg left of straight) -> CB slight left, dir 2A"
cx '{"mv":34,"turn_side":"R","angle":90,"distance_m":1500}' '01 15 08 63 00 00 0C 00 01 10 05' "anti-clockwise roundabout (right-hand traffic) 90 deg, 1.5 km -> 63 (right), far"
cx '{"mv":31,"turn_side":"L","angle":90,"distance_m":16}' '01 15 08 C9 00 00 24 00 10 00 00' "roundabout EXIT (type 31) with side L + angle 90 -> C9"
cx '{"mv":32,'"$RB"',"distance_m":120}' '01 15 08 02 00 00 00 00 00 00 F0' "roundabout without angle -> no arrow (no guessed exit)"
printf 'AA_CLUSTER_TBT=1\nAA_TBT_ROUNDABOUT=0\n' > "$ST"
cx '{"mv":32,'"$RB"',"angle":90,"distance_m":50}' '01 15 08 02 00 00 00 00 00 00 F0' "AA_TBT_ROUNDABOUT=0 -> no roundabout icon"
grep -q 'AA_TBT_ROUNDABOUT=0' "$T/out" && ok "  + the log says why" || ko "rb off log $(grep 'arrow OFF' "$T/out")"
printf 'AA_CLUSTER_TBT=1\n' > "$ST"
cx '{"mv":8,"distance_m":82,"disp_e3":80000,"disp_unit":1,"road":"towards R100"}' '01 15 08 0D 00 00 0C 00 50 00 00' "the hh:mm stop: phone 82 m, Maps shows 80 m -> cluster 80 m (the HU's own rounding)"
grep -q 'ay=\[01 23 08 FF FF FF 00 FF FF 00 15\]' "$T/out" && grep -q 'shows 80 m (as Maps shows it' "$T/out" && ok "  + bar from the real 82 m (21 %)" || ko "82 bar $(grep -o 'ay=\[01 23[0-9A-F ]*\]' "$T/out" | sort -u)"
cx '{"mv":8,"distance_m":1327,"disp_e3":1300,"disp_unit":3}' '01 15 08 43 00 00 0C 00 01 10 03' "phone 1327 m shown as '1.3 km' (unit km with one decimal) -> 1.3 km"
cx '{"mv":23,"distance_m":8316,"disp_e3":8000,"disp_unit":2}' '01 15 08 AE 00 00 24 00 08 10 00' "phone 8316 m shown as '8 km' (whole km) -> 8.0 km, off-ramp left = far fork AE"
cx '{"mv":8,"distance_m":1327,"disp_e3":800,"disp_unit":5}' '01 15 08 43 00 00 0C 00 01 10 03' "phone in miles -> own metric rounding of the metres (1.3 km)"
grep -q 'nav-follow: destination page: no destination distance + ETA from the phone (dest_m -1' "$T/out" && grep -q 'AA_TBT_VER16' "$T/out" && ok "no destination from the phone -> logged once why the 2nd cluster page is blank" || ko "dest log $(grep destination "$T/out")"
[ "$(grep -c 'destination page' "$T/out")" = 1 ] && ok "  (logged once per guidance, not every cycle)" || ko "dest log count $(grep -c 'destination page' "$T/out")"
# AAP 1.6 record (rich 0x8006/0x8007): display string "1.3" km, final destination 42 km ETA 12:30 + its name, a charging stop before it
R16='"mv":8,"distance_m":1327,"disp_e3":1300,"disp_unit":3,"dest_m":42000,"eta_hhmm":"12:30","eta_s":2700,"dest_name":"Home","ndest":2,"next_m":12000,"dests":"IONITY North | Home","wps":"12000/hh:mm0;42000/hh:mm00","fmt":2'
cx "{$R16}" '01 E7 08 10 00 2D 00 00 2A 0A 00' "AAP 1.6: destination 42 km, 45 min to go -> 0x1E7 10 00 2D 00 00 2A 0A 00 (remaining-time mode 0A, what AppNavi sends on this car)"
grep -q 'ay=\[01 15 08 43 00 00 0C 00 01 10 03\]' "$T/out" && grep -q 'SetCANTPMicomRecv ay=\[04 9B 0C F4 00 48 00 6F 00 6D 00 65 00 00 00 \]' "$T/out" && ! grep -q 'destination page: no destination' "$T/out" \
  && ok "  + arrow 1.3 km (the phone's display string) + destination name 'Home' (TP F4 00); no 'blank page' note" || ko "1.6 rec $(grep -o 'ay=\[[0-9A-F ]*\]' "$T/out" | sort -u | tr '\n' ' ')"
[ "$(grep -c 'ay=\[01 E7 08 10' "$T/out")" = 1 ] && ok "  + 0x1E7 sent once in the run (on change only, like AppNavi)" || ko "1E7 count $(grep -c 'ay=\[01 E7 08 10' "$T/out")"
grep -q 'ay=\[01 E7 08 FF FF FF 00 FF FF FF 00\]' "$T/out" && grep -q 'ay=\[04 9B 04 F4 00 00 00 \]' "$T/out" && ok "  + end of guidance clears the destination like AppNavi: 0x1E7 FF FF FF 00 FF FF FF 00 + empty name F4 00 00 00 (no stale 'Co. Middle' later)" || ko "dest clear $(grep -o 'ay=\[0[14] [0-9A-F ]*\]' "$T/out" | sort -u | tr '\n' ' ')"
printf 'AA_CLUSTER_TBT=1\nAA_TBT_ETA=1\n' > "$ST"
cx "{$R16}" '01 E7 08 10 0C 1E 00 00 2A 09 00' "AA_TBT_ETA=1 -> ETA clock 12:30 from the phone (MurzzZ 09)"
printf 'AA_CLUSTER_TBT=1\n' > "$ST"
# drive: the phone's first step is 'depart' with no distance for minutes -> AppNavi's "route active, no turn" frame
cx '{"mv":1,"distance_m":-1,"road":"towards Parkway Park Green","dest_m":79400,"eta_s":3060,"dest_name":"Co. Middle"}' '01 15 08 02 00 00 00 00 00 00 F0' "phone says 'depart' (no distance) -> 0x115 02 00 00 00 00 00 00 F0 (AppNavi's route-active frame), not the compass clear"
grep -q 'ay=\[01 E7 08 14 00 33 00 00 4F 0A 00\]' "$T/out" && grep -q 'ay=\[04 9B 18 F4 00 43 00 6F 00' "$T/out" && ok "  + destination 79.4 km, 0:51 to go + 'Co. Middle' sent with it" || ko "depart dest $(grep -o 'ay=\[0[14] [0-9A-F ]*\]' "$T/out" | sort -u | tr '\n' ' ')"
printf 'AA_CLUSTER_TBT=1\nAA_TBT_NOTURN=0\n' > "$ST"
cx '{"mv":1,"distance_m":-1}' '01 15 08 08 00 00 00 00 00 00 F0' "AA_TBT_NOTURN=0 -> the old clear (type 08) for a step without an arrow"
grep -q 'ay=\[01 15 08 02' "$T/out" && ko "02 frame sent with AA_TBT_NOTURN=0" || ok "  (no 02 frame in that run)"
printf 'AA_CLUSTER_TBT=1\n' > "$ST"
# refresh setting (test aid): identical frames re-sent every N s
printf 'AA_CLUSTER_TBT=1\nAA_TBT_REFRESH_S=1\n' > "$ST"; echo '{"mv":8,"distance_m":250}' > "$OV"; sleep 0.5; rc=$(fol moving nav-follow --for 3)
n=$(grep -c 'ay=\[01 15 08 0D 00 00 0C 00 FA 00 00\]' "$T/out"); [ "$n" -ge 2 ] && [ "$n" -le 4 ] && ok "AA_TBT_REFRESH_S=1 -> identical 0x115 re-sent ~1 s ($n in 3 s)" || ko "refresh n=$n"
printf 'AA_CLUSTER_TBT=1\n' > "$ST"
# grace: a depart / re-route blip keeps the arrow; a lasting step without an arrow clears after 2.5 s
echo '{"mv":8,"distance_m":82,"road":"Turn right"}' > "$OV"; sleep 0.5
( sleep 1.2; echo '{"mv":1,"distance_m":0,"road":"Exit the parking lot"}' > "$OV"; sleep 1.2; echo '{"mv":8,"distance_m":80,"road":"Turn right"}' > "$OV" ) & rc=$(fol moving nav-follow --for 4); wait
[ "$(grep -c 'ay=\[01 15 08 08 00 00 00 00 00 00 F0\]' "$T/out")" = 2 ] && grep -q 'keeping the last arrow up to 2500 ms' "$T/out" && ok "1.2 s 'depart' blip (hh:mm on the drive) -> last arrow kept, no flash to the compass (only the 2 end clears)" || ko "grace blip $(grep -E 'OFF|keeping|08 00 00 00 00 00 00 F0' "$T/out" | head)"
echo '{"mv":8,"distance_m":82}' > "$OV"; sleep 0.5
( sleep 1.2; echo '{"mv":29,"distance_m":515,"road":"M00"}' > "$OV" ) & rc=$(fol moving nav-follow --for 5); wait
python3 -I - "$T/out" <<'PYEOF' && ok "a merge (no cluster arrow) that lasts -> arrow cleared ~2.5 s after the last arrow (not at once, not never)" || ko "grace expiry $(grep -E 'OFF|keeping' "$T/out")"
import re,sys
L=open(sys.argv[1]).read().splitlines(); t=lambda l:int(re.search(r't\+ *(\d+)ms',l).group(1))
k=[t(l) for l in L if 'keeping the last arrow' in l]; o=[t(l) for l in L if 'after the grace' in l and 'would send' in l]
sys.exit(0 if k and o and 1900<=o[0]-k[0]<=3100 else 1)   # k = first cycle without an arrow (<= 500 ms after the last one)
PYEOF
# distance smoothing: small increase held, big jump (re-route) shown at once; near/far hysteresis 400/450
echo '{"mv":8,"distance_m":100}' > "$OV"; sleep 0.5
( sleep 1.2; echo '{"mv":8,"distance_m":110}' > "$OV"; sleep 1.5; echo '{"mv":8,"distance_m":300}' > "$OV" ) & rc=$(fol moving nav-follow --for 4); wait
grep -q 'ay=\[01 15 08 0D 00 00 0C 00 64 00 00\]' "$T/out" && ! grep -q 'ay=\[01 15 08 0D 00 00 0C 00 6E' "$T/out" && grep -q 'ay=\[01 15 08 0D 00 00 0C 01 2C 00 00\]' "$T/out" \
  && ok "100 m -> 110 m (GPS jitter, +10) not shown; -> 300 m (re-route, +200) shown at once" || ko "smooth $(grep -o 'ay=\[01 15[0-9A-F ]*\]' "$T/out" | uniq | tr '\n' ' ')"
echo '{"mv":8,"distance_m":100}' > "$OV"; sleep 0.5
( sleep 1.2; echo '{"mv":8,"distance_m":115}' > "$OV" ) & rc=$(fol moving nav-follow --for 6); wait
grep -q 'ay=\[01 15 08 0D 00 00 0C 00 73 00 00\]' "$T/out" && ok "a small increase that persists >= 3 s is shown (115 m)" || ko "smooth persist $(grep -o 'ay=\[01 15[0-9A-F ]*\]' "$T/out" | uniq | tr '\n' ' ')"
echo '{"mv":8,"distance_m":300}' > "$OV"; sleep 0.5
( sleep 1.2; echo '{"mv":8,"distance_m":440}' > "$OV"; sleep 1.2; echo '{"mv":8,"distance_m":600}' > "$OV" ) & rc=$(fol moving nav-follow --for 4); wait
grep -q 'ay=\[01 15 08 0D 00 00 0C 01 B8 00 00\]' "$T/out" && grep -q 'ay=\[01 15 08 43 00 00 0C 02 58 00 00\]' "$T/out" && ok "near/far hysteresis: 300 near -> 440 (re-route jump) stays near (0D) -> 600 far (43)" || ko "hyst $(grep -o 'ay=\[01 15[0-9A-F ]*\]' "$T/out" | uniq | tr '\n' ' ')"
kill $FP 2>/dev/null; wait $FP 2>/dev/null
# idle logging: the reason is logged when it changes, not every 500 ms (5308 of 8146 CANTX lines on were idle repeats)
echo '{"active":0}' > "$OV"; FP=$(feed "$NAV" "$OV"); sleep 0.5; rc=$(fol moving nav-follow --for 3); kill $FP 2>/dev/null; wait $FP 2>/dev/null
[ "$(grep -c 'idle, nothing sent' "$T/out")" = 1 ] && ok "idle for 3 s -> ONE 'idle, nothing sent' line (the record age no longer makes every cycle a new reason)" || ko "idle lines $(grep -c 'idle, nothing sent' "$T/out")"
# replay of the real drive (parking lot hh:mm - hh:mm: right/depart/right/left/depart/right flip-flops) at real speed
AALOG="$HERE/../../../../extras/test-captures/drive1.aa_nav.log"
if [ -f "$AALOG" ] && [ -f "${AALOG%.aa_nav.log}.window" ]; then
  read -r W0 W1 < "${AALOG%.aa_nav.log}.window"   # private: the replay window (wall clock) of that drive
  python3 -I - "$AALOG" "$NAV" "$T" "$W0" "$W1" <<'PYEOF' &
import re, sys, json, time, os, glob
log, nav, T, a, b = sys.argv[1:6]
ts = lambda s: sum(float(x)*m for x, m in zip(s.split(':'), (3600, 60, 1)))
rx = re.compile(r"^\[aa-nav ([0-9:.]+)\] NAV 0x800\d -> active=(\d) .*?\((-?\d+)\) side=(\d) dist=(-?\d+) m road='([^']*)'")
ev = []
for l in open(log, errors='replace'):
    m = rx.match(l)
    if m and ts(a) <= ts(m.group(1)) <= ts(b):
        sd = {"1": "L", "2": "R"}.get(m.group(4), "")
        ev.append((ts(m.group(1)) - ts(a), dict(active=int(m.group(2)), mv=int(m.group(3)), turn_side=sd, distance_m=int(m.group(5)), road=m.group(6))))
t0 = time.time(); cur = ev[0][1] if ev else {}   # the state the phone had already sent when the window starts
while time.time() - t0 < ts(b) - ts(a) + 1:
    el = time.time() - t0
    for t, o in ev:
        if t <= el: cur = o
    r = {"seq": 9, "T": int(time.time()*1000), "M": int(time.clock_gettime(time.CLOCK_MONOTONIC)*1000), "src": "aa", "gen": 1, "link": 1, "active": 1, "mv": -1,
         "distance_m": -1, "step_s": -1, "road": "", "dest_m": -1, "eta_s": -1, "eta_hhmm": "", "dest_name": "", "fmt": 1, "end": 9}
    r.update(cur); open(nav + ".tmp", "w").write(json.dumps(r, separators=(",", ":")) + "\n"); os.replace(nav + ".tmp", nav)
    for f in glob.glob(T + "/moving_*.json"): os.utime(f)
    time.sleep(0.2)
PYEOF
  RP=$!; sleep 0.3; rc=$(fol moving nav-follow --for 15); wait $RP 2>/dev/null
  n115=$(grep -c 'would send SetCANMicomRecv ay=\[01 15' "$T/out"); noff=$(grep -c 'arrow OFF' "$T/out")
  [ "$noff" = 0 ] && [ "$(grep -c 'ay=\[01 15 08 08 00 00 00 00 00 00 F0\]' "$T/out")" = 2 ] && ok "REAL DRIVE replay (parking lot, depart blips + right/left changes): no compass flash; $n115 0x115 frames in 15 s (the drive sent ~15 keep-alives + 3 arrow-OFF here)" \
    || ko "replay noff=$noff $(grep -E 'OFF|keeping|ay=\[01 15|idle|GO' "$T/out" | head -20)"
  python3 -I - "$T/out" <<'PYEOF' && ok "  replay: every ID still >= 500 ms apart" || ko "replay rate"
import re,sys
per={}
for l in open(sys.argv[1]):
    m=re.search(r't\+ *(\d+)ms\] DRYRUN would send SetCAN\w+ ay=\[(0. ..)',l)
    if m: per.setdefault(m.group(2),[]).append(int(m.group(1)))
sys.exit(0 if all(b-a>=499 for v in per.values() for a,b in zip(v,v[1:])) else 1)
PYEOF
else echo "  SKIP  real-drive replay ($AALOG not present)"; fi

echo "== precond-timer (Battery Preconditioning mode; may run while driving; 0x227/0x558 only) =="
PT=$T/ptreq; pt(){ c=$1; shift; touch "$T/${c}_all.json" "$T/${c}_can.json"; NDG_CANALL=$T/${c}_all.json NDG_CANJSON=$T/${c}_can.json NDG_PTREQ=$PT "$@"; }
echo "3 15 15 tokA" > "$PT"
pt moving env NDG_PTSECS=12 "$S" --dry-run precond-timer x > "$T/pt1" 2>&1 & P1=$!
( for i in $(seq 1 26); do touch "$T/moving_all.json" "$T/moving_can.json"; sleep 1; done ) & TP1=$!
sleep 6.5; echo "3 15 40 tokB" > "$PT"; wait $P1; rc=$?; kill $TP1 2>/dev/null; wait $TP1 2>/dev/null
grep -q 'DRYRUN.*id=0x227 precond-timer 0x227 status 2 conn 3' "$T/pt1" && ok "while MOVING (Inster): ONE 0x227 status 2 / ultra connector" || ko "pt 0x227 $(head -5 "$T/pt1")"
[ "$(grep -c 'DRYRUN.*precond-timer 0x227' "$T/pt1")" = 1 ] && ok "0x227 sent once (re-target with the same connector = no new 0x227)" || ko "0x227 count $(grep -c 'precond-timer 0x227' "$T/pt1")"
n558=$(grep -c 'DRYRUN.*precond-timer 0x558' "$T/pt1"); [ "$n558" -ge 4 ] && [ "$n558" -le 6 ] && ok "0x558 at the vendor cadence (5.1 s): $n558 in ~19 s (7 s + a 12 s re-targeted countdown)" || ko "0x558 count $n558"
grep -q 'precond-timer 0x558 15 km 1 min' "$T/pt1" && ok "first 0x558 = 15 km (start km), min counted from the time" || ko "first 558 $(grep 'precond-timer 0x558' "$T/pt1" | head -1)"
grep -q 'RE-TARGET #1 (tokB).*40 km' "$T/pt1" && grep -q 'precond-timer 0x558 40 km' "$T/pt1" && ok "re-target: new km at once, countdown restarted" || ko "retarget $(grep -i 're-target\|0x558' "$T/pt1")"
grep -q 'countdown finished' "$T/pt1" && grep -q 'DRYRUN.*0x558 invalid' "$T/pt1" && grep -q 'DRYRUN.*CANCEL (0x227 status 0' "$T/pt1" && [ "$rc" = 0 ] && ok "countdown done -> vendor CANCEL (0x558 invalid + 0x227 0/0), rc 0" || ko "end rc=$rc $(tail -4 "$T/pt1")"
[ "$(grep -c 'CANCEL (0x227 status 0' "$T/pt1")" = 1 ] && ok "exactly one cancel (none between re-targets)" || ko "cancels $(grep -c 'CANCEL (0x227' "$T/pt1")"
grep 'precond-timer 0x558' "$T/pt1" | sed -n 's/.*0x558 \([0-9]*\) km.*/\1/p' | awk 'NR>1&&$1>p{up++}{p=$1}END{exit up!=1}' && ok "km counts down between sends (one rise = the re-target): $(grep -o '0x558 [0-9]* km' "$T/pt1" | cut -d' ' -f2 | tr '\n' ' ')" || ko "km not decreasing $(grep -o '0x558 [0-9]* km [0-9]* min' "$T/pt1" | tr '\n' ' ')"
echo "3 15 15 tokC" > "$PT"; rc=$(pt not2d "$S" --dry-run precond-timer x > "$T/pt2" 2>&1; echo $?)
[ "$rc" = 4 ] && ! grep -q DRYRUN "$T/pt2" && grep -q 'TIMER interlock: not CARFAM 2D' "$T/pt2" && ok "not an Inster (not 2D) -> refused, nothing sent (rc 4)" || ko "not2d rc=$rc $(cat "$T/pt2")"
echo "3 15 15 tokK" > "$PT"; rc=$(pt kona2d "$S" --dry-run precond-timer x > "$T/pt2k" 2>&1; echo $?)
[ "$rc" = 4 ] && ! grep -q DRYRUN "$T/pt2k" && grep -q 'not an Inster (CARCODE != AX)' "$T/pt2k" && ok "2D car that is not an Inster (Kona) -> preconditioning refused, nothing sent (rc 4)" || ko "kona2d pt rc=$rc $(cat "$T/pt2k")"
echo "3 15 15 tok3" > "$PT"; rc=$(NDG_SETTINGS=$T/3d.conf NDG_PTSECS=3 pt moving_i5 "$S" --dry-run precond-timer x > "$T/pt3d" 2>&1; echo $?)
grep -q 'DRYRUN would send SetCANMicomRecv ay=\[00 C7 08 FF 00 00 40 03 00 00 00\]' "$T/pt3d" && grep -q 'ay=\[04 ED 08' "$T/pt3d" && grep -q 'ay=\[00 C7 08 FF 00 00 00 00 00 00 00\]' "$T/pt3d" \
  && ok "3D-High + both opt-ins: preconditioning = 0x0C7 40 03 (= AppNavi 3DH / Fidel10 START), 0x4ED km/min, cancel 0x0C7 00 00" || ko "3d precond rc=$rc $(grep -E 'DRYRUN|REFUSED' "$T/pt3d" | head -5)"
rc=$(NDG_CANALL=$T/stale_all.json NDG_CANJSON=$T/stale_can.json NDG_PTREQ=$PT "$S" --dry-run precond-timer x > "$T/pt3" 2>&1; echo $?)
[ "$rc" = 4 ] && ! grep -q DRYRUN "$T/pt3" && ok "stale CAN data -> refused, nothing sent (rc 4)" || ko "stale rc=$rc $(cat "$T/pt3")"
for bad in "4 15 15 t" "3 0 15 t" "3 61 15 t" "3 15 0 t" "3 15 301 t" "3 15"; do echo "$bad" > "$PT"
  rc=$(pt moving "$S" --dry-run precond-timer x > "$T/pt4" 2>&1; echo $?); [ "$rc" = 8 ] && ! grep -q DRYRUN "$T/pt4" || { ko "bad request '$bad' rc=$rc"; continue; }; done
ok "bad requests (connector 4, 0 / 61 min, 0 / 301 km, missing token) -> rc 8, nothing sent"
echo "== precond module scripts (45 start / re-target, 46 stop) with a --dry-run sender =="
if ls /tmp/.ndg_ptimer* /tmp/.ndg_tap/aa/PRECOND_* >/dev/null 2>&1; then ko "host /tmp already has .ndg_ptimer*/.ndg_tap files - skipped"; else
  PU=$T/pcusb; mkdir -p $PU/modules/precond $PU/bin $T/pcstg; cp "$HERE"/../precond/*.sh $PU/modules/precond/; cp "$BIN/CANService" $PU/bin/
  mkdir -p /tmp/.ndg_tap/aa; for v in 5 10 15 20 30; do echo p > /tmp/.ndg_tap/aa/PRECOND_MIN_$v; done; for v in 0 5 10 20 30 50; do echo p > /tmp/.ndg_tap/aa/PRECOND_KM_$v; done
  for v in 1 2 3; do echo p > /tmp/.ndg_tap/aa/PRECOND_CONN_$v; done; sleep 1.1; cat /tmp/.ndg_tap/aa/PRECOND_MIN_20 /tmp/.ndg_tap/aa/PRECOND_KM_0 /tmp/.ndg_tap/aa/PRECOND_CONN_3 >/dev/null
  ( for i in $(seq 1 14); do touch "$T/moving_all.json" "$T/moving_can.json"; sleep 1; done ) & TP2=$!
  pce(){ NDG_PC_DRY=1 NDG_PC_STAGE_TEST=$T/pcstg NDG_PTPID=/tmp/.ndg_ptimer.pid NDG_CANALL=$T/moving_all.json NDG_CANJSON=$T/moving_can.json sh "$PU/modules/$1"; }
  pce precond/start.sh > $T/pc45 2>&1; sleep 1.5
  grep -q '^3 20 20 t' /tmp/.ndg_ptimer.req && ok "45: hub picks (20 min, Auto km, ultra) -> request '3 20 20' (Auto = km same as min)" || ko "req $(cat /tmp/.ndg_ptimer.req)"
  L=$(cat /tmp/.ndg_ptimer.logpath); grep -q 'DRYRUN.*precond-timer 0x227 status 2 conn 3' "$L" && grep -q 'precond-timer 0x558 20 km 20 min' "$L" && ok "45: sender running while moving: 0x227 ultra + 0x558 20 km 20 min (log $(basename "$L"))" || ko "45 log $(tail -3 "$L")"
  grep -q '^.* on: 20 km / 20 min' /tmp/.ndg_ptimer_status && ok "45: status line '$(cut -d' ' -f2- /tmp/.ndg_ptimer_status)'" || ko "status $(cat /tmp/.ndg_ptimer_status)"
  sleep 1.1; cat /tmp/.ndg_tap/aa/PRECOND_KM_50 >/dev/null; pce precond/start.sh > $T/pc45b 2>&1; sleep 1.5
  grep -q 're-target' $T/pc45b && grep -q 'RE-TARGET #1.*50 km in 20 min' "$L" && [ "$(grep -c 'precond-timer: ' "$L" | head -1)" -ge 2 ] && ! grep -q 'CANCEL (0x227 status 0' "$L" && ok "45 again while running: re-target to 50 km, no cancel, same sender" || ko "retarget $(cat $T/pc45b) $(grep -i 're-target' "$L")"
  pce precond/stop.sh > $T/pc46 2>&1
  grep -q 'DRYRUN.*CANCEL (0x227 status 0' "$L" && grep -q 'off: stopped' /tmp/.ndg_ptimer_status && [ ! -f /tmp/.ndg_ptimer.pid ] && ok "46: stop -> the vendor CANCEL, sender gone, status 'off: stopped'" || ko "stop $(cat $T/pc46) $(tail -2 "$L")"
  printf 'INSTER=0\n' > $T/carconf; cp $T/carconf /tmp/.ndg_car.conf.pctest 2>/dev/null
  kill $TP2 2>/dev/null; wait $TP2 2>/dev/null
  rm -rf /tmp/.ndg_ptimer* /tmp/.ndg_tap/aa/PRECOND_* /tmp/.ndg_car.conf.pctest; rmdir /tmp/.ndg_tap/aa /tmp/.ndg_tap 2>/dev/null; rm -f "$L" "$L.out"
fi
echo "== $pass passed, $fail failed =="
[ $fail = 0 ]
