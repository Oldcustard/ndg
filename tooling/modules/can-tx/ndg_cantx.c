/* ndg_cantx.c -> bin/CANService : the ONLY CAN transmitter in the NDG tooling (Inster S5W_L, fw 260128).
 *
 * APPROVED SCOPE (the maintainer; WIDENED the same evening after the on-car recording + MurzzZ layouts).
 * INSTER (2D family only - refused unless ndg_canrx reports CARFAM 2D), via SetCANMicomRecv unless noted:
 *     0x115  nav -> cluster: maneuver type/direction + distance (MurzzZ PLAN s8, same firmware)
 *     0x123  nav -> cluster: approach bar 00 00 00 00 FF FF 00 LL (LL 0..100)
 *     0x1E7  nav -> cluster: destination distance + ETA (byte 6 = 09)
 *     0x49B  ISO-TP via com.lge.car.micom.can.SetCANTPMicomRecv(ay): street (F0 ..) / destination (F4 00 ..) UTF-16LE text
 *     0x227  preconditioning "EV station on route" status/connector, vendor AppNavi 2D layout FF 00 00 SS CC 00 00 00
 *     0x558  preconditioning km/min to the station, vendor AppNavi 2D layout (>= 1 s apart)
 * OTHER CARS (hidden test, no effect on the Inster), via
 *   com.lge.car.micom /Can com.lge.car.micom.can.SetCANMicomRecv(ay)   (wire cmd 0x400, M-CAN)
 *     0x4E8  cluster distance/flag display (WiCAN layout)
 *     0x4CC  cluster icon request, data[0] = 0x02
 * 0x0C7 (Fidel10/WiCAN Ioniq 5 battery conditioning) was REMOVED (decision A): it is a 3DHigh HU message,
 *   the Inster (2D) equivalent is 0x227 + 0x558 (PRECONDITIONING.md). 0x227/0x558 are planned but NOT approved: the hub
 *   shows them as dry-run text only; this binary cannot send them (or 0x0C7) - refused with rc 3 like any other ID.
 *   (Fork note: 0x0C7 is never accepted as a requested ID. On a 3D-High car to3g() turns 0x227 into 0x0C7 - upstream
 *   behaviour for the precond relay - and nav-follow's ROUTE STATE uses that path, limited in tx() to AppNavi's own two
 *   payloads ff 00 00 20 / ff 00 00 00 00 00 00 00.)
 * (Fork, 2026-12-15, AA_TBT_LANES=1: nav-follow on a 3D-High car may also send the lane picture as ISO-TP 0x680 + 0x681
 *   (AppNavi sendClusterLaneInfoData_Linux shape, checked by lane_ok) through the same SetCANTPMicomRecv call site, and
 *   the 0x640 lane-point distance in 0x123 bytes 0-1. Refused on any other car and outside nav-follow.)
 * (Fork, 2026-12-15, AA_TBT_CARDS=1: nav-follow on a 3D-High car may send AppNavi's TBT "card" as TP text kind F2 on the
 *   approved text ID (F2 00 00 00 clear, or F2 01 <arrow code> 00 00 <road UTF-16LE> 00 00 00 00, tp_ok shape);
 *   AA_TBT_4DF=1 adds ID 0x4DF with exactly AppNavi's route-start frame 00 00 08 00 00 00 00 00. Both 3D-High only.)
 * The allowlist and the 0x4CC/0x4E8 payload rules are HARD-CODED below (not configurable, no bypass flag, no env).
 * Nothing else is ever called: no other MICOM method, no other bus, no ISO-TP/UDS, no CAN socket at all.
 *
 * WHY THE NAME: micommanager_userspace only accepts callers whose /proc/<pid>/exe (canonicalised) BASENAME is in
 * its binary_list; "CANService" is listed and nothing in the rootfs ships it (MICOM-WRITE-REFERENCE.md s2.2).
 * The executable must therefore be a real file named CANService (a symlink or a script does not pass).
 *
 * TRANSPORT: a minimal raw D-Bus client (unix socket /var/run/dbus/system_bus_socket, AUTH EXTERNAL as uid 0,
 * Hello, then one method_call per frame, waiting for its reply so our PID is alive while micommanager resolves
 * /proc/<pid>/exe). Static binary: no libdbus, no glibc version coupling.
 * Payload (11 bytes): [ID_hi, ID_lo, 0x08, d0..d7]  (micommanager passes it byte-for-byte to MICOM 0x400).
 *
 * PARKED INTERLOCK (every frame, also re-checked every hold cycle): reads ndg_canrx's receive-only JSON
 *   /tmp/.ndg_can.json + /tmp/.ndg_canall.json, both rewritten every 500 ms. ALL of:
 *   - both files fresh (mtime <= 2000 ms)
 *   - can1 0x4F1 CLU11 CF_Clu_Vanz == 0, frame age <= 2000 ms
 *   - can1 0x386 WHL_SPD11 FL/FR/RL/RR raw == 0, age <= 2000 ms
 *   - can1 0x394 TCS13 StandStill == 1, age <= 2000 ms
 *   - can0 0x56E CF_Clu speed == 0 if it has been seen (on-change frame; absent = accepted, can1 decides)
 *   - parking brake: can1 0x490 EPB11 EPB_STATUS == 2 AND can1 0x394 TCS13 PBRAKE_ACT == 1, both age <= 2000 ms
 *     (gear P is NOT used: 0x200/0x1AD gear codes are unconfirmed on 2D, see CAN-INVENTORY.md)
 *   Any failure -> REFUSED (logged with the reason), nothing sent.
 *
 * RATE: >= 40 ms between ANY two frames (also across processes: /tmp/.ndg_cantx.rate, read-modify-written per frame under
 *   the short /tmp/.ndg_cantx.rate.lock); 0x4E8 and 0x4CC each <= 5 Hz (>= 200 ms apart). Display holds re-send at 2..5 Hz.
 *
 * CHANNEL LOCKS (the maintainer: turn-by-turn and preconditioning must run at the same time; one sender per channel;
 *   manual preconditioning OVERRIDES the Maps relay):
 *     NAV  /tmp/.ndg_cantx.lock     0x115 / 0x123 / 0x1E7 / TP 0x49B (and the other-cars 0x4E8/0x4CC hand tests)
 *     PC   /tmp/.ndg_cantx.pc.lock  0x227 / 0x558
 *   hand tests (CAN TX page): BOTH locks (exclusive, as before). nav-follow: NAV while showing guidance, PC while the Maps
 *   relay owns preconditioning. precond-timer: PC only. While a precond-timer runs (/tmp/.ndg_ptimer.pid alive) the relay
 *   stands down WITHOUT a cancel (the timer's own 0x227 replaces its request). When the timer ends (countdown / Stop) and
 *   the relay still wants preconditioning (/tmp/.ndg_cantx.pc_want, refreshed every 500 ms), the timer hands back via
 *   /tmp/.ndg_cantx.pc_handoff instead of cancelling; the relay then owes the cancel and sends its own 0x227 + 0x558.
 *   A handoff nobody takes within 2.5 s is withdrawn and the timer sends the vendor cancel itself.
 *
 * LOG: every frame (and every refusal) -> --log <USB>/logs/<ts>/CANTX_<ts>.log (path chosen by aa-cluster-tbt/_cantx.sh = the plug
 *   session folder) : wall time, ID, bytes, interlock, result.
 *   Acceptance is NOT visible in the D-Bus reply (micommanager answers rejected Set* calls normally); check the car
 *   DLT (app MMUS): "got binary_list and insert - CANService" = accepted, "Dose not listed in binary_list" = rejected.
 *
 * AA -> CLUSTER TURN-BY-TURN WHILE DRIVING (the maintainer late; mode nav-follow, the ONLY mode that may transmit
 *   while moving). The PARKED interlock is replaced, for this mode only, by the FOLLOW interlock - ALL of:
 *     - /tmp/.ndg_settings.conf has the line AA_CLUSTER_TBT=1 (the stick setting; the hub's AA page toggles it)
 *     - /tmp/.ndg_aa_nav.json (written by bin/aa_nav.so inside AppProjection) is complete (seq == end), fresh
 *       (CLOCK_MONOTONIC M <= 3000 ms old; the shim rewrites it every second) and says active=1 (phone guidance running)
 *     - ndg_canrx reports CARFAM 2D (Inster)
 *   Frames: ONLY 0x115 / 0x123 / 0x1E7 + ISO-TP 0x49B (anything else -> rc 3, also inside this mode), the same payload
 *   rules as the hand tests, values ONLY from the phone's record (maneuver -> MurzzZ table via aa_to_man, roundabouts with
 *   the phone's exit angle -> the factory AppNavi roundabout icons 0x60+k / 0xC0+k (AA_TBT_ROUNDABOUT=0 disables), the
 *   distance as Maps itself displays it (0x8005 display_distance), street / destination text UTF-8 -> UTF-16LE capped at
 *   80 B, ETA from the phone). <= 2 Hz per ID (>= 500 ms apart). Like AppNavi (FrameCluster, 260127): evaluated every
 *   500 ms, each frame sent ONLY WHEN IT CHANGES (no keep-alive; AA_TBT_REFRESH_S=N re-sends every N s, test aid). A step
 *   without a cluster arrow (depart / re-route blip, distance not yet known) keeps the last arrow for <= 2.5 s, then the
 *   arrow is cleared; small distance increases (GPS jitter) are shown only after 3 s; near/far switches at 400/450 m.
 *   Any interlock loss (setting off, record
 *   stale/inactive/incomplete, AA disconnect, not 2D) or SIGTERM -> 0x115 CLEAR x2 + bar 0 (exempt, like nav-clear), then
 *   idle (no TX) until the interlock holds again. Holds the exclusive TX lock only while showing guidance.
 *
 * MAPS -> BATTERY PRECONDITIONING WHILE DRIVING (the maintainer night; also inside nav-follow): 0x227 + 0x558 ONLY,
 *   ONLY while ALL hold (the PRECOND interlock): /tmp/.ndg_settings.conf AA_PRECOND=1 (a stop the phone marks as a charging
 *   station, or one the user marked with the AA page button; see pc_match) or 2 (any destination); the AA record is complete, fresh and active with a destination
 *   distance + ETA; CARFAM 2D. Mirrors AppNavi: ONE 0x227 status 2 + connector (AA_PRECOND_CONN, default 3) per
 *   route / destination change, 0x558 km/min every 5.1 s (vendor >= 5001 ms). Interlock lost (setting off at once;
 *   record stale / guidance ended after a 10 s grace) or SIGTERM -> the vendor CANCEL (0x227 0/0 + 0x558 invalid, exempt).
 *
 * BATTERY PRECONDITIONING TIMER (the maintainer: "a Battery Preconditioning mode that sends Ultra in 15 min in 15 km,
 *   counts down that time and scales down the km"; both builds; mode precond-timer). Started by an explicit tap; MAY run while
 *   driving. 0x227 + 0x558 ONLY (anything else -> rc 3), ONLY while the TIMER interlock holds: ndg_canrx data fresh
 *   (can.json + canall.json <= 2000 ms) AND CARFAM 2D (Inster). AppNavi-shaped: ONE 0x227 status 2 + connector, then 0x558
 *   every 5.1 s with km and min counting down linearly to 0 over the chosen time (min = ceil(remaining s / 60); km scaled
 *   from the start km, >= 1 while time remains). A request file (written by the start tap) is re-read every 1 s: a new token
 *   = re-target (new time/km restart the countdown; connector change = ONE new 0x227), never a cancel in between. Countdown
 *   done, STOP (SIGTERM), interlock lost or the 60 min cap -> the vendor CANCEL (0x558 invalid + 0x227 0/0, exempt).
 *
 * Usage: CANService [--dry-run] [--log F] [--status F] [--rate HZ] <mode> ...
 *   send <id> <b0> .. <b7>                 one frame (id in allowlist; 0x4CC/0x4E8 payload must pass the rules)
 *   cluster <value> <tenths> <unit> <flag> [--hold S]   display (default hold 3 s), re-sent at --rate, then CLEAR
 *   countdown <from_s> <unit> <flag>       value counts down 1/s to 0 (re-sent at --rate), then CLEAR
 *   cluster-clear                          0x4E8 neutral frame x2 (flag F, value 0)
 *   stop-all                               cluster-clear (there is nothing else left to stop)
 *   check                                  print the interlock; sends nothing
 *   watch <secs>                           log preconditioning feedback (2D 0x55E/0x57E, 3DH 0x25D/0x2AD, heater W) 1/s; no TX
 *   cluster-params <dir> [--hold S]        like cluster, values taken from the newest-atime file per group in <dir>
 *   precond <st> <conn> <km> <min> <per> <dur_s> [resend_s]   Inster 0x227 once + 0x558 every <per> s, then the vendor CANCEL
 *   precond-params <dir>                   same, values from the hub page's picks; LIVE: picks are re-read every 1 s (km/min ->
 *                                          next 0x558, connector/status -> ONE new 0x227, never a cancel); START again
 *                                          (P_PCUPD token from the 53 tap) re-reads period/duration and restarts the timer
 *   nav-follow [--for S]                   AA turn-by-turn -> cluster (FOLLOW interlock above); until SIGTERM / S seconds
 *   precond-timer <reqfile>                the preconditioning timer above; <reqfile> = one line "<conn 0-3> <min 1-60> <km 1-300> <token>"
 *   nav-follow-probe <id> <b0..b7>         --dry-run ONLY: one frame through the nav-follow policy (host tests)
 * --dry-run: identical checks and pacing, but prints the frames instead of calling D-Bus (no socket is opened,
 *   no lock/rate/status files are touched). Only in --dry-run may NDG_CANJSON / NDG_CANALL / NDG_AANAV / NDG_SETTINGS / NDG_PCUPD
 *   point the interlocks at other files (host tests). Exit: 0 ok, 2 usage, 3 ID not allowed, 4 interlock, 6 busy, 7 D-Bus, 8 payload.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <dirent.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>

/* ------------------------------------------------------------------ hard-coded policy (NOT configurable) */
/* Roundabout icons (0x115 byte 0), from the factory AppNavi 260127 FrameCluster::ConvertRGIcoidToClusterID (file 0x36deaf0):
   RG roundabout icons 0x0F..0x16 -> 0x60+k (right-hand traffic, counter-clockwise) / 0xC0+k (left-hand traffic, clockwise),
   k = exit position on a clock face, 0 = straight on (k used: 0 1 3 4 6 8 9 11). The same function returns exactly the
   MurzzZ far codes for ordinary turns (41 straight, 46 left, 43 right, 47/42 slight, 45/44 sharp, 48 U-turn). */
static int rb_type_ok(uint8_t t){
  int b = (t&0xF0)==0x60 || (t&0xF0)==0xC0, k=t&0x0F;
  return b && (k==0||k==1||k==3||k==4||k==6||k==8||k==9||k==11); }
static const uint16_t ALLOWED_IDS[] = { 0x4E8, 0x4CC, 0x63E, 0x642, 0x4DF, 0x115, 0x123, 0x1E7, 0x227, 0x558 };
#define ALLOWED_TXT "{0x4E8,0x4CC,0x63E,0x642,0x4DF,0x115,0x123,0x1E7,0x227,0x558; TP 0x49B}"
#define ID_TP_TEXT 0x49B          /* the ONLY ISO-TP ID; only via tx_tp() */
#define ID_NAV  0x115
#define ID_BAR  0x123
#define ID_DEST 0x1E7
#define ID_PCST 0x227
#define ID_PCDT 0x558
static int inster_id(uint16_t id){ return id==ID_NAV||id==ID_BAR||id==ID_DEST||id==ID_PCST||id==ID_PCDT||id==ID_TP_TEXT; }
/* 0x115 clear (MurzzZ: type 08, byte 7 = F0) */
static const uint8_t NAV_CLEAR[8] = {0x08,0x00,0x00,0x00,0x00,0x00,0x00,0xF0};
/* AppNavi 260127 on THIS car (hu_can_tx.log): a route that is active but has no turn to show yet (parked at the
   start) is 0x115 DisplayType 02 ... F0 (+ 0x1E7 + destination name); a cancelled route ends with 0x1E7 all-invalid and an
   EMPTY destination name (TP F4 00 00 00). The 02 frame's byte 3 is AppNavi's bearing to the route; we have none -> 00. */
static const uint8_t NAV_NOTURN[8] = {0x02,0x00,0x00,0x00,0x00,0x00,0x00,0xF0};
/* AppNavi on the 3D-High IONIQ 6 (12-12 captures): after a manoeuvre is passed with no next turn it sends 0x4CC 02 ..,
   the 0x63E all-FF list clear, then this reset 0x4CC 09 ff ff 00 ff ff ff f0 (also at route start). 3D-High only
   (passed to the wire unchanged by to3g; never sent to a 2D car), nav-follow with AA_TBT_LIST=1 only. */
static const uint8_t NAV_RESET[8]  = {0x09,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xF0};
/* 3D-High destination (AppNavi, built-in route 15-12 t=1250-1260, work/logs/drive-20261216.md): approaching the destination
   it sends 0x4CC 70 00 00 00 <metres LE> 00 00 (the flag, counting down) and the card F2 01 70 00 00 "Destination"; on
   arrival 0x4CC 03 ff ff ff ff ff ff f0, then its clears and ~3 s later the 08 idle frame. 3D-High only (refused on 2D).
   Built here as the Inster-shape 0x115 frame [70 00 00 00 hi lo unit tenth] that to3g turns into AppNavi's layout. */
#define NAV_DEST_CODE 0x70
static const uint8_t NAV_ARRIVED[8] = {0x03,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xF0};
static const uint8_t DEST_INVALID[8] = {0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0x00};
static const uint8_t TP_DEST_EMPTY[4] = {0xF4,0x00,0x00,0x00};
static const uint8_t BAR_IDLE[8] = {0xFF,0xFF,0xFF,0xC0,0xFF,0xFF,0xFF,0x00};   /* AppNavi InitSendData 0x36dc980 */
/* 0x227 vendor cancel (AppNavi inType 5: status 0, connector 0) and 0x558 invalid (7FF km / 3FF min) */
static const uint8_t PC_CANCEL[8]  = {0xFF,0x00,0x00,0x00,0x00,0x00,0x00,0x00};
static const uint8_t PC_DT_INV[8]  = {0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xF8};
#define ID_CLUSTER 0x4E8
#define ID_ICON    0x4CC
/* 3D-High cluster "TBT list" (AppNavi sendClusterTBTListInfo_Linux, 3gen), decoded 2026-12-15 from 179 AppNavi frames
   (work/logs/hud-63e-decode-20261215.md): three entries = this manoeuvre, the next, the one after.
   b0 / b1 = unit of entry 1 / 2 (00 = m, T1 = km + T tenths), b2-3 = entry 1 little-endian (always the 0x4CC distance),
   b4-5 / b6-7 = entries 2 / 3 (ff ff = none); all-FF = cleared. AA gives only the current step -> b1 00, b4-7 ff.
   HUD experiment: the HUD may need the list, not just the arrow (see AA_TBT_LIST). */
#define ID_LIST    0x63E
static const uint8_t LIST_CLEAR[8] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
/* 3D-High junction pattern 0x642 (AppNavi sendClusterPattern_Linux, 3gen twin of 0x1E8; CLUSTER-IDS-APPNAVI.md):
   Advanced_TBT_Display 0x0000 = "a turn item exists, no junction picture", all-FF = cleared. AppNavi brackets every
   manoeuvre with these two frames (12-12 captures) and the HUD showed "calculating" right after the first one (15-12).
   HUD experiment (AA_TBT_LIST=1): ONLY these two exact payloads, 3D-High only. */
#define ID_PATTERN 0x642
static const uint8_t PAT_TURN[8]  = {0x00,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0x00};
static const uint8_t PAT_CLEAR[8] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00};
/* 3D-High 0x4DF: AppNavi sends exactly this once per route, 0.7 s after its first TBT card (built-in drive 15-12, t=103.11).
   Meaning unknown (not a constant in AppNavi). Nav-follow with AA_TBT_4DF=1 only, 3D-High only, this one payload. */
#define ID_RSTART  0x4DF
static const uint8_t RSTART[8] = {0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00};
/* TBT card (AppNavi sendClusterTBTListTPInfo_Linux): TP text kind F2. Clear = F2 00 00 00; one card =
   F2 01 <far arrow code> 00 00 <road of that manoeuvre, UTF-16LE> 00 00 00 00 (AppNavi: up to 3 codes, one name). */
static const uint8_t TP_CARD_EMPTY[4] = {0xF2,0x00,0x00,0x00};
/* 3D-High lane guidance (AppNavi sendClusterLaneInfoData_Linux, 3gen ISO-TP 0x680 + 0x681, the same 81 bytes to both;
   traced in the car's AppNavi 2026-12-15, work/logs/appnavi-frames-vs-aa-20261215.md):
   F1, lanes 1..8, 00, then per lane i byte 3+i = 2 bits per icon slot k (1 = this way / lit, 3 = not this way / dimmed;
   no route: all 1 - built-in route drive 15-12 re-read 16-12, work/logs/drive-20261216.md),
   byte 0x13+3i+k = icon code (AppNavi's clock-derived code: 0 straight, 1 slight right, 2 slight left, 3 right, 4 left,
   5 sharp right, 6 sharp left, 7/8 U-turn), everything else 00. Clear = F1 + 80 x 00. AppNavi pairs it with the 0x640
   lane-point distance (bytes 0-1, metres). Nav-follow with AA_TBT_LANES=1 only, 3D-High only. */
#define ID_LANE_A 0x680
#define ID_LANE_B 0x681
#define LANE_LEN  81
#define LANE_SHOW_M 1000      /* lanes shown from 1 km before the turn (AppNavi on 12-12: from 700 m) */
static uint8_t LANE_CLEAR[LANE_LEN] = {0xF1};
static const uint8_t ICON_REQ[8]   = {0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00};
/* neutral 0x4E8: tenths 0 / unit m, value 0, flag F (none) -- Fidel10/WiCAN layout */
static const uint8_t CLUSTER_CLEAR[8] = {0x00,0x00,0x00,0x00,0x00,0x00,0x0F,0x00};
#define GAP_ANY_MS   40      /* >= 40 ms between any two frames */
#define GAP_DISP_MS  200     /* 0x4E8 / 0x4CC each <= 5 Hz */
#define FRESH_MS     2000    /* interlock data freshness */
#define HOLD_MAX_S   120

static const char *DBUS_SOCK = "/var/run/dbus/system_bus_socket";
static const char *P_CANJSON = "/tmp/.ndg_can.json", *P_CANALL = "/tmp/.ndg_canall.json";
/* (public release): the Inster frames need the car to BE an Inster, not just any 2D-family car (Kona, Niro,
 * Soul ... are 2D-family too, and their meaning of 0x115/0x227/0x558 is unverified). CARCODE comes from ndg_canrx, which
 * takes it from payload.sh (MICOM dmesg "Car Type : AX" or AppHomeScreen -pvv:0x55). Unknown car type = refused. */
static int setting_int(const char *key, int def);
/* later (the maintainer): another car with the Inster's message set may TRY the Inster frames when its owner opted in
 * (stick setting TRY_UNTESTED=1, "Try it anyway" in the hub). That is the 2D family and 3D-Low: AppNavi builds the SAME
 * classic messages for canDBGen < 2 (2D, 3DLow) and switches to other IDs only for >= 2 (3DHigh). Logged as untested. */
static int is_ax_json(const char *j){ return j && strstr(j,"\"CARCODE\":\"AX\"") != NULL; }
static int is_classic_json(const char *j){ return j && (strstr(j,"\"CARFAM\":\"2D\"") || strstr(j,"\"CARFAM\":\"3DL\"")); }
static int is_inster_json(const char *j){
  if (!is_classic_json(j)) return 0;
  return (is_ax_json(j) && strstr(j,"\"CARFAM\":\"2D\"")) || setting_int("TRY_UNTESTED",0) == 1; }
/* (the maintainer: "if we can theorize 3d can messages then include ... label them untested, even more untested"):
 * 3D-High cars (Ioniq 5/6, EV6). AppNavi's own >= 2 branch sends the same content under other IDs with swapped byte /
 * nibble order (Ghidra, features/can-tx/3D-HIGH-TX.md). We build the Inster frame as always, check it with the same
 * rules, then translate it (to3g). Needs TWO opt-ins: TRY_UNTESTED=1 and TRY_3D_CAN=1. Never tried on any car. */
static int is_3d_json(const char *j){ return j && strstr(j,"\"CARFAM\":\"3DH\"") && setting_int("TRY_UNTESTED",0) == 1 && setting_int("TRY_3D_CAN",0) == 1; }
static int tx_car_ok(const char *j){ return is_inster_json(j) || is_3d_json(j); }
static const char *carword(const char *j){
  if (is_3d_json(j)) return "3D-High car: THEORETICAL translated frames (TRY_UNTESTED=1 + TRY_3D_CAN=1), never tried on any car";
  if (!is_inster_json(j)) return "NOT an Inster or an opted-in car (needs CARFAM 2D + CARCODE AX, or TRY_UNTESTED=1 on 2D/3DL, or both opt-ins on 3DH)";
  return (is_ax_json(j) && strstr(j,"\"CARFAM\":\"2D\"")) ? "Inster (AX, 2D)" : "untested 2D/3DL car (not an Inster; TRY_UNTESTED=1)"; }
/* Inster (classic) frame -> the 3D-High frame AppNavi sends for the same content (canDBGen >= 2 branch). */
#define SWN(x) ((uint8_t)((((x) >> 4) & 0x0F) | (((x) & 0x0F) << 4)))
/* CAR-CHECKED 2026-12-12 against AppNavi's own frames on an IONIQ 6 (fw 260319, HU CAN-TX capture during built-in
 * guidance): 0x4CC km = `43 00 00 FF 01 00 F1 70` (1.7 km: d6 high nibble F, not 0); 0x640 bar = `FF FF FF 00 FF FF FF LL`
 * (d6 FF; also FF when idle); 0x4E8 d3 = the icon byte AppNavi last sent on 0x4CC (`31 11 3A 24 03 00 60 00` while 0x4CC
 * shows 0x24). Everything else below matched as theorised. */
static uint8_t g_icon3d = 0xFF;   /* d3 of the last 0x4CC built here: repeated in 0x4E8 d3 */
static uint16_t to3g(uint16_t id, const uint8_t c[8], uint8_t n[8]){
  memcpy(n,c,8);
  switch (id){
  case 0x115:
    if (c[0]==0x08 || c[0]==0x02){ n[7]=0; g_icon3d=n[3]; return 0x4CC; }   /* idle/clear or route-active no-turn */
    if (!memcmp(c,NAV_RESET,8)){ g_icon3d=0; return 0x4CC; }      /* AppNavi's reset 09 ff ff 00 ff ff ff f0, as is */
    if (!memcmp(c,NAV_ARRIVED,8)){ g_icon3d=0xFF; return 0x4CC; }  /* AppNavi's arrival 03 ff ff ff ff ff ff f0, as is */
    if (c[0]==NAV_DEST_CODE){ n[3]=0; n[4]=c[5]; n[5]=c[4];        /* destination flag: AppNavi 70 00 00 00 2c 01 00 00 (300 m) */
      if (c[6]>>4){ n[6]=(uint8_t)(0xF0|(c[6]>>4)); n[7]=SWN(c[7]); } else { n[6]=0; n[7]=0; }   /* km form: inferred, not seen */
      g_icon3d=0; return 0x4CC; }
    n[4]=c[5]; n[5]=c[4];                                        /* 3D-High 0x4CC: distance little-endian */
    if (c[6]>>4){ n[3]=0xFF; n[6]=(uint8_t)(0xF0|(c[6]>>4)); n[7]=SWN(c[7]); }   /* km: F + unit, tenths in high nibble */
    else if (c[0]!=0x0D && c[0]!=0x1F && c[0]!=0x19){ n[3]=0xFF; n[6]=0xF0; n[7]=0; } /* far metres */
    else { n[6]=0; n[7]=0; }                                     /* near metres (0x0D/0x1F/0x19) */
    g_icon3d=n[3]; return 0x4CC;
  case 0x123: if (!memcmp(c,BAR_IDLE,8)){ static const uint8_t I3[8]={0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0x00}; memcpy(n,I3,8); return 0x640; }  /* AppNavi 3DH idle */
    n[0]=c[1]; n[1]=c[0]; n[2]=SWN(c[2]); n[3]=(uint8_t)(((c[3]>>6)&3)|((c[3]&0x0F)<<4)); n[4]=c[5]; n[5]=c[4]; n[6]=0xFF; return 0x640;
  case 0x1E7: n[0]=SWN(c[0]); n[3]=g_icon3d; n[4]=c[5]; n[5]=c[4]; n[6]=(uint8_t)(((c[6]&3)<<6)|(((c[6]>>2)&3)<<4)|((c[6]>>4)&0x0F)); return 0x4E8;
  case 0x227: n[3]=(uint8_t)((c[3]&7)<<5); n[4]=(uint8_t)((c[4]>>5)&7); return 0x0C7;   /* status<<5, connector in b0-2 */
  case 0x558: { unsigned D=((unsigned)c[5]<<3)|(c[6]>>5), T=((unsigned)(c[6]&0x1F)<<5)|(c[7]>>3);
                n[5]=(uint8_t)(D&0xFF); n[6]=(uint8_t)(((D>>8)&7)|((T&0x1F)<<3)); n[7]=(uint8_t)((T>>5)&0x1F); return 0x4ED; }  /* Intel */
  }
  return 0; }
static const char *P_LOCK = "/tmp/.ndg_cantx.lock", *P_RATE = "/tmp/.ndg_cantx.rate";   /* P_LOCK = the NAV channel */
static const char *P_LOCK_PC = "/tmp/.ndg_cantx.pc.lock", *P_LOCK_RATE = "/tmp/.ndg_cantx.rate.lock";
static const char *P_PCWANT = "/tmp/.ndg_cantx.pc_want", *P_PCHAND = "/tmp/.ndg_cantx.pc_handoff";
static const char *P_PTPID = "/tmp/.ndg_ptimer.pid";
static const char *P_RING = "/tmp/.ndg_cantx.ring", *P_HOLDPID = "/tmp/.ndg_cantx.hold.pid";
static const char *p_status = "/tmp/.ndg_cantx.json";
static const char *P_AANAV = "/tmp/.ndg_aa_nav.json", *P_SETTINGS = "/tmp/.ndg_settings.conf", *P_FOLLOWPID = "/tmp/.ndg_cantx.follow.pid";
#define FOLLOW_STALE_MS 3000   /* nav record older than this -> clear */
#define FOLLOW_GAP_MS   500    /* nav-follow: every ID <= 2 Hz */
#define REACT_GAP_MS    150    /* nav-follow RE-ASSERT (only right after another app replaced our frame on the cluster): */
#define REACT_MAX_S     5      /*   per-ID gap 150 ms and at most 5 per rolling second, i.e. <= ~6.7 Hz only while under attack */
static int g_fast = 0;         /* 1 = this tx() is such a re-assert (rate limiter uses REACT_GAP_MS) */
static int g_follow = 0;       /* 1 = nav-follow policy: FOLLOW / PRECOND interlocks instead of PARKED */
static int g_ptimer = 0;       /* 1 = precond-timer policy: TIMER interlock (fresh data + 2D) instead of PARKED, 0x227/0x558 only */
/* nav-follow's ROUTE STATE frame (see nav_follow). AppNavi sends it on a 3D-High car as 0x0C7 = ff 00 00 20 00 00 00 00
   when a route starts (and ff 00 00 00 .. = no route); it is the 2D 0x227 (status<<5) translated by to3g(). g_rs makes
   that one TX call use the NAV interlock instead of the preconditioning relay's. */
static int g_rs = 0;
static int g_rs_on = 0;       /* 1 = our route-state ACTIVE frame is standing (the cancel is owed) */
static int g_pat_on = 0;      /* 1 = our 0x642 "turn exists" frame is standing (the all-FF clear is owed) */
static int g_lane_on = 0;     /* 1 = our 0x680/0x681 lane picture is standing (the clear is owed) */
static int g_list_on = 0;     /* 1 = our 0x63E TBT list is standing (the all-FF clear is owed) */
static int g_card_on = 0;     /* 1 = our F2 TBT card is standing (the F2 clear is owed) */
#define RS_REASSERT_MS 30000   /* re-send the route state every 30 s while guiding (AppNavi: once per route) */
#define PC_PERIOD_MS 5100  /* relay 0x558 cadence (AppNavi >= 5001 ms) */
#define PC_GRACE_MS 10000  /* record stale / guidance off this long -> vendor cancel */
static char g_follow_why[400] = "";

static int dry = 0;
static const char *logpath = NULL;
static double rate_hz = 4.0;
static volatile sig_atomic_t g_stop = 0;
static const char *g_mode = "?";
static char g_state[96] = "idle";

/* ------------------------------------------------------------------ time */
static long mono_ms(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec*1000L + t.tv_nsec/1000000; }
static long wall_ms(void){ struct timespec t; clock_gettime(CLOCK_REALTIME,&t); return t.tv_sec*1000L + t.tv_nsec/1000000; }
/* : the last payload ANY head-unit app asked MICOM to send for a cluster ID, as noted (listen-only) by payload.sh's
 * HU CAN-TX capture in /tmp/.ndg_hu_<lo byte> ("08 00 00 24 00 00 00 f0"). 1 = read; *mt = its write time (wall ms).
 * nav-follow uses it to notice AppNavi overwriting our arrow (its no-route 0x115 type 08 / 0x1E7) and re-send ours. */
static int hu_last(const char *lo, uint8_t b[8], long *mt){
  char p[96]; const char *d = getenv("NDG_HUDIR"); snprintf(p,sizeof p,"%s/.ndg_hu_%s", d && *d ? d : "/tmp", lo);
  struct stat st; if (stat(p,&st)) return 0;
  FILE *f=fopen(p,"r"); if (!f) return 0; unsigned v[8]; int n=fscanf(f,"%x %x %x %x %x %x %x %x",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7]); fclose(f);
  if (n!=8) return 0; for (int i=0;i<8;i++) b[i]=(uint8_t)v[i];
  *mt = (long)st.st_mtim.tv_sec*1000L + st.st_mtim.tv_nsec/1000000; return 1; }
/* 3D-High: what we last SENT on 0x4CC / 0x640 / 0x4E8 after to3g() (AppNavi overwrites those, not the Inster IDs).
 * [0]=0x4CC [1]=0x640 [2]=0x4E8; g_w3dv[k]=1 once sent. */
static uint8_t g_w3d[3][8]; static int g_w3dv[3];
static int w3d_k(uint16_t wid){ return wid==0x4CC?0:wid==0x640?1:wid==0x4E8?2:-1; }
/* The capture (/tmp/.ndg_hu_<lo>) is written by a shell loop that reads dbus-monitor: under load it lags 0.5-1 s behind
   the bus. So the file can still hold a frame WE sent one or two sends ago while g_w3d[] already holds the newest one,
   and comparing against "the newest" alone raised a bogus "another app sent ... over ours" for our own older frame
   (109 of 191 alarms on the 2026-12-14 13:38 drive). A captured frame is "ours" if it is ANY of our last few. */
#define W3D_HIST 8
static uint8_t g_wh[3][W3D_HIST][8]; static int g_whn[3];
static long g_over_hm = 0;   /* capture time of the frame that was flagged */
static void w3d_remember(int k, const uint8_t w[8]){ memcpy(g_wh[k][g_whn[k]%W3D_HIST],w,8); g_whn[k]++; }
static int w3d_ours(int k, const uint8_t b[8]){ int i, n = g_whn[k]<W3D_HIST?g_whn[k]:W3D_HIST;
  for (i=0;i<n;i++) if (!memcmp(g_wh[k][i],b,8)) return 1; return 0; }
/* another app sent its own frame for our Inster ID `id` (or its 3D-High twin) after `since` (wall ms) and it differs
 * from ours -> 1, hb = their payload. The capture writes /tmp/.ndg_hu_<lo byte> for 0x115/0x123/0x1E7/0x4CC/0x640/0x4E8. */
static int hu_over(uint16_t id, const uint8_t ours[8], long since, uint8_t hb[8]){
  long hm; char lo[4]; snprintf(lo,sizeof lo,"%02x",id&0xFF);
  if (hu_last(lo,hb,&hm) && hm > since+50 && memcmp(hb,ours,8)){ g_over_hm=hm; return 1; }
  uint16_t t = id==0x115?0x4CC : id==0x123?0x640 : id==0x1E7?0x4E8 : 0; int k=w3d_k(t);
  if (k>=0 && g_w3dv[k]){ snprintf(lo,sizeof lo,"%02x",t&0xFF);
    if (hu_last(lo,hb,&hm) && hm > since+50 && !w3d_ours(k,hb)){ g_over_hm=hm; return 1; } }
  return 0; }
/* the last 0x680 lane frame ANY app sent (payload.sh: first 8 payload bytes in /tmp/.ndg_hu_80) is newer than ours and is
   neither our current nor our previous picture -> another app replaced ours */
static int lane_over(const uint8_t *ours, const uint8_t prev[8], long since){
  uint8_t hb[8]; long hm;
  if (!hu_last("80",hb,&hm) || hm <= since+50) return 0;
  if (!memcmp(hb,ours,8) || !memcmp(hb,prev,8)) return 0;
  g_over_hm=hm; return 1; }
static void sleep_ms(long ms){ if (ms<=0) return; struct timespec r={ms/1000,(ms%1000)*1000000L}; while (nanosleep(&r,&r)<0 && errno==EINTR && !g_stop); }
static long t_start;
static void wall_str(char *b, size_t n){
  long w=wall_ms(); time_t s=w/1000; struct tm tm; localtime_r(&s,&tm);
  size_t k=strftime(b,n,"%Y-%m-%d %H:%M:%S",&tm); snprintf(b+k,n-k,".%03ld",w%1000); }

/* ------------------------------------------------------------------ log + status ring */
static void sanitize(char *s){ for (;*s;s++) if (*s=='"'||*s=='\\'||(unsigned char)*s<0x20) *s=' '; }
static void ring_add(const char *line){
  if (dry) return;
  static char buf[40][400]; int n=0; FILE *f=fopen(P_RING,"r");   /* 400 B lines: the hub shows a tapped line in full */
  if (f){ while (n<40 && fgets(buf[n],sizeof buf[n],f)){ buf[n][strcspn(buf[n],"\n")]=0; n++; } fclose(f); }
  int keep = n>=14 ? 13 : n; FILE *o=fopen(P_RING,"w"); if (!o) return;
  for (int i=n-keep;i<n;i++) fprintf(o,"%s\n",buf[i]);
  char l[400]; snprintf(l,sizeof l,"%s",line); sanitize(l); fprintf(o,"%s\n",l); fclose(o); }
static char g_fsum[200]="", g_fstate[16]="";     /* nav-follow: one human line + state (showing|noturn|idle|busy) */
static void write_status(const char *il){
  if (dry || !p_status) return;
  char tmp[300]; snprintf(tmp,sizeof tmp,"%s.tmp",p_status); FILE *o=fopen(tmp,"w"); if (!o) return;
  char st[96]; snprintf(st,sizeof st,"%s",g_state); sanitize(st);
  char ilc[400]; snprintf(ilc,sizeof ilc,"%s",il?il:""); sanitize(ilc);
  char lp[300]; snprintf(lp,sizeof lp,"%s",logpath?logpath:""); sanitize(lp);
  char fs[200]; snprintf(fs,sizeof fs,"%s",g_fsum); sanitize(fs);
  fprintf(o,"{\"T\":%ld,\"mode\":\"%s\",\"state\":\"%s\",\"pid\":%d,\"il\":\"%s\",\"log\":\"%s\",\"fstate\":\"%s\",\"follow\":\"%s\",\"last\":[",
          wall_ms()/1000,g_mode,st,(int)getpid(),ilc,lp,g_fstate,fs);
  FILE *f=fopen(P_RING,"r"); int first=1; char l[420];
  if (f){ while (fgets(l,sizeof l,f)){ l[strcspn(l,"\n")]=0; sanitize(l); fprintf(o,"%s\"%s\"",first?"":",",l); first=0; } fclose(f); }
  fprintf(o,"]}\n"); fclose(o); rename(tmp,p_status); }
static void logf_(const char *fmt, ...){
  char msg[1200], ts[40]; va_list ap; va_start(ap,fmt); vsnprintf(msg,sizeof msg,fmt,ap); va_end(ap);
  wall_str(ts,sizeof ts);
  if (dry) printf("[t+%5ldms] %s\n", mono_ms()-t_start, msg); else printf("%s %s\n",ts,msg);
  fflush(stdout);
  if (logpath){ FILE *f=fopen(logpath,"a"); if (f){ fprintf(f,"%s pid=%d %s%s\n",ts,(int)getpid(),dry?"[DRY-RUN] ":"",msg); fclose(f); } }
  char sh[400]; snprintf(sh,sizeof sh,"%.8s %s",ts+11,msg); ring_add(sh); }

/* ------------------------------------------------------------------ policy checks */
static int id_allowed(long id){ for (size_t i=0;i<sizeof ALLOWED_IDS/sizeof ALLOWED_IDS[0];i++) if (id==ALLOWED_IDS[i]) return 1; return 0; }
static int payload_ok(uint16_t id, const uint8_t d[8], const char **why){
  if (id==ID_RSTART){ if (!memcmp(d,RSTART,8)) return 1; *why="0x4DF payload must be 00 00 08 00 00 00 00 00 (AppNavi route start)"; return 0; }
  if (id==ID_PATTERN){ if (!memcmp(d,PAT_TURN,8) || !memcmp(d,PAT_CLEAR,8)) return 1;
    *why="0x642 payload must be 00 00 FF FF FF FF 00 00 (turn, no picture) or FF FF FF FF FF FF 00 00 (cleared)"; return 0; }
  if (id==ID_LIST){            /* 3D-High TBT list (HUD experiment, AA_TBT_LIST=1): only the shape nav-follow builds
                                  (one entry: u 00 dd dd ff ff ff ff, u = 00 metres or T1 km) or the all-FF clear */
    if (!memcmp(d,LIST_CLEAR,8)) return 1;
    int km = d[0]!=0;
    if ((d[1] && d[1]!=0xFF) || d[4]!=0xFF || d[5]!=0xFF || d[6]!=0xFF || d[7]!=0xFF || (km && ((d[0]&0x0F)!=1 || (d[0]>>4)>9 || d[3] || d[2]>99))){
      *why="0x63E payload must be 00 00|FF mm mm FF FF FF FF (metres; FF = destination), T1 00 kk 00 FF FF FF FF (km, T tenths) or all FF"; return 0; }
    return 1; }
  if (id==ID_ICON){ if (!memcmp(d,ICON_REQ,8)) return 1; *why="0x4CC payload must be 02 00 00 00 00 00 00 00"; return 0; }
  if (id==ID_CLUSTER){
    if ((d[0]&0x0F) > 4){ *why="0x4E8 unit nibble must be 0..4"; return 0; }
    if (d[1]||d[2]||d[3]||d[7]){ *why="0x4E8 bytes 1,2,3,7 must be 0 (WiCAN layout)"; return 0; }
    uint8_t f=d[6]; if (!(f<=4 || f==0x0F)){ *why="0x4E8 flag must be 0..4 or F"; return 0; }
    return 1; }
  if (id==ID_NAV){
    if (!memcmp(d,NAV_CLEAR,8) || !memcmp(d,NAV_NOTURN,8) || !memcmp(d,NAV_RESET,8) || !memcmp(d,NAV_ARRIVED,8)) return 1;
    static const uint8_t T[]={0x0D,0x1F,0x19,0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0xAD,0xAE,NAV_DEST_CODE}; int ok=0;
    for (size_t i=0;i<sizeof T;i++) if (d[0]==T[i]) ok=1;
    int rb = rb_type_ok(d[0]);
    if (!ok && !rb){ *why="0x115 maneuver type not in the MurzzZ table / the AppNavi roundabout icons / the 3D-High destination flag 70"; return 0; }
    if (d[0]==NAV_DEST_CODE && d[3]){ *why="0x115 destination flag 70: byte 3 must be 0"; return 0; }
    if (d[1]||d[2]){ *why="0x115 bytes 1,2 must be 0"; return 0; }
    if (!(d[3]==0x00||d[3]==0x06||d[3]==0x0C||d[3]==0x12||d[3]==0x1E||d[3]==0x24||d[3]==0x2A||(rb && d[3]==0x18))){ *why="0x115 direction not in table"; return 0; }
    if ((d[6]&0x0F) || (d[6]>>4)>1){ *why="0x115 byte 6 = unit<<4 (0 m / 1 km)"; return 0; }
    if ((d[7]>>4) || (d[7]&0x0F)>9){ *why="0x115 byte 7 = tenth 0..9"; return 0; }
    return 1; }
  if (id==ID_BAR){
    /* 0x123 = vendor HU_CLU_PE_07 (CLUSTER-MESSAGES.md): bytes 0-2 = Remained_Distance to the LANE-guidance point. We have no
       lane point: FF FF FF (else the cluster shows a stray "0 m" box), bar in byte 7; idle = AppNavi's InitSendData frame */
    if (!memcmp(d,BAR_IDLE,8)) return 1;
    /* AA_TBT_LANES (3D-High only, checked in tx()): bytes 0-1 = metres to the lane point (big-endian here; to3g swaps),
       1..LANE_SHOW_M, byte 2 = 00 (unit m) - AppNavi's 640 bc 02 00 00 .. next to its lane picture (12-12) */
    if (d[0]!=0xFF && d[2]==0 && !d[3] && d[4]==0xFF && d[5]==0xFF && !d[6] && d[7]<=100){
      unsigned m=((unsigned)d[0]<<8)|d[1]; if (m>=1 && m<=LANE_SHOW_M) return 1;
      *why="0x123 lane-point distance must be 1..1000 m"; return 0; }
    if (d[0]!=0xFF||d[1]!=0xFF||d[2]!=0xFF||d[3]||d[4]!=0xFF||d[5]!=0xFF||d[6]||d[7]>100){ *why="0x123 must be FF FF FF 00 FF FF 00 LL (LL 0..100) or the idle FF FF FF C0 FF FF FF 00"; return 0; }
    return 1; }
  if (id==ID_DEST){
    if (!memcmp(d,DEST_INVALID,8)) return 1;                 /* AppNavi's end-of-route frame */
    /* byte 6: 09 = ETA clock (HH:MM, MurzzZ), 0A = remaining time (H:MM to go; what AppNavi sends on THIS car) */
    if ((d[0]>>4)>1 || (d[0]&0x0F)>9 || !(d[6]==0x09||d[6]==0x0A) || d[1]>(d[6]==0x09?23:99) || d[2]>59 || d[3] || d[7]){ *why="0x1E7 must be [unit<<4|tenth] HH MM 00 dist_hi dist_lo 09|0A 00"; return 0; }
    return 1; }
  if (id==ID_PCST){
    int st=d[3], cn=d[4]>>5;
    if (d[0]!=0xFF||d[1]||d[2]||d[5]||d[6]||d[7]||(d[4]&0x1F)){ *why="0x227 must be the AppNavi layout FF 00 00 SS CC 00 00 00"; return 0; }
    if (!(st<=2||st==7) || (cn>3 && cn!=7) || (st==7)!=(cn==7) || (st<2 && cn)){ *why="0x227 status 0/1/2 (+connector 0..3 only with status 2) or 7/7"; return 0; }
    if (st==2 && cn==1){ *why="0x227 connector 1 (AC) refused: the car treats it like a cancel (on-car)"; return 0; }
    return 1; }
  if (id==ID_PCDT){
    if (d[0]!=0xFF||d[1]||d[2]||d[3]||d[4]||(d[7]&7)){ *why="0x558 must be FF 00 00 00 00 D>>3 .. (AppNavi layout)"; return 0; }
    return 1; }
  *why="ID not allowed"; return 0; }
/* lane picture 0x680/0x681: exactly AppNavi's stTPLaneInfo shape (see ID_LANE_A); anything else is refused */
/* lane icon codes, from AppNavi's own frames paired with the phone's lanes at the same junctions (drives 15-12): a clockwise
   compass 1 straight, 2 slight right, 3 right, 4 sharp right, 5 U-turn, 6 sharp left, 7 left, 8 slight left (1/2/3/7 seen,
   the rest by the pattern); a straight+right lane = 10 + 12. Other two-arrow codes exist (09 0C 0D 13 14 23) but are not
   tied to phone data, so they are never sent. */
static int lane_icon_ok(uint8_t ic){ return (ic>=1 && ic<=8) || ic==0x10 || ic==0x12; }
static int lane_ok(const uint8_t *p, int n, const char **why){
  if (n!=LANE_LEN || p[0]!=0xF1){ *why="lane frame must be 81 bytes starting F1"; return 0; }
  if (!memcmp(p,LANE_CLEAR,LANE_LEN)) return 1;
  int nl=p[1];
  if (nl<1 || nl>8 || p[2]){ *why="lane frame: 1..8 lanes, byte 2 = 00"; return 0; }
  for (int i=0;i<16;i++){
    uint8_t pv=p[3+i];
    for (int k=0;k<3;k++){ int v=(pv>>(2*k))&3, ic=p[0x13+3*i+k];
      if (i>=nl && (v||ic)){ *why="lane frame: data beyond the lane count"; return 0; }
      if (v==2){ *why="lane frame: possibility 2 is not used (1 this way, 3 not this way)"; return 0; }
      if (!v && ic){ *why="lane frame: icon in an unused slot"; return 0; }
      if (v && !lane_icon_ok(ic)){ *why="lane frame: icon code 1..8 (compass) or 0x10/0x12 (straight+right lane)"; return 0; } }
    if (pv>>6){ *why="lane frame: possibility bits 6-7 unused"; return 0; } }
  for (int b=0x43;b<LANE_LEN;b++) if (p[b]){ *why="lane frame: bytes 0x43.. (pocket/bus/hi-pass masks) must be 00"; return 0; }
  return 1; }
/* ISO-TP 0x49B text: F0 + UTF-16LE + 00 00 (street) or F4 00 + UTF-16LE + 00 00 (destination); <= 80 bytes */
static int card_code_ok(uint8_t c){ return (c>=0x41 && c<=0x49) || c==0xAD || c==0xAE || c==NAV_DEST_CODE || rb_type_ok(c); }
static int tp_ok(const uint8_t *p, int n, const char **why){
  if (n<4 || n>80){ *why="0x49B text length 4..80"; return 0; }
  if (p[0]==0xF2){             /* TBT card (AA_TBT_CARDS): the clear, or one card in AppNavi's shape */
    if (n==4 && !memcmp(p,TP_CARD_EMPTY,4)) return 1;
    if (n<9 || p[1]!=1 || !card_code_ok(p[2]) || p[3] || p[4]){ *why="F2 card must be F2 00 00 00 or F2 01 <far arrow code> 00 00 <name> 00 00 00 00"; return 0; }
    if ((n-5)%2 || p[n-1] || p[n-2] || p[n-3] || p[n-4]){ *why="F2 card: UTF-16LE name + 00 00 00 00"; return 0; }
    for (int i=5;i<n-4;i+=2) if (!p[i] && !p[i+1]){ *why="F2 card: NUL inside the name"; return 0; }
    return 1; }
  int hdr = p[0]==0xF0 ? 1 : (p[0]==0xF4 && p[1]==0x00 ? 2 : 0);
  if (!hdr){ *why="0x49B must start F0 (street) or F4 00 (destination)"; return 0; }
  if ((n-hdr)%2 || p[n-1] || p[n-2]){ *why="0x49B: UTF-16LE + 00 00 terminator"; return 0; }
  return 1; }

/* ------------------------------------------------------------------ ndg_canrx JSON (receive-only data) */
static char *slurp(const char *p, long *age_ms){
  struct stat st; if (stat(p,&st)<0) return NULL;
  struct timespec now; clock_gettime(CLOCK_REALTIME,&now);
  *age_ms = (now.tv_sec - st.st_mtim.tv_sec)*1000L + (now.tv_nsec - st.st_mtim.tv_nsec)/1000000L;
  FILE *f=fopen(p,"r"); if (!f) return NULL;
  size_t cap=1<<20; char *b=malloc(cap+1); if (!b){ fclose(f); return NULL; }
  size_t n=fread(b,1,cap,f); fclose(f); b[n]=0; return b; }
/* "KEY":number  (exact key match) */
static int jnum(const char *j, const char *key, double *v){
  char pat[64]; snprintf(pat,sizeof pat,"\"%s\":",key); const char *p=j;
  while ((p=strstr(p,pat))){ if (p==j || p[-1]=='{' || p[-1]==','){ char *e; double x=strtod(p+strlen(pat),&e); if (e!=p+strlen(pat)){ *v=x; return 1; } } p++; }
  return 0; }
static int jok(const char *j, const char *key){ char k[64]; snprintf(k,sizeof k,"%s_OK",key); double v; return jnum(j,k,&v) && v==1; }
typedef struct { int ok; long age; uint8_t d[8]; int len; } frame_t;
/* canall row: [bus,"ID",dlc,count,rate,age_ms,"HEX",...] ; effective age = row age + file age */
static frame_t row(const char *all, long fileage, int bus, int id){
  frame_t f; memset(&f,0,sizeof f); char pat[32]; snprintf(pat,sizeof pat,"[%d,\"%03X\",",bus,id);
  const char *p=all?strstr(all,pat):NULL; if (!p) return f;
  int dlc; long cnt, age; double rate; char hex[40];
  if (sscanf(p+strlen(pat),"%d,%ld,%lf,%ld,\"%32[0-9A-Fa-f]\"",&dlc,&cnt,&rate,&age,hex)!=5) return f;
  int n=(int)strlen(hex)/2; if (n>8) n=8;
  for (int i=0;i<n;i++){ unsigned b; sscanf(hex+2*i,"%2x",&b); f.d[i]=(uint8_t)b; }
  f.len=n; f.age=age+(fileage>0?fileage:0); f.ok=1; return f; }

typedef struct {
  int ok; char why[700]; int fam2d; int inster; int car3d; int fresh;
  double soc; int soc_ok; double amb; int amb_ok; double heatw; int heat_ok;
} il_t;

static void interlock(il_t *r){
  memset(r,0,sizeof *r);
  const char *pj=P_CANJSON, *pa=P_CANALL;
  if (dry){ if (getenv("NDG_CANJSON")) pj=getenv("NDG_CANJSON"); if (getenv("NDG_CANALL")) pa=getenv("NDG_CANALL"); }
  long aj=-1, aa=-1; char *j=slurp(pj,&aj), *a=slurp(pa,&aa);
  char *w=r->why; size_t n=sizeof r->why; int bad=0;
  if (j){ r->fam2d = strstr(j,"\"CARFAM\":\"2D\"")!=NULL; r->inster = is_inster_json(j); r->car3d = !r->inster && is_3d_json(j); }   /* identity: read even if the file is stale (it does not change) */
#define ADD(...) do{ size_t _l=strlen(w); snprintf(w+_l,n-_l,__VA_ARGS__); }while(0)
  if (j && r->inster && !(is_ax_json(j) && r->fam2d)) ADD("UNTESTED 2D/3DL car, not an Inster (TRY_UNTESTED=1); ");
  if (r->car3d) ADD("THEORETICAL 3D-High translation, never tried (TRY_UNTESTED=1 + TRY_3D_CAN=1); ");
  if (!j || !a){ ADD("NO-DATA: %s missing (is ndg_canrx running?)", !j?pj:pa); free(j); free(a); return; }
  if (aj>FRESH_MS || aa>FRESH_MS){ ADD("STALE: can.json %ldms canall.json %ldms (>%d)", aj, aa, FRESH_MS); free(j); free(a); return; }
  ADD("files %ld/%ldms", aj, aa); r->fresh=1;
  frame_t clu=row(a,aa,1,0x4F1), whl=row(a,aa,1,0x386), tcs=row(a,aa,1,0x394), epb=row(a,aa,1,0x490), g56e=row(a,aa,0,0x56E);
  if (!clu.ok || clu.age>FRESH_MS){ ADD("; CLU11 0x4F1 %s", clu.ok?"stale":"missing"); bad=1; }
  else { unsigned v=clu.d[1] | ((unsigned)(clu.d[2]&1)<<8); ADD("; Vanz %u", v); if (v){ bad=1; ADD("!=0"); } }
  if (!whl.ok || whl.age>FRESH_MS){ ADD("; WHL_SPD11 0x386 %s", whl.ok?"stale":"missing"); bad=1; }
  else { unsigned s[4]; for (int i=0;i<4;i++) s[i]=whl.d[2*i] | ((unsigned)(whl.d[2*i+1]&0x3F)<<8);
         ADD("; whl %u/%u/%u/%u", s[0],s[1],s[2],s[3]); if (s[0]||s[1]||s[2]||s[3]){ bad=1; ADD("!=0"); } }
  /* parking brake (on-car: TCS13 StandStill dropped to 0 after a few s parked with EPB applied, wheels 0 -> a nav
     test was cut off). Now: wheels 0 AND Vanz 0 (above) AND (EPB applied OR (StandStill AND PBRAKE_ACT)). */
  int brk_tcs=0, brk_epb=0;
  if (!tcs.ok || tcs.age>FRESH_MS) ADD("; TCS13 0x394 %s", tcs.ok?"stale":"missing");
  else { int ss=(tcs.d[5]>>7)&1, pb=(tcs.d[6]>>5)&1; ADD("; standstill %d pbrake %d", ss, pb); brk_tcs = ss && pb; }
  if (!epb.ok || epb.age>FRESH_MS) ADD("; EPB11 0x490 %s", epb.ok?"stale":"missing");
  else { int st=(epb.d[2]>>3)&7; ADD("; EPB %d", st); brk_epb = st==2; }
  if (!brk_tcs && !brk_epb){ bad=1; ADD("(parking brake not confirmed: need EPB=2 or standstill+pbrake)"); }
  if (g56e.ok){ unsigned v=((unsigned)(g56e.d[5]&1)<<8) + g56e.d[6]; ADD("; 0x56E spd %u", v); if (v){ bad=1; ADD("!=0"); } }
  else ADD("; 0x56E not seen");
  ADD("; gear P n/a");
  double v;
  if (jok(j,"SOC") && jnum(j,"SOC",&v)){ r->soc=v; r->soc_ok=1; }
  if (jok(j,"AMB") && jnum(j,"AMB",&v)){ r->amb=v; r->amb_ok=1; }
  if (jok(j,"HEATW") && jnum(j,"HEATW",&v)){ r->heatw=v; r->heat_ok=1; }
  r->ok=!bad;
  free(j); free(a);
#undef ADD
}

/* ------------------------------------------------------------------ minimal raw D-Bus client */
static int dfd=-1; static uint32_t dserial=1;
typedef struct { uint8_t *b; size_t n, cap; } buf_t;
static void bput(buf_t *b, const void *p, size_t n){ if (b->n+n>b->cap){ b->cap=(b->n+n)*2+64; b->b=realloc(b->b,b->cap); } memcpy(b->b+b->n,p,n); b->n+=n; }
static void bpad(buf_t *b, size_t a){ static const uint8_t z[8]={0}; while (b->n%a) bput(b,z,1); }
static void bu32(buf_t *b, uint32_t v){ bpad(b,4); bput(b,&v,4); }
static void bstr(buf_t *b, const char *s){ bu32(b,(uint32_t)strlen(s)); bput(b,s,strlen(s)+1); }
static void bsig(buf_t *b, const char *s){ uint8_t l=(uint8_t)strlen(s); bput(b,&l,1); bput(b,s,l+1); }
static void hfield(buf_t *h, uint8_t code, const char *sig, const char *val){ bpad(h,8); bput(h,&code,1); bsig(h,sig);
  if (sig[0]=='g') bsig(h,val); else bstr(h,val); }
static int wr_all(const void *p, size_t n){ const uint8_t *c=p; while (n){ ssize_t k=write(dfd,c,n); if (k<0){ if (errno==EINTR) continue; return -1; } c+=k; n-=(size_t)k; } return 0; }
static int rd_all(void *p, size_t n, int tmo){ uint8_t *c=p; while (n){ struct pollfd pf={dfd,POLLIN,0}; int r=poll(&pf,1,tmo); if (r<=0) return -1;
  ssize_t k=read(dfd,c,n); if (k<=0){ if (k<0&&errno==EINTR) continue; return -1; } c+=k; n-=(size_t)k; } return 0; }
static uint32_t send_call(const char *dest, const char *path, const char *iface, const char *member, const uint8_t *ay, size_t ayn){
  buf_t body={0}, h={0}, m={0};
  if (ay){ bu32(&body,(uint32_t)ayn); bput(&body,ay,ayn); }
  hfield(&h,1,"o",path); hfield(&h,2,"s",iface); hfield(&h,3,"s",member); hfield(&h,6,"s",dest);
  if (ay) hfield(&h,8,"g","ay");
  uint32_t serial=dserial++; uint8_t fix[4]={'l',1,0,1}; bput(&m,fix,4);
  uint32_t bl=(uint32_t)body.n; bput(&m,&bl,4); bput(&m,&serial,4);
  uint32_t hl=(uint32_t)h.n; bput(&m,&hl,4); bput(&m,h.b,h.n); bpad(&m,8); if (body.n) bput(&m,body.b,body.n);
  int r=wr_all(m.b,m.n); free(body.b); free(h.b); free(m.b); return r<0?0:serial; }
/* wait for the reply to <serial>: 0 = method_return, 1 = error (name in err), -1 = timeout/IO */
static int wait_reply(uint32_t serial, char *err, size_t en, int tmo){
  long until=mono_ms()+tmo;
  for (;;){
    long left=until-mono_ms(); if (left<=0) return -1;
    uint8_t fx[16]; if (rd_all(fx,16,(int)left)<0) return -1;
    if (fx[0]!='l') return -1;
    uint32_t bl, hl; memcpy(&bl,fx+4,4); memcpy(&hl,fx+12,4);
    size_t rest=hl + ((8-((16+hl)%8))%8) + bl; if (rest>(1u<<20)) return -1;
    uint8_t *x=malloc(rest+1); if (!x || rd_all(x,rest,(int)left)<0){ free(x); return -1; }
    uint32_t rs=0; char en_[128]=""; size_t o=0;
    while (o<hl){ o=(o+7)&~(size_t)7; if (o>=hl) break; uint8_t code=x[o++]; uint8_t sl=x[o++]; char sig=(char)x[o]; o+=sl+1;
      if (sig=='u'){ o=(o+3)&~(size_t)3; uint32_t v; memcpy(&v,x+o,4); o+=4; if (code==5) rs=v; }
      else if (sig=='s'||sig=='o'){ o=(o+3)&~(size_t)3; uint32_t l; memcpy(&l,x+o,4); o+=4; if (code==4){ snprintf(en_,sizeof en_,"%.*s",(int)(l<127?l:127),(char*)x+o); } o+=l+1; }
      else if (sig=='g'){ uint8_t l=x[o]; o+=1+l+1; }
      else break; }
    free(x);
    if ((fx[1]==2||fx[1]==3) && rs==serial){ if (fx[1]==3){ snprintf(err,en,"%s",en_[0]?en_:"error"); return 1; } return 0; }
  }
}
static int dbus_open(char *err, size_t en){
  if (getenv("NDG_DBUS_SOCK")) DBUS_SOCK=getenv("NDG_DBUS_SOCK");   /* host mock-bus test only; can only REDIRECT the call */
  dfd=socket(AF_UNIX,SOCK_STREAM,0); if (dfd<0){ snprintf(err,en,"socket: %s",strerror(errno)); return -1; }
  struct sockaddr_un a; memset(&a,0,sizeof a); a.sun_family=AF_UNIX; snprintf(a.sun_path,sizeof a.sun_path,"%s",DBUS_SOCK);
  socklen_t al=sizeof a;
  /* : the standard DBUS_SYSTEM_BUS_ADDRESS, unix:path= or unix:abstract= (the dev VM's system bus is abstract).
   * Unset on the car -> the fixed path above. It only chooses WHICH system bus; the call itself is unchanged. */
  { const char *e=getenv("DBUS_SYSTEM_BUS_ADDRESS"); if (e && !getenv("NDG_DBUS_SOCK")){
      const char *v; char tmp[100];
      if ((v=strstr(e,"unix:path="))){ snprintf(tmp,sizeof tmp,"%s",v+10); tmp[strcspn(tmp,",;")]=0; snprintf(a.sun_path,sizeof a.sun_path,"%s",tmp); }
      else if ((v=strstr(e,"unix:abstract="))){ snprintf(tmp,sizeof tmp,"%s",v+14); tmp[strcspn(tmp,",;")]=0;
        memset(a.sun_path,0,sizeof a.sun_path); memcpy(a.sun_path+1,tmp,strlen(tmp)); al=(socklen_t)(offsetof(struct sockaddr_un,sun_path)+1+strlen(tmp)); } } }
  if (connect(dfd,(struct sockaddr*)&a,al)<0){ snprintf(err,en,"connect %s: %s",a.sun_path[0]?a.sun_path:"(abstract)",strerror(errno)); close(dfd); dfd=-1; return -1; }
  char uid[16], hex[40]="", line[256]; snprintf(uid,sizeof uid,"%u",(unsigned)getuid());
  for (char *p=uid;*p;p++) snprintf(hex+strlen(hex),sizeof hex-strlen(hex),"%02x",(unsigned char)*p);
  char auth[96]; int n=snprintf(auth,sizeof auth,"AUTH EXTERNAL %s\r\n",hex);
  if (wr_all("\0",1)<0 || wr_all(auth,(size_t)n)<0){ snprintf(err,en,"auth write"); return -1; }
  size_t k=0; while (k<sizeof line-1){ if (rd_all(line+k,1,2000)<0) break; if (line[k++]=='\n') break; } line[k]=0;
  if (strncmp(line,"OK ",3)){ snprintf(err,en,"auth rejected: %.60s",line); return -1; }
  if (wr_all("BEGIN\r\n",7)<0){ snprintf(err,en,"begin"); return -1; }
  uint32_t s=send_call("org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","Hello",NULL,0);
  if (!s || wait_reply(s,err,en,2000)!=0){ if (!err[0]) snprintf(err,en,"Hello failed"); return -1; }
  return 0; }

/* ------------------------------------------------------------------ rate limiter + lock */
static long last_any=-100000, last_disp[2]={-100000,-100000};   /* [0]=0x4E8 [1]=0x4CC */
static long last_id[8]={-100000,-100000,-100000,-100000,-100000,-100000,-100000,-100000};   /* 115 123 1E7 227 558 49B */
static int  idx_of(uint16_t id){ return id==ID_NAV?0:id==ID_BAR?1:id==ID_DEST?2:id==ID_PCST?3:id==ID_PCDT?4:id==ID_TP_TEXT?5:id==ID_LANE_A?6:id==ID_LANE_B?7:-1; }
static long gap_of(uint16_t id){ long g = id==ID_PCDT?1000 : (id==ID_PCST||id==ID_TP_TEXT)?500 : 200;
  if (!g_follow) return g; return (g_fast && g<=FOLLOW_GAP_MS) ? REACT_GAP_MS : (g<FOLLOW_GAP_MS?FOLLOW_GAP_MS:g); }
/* reactive re-assert budget (see REACT_GAP_MS); stamps a slot when it grants, so the caller must then send */
static long g_rb_t[REACT_MAX_S]; static int g_rb_n=0;
static int react_ok(void){ long now=mono_ms(); int i,j=0;
  for (i=0;i<g_rb_n;i++) if (now-g_rb_t[i] < 1000) g_rb_t[j++]=g_rb_t[i];
  g_rb_n=j; if (g_rb_n>=REACT_MAX_S) return 0; g_rb_t[g_rb_n++]=now; return 1; }
static int g_react_n=0; static long g_react_ms=0, g_react_rec=0;   /* count, cost per re-assert, capture->re-assert */
static int lockfd=-1, pclockfd=-1, ratefd=-1;   /* lockfd = NAV channel, pclockfd = PC channel, ratefd = per-frame rate lock */
/* cross-process state = the newest of ours and the file's (two senders may run at once on different channels) */
static void rate_load(void){ if (dry) return; FILE *f=fopen(P_RATE,"r"); if (!f) return;
  long a,b,c; if (fscanf(f,"%ld %ld %ld",&a,&b,&c)==3){ if (a>last_any) last_any=a; if (b>last_disp[0]) last_disp[0]=b; if (c>last_disp[1]) last_disp[1]=c; } fclose(f); }
static void rate_save(void){ if (dry) return; FILE *f=fopen(P_RATE,"w"); if (!f) return; fprintf(f,"%ld %ld %ld\n",last_any,last_disp[0],last_disp[1]); fclose(f); }
static void rate_unlock(void){ if (ratefd>=0){ flock(ratefd,LOCK_UN); close(ratefd); ratefd=-1; } }
static void gap_sleep(long until){ if (g_follow){ long left; while ((left=until-mono_ms())>0){ struct timespec r={left/1000,(left%1000)*1000000L}; nanosleep(&r,NULL); } return; }   /* a signal never shortens a nav-follow gap */
  sleep_ms(until-mono_ms()); }
/* 1) the per-ID gap (in-process, no lock held); 2) under the rate lock: re-read the shared state, wait the global 40 ms /
   display gaps. The caller stamps last_any and calls rate_commit() (save + unlock) BEFORE the D-Bus call. */
static void rate_wait(uint16_t id){
  int k=idx_of(id); if (k>=0) gap_sleep(last_id[k]+gap_of(id)+1);   /* +1: ms truncation must never shave a gap below its limit */
  if (!dry){ ratefd=open(P_LOCK_RATE,O_RDWR|O_CREAT,0600); if (ratefd>=0) flock(ratefd,LOCK_EX); }
  rate_load();
  long need=last_any+GAP_ANY_MS;
  if (id==ID_CLUSTER && last_disp[0]+GAP_DISP_MS>need) need=last_disp[0]+GAP_DISP_MS;
  if (id==ID_ICON && last_disp[1]+GAP_DISP_MS>need) need=last_disp[1]+GAP_DISP_MS;
  gap_sleep(need+1); }
static void rate_commit(void){ rate_save(); rate_unlock(); }
static int lock_take_fd(int *fd, const char *path, int tries){
  if (dry) return 0;
  if (*fd<0) *fd=open(path,O_RDWR|O_CREAT,0600); if (*fd<0) return -1;
  for (int i=0;i<tries;i++){ if (flock(*fd,LOCK_EX|LOCK_NB)==0) return 0; if (i+1<tries) sleep_ms(100); }
  return -1; }
static void lock_drop_fd(int *fd){ if (!dry && *fd>=0){ flock(*fd,LOCK_UN); close(*fd); *fd=-1; } }
/* hand tests (CAN TX page): BOTH channels, ~3 s of retries, exclusive as before */
static int take_lock(void){
  if (lock_take_fd(&lockfd,P_LOCK,30)<0) return -1;
  if (lock_take_fd(&pclockfd,P_LOCK_PC,30)<0){ lock_drop_fd(&lockfd); return -1; }
  return 0; }

/* ------------------------------------------------------------------ nav-follow interlock (AA record + setting + 2D) */
typedef struct { int ok_rec; int active; int mv; long dist, dest_m, eta_s, age; int eta_hh, eta_mm; char road[100], dest_name[100];
                 int side, angle, disp_unit; long disp_e3; int ndest; long next_m; char dests[220], wps[220], dchg[170], dest_kind[16], lanes[80]; } aanav_t;
/* "KEY":"string" with \" \\ \uXXXX unescaped to UTF-8 */
static int jstr(const char *j, const char *key, char *out, size_t cap){
  char pat[64]; snprintf(pat,sizeof pat,"\"%s\":\"",key); const char *p=j; out[0]=0;
  while ((p=strstr(p,pat))){ if (p==j || p[-1]=='{' || p[-1]==',') break; p++; }
  if (!p) return 0;
  p+=strlen(pat); size_t o=0;
  while (*p && *p!='"'){
    unsigned c=(unsigned char)*p++; int esc=0;
    if (c=='\\'){ if (*p=='u'){ unsigned u; if (sscanf(p+1,"%4x",&u)!=1) return 0; p+=5; c=u; esc=1; } else c=(unsigned char)*p++; }
    char b[4]; int n=0;
    if (c<0x80 || !esc) b[n++]=(char)c;            /* raw UTF-8 bytes are copied as they are */
    else if (c<0x800){ b[n++]=(char)(0xC0|c>>6); b[n++]=(char)(0x80|(c&0x3F)); }
    else { b[n++]=(char)(0xE0|c>>12); b[n++]=(char)(0x80|((c>>6)&0x3F)); b[n++]=(char)(0x80|(c&0x3F)); }
    if (o+n>=cap) break;
    memcpy(out+o,b,n); o+=n; }
  out[o]=0; return *p=='"'; }
static int setting_on(void){
  const char *ps=P_SETTINGS; if (dry && getenv("NDG_SETTINGS")) ps=getenv("NDG_SETTINGS");
  FILE *f=fopen(ps,"r"); if (!f) return 0;
  char l[128]; int on=0;
  while (fgets(l,sizeof l,f)) if (!strncmp(l,"AA_CLUSTER_TBT=",15)) on = (l[15]=='1' && (l[16]=='\n'||l[16]==0||l[16]==' '||l[16]=='\r'));
  fclose(f); return on; }
/* KEY=<digits> from the settings file; def when absent / malformed */
static int setting_int(const char *key, int def){
  const char *ps=P_SETTINGS; if (dry && getenv("NDG_SETTINGS")) ps=getenv("NDG_SETTINGS");
  FILE *f=fopen(ps,"r"); if (!f) return def;
  char l[128]; size_t kl=strlen(key); int v=def;
  while (fgets(l,sizeof l,f)) if (!strncmp(l,key,kl) && l[kl]=='=' && l[kl+1]>='0' && l[kl+1]<='9'){
    char *e; long x=strtol(l+kl+1,&e,10); if ((*e=='\n'||*e==0||*e==' '||*e=='\r'||*e=='#') && x>=0 && x<100000) v=(int)x; }
  fclose(f); return v; }
static void aanav_read(aanav_t *n);
/* ---- Maps -> preconditioning: which destination is a charger (the maintainer: no keyword / whitelist matching).
   ONLY two sources: (1) the phone's own charging-station field (0x8006 destination field 2, AA-CHARGER-SIGNALS.md: rated
   power -> connector: < 50 kW = AC, NOT armed (the car treats connector 1 like a cancel), 50-149 kW = 2, >= 150 kW = 3);
   (2) a destination the user marked with the AA page button "This destination is a charger" (tap 87 writes the phone's exact
   destination name to /tmp/.ndg_chargers.ram and <stick>/ndg-chargers.conf). Matched by the WHOLE name (case-insensitive,
   trimmed), never by a substring or keyword. Every AA destination/waypoint is checked in route order; the first hit wins. */
typedef struct { int hit, conn, ac_only, idx; char rule[120], name[100]; } pc_match_t;
static char g_stick[300]="";                     /* stick root, from --log (<stick>/NET_x/CANTX_x.log) */
static const char *pc_path(const char *env, const char *file, char *b, size_t n){
  if (dry && getenv(env)) return getenv(env);
  if (!g_stick[0]) return NULL; snprintf(b,n,"%s/%s",g_stick,file); return b; }
static void pc_trimlow(const char *in, char *o, size_t n){
  size_t k=0; while (*in==' '||*in=='\t') in++;
  for (; *in && *in!='\r' && *in!='\n' && k+1<n; in++) o[k++] = (char)((*in>='A'&&*in<='Z') ? *in+32 : *in);
  while (k && (o[k-1]==' '||o[k-1]=='\t')) k--; o[k]=0; }
static void pc_match(const char *name, pc_match_t *m){
  memset(m,0,sizeof *m); m->idx=-1; snprintf(m->name,sizeof m->name,"%s",name);
  if (!name[0]) return;
  char lo[160]; pc_trimlow(name,lo,sizeof lo); if (!lo[0]) return;
  char pb[340]; const char *lists[2]={ dry && getenv("NDG_CHARGERS_RAM") ? getenv("NDG_CHARGERS_RAM") : "/tmp/.ndg_chargers.ram",
                                        pc_path("NDG_CHARGERS","ndg-chargers.conf",pb,sizeof pb) };
  for (int L=0;L<2;L++){ if (!lists[L]) continue; FILE *f=fopen(lists[L],"r"); if (!f) continue; char l[160]; int n=0;
    while (n++<200 && fgets(l,sizeof l,f)){ char e[160]; pc_trimlow(l,e,sizeof e);
      if (e[0] && e[0]!='#' && !strcmp(lo,e)){ m->hit=1; m->conn=0; snprintf(m->rule,sizeof m->rule,"marked by you as a charger (this-is-a-charger button)"); fclose(f); return; } }
    fclose(f); } }
/* the relay target: first charger among the destinations (mode 1) or the final destination (mode 2) */
typedef struct { int ok; char name[100]; long m, s; int hh, mm, conn, ac_only, idx, n; char rule[120]; } pc_tgt_t;
static void pc_target(const aanav_t *n, int mode, pc_tgt_t *t){
  memset(t,0,sizeof *t); t->m=t->s=-1; t->hh=t->mm=-1; t->idx=-1;
  char items[8][100]; int ni=0;
  if (n->dests[0]){ const char *p=n->dests; while (*p && ni<8){ const char *q=strstr(p," | "); size_t l=q?(size_t)(q-p):strlen(p);
      if (l>=sizeof items[0]) l=sizeof items[0]-1; memcpy(items[ni],p,l); items[ni][l]=0; ni++; if (!q) break; p=q+3; } }
  if (!ni && n->dest_name[0]){ snprintf(items[0],sizeof items[0],"%s",n->dest_name); ni=1; }
  t->n=ni;
  int pick=-1; pc_match_t pm; memset(&pm,0,sizeof pm);
  /* AA 1.6+: the phone MARKS chargers (destination field 2 = charging station, rated power): the first marked stop wins */
  long ckw[8]; int anyc=0; for (int i=0;i<8;i++) ckw[i]=-1;
  { const char *p=n->dchg; for (int i=0;i<8 && *p;i++){ long kw; if (*p!='-' && sscanf(p,"%ld/",&kw)==1){ ckw[i]=kw; anyc=1; }
      const char *q=strchr(p,'|'); if (!q) break; p=q+1; } }
  if (mode==2){ pick = ni ? ni-1 : -1; snprintf(t->rule,sizeof t->rule,"any destination (AA_PRECOND=2)"); }
  else if (anyc){ for (int i=0;i<ni && i<8;i++) if (ckw[i]>=0){ pick=i;
      t->conn = ckw[i]>=150 ? 3 : ckw[i]>=50 ? 2 : 0; t->ac_only = ckw[i]<50;
      snprintf(t->rule,sizeof t->rule,"the phone's charging-station field (%ld kW)",ckw[i]); break; } }
  if (mode!=2 && pick<0) for (int i=0;i<ni;i++){ pc_match(items[i],&pm); if (pm.hit){ pick=i; snprintf(t->rule,sizeof t->rule,"%s",pm.rule); t->ac_only=0; t->conn=0; break; } }
  if (pick<0 && mode==2 && !ni){ pick=0; }                     /* no names at all: the final destination's numbers */
  if (pick<0) return;
  t->idx=pick; snprintf(t->name,sizeof t->name,"%s",pick<ni?items[pick]:n->dest_name);
  /* its distance/time: the matching wps item "m/eta/s" (route order), else the final destination / next stop numbers */
  char wl[220]; snprintf(wl,sizeof wl,"%s",n->wps); int wi=0; char *sv=NULL; int got=0;
  for (char *w=strtok_r(wl,";",&sv); w; w=strtok_r(NULL,";",&sv), wi++){
    long wm=-1, ws=-1; char we[16]=""; if (sscanf(w,"%ld/%15[^/]/%ld",&wm,we,&ws)<1) continue;
    /* 0x8007 entry i pairs with 0x8006 destination i (route order; it often carries only the next one) */
    if (wi == pick){ t->m=wm; t->s=ws; int h,mi; if (sscanf(we,"%d:%d",&h,&mi)==2){ t->hh=h; t->mm=mi; } got=1; break; } }
  if (!got){ int fin = !strcmp(n->dest_kind,"next stop") ? 0 : 1;   /* what the record's dest_* numbers belong to */
             if (ni<=1 || (fin && pick==ni-1) || (!fin && pick==0)){ t->m=n->dest_m; t->s=n->eta_s; t->hh=n->eta_hh; t->mm=n->eta_mm; }
             else if (pick==0 && n->next_m>=0){ t->m=n->next_m; } }
  t->ok = t->m>=0 && (t->s>=0 || t->hh>=0); }
/* the PRECOND interlock (0x227/0x558 while driving): 1 = TX allowed; why = human text either way */
static int pc_follow_ok(aanav_t *n, char *why, size_t wn){
  int mode=setting_int("AA_PRECOND",0); aanav_read(n);
  long aj=-1; const char *pj=P_CANJSON; if (dry && getenv("NDG_CANJSON")) pj=getenv("NDG_CANJSON");
  char *j=slurp(pj,&aj); int fam2d = tx_car_ok(j); char cw[200]; snprintf(cw,sizeof cw,"%s",carword(j)); free(j);
  int fresh = n->ok_rec && n->age>=-1000 && n->age<=FOLLOW_STALE_MS;
  pc_tgt_t t; pc_target(n,mode,&t);
  int dest = n->dest_m>=0 && (n->eta_s>=0 || n->eta_hh>=0);
  char tg[260];
  if (t.idx<0) snprintf(tg,sizeof tg,"%s%.60s%s",n->dest_name[0]?"'":"",n->dest_name[0]?n->dest_name:"(no name)",n->dest_name[0]?(t.n>1?"' (no charger among the stops)":"' (not a charger)"):"");
  else snprintf(tg,sizeof tg,"'%.60s' (charger by %s%s%s)",t.name,t.rule,t.n>1?", stop ":"",t.n>1?(t.idx==0?"1":t.idx==t.n-1?"last":"n"):"");
  if (t.ac_only) snprintf(tg+strlen(tg),sizeof tg-strlen(tg)," AC-only charger: the car ignores AC (test), not armed");
  snprintf(why,wn,"setting AA_PRECOND=%d; nav record %s; guidance %s; destination %s %s; car %s",
           mode, !n->ok_rec?"MISSING/INCOMPLETE":fresh?"fresh":"STALE", n->active?"ACTIVE":"inactive",
           dest?"known":"UNKNOWN", tg, cw);
  return (mode==1||mode==2) && t.idx>=0 && t.ok && !t.ac_only && fresh && n->active && fam2d; }
static void aanav_read(aanav_t *n){
  memset(n,0,sizeof *n); n->mv=-1; n->dist=n->dest_m=n->eta_s=-1; n->eta_hh=n->eta_mm=-1; n->age=-1; n->angle=-1; n->disp_unit=-1; n->disp_e3=-1;
  const char *pn=P_AANAV; if (dry && getenv("NDG_AANAV")) pn=getenv("NDG_AANAV");
  long fa; char *j=slurp(pn,&fa); if (!j) return;
  double seq=-1, end=-2, M=-1, v;
  if (jnum(j,"seq",&seq) && jnum(j,"end",&end) && seq==end && jnum(j,"M",&M)){
    n->ok_rec=1; n->age=mono_ms()-(long)M;
    if (jnum(j,"active",&v)) n->active=v==1;
    if (jnum(j,"mv",&v)) n->mv=(int)v;
    if (jnum(j,"distance_m",&v)) n->dist=(long)v;
    if (jnum(j,"dest_m",&v)) n->dest_m=(long)v;
    if (jnum(j,"eta_s",&v)) n->eta_s=(long)v;
    char e[16]; int hh,mm;
    if (jstr(j,"eta_hhmm",e,sizeof e) && sscanf(e,"%d:%d",&hh,&mm)==2 && hh>=0 && hh<=23 && mm>=0 && mm<=59){ n->eta_hh=hh; n->eta_mm=mm; }
    if (jnum(j,"angle",&v) && v>=0 && v<=360) n->angle=(int)v;
    if (jnum(j,"disp_e3",&v) && v>=0 && v<=2e9) n->disp_e3=(long)v;
    if (jnum(j,"disp_unit",&v) && v>=1 && v<=7) n->disp_unit=(int)v;
    { char sd[8]; if (jstr(j,"turn_side",sd,sizeof sd)) n->side = sd[0]=='L'?1 : sd[0]=='R'?2 : 0; }
    if (jnum(j,"ndest",&v) && v>=0 && v<100) n->ndest=(int)v;
    n->next_m=-1; if (jnum(j,"next_m",&v) && v>=0) n->next_m=(long)v;
    if (!jstr(j,"dests",n->dests,sizeof n->dests)) n->dests[0]=0;
    if (!jstr(j,"wps",n->wps,sizeof n->wps)) n->wps[0]=0;
    if (!jstr(j,"dchg",n->dchg,sizeof n->dchg)) n->dchg[0]=0;
    if (!jstr(j,"dest_kind",n->dest_kind,sizeof n->dest_kind)) n->dest_kind[0]=0;
    if (!jstr(j,"lanes",n->lanes,sizeof n->lanes)) n->lanes[0]=0;
    if (!jstr(j,"road",n->road,sizeof n->road)) n->road[0]=0;
    if (!jstr(j,"dest_name",n->dest_name,sizeof n->dest_name)) n->dest_name[0]=0; }
  free(j); }
/* the FOLLOW interlock: 1 = TX allowed; why = human text either way */
static int follow_ok(aanav_t *n, char *why, size_t wn){
  int st=setting_on(); aanav_read(n);
  long aj=-1; const char *pj=P_CANJSON; if (dry && getenv("NDG_CANJSON")) pj=getenv("NDG_CANJSON");
  char *j=slurp(pj,&aj); int fam2d = tx_car_ok(j); char cw[200]; snprintf(cw,sizeof cw,"%s",carword(j)); free(j);
  int fresh = n->ok_rec && n->age>=-1000 && n->age<=FOLLOW_STALE_MS;
  snprintf(why,wn,"setting AA_CLUSTER_TBT=%d; nav record %s; guidance %s; car %s",
           st, !n->ok_rec?"MISSING/INCOMPLETE":fresh?"fresh":"STALE", n->active?"ACTIVE":"inactive", cw);
  if (n->ok_rec){ size_t l=strlen(why); snprintf(why+l,wn-l," (record age %ld ms)",n->age); }
  return st && fresh && n->active && fam2d; }

/* ------------------------------------------------------------------ the one TX path */
static char il_last[700]="";
static int tx(uint16_t id, const uint8_t d[8], const char *what, int need_il){
  char hx[64]; snprintf(hx,sizeof hx,"%02X %02X %02X %02X %02X %02X %02X %02X",d[0],d[1],d[2],d[3],d[4],d[5],d[6],d[7]);
  const char *why="";
  if (!id_allowed(id)){ logf_("REFUSED id=0x%03X [%s] %s: ID NOT IN HARD-CODED ALLOWLIST " ALLOWED_TXT "%s",id,hx,what,
                                  (id==0x0C7||id==0x4ED)?" (Ioniq 5 preconditioning IDs are not approved)":""); return 3; }
  if (!payload_ok(id,d,&why)){ logf_("REFUSED id=0x%03X [%s] %s: %s",id,hx,what,why); return 8; }
  if (g_follow && !(id==ID_NAV||id==ID_BAR||id==ID_DEST||id==ID_PCST||id==ID_PCDT||id==ID_LIST||id==ID_PATTERN||id==ID_RSTART)){ logf_("REFUSED id=0x%03X [%s] %s: nav-follow may only send 0x115/0x123/0x1E7 (+TP 0x49B), the Maps precond relay 0x227/0x558, the 3D-High TBT list 0x63E, junction pattern 0x642 and route start 0x4DF",id,hx,what); return 3; }
  il_t il; interlock(&il); snprintf(il_last,sizeof il_last,"%s",il.why);
  if (id==ID_RSTART && !g_follow){ logf_("REFUSED id=0x4DF [%s] %s: the route-start frame is nav-follow only",hx,what); return 3; }
  if ((id==ID_CLUSTER||id==ID_ICON||id==ID_LIST||id==ID_PATTERN||id==ID_RSTART) && il.fresh && !il.fam2d && !il.car3d){ logf_("REFUSED id=0x%03X [%s] %s: 3D-High-only ID: needs a 3D-High car and both opt-ins (TRY_UNTESTED=1 + TRY_3D_CAN=1)",id,hx,what); write_status(il.why); return 3; }
  if (id==ID_RSTART && (il.fam2d || !il.car3d)){ logf_("REFUSED id=0x4DF [%s] %s: 3D-High only (ndg_canrx does not report an opted-in 3D-High car)",hx,what); write_status(il.why); return 3; }
  if ((id==ID_CLUSTER||id==ID_ICON||id==ID_LIST||id==ID_PATTERN) && il.fam2d){ logf_("REFUSED id=0x%03X [%s] %s: 3D-High-only ID on an Inster (CARFAM 2D): 0x4E8 is the Inster's live radio-text ID, 0x4CC/0x63E unknown here",id,hx,what); write_status(il.why); return 3; }
  if (g_follow){ aanav_t n; char fw[400]; int pcid = (id==ID_PCST||id==ID_PCDT) && !g_rs;   /* g_rs: nav-follow's route state, nav interlock */
    int fo = pcid ? pc_follow_ok(&n,fw,sizeof fw) : follow_ok(&n,fw,sizeof fw);
    if (need_il && !fo){ logf_("REFUSED id=0x%03X [%s] %s: %s interlock: %s",id,hx,what,pcid?"PRECOND-RELAY":"NAV-FOLLOW",fw); write_status(fw); return 4; }
    snprintf(g_follow_why,sizeof g_follow_why,"%s%s",need_il?"":"[exempt clear] ",fw); snprintf(il.why,sizeof il.why,"%s",g_follow_why); }
  else if (g_ptimer){
    if (!(id==ID_PCST||id==ID_PCDT)){ logf_("REFUSED id=0x%03X [%s] %s: precond-timer may only send 0x227/0x558",id,hx,what); return 3; }
    if (need_il && !(il.fresh && (il.inster || il.car3d))){ logf_("REFUSED id=0x%03X [%s] %s: TIMER interlock: %s%s",id,hx,what,il.inster?"":(il.fam2d?"not an Inster (CARCODE != AX) and TRY_UNTESTED is off; ":"not CARFAM 2D; "),il.why); write_status(il.why); return 4; }
    char tw[700]; snprintf(tw,sizeof tw,"%s | %s",need_il?"data fresh, 2D, moving allowed":"[exempt cancel]",il.why); snprintf(il.why,sizeof il.why,"%s",tw); }
  else if (need_il && !il.ok){ logf_("REFUSED id=0x%03X [%s] %s: NOT PARKED/DATA: %s",id,hx,what,il.why); write_status(il.why); return 4; }
  if (id==ID_BAR && d[0]!=0xFF && !il.car3d){ logf_("REFUSED id=0x123 [%s] %s: the lane-point distance is a 3D-High (0x640) form only",hx,what); return 3; }
  if (id==ID_NAV && (d[0]==NAV_DEST_CODE || !memcmp(d,NAV_ARRIVED,8)) && !il.car3d){ logf_("REFUSED id=0x115 [%s] %s: the destination flag 70 / arrival 03 are AppNavi's 3D-High frames (0x4CC) only",hx,what); return 3; }
  if (id==ID_NAV && !memcmp(d,NAV_RESET,8) && !il.car3d){ logf_("REFUSED id=0x115 [%s] %s: the 09 reset is AppNavi's 3D-High frame (0x4CC) only",hx,what); return 3; }
  if (inster_id(id) && !il.inster && !il.car3d){ logf_("REFUSED id=0x%03X [%s] %s: Inster-only frame and ndg_canrx does not report %s",id,hx,what,il.fam2d?"CARCODE AX (a 2D car that is not an Inster; TRY_UNTESTED=1 lets its owner try)":"CARFAM 2D + CARCODE AX"); write_status(il.why); return 3; }
  rate_wait(id);
  { int k=idx_of(id); if (k>=0) last_id[k]=mono_ms(); }
  uint16_t wid=id; uint8_t w[8]; memcpy(w,d,8);
  if (il.car3d && inster_id(id) && id!=ID_TP_TEXT){ wid=to3g(id,d,w);
    if (!wid){ logf_("REFUSED id=0x%03X [%s] %s: no 3D-High translation for this ID",id,hx,what); return 3; }
    snprintf(hx,sizeof hx,"%02X %02X %02X %02X %02X %02X %02X %02X",w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7]);
    logf_("3D-THEORY 0x%03X -> 0x%03X [%s] (AppNavi canDBGen>=2 layout; untested)",id,wid,hx); }
  /* nav-follow's route state may put exactly AppNavi's two 0x0C7 frames on the wire and nothing else: 3D-High only
     (never tried as 0x227 on a 2D car), and only ff 00 00 20 .. (route active, no station) / ff 00 00 00 .. (no route).
     0x0C7 is also the 3D-High battery-conditioning status; any other status/connector from this path is refused. */
  if (g_rs){ static const uint8_t RS_ON[8]={0xFF,0,0,0x20,0,0,0,0}, RS_OFF[8]={0xFF,0,0,0,0,0,0,0};
    if (!il.car3d || wid!=0x0C7 || (memcmp(w,RS_ON,8) && memcmp(w,RS_OFF,8))){
      logf_("REFUSED id=0x%03X [%s] %s: route state is 3D-High 0x0C7 ff 00 00 20/00 00 00 00 00 only",id,hx,what); return 3; } }
  /* what we put on THIS wire ID (also in dry-run, so the overwrite logic can be tested): recorded before the call */
  { int k=w3d_k(wid); if (k>=0 && wid!=id){ memcpy(g_w3d[k],w,8); g_w3dv[k]=1; w3d_remember(k,w); } }
  uint8_t ay[11]={(uint8_t)(wid>>8),(uint8_t)wid,0x08,w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7]};
  long t=mono_ms(); last_any=t; if (id==ID_CLUSTER) last_disp[0]=t; if (id==ID_ICON) last_disp[1]=t;
  rate_commit();
  if (dry){
    logf_("DRYRUN would send SetCANMicomRecv ay=[%02X %02X %02X %s] id=0x%03X %s | %s: %s",ay[0],ay[1],ay[2],hx,id,what,g_follow?"follow":(g_ptimer?"timer":"parked"),il.why);
    return 0; }
  char err[160]=""; int rc=0;   /* NOTE: per-ID gaps (last_id) are in-process only; cross-process = GAP_ANY_MS (rate lock) + one sender per channel lock */
  if (dfd<0 && dbus_open(err,sizeof err)<0){ logf_("SEND-ERROR id=0x%03X [%s] %s -> D-Bus: %s",id,hx,what,err); write_status(il.why); return 7; }
  uint32_t s=send_call("com.lge.car.micom","/Can","com.lge.car.micom.can","SetCANMicomRecv",ay,sizeof ay);
  if (!s) { snprintf(err,sizeof err,"write failed"); rc=-1; } else rc=wait_reply(s,err,sizeof err,1500);
  if (rc==0) logf_("SENT id=0x%03X [%s] %s -> D-Bus method_return (acceptance: see DLT MMUS) | %s: %s",id,hx,what,g_follow?"follow":(g_ptimer?"timer":"parked"),il.why);
  else logf_("SEND-ERROR id=0x%03X [%s] %s -> %s | %s: %s",id,hx,what,rc<0?"timeout/io":err,g_follow?"follow":"parked",il.why);
  write_status(il.why);
  return rc==0?0:7; }

/* the ONLY SetCANTPMicomRecv call site: ay = [id_hi id_lo len payload..], built by tx_tp (0x49B/0x6E7 text) or
   tx_lane (0x680/0x681 lanes) after their own checks. 0 ok, -1 timeout/io, -2 no D-Bus, >0 error reply */
static int tp_wire(const uint8_t *ay, size_t n, char *err, size_t en){
  if (dfd<0 && dbus_open(err,en)<0) return -2;
  uint32_t s=send_call("com.lge.car.micom","/Can","com.lge.car.micom.can","SetCANTPMicomRecv",ay,n);
  return s ? wait_reply(s,err,en,1500) : -1; }
/* lane picture: 0x680 then 0x681 (AppNavi ~0.4 s apart), nav-follow only, 3D-High only, same FOLLOW interlock as the
   text (the clear is exempt, like the destination-name clear) */
static int tx_lane(const uint8_t *p, const char *what, int need_il){
  const char *why=""; int clr=!memcmp(p,LANE_CLEAR,LANE_LEN);
  char hx[3*24+8]=""; for (int i=0;i<24;i++) snprintf(hx+3*i,sizeof hx-3*i,"%02X ",p[i]); strcat(hx,"..");
  if (!lane_ok(p,LANE_LEN,&why)){ logf_("REFUSED TP id=0x680 [%s] %s: %s",hx,what,why); return 8; }
  if (!g_follow){ logf_("REFUSED TP id=0x680 %s: lane frames are nav-follow only",what); return 3; }
  il_t il; interlock(&il); snprintf(il_last,sizeof il_last,"%s",il.why);
  if (!il.car3d || il.fam2d){ logf_("REFUSED TP id=0x680 %s: 3D-High-only (ndg_canrx does not report an opted-in 3D-High car)",what); return 3; }
  { aanav_t nn; char fw[400]; if (!follow_ok(&nn,fw,sizeof fw) && !(clr && !need_il)){ logf_("REFUSED TP id=0x680 [%s] %s: NAV-FOLLOW interlock: %s",hx,what,fw); write_status(fw); return 4; }
    snprintf(il.why,sizeof il.why,"%s%s",clr&&!need_il?"[exempt clear] ":"",fw); }
  int rc=0;
  for (int w=0;w<2 && !rc;w++){
    uint16_t lid = w ? ID_LANE_B : ID_LANE_A;
    rate_wait(lid); last_id[w?7:6]=mono_ms(); last_any=last_id[w?7:6]; rate_commit();
    uint8_t ay[3+LANE_LEN]; ay[0]=0x06; ay[1]=lid==ID_LANE_A?0x80:0x81; ay[2]=LANE_LEN; memcpy(ay+3,p,LANE_LEN);
    if (dry){ logf_("DRYRUN would send SetCANTPMicomRecv ay=[06 %02X 51 %s] %s | follow: %s",ay[1],hx,what,il.why); continue; }
    char err[160]=""; int r=tp_wire(ay,sizeof ay,err,sizeof err);
    if (r==0) logf_("SENT TP id=0x%03X [%s] %s -> D-Bus method_return",lid,hx,what);
    else { logf_("SEND-ERROR TP id=0x%03X [%s] %s -> %s",lid,hx,what,r==-2?err:r<0?"timeout/io":err); rc=7; } }
  write_status(il.why); return rc; }
/* AA lanes "4+1|1|5*" (shape, '*' = recommended, '+' = more arrows in a lane, '|' = next lane, left to right) -> lane
   frame. AA shapes: 1 straight, 2/3 slight L/R, 4/5 L/R, 6/7 sharp L/R, 8/9 U-turn L/R. 0 = nothing to show.
   Cluster icons: see lane_icon_ok. One arrow per lane as a rule; straight+right = AppNavi's 10 + 12; any other
   two-arrow lane shows its recommended arrow (else its first), as its real codes are unknown. */
static int lane_build(const char *s, uint8_t p[LANE_LEN], char *desc, size_t dn){
  static const int A2C[10]={-1,1,8,2,7,3,6,4,5,5};
  int sh[8][3], hl[8][3], na[8]; memset(na,0,sizeof na);
  memset(p,0,LANE_LEN); p[0]=0xF1; desc[0]=0;
  int lane=0;
  for (const char *c=s; *c; ){
    if (*c=='|'){ lane++; c++; if (lane>=8) return 0; continue; }
    if (*c=='+'){ c++; continue; }
    if (*c<'0' || *c>'9'){ c++; continue; }                       /* '?' = a lane with no arrow */
    int v=0; while (*c>='0' && *c<='9'){ v=v*10+(*c-'0'); c++; }
    int h = *c=='*'; if (h) c++;
    if (v<1 || v>9 || na[lane]>=3) continue;
    sh[lane][na[lane]]=v; hl[lane][na[lane]]=h; na[lane]++; }
  int any=0, combo=0, anyhl=0;
  for (int i=0;i<=lane;i++) for (int j=0;j<na[i];j++) if (hl[i][j]) anyhl=1;
#define LPOS(h) ((h)||!anyhl ? 1 : 3)      /* AppNavi: 1 = this way (lit), 3 = not this way; no recommendation -> all 1 */
  for (int i=0;i<=lane;i++){
    if (!na[i]) continue;
    any=1;
    if (na[i]==2 && ((sh[i][0]==1 && sh[i][1]==5) || (sh[i][0]==5 && sh[i][1]==1))){
      int st = sh[i][0]==1 ? 0 : 1;                                  /* straight slot first, as AppNavi */
      p[0x13+3*i]=0x10; p[0x13+3*i+1]=0x12;
      p[3+i]=(uint8_t)(LPOS(hl[i][st]) | (LPOS(hl[i][1-st])<<2)); continue; }
    int k=0; if (na[i]>1){ combo=1; for (int j=0;j<na[i];j++) if (hl[i][j]){ k=j; break; } }
    p[0x13+3*i]=(uint8_t)A2C[sh[i][k]]; p[3+i]=(uint8_t)LPOS(hl[i][k]); }
#undef LPOS
  if (!any) return 0;
  p[1]=(uint8_t)(lane+1);
  snprintf(desc,dn,"%d lanes '%s'%s",lane+1,s,combo?" (two-arrow lane shown with one arrow)":"");
  return 1; }
/* ISO-TP text on 0x49B: SetCANTPMicomRecv([04 9B len payload..]) */
static int tx_tp(const uint8_t *p, int n, const char *what, int need_il){
  const char *why=""; char hx[3*80+4]=""; for (int i=0;i<n && i<80;i++) snprintf(hx+3*i,sizeof hx-3*i,"%02X ",p[i]);
  if (!tp_ok(p,n,&why)){ logf_("REFUSED TP id=0x49B [%s] %s: %s",hx,what,why); return 8; }
  il_t il; interlock(&il); snprintf(il_last,sizeof il_last,"%s",il.why);
  int empty = n==4 && (!memcmp(p,TP_DEST_EMPTY,4) || !memcmp(p,TP_CARD_EMPTY,4));   /* name / card clear: exempt like the 0x115 clear */
  if (p[0]==0xF2 && (!g_follow || !il.car3d || il.fam2d)){ logf_("REFUSED TP id=0x49B [%s] %s: the F2 TBT card is nav-follow + 3D-High only",hx,what); return 3; }
  if (g_follow){ aanav_t nn; char fw[400]; if (!follow_ok(&nn,fw,sizeof fw) && !(empty && !need_il)){ logf_("REFUSED TP id=0x49B [%s] %s: NAV-FOLLOW interlock: %s",hx,what,fw); write_status(fw); return 4; }
    snprintf(il.why,sizeof il.why,"%s%s",empty&&!need_il?"[exempt clear] ":"",fw); }     /* text is never exempt, only its clear */
  else if (need_il && !il.ok){ logf_("REFUSED TP id=0x49B [%s] %s: NOT PARKED/DATA: %s",hx,what,il.why); write_status(il.why); return 4; }
  if (!il.inster && !il.car3d){ logf_("REFUSED TP id=0x49B %s: Inster-only and ndg_canrx does not report CARFAM 2D + CARCODE AX (or an opted-in car)",what); return 3; }
  rate_wait(ID_TP_TEXT); last_id[5]=mono_ms(); last_any=last_id[5]; rate_commit();
  uint8_t ay[3+80]; ay[0]=0x04; ay[1]=0x9B; ay[2]=(uint8_t)n; memcpy(ay+3,p,n);
  if (il.car3d){ ay[0]=0x06; ay[1]=0xE7; logf_("3D-THEORY TP 0x49B -> 0x6E7 (same payload; AppNavi canDBGen>=2; untested)"); }   /* 3D-High text ID */
  if (dry){ logf_("DRYRUN would send SetCANTPMicomRecv ay=[%02X %02X %02X %s] %s | %s: %s",ay[0],ay[1],n,hx,what,g_follow?"follow":"parked",il.why); return 0; }
  char err[160]=""; int rc=tp_wire(ay,(size_t)n+3,err,sizeof err);
  if (rc==-2){ logf_("SEND-ERROR TP 0x49B %s -> D-Bus: %s",what,err); return 7; }
  if (rc==0) logf_("SENT TP id=0x49B [%s] %s -> D-Bus method_return | %s: %s",hx,what,g_follow?"follow":"parked",il.why);
  else logf_("SEND-ERROR TP id=0x49B [%s] %s -> %s",hx,what,rc<0?"timeout/io":err);
  write_status(il.why); return rc==0?0:7; }

/* ------------------------------------------------------------------ Inster nav -> cluster (MurzzZ PLAN s8 encoder) */
/* maneuver index (hub): 0 straight 1 slight-L 2 left 3 sharp-L 4 U-turn-L 5 fork-L 6 slight-R 7 right 8 sharp-R 9 fork-R */
/* index 10 (nav-follow only; the hub test stays 0..9): right U-turn as AppNavi on the IONIQ 6 (built-in drive 15-12, left-hand
   traffic): near 1F with direction 0C, far / card code 49 */
static const char *MAN_NAME[11]={"straight","slight left","left","sharp left","left U-turn","left fork","slight right","right","sharp right","right fork","right U-turn"};
static const uint8_t MAN_NEAR[11]={0x0D,0x0D,0x0D,0x0D,0x1F,0x19,0x0D,0x0D,0x0D,0x19,0x1F};
static const uint8_t MAN_FAR[11] ={0x41,0x47,0x46,0x45,0x48,0xAE,0x42,0x43,0x44,0xAD,0x49};
static const uint8_t MAN_DIR[11] ={0x00,0x2A,0x24,0x1E,0x24,0x24,0x06,0x0C,0x12,0x0C,0x0C};
/* text presets (no keyboard on the hub): street / destination names, sent as UTF-16LE */
static const char *STREET[4]={"","NDG test","Main Street","Hauptstrasse"};
static const char *DESTN[3]={"","Fast charger","Home"};
static int utf16_text(uint8_t *o, int hdr, const char *s){ int n=0; if (hdr==1) o[n++]=0xF0; else { o[n++]=0xF4; o[n++]=0x00; }
  for (;*s && n<76;s++){ o[n++]=(uint8_t)*s; o[n++]=0; } o[n++]=0; o[n++]=0; return n; }
static void nav_frames(int man, unsigned meters, uint8_t f115[8], uint8_t f123[8]){
  memset(f115,0,8); memset(f123,0,8);
  int near = meters < 400; unsigned whole, unit=0, tenth=0;
  if (meters >= 1000){ unit=1; whole=meters/1000; tenth=(meters%1000)/100; } else whole=meters;
  f115[0]= near ? MAN_NEAR[man] : MAN_FAR[man]; f115[3]=MAN_DIR[man];
  f115[4]=(whole>>8)&0xFF; f115[5]=whole&0xFF; f115[6]=(uint8_t)(unit<<4); f115[7]=(uint8_t)tenth;
  unsigned bar = near ? (meters*100+399)/400 : 0; if (near && bar<1) bar=1; if (bar>100) bar=100;
  f123[0]=f123[1]=f123[2]=0xFF; f123[4]=0xFF; f123[5]=0xFF; f123[7]=(uint8_t)bar; }
static void dest_frame(unsigned dm, int eta_min, uint8_t f[8]){
  memset(f,0,8); unsigned unit = dm>=1000, whole = unit ? dm/1000 : dm, tenth = unit ? (dm%1000)/100 : 0;
  long w=wall_ms()/1000 + (long)eta_min*60; time_t t=(time_t)w; struct tm tm; localtime_r(&t,&tm);
  f[0]=(uint8_t)((unit<<4)|tenth); f[1]=(uint8_t)tm.tm_hour; f[2]=(uint8_t)tm.tm_min; f[4]=(whole>>8)&0xFF; f[5]=whole&0xFF; f[6]=0x09; }
static int nav_clear(int need_il){
  int rc=tx(ID_NAV,NAV_CLEAR,"nav CLEAR 1/2 (0x115 type 08, F0)",need_il); if (rc) return rc;
  tx(ID_BAR,BAR_IDLE,"nav bar idle (AppNavi idle frame)",need_il);
  rc=tx(ID_NAV,NAV_CLEAR,"nav CLEAR 2/2",need_il);
  /* like AppNavi's cancel: destination frame invalid + empty destination name (else the cluster keeps the old one) */
  tx(ID_DEST,DEST_INVALID,"nav destination cleared (0x1E7 invalid)",need_il);
  tx_tp(TP_DEST_EMPTY,4,"nav destination name cleared",need_il);
  return rc; }
/* nav session: static (approach=0) or approach demo (distance falls at 10 m/s). Re-sent at 2 Hz (0x115/0x123),
   text + destination once at start and every 5 s. Ends with nav_clear (interlock lost -> ONE exempt 0x115 CLEAR). */
static int nav_run(int man, unsigned meters, int street, int eta_off, unsigned dest_m, int destname, int hold_s, int approach){
  if (man<0||man>9||meters>9999||street<0||street>3||destname<0||destname>2||eta_off<0||eta_off>600||dest_m>999000){ logf_("REFUSED nav: bad parameters"); return 8; }
  if (hold_s<1) hold_s=1; if (hold_s>HOLD_MAX_S) hold_s=HOLD_MAX_S;
  if (approach){ int need=(int)(meters/10)+2; if (need<hold_s) hold_s=need; if (hold_s>HOLD_MAX_S) hold_s=HOLD_MAX_S; }
  if (!dry){ FILE *f=fopen(P_HOLDPID,"w"); if (f){ fprintf(f,"%d\n",(int)getpid()); fclose(f); } }
  logf_("nav %s: %s, %u m, street '%s', dest %s%u m eta +%d min name '%s', %d s, then CLEAR. (Cluster: select the navigation page; no factory route active.)",
        approach?"APPROACH demo (10 m/s)":"hold", MAN_NAME[man], meters, STREET[street], dest_m?"":"off ", dest_m, eta_off, DESTN[destname], hold_s);
  long t0=mono_ms(), end=t0+hold_s*1000L, last_slow=-100000; int rc=0, n=0;
  while (!g_stop && mono_ms()<end){
    long cyc=mono_ms(); unsigned m=meters;
    if (approach){ long el=(cyc-t0)/100; m = (unsigned)el >= meters ? 0 : meters-(unsigned)el; }   /* 10 m per 1 s */
    uint8_t f115[8], f123[8]; nav_frames(man,m,f115,f123);
    char w[96]; snprintf(w,sizeof w,"nav %s %u m #%d",MAN_NAME[man],m,++n);
    snprintf(g_state,sizeof g_state,"nav %s %u m (%lds/%ds)",MAN_NAME[man],m,(cyc-t0)/1000,hold_s);
    if ((rc=tx(ID_NAV,f115,w,1))) break;
    if ((rc=tx(ID_BAR,f123,"nav bar",1))) break;
    if (cyc-last_slow >= 5000){ last_slow=cyc;
      /* optional fields: a failure (e.g. the TP method errors) is logged and that field is dropped for this run;
         only NOT PARKED (rc 4) ends the session */
      if (street){ uint8_t t[80]; int k=utf16_text(t,1,STREET[street]); int r=tx_tp(t,k,"street text",1);
        if (r==4){ rc=4; break; } if (r){ logf_("street text failed (rc %d) - continuing without it",r); street=0; } }
      if (dest_m){ uint8_t fd[8]; dest_frame(dest_m,eta_off,fd); int r=tx(ID_DEST,fd,"destination dist+ETA",1);
        if (r==4){ rc=4; break; } if (r){ logf_("destination frame failed (rc %d) - continuing without it",r); dest_m=0; destname=0; }
        if (destname){ uint8_t t[80]; int k=utf16_text(t,2,DESTN[destname]); int r2=tx_tp(t,k,"destination name",1);
          if (r2==4){ rc=4; break; } if (r2){ logf_("destination name failed (rc %d) - continuing without it",r2); destname=0; } } } }
    if (approach && m==0 && (cyc-t0)>1000) break;
    sleep_ms(500-(mono_ms()-cyc));
  }
  int rc2;
  if (rc==4 && n<=1){ logf_("not PARKED before any nav frame: nothing to clear, nothing sent"); rc2=4; }
  else if (rc==4){ logf_("interlock lost during nav: ONE 0x115 CLEAR (exempt, like the cluster clear), then stop"); tx(ID_NAV,NAV_CLEAR,"nav CLEAR on leaving PARKED (1/1, interlock-exempt)",0); rc2=4; }
  else rc2=nav_clear(1);
  if (!dry) unlink(P_HOLDPID);
  snprintf(g_state,sizeof g_state,"idle"); write_status(il_last);
  return rc?rc:rc2; }

/* ------------------------------------------------------------------ AA turn-by-turn -> cluster (nav-follow) */
/* AA maneuver (rich NavigationType numbering, see aa-cluster-tbt/aa_nav_parse.h) -> MAN_* index of the MurzzZ table.
   -1 = no arrow for it (roundabouts, merges, ferries, depart, destination, unknown): the arrow is CLEARED,
   never replaced by a nearby familiar one (MurzzZ s7). Ramps use the MurzzZ "forks or exits" / turn classes. */
static int aa_to_man(int t){
  switch (t){
    case 36: return 0;                              /* straight */
    case 5: case 13: return 1;                      /* slight left, on-ramp slight left */
    case 7: case 15: return 2;                      /* left, on-ramp left */
    case 9: case 17: return 3;                      /* sharp left, on-ramp sharp left */
    case 11: return 4;                              /* U-turn left */
    case 12: return 10;                             /* U-turn right (AppNavi 1F/49, direction 0C) */
    case 3: case 25: case 21: case 23: return 5;    /* keep left, fork left, off-ramp slight/normal left */
    case 6: case 14: return 6;                      /* slight right, on-ramp slight right */
    case 8: case 16: return 7;                      /* right, on-ramp right */
    case 10: case 18: return 8;                     /* sharp right, on-ramp sharp right */
    case 4: case 26: case 22: case 24: return 9;    /* keep right, fork right, off-ramp slight/normal right */
    default: return -1; } }
/* ---- nav-follow display model (fixes after the drive, see features/aa-cluster-tbt/README.md "Drive 1")
   Factory reference (AppNavi 260127, FrameCluster / NaviDrivingAssistManager::sendClusterTurnData_Linux): the cluster
   data is recomputed every >= 500 ms and 0x115 / 0x1E7 / text are sent ONLY WHEN THEY CHANGE (memcmp against the last
   frame); MICOM holds the last frame. The distance shown is the HU's own display rounding. We do the same: */
#define FOLLOW_GRACE_MS 2500   /* a step with no cluster arrow / no distance keeps the last arrow this long (re-route blips) */
#define SMOOTH_UP_MS    3000   /* a small distance INCREASE (GPS jitter) must persist this long before it is shown */
#define NEAR_IN_M        400   /* near (junction) layout below 400 m (MurzzZ) ... */
#define NEAR_OUT_M       450   /* ... and back to far only at >= 450 m (hysteresis) */
typedef struct { int ok, rb, dest; uint8_t tn, tf, dir; char name[64]; } arrow_t;
static const uint8_t RB_DIR[12]={0x00,0x06,0,0x0C,0x12,0,0x18,0,0x1E,0x24,0,0x2A};   /* exit k -> direction (7.5 deg units) */
static const char *RB_NAME[12]={"straight on","slight right","","right","sharp right","","back (U)","","sharp left","left","","slight left"};
/* AA step -> cluster arrow. 0 = no arrow for it (merges, depart, ferries, destination, unknown, roundabouts without an exit
   angle): never a substitute arrow (MurzzZ s7). Roundabouts with the phone's exit angle -> the factory roundabout icon. */
static int aa_arrow(const aanav_t *n, int rb_on, int dest_on, arrow_t *a){
  memset(a,0,sizeof *a);
  /* AA destination steps (39 destination, 40 straight, 41 left, 42 right; aa_nav_parse.h) -> AppNavi's destination flag 70
     (3D-High, AA_TBT_DEST=1). AppNavi has no side for it (one capture), so left / right show the same flag. */
  if (dest_on && n->mv>=39 && n->mv<=42){ static const char *S[4]={"","ahead","on the left","on the right"};
    a->ok=1; a->dest=1; a->tn=a->tf=NAV_DEST_CODE; a->dir=0; snprintf(a->name,sizeof a->name,"destination %s",S[n->mv-39]); return 1; }
  int man=aa_to_man(n->mv);
  if (man>=0){ a->ok=1; a->tn=MAN_NEAR[man]; a->tf=MAN_FAR[man]; a->dir=MAN_DIR[man]; snprintf(a->name,sizeof a->name,"%s",MAN_NAME[man]); return 1; }
  int cw=-1;
  if (n->mv==32||n->mv==33) cw=1; else if (n->mv==34||n->mv==35) cw=0;           /* CW = left-hand traffic (IE/UK) */
  else if ((n->mv==30||n->mv==31) && n->side) cw = n->side==1;
  if (cw<0 || !rb_on || n->angle<=0 || n->angle>360) return 0;
  /* turn_angle = exit angle measured in the direction of travel (on-car: 1st exit 90, 2nd 180, city). Right-positive turn: */
  int t = cw ? n->angle-180 : 180-n->angle, k;
  if (t>=-20 && t<=20) k=0; else if (t>20 && t<=60) k=1; else if (t>60 && t<=120) k=3; else if (t>120 && t<=165) k=4;
  else if (t<-20 && t>=-60) k=11; else if (t<-60 && t>=-120) k=9; else if (t<-120 && t>=-165) k=8; else k=6;
  a->ok=1; a->rb=1; a->tn=a->tf=(uint8_t)((cw?0xC0:0x60)+k); a->dir=RB_DIR[k];
  snprintf(a->name,sizeof a->name,"roundabout (%s) %d deg -> %s",cw?"clockwise":"anti-clockwise",n->angle,RB_NAME[k]);
  return 1; }
/* the phone's displayed distance (what Maps shows) -> cluster whole/unit/tenth; 0 = not usable */
static int phone_disp(const aanav_t *n, unsigned long *whole, unsigned *unit, unsigned *tenth){
  long e=n->disp_e3; if (e<0) return 0;
  switch (n->disp_unit){
    case 1: *whole=(unsigned long)(e+500)/1000; *unit=0; *tenth=0; return *whole<=9999;              /* metres */
    case 2: *whole=(unsigned long)(e+500)/1000; *unit=1; *tenth=0; return *whole<=999;               /* km */
    case 3: *whole=(unsigned long)e/1000; *unit=1; *tenth=(unsigned)((e/100)%10); return *whole<=999; /* km, one decimal */
    default: return 0; } }                                                                           /* miles/feet/yards: own */
/* own rounding (no phone display): MurzzZ s7, km with one decimal ABOVE 900 m, metres up to and including 900 m */
static void own_disp(unsigned long meters, unsigned long *whole, unsigned *unit, unsigned *tenth){
  if (meters > 900){ *unit=1; *whole=meters/1000; *tenth=(unsigned)((meters%1000)/100); if (*whole>999){ *whole=999; *tenth=9; } }
  else { *unit=0; *whole=meters; *tenth=0; } }
static void follow_frames(const arrow_t *a, int near, unsigned long held_m, unsigned long whole, unsigned unit, unsigned tenth, uint8_t f115[8], uint8_t f123[8]){
  memset(f115,0,8); memset(f123,0,8);
  f115[0]= near ? a->tn : a->tf; f115[3]=a->dir;
  f115[4]=(uint8_t)((whole>>8)&0xFF); f115[5]=(uint8_t)(whole&0xFF); f115[6]=(uint8_t)(unit<<4); f115[7]=(uint8_t)tenth;
  unsigned long bar = near ? (held_m*100+399)/400 : 0; if (near && bar<1) bar=1; if (bar>100) bar=100;
  f123[0]=f123[1]=f123[2]=0xFF; f123[4]=0xFF; f123[5]=0xFF; f123[7]=(uint8_t)bar; }
/* per-step distance smoothing: decreases at once, big jumps (re-route) at once, small increases only after SMOOTH_UP_MS */
typedef struct { int have, mv, angle, near, dvalid; char road[100]; long h, up_since; unsigned long dw; unsigned du, dt; } smooth_t;
/* 0x1E7 with the phone's local ETA (HH:MM). Destination units switch at 1000 m (MurzzZ s7). */
static void dest_frame_hm(unsigned long dm, int hh, int mm, uint8_t f[8]){
  memset(f,0,8); unsigned long unit = dm>=1000, whole = unit ? dm/1000 : dm, tenth = unit ? (dm%1000)/100 : 0;
  if (whole>65535){ whole=65535; tenth=9; }
  f[0]=(uint8_t)((unit<<4)|tenth); f[1]=(uint8_t)hh; f[2]=(uint8_t)mm; f[4]=(uint8_t)((whole>>8)&0xFF); f[5]=(uint8_t)(whole&0xFF); f[6]=0x09; }
/* phone text (UTF-8) -> 0x49B payload: F0 / F4 00 + UTF-16LE (surrogate pairs kept whole) + 00 00, total <= 80 B */
static int utf8_tp(uint8_t *o, int hdr, const char *s){
  int n=0; if (hdr==1) o[n++]=0xF0; else { o[n++]=0xF4; o[n++]=0x00; }
  const unsigned char *p=(const unsigned char*)s;
  while (*p){
    unsigned c; int k = *p<0x80?1 : (*p>>5)==6?2 : (*p>>4)==14?3 : (*p>>3)==30?4 : 0;
    for (int i=1;i<k;i++) if ((p[i]&0xC0)!=0x80){ k=0; break; }
    if (!k){ p++; continue; }
    c = k==1 ? p[0] : k==2 ? ((p[0]&0x1Fu)<<6)|(p[1]&0x3Fu) : k==3 ? ((p[0]&0x0Fu)<<12)|((p[1]&0x3Fu)<<6)|(p[2]&0x3Fu)
                    : ((p[0]&0x07u)<<18)|((p[1]&0x3Fu)<<12)|((p[2]&0x3Fu)<<6)|(p[3]&0x3Fu);
    p+=k;
    if (c<0x20 || (c>=0xD800 && c<=0xDFFF) || c>0x10FFFF) continue;
    int need = c>0xFFFF ? 4 : 2;
    if (n+need+2>80) break;
    if (c>0xFFFF){ unsigned v=c-0x10000, hi=0xD800|(v>>10), lo=0xDC00|(v&0x3FF); o[n++]=hi&0xFF; o[n++]=(uint8_t)(hi>>8); o[n++]=lo&0xFF; o[n++]=(uint8_t)(lo>>8); }
    else { o[n++]=c&0xFF; o[n++]=(uint8_t)(c>>8); } }
  o[n++]=0; o[n++]=0; return n; }
/* TBT card (F2): F2 01 code 00 00 + the road as UTF-16LE (cut to fit 80 bytes, never inside a surrogate pair) + 00 00 00 00 */
static int card_tp(uint8_t *o, uint8_t code, const char *road){
  uint8_t t[84]; int k=utf8_tp(t,1,road), tl=k-3;                 /* t = F0 + text + 00 00 -> text = t[1..k-3] */
  if (tl>80-9) tl=80-9; tl&=~1;
  if (tl>=2 && (t[tl]&0xFC)==0xD8) tl-=2;                         /* t[1+tl-2..] low byte, t[tl] = high byte of the last unit */
  int n=0; o[n++]=0xF2; o[n++]=0x01; o[n++]=code; o[n++]=0; o[n++]=0;
  memcpy(o+n,t+1,(size_t)tl); n+=tl; o[n++]=0; o[n++]=0; o[n++]=0; o[n++]=0; return n; }
static int lock_try(void){ return dry ? 1 : lock_take_fd(&lockfd,P_LOCK,1)==0; }          /* NAV channel */
static void lock_release(void){ lock_drop_fd(&lockfd); }
static int pclock_try(void){ return dry ? 1 : lock_take_fd(&pclockfd,P_LOCK_PC,1)==0; }    /* PC channel */
static void pclock_release(void){ lock_drop_fd(&pclockfd); }
/* pid in file f is alive and its cmdline contains tag */
static int pidfile_alive(const char *f, const char *tag){
  if (!f) return 0; FILE *x=fopen(f,"r"); if (!x) return 0; int pid=0; if (fscanf(x,"%d",&pid)!=1) pid=0; fclose(x);
  if (pid<=1) return 0; char cp[64], b[512]; snprintf(cp,sizeof cp,"/proc/%d/cmdline",pid);
  int fd=open(cp,O_RDONLY); if (fd<0) return 0; ssize_t n=read(fd,b,sizeof b-1); close(fd); if (n<=0) return 0;
  for (ssize_t i=0;i<n;i++) if (!b[i]) b[i]=' '; b[n]=0; return strstr(b,tag)!=NULL; }
/* the manual Battery Preconditioning timer is running (it OVERRIDES the Maps relay) */
static int ptimer_active(void){ const char *f = dry ? getenv("NDG_PTPID") : P_PTPID; return pidfile_alive(f,"precond-timer"); }
static const char *pcwant_path(void){ return dry ? getenv("NDG_PCWANT") : P_PCWANT; }
static const char *pchand_path(void){ return dry ? getenv("NDG_PCHAND") : P_PCHAND; }
/* the only exempt frames of nav-follow: the fixed approved clear (0x115 08..F0 x2 + bar 0) */
/* ROUTE STATE (AppNavi's own frame, see g_rs): 1 = a route is active (3D-High 0x0C7 ff 00 00 20 00 00 00 00, 2D 0x227
   status 1), 0 = no route (ff 00 00 00 ..). Without it a 3D-High cluster sees "no route" and never draws our arrow:
   the built-in nav sends it at route start (2026-12-12 capture, session -065102). */
static int rs_frame(int on, const char *what, int need_il){
  static int refused = 0;                   /* policy refusal (not a 3D-High car): never retried by this process */
  if (refused) return 3;
  uint8_t d[8]={0xFF,0,0,0,0,0,0,0}; d[3]=(uint8_t)(on?1:0);
  g_rs=1; int r=tx(ID_PCST,d,what,need_il); g_rs=0;
  if (r==3) refused=1;
  if (!r) g_rs_on=on;                       /* the ACTIVE frame is standing -> we owe the cancel */
  return r; }
/* AA_NAVI_MUTE=1 (3D-High): navi_mute.so (aa-cluster-tbt/navi_mute.sh, injected into AppNavi) drops AppNavi's own cluster
   frames while this file is younger than 3 s. Touched every cycle while we show guidance, removed the moment we stop:
   AppNavi's frames flow again at once (or within 3 s if CANService dies). The dry run never touches it. */
static const char *P_NAVIMUTE = "/tmp/.ndg_navi_mute";
static int g_mute_on = 0;
static void navi_mute(int on){
  if (dry) return;
  if (on){ int fd=open(P_NAVIMUTE,O_WRONLY|O_CREAT|O_CLOEXEC,0644); if (fd>=0){ futimens(fd,NULL); close(fd); }
           if (!g_mute_on){ g_mute_on=1; logf_("nav-follow: AppNavi's cluster frames MUTED while we guide (AA_NAVI_MUTE=1, %s)",P_NAVIMUTE); } }
  else if (g_mute_on){ unlink(P_NAVIMUTE); g_mute_on=0; logf_("nav-follow: AppNavi's cluster frames unmuted"); } }
#define DEST_ARRIVE_M 300      /* guidance ending within this distance of the destination flag = arrived */
static void follow_clear(const char *why, int arrived){
  char w[160];
  /* arrived (3D-High): AppNavi's order - 03 arrival frame, its other clears, the 08 idle frame ~3 s later */
  if (arrived && tx(ID_NAV,NAV_ARRIVED,"nav-follow ARRIVED (0x4CC 03 ff .. f0, as AppNavi at the destination)",0)) arrived=0;
  if (!arrived){
    snprintf(w,sizeof w,"nav-follow CLEAR 1/2 (%s)",why); tx(ID_NAV,NAV_CLEAR,w,0);
    tx(ID_BAR,BAR_IDLE,"nav-follow bar idle (AppNavi idle frame)",0);
    tx(ID_NAV,NAV_CLEAR,"nav-follow CLEAR 2/2",0); }
  tx(ID_DEST,DEST_INVALID,"nav-follow destination cleared (0x1E7 invalid, AppNavi end of route)",0);
  tx_tp(TP_DEST_EMPTY,4,"nav-follow destination name cleared (empty F4)",0);
  if (g_rs_on) rs_frame(0,"nav-follow route state cleared (0x0C7/0x227 status 0, as AppNavi end of route)",0);
  if (g_list_on && !tx(ID_LIST,LIST_CLEAR,"nav-follow TBT list cleared (0x63E all-FF, AppNavi end of route)",0)) g_list_on=0;
  if (g_pat_on && !tx(ID_PATTERN,PAT_CLEAR,"nav-follow junction pattern cleared (0x642 all-FF, AppNavi end of route)",0)) g_pat_on=0;
  if (g_lane_on && !tx_lane(LANE_CLEAR,"nav-follow lanes cleared (F1 + 00s, end of route)",0)) g_lane_on=0;
  if (g_card_on && !tx_tp(TP_CARD_EMPTY,4,"nav-follow TBT card cleared (F2 00 00 00, end of route)",0)) g_card_on=0;
  if (arrived){
    for (int i=0;i<30 && !g_stop;i++) sleep_ms(100);                /* the arrival frame stands ~3 s, as AppNavi's */
    snprintf(w,sizeof w,"nav-follow CLEAR 1/2 (%s, after the arrival frame)",why); tx(ID_NAV,NAV_CLEAR,w,0);
    tx(ID_BAR,BAR_IDLE,"nav-follow bar idle (AppNavi idle frame)",0);
    tx(ID_NAV,NAV_CLEAR,"nav-follow CLEAR 2/2",0); } }
static void pc_st(uint8_t d[8], int st, int cn);
static void pc_dt(uint8_t d[8], unsigned D, unsigned T);
/* ---- Maps -> preconditioning relay state (one per nav-follow process) */
static int  pc_on=0;            /* 1 = our 0x227 status 2 is standing (cancel owed) */
static char g_pcsum[120]="";    /* hub line while the relay stands down for the manual timer */
static long pc_ldt=-100000, pc_lost=-1, pc_lastm=-1;
static char pc_dest[100]="", pc_lastwhy[400]="";
static int  pc_yield=0;         /* 1 = standing down for the manual timer (no cancel sent; its 0x227 replaced ours) */
static void pc_relay_cancel(const char *why){
  char w[200]; snprintf(w,sizeof w,"precond-relay CANCEL (0x227 status 0/0, vendor guidance-cancel) - %.150s",why);
  tx(ID_PCDT,PC_DT_INV,"precond-relay 0x558 invalid (7FF km / 3FF min) - vendor order: invalid first",0); sleep_ms(160);
  tx(ID_PCST,PC_CANCEL,w,0);
  pc_on=0; pc_dest[0]=0; pc_lastm=-1; pc_lost=-1; }
/* one relay step; returns 1 while the relay wants the TX lock */
static int pc_relay_step(int lockheld){
  aanav_t n; char why[400]; int ok=pc_follow_ok(&n,why,sizeof why); long now=mono_ms();
  /* tell a running manual timer whether we would take preconditioning back when it ends */
  { const char *wf=pcwant_path(); if (wf){ if (ok){ FILE *f=fopen(wf,"w"); if (f){ fprintf(f,"%d\n",(int)getpid()); fclose(f); } } else unlink(wf); } }
  /* a timer that just ended handed its standing 0x227 to us: we now owe the cancel, and send our own 0x227 at once */
  { const char *hf=pchand_path(); if (hf && !access(hf,F_OK) && unlink(hf)==0){
      logf_("precond-relay: HANDOFF from the manual timer - the Maps relay takes preconditioning back (no cancel in between)");
      pc_on=1; pc_dest[0]=0; pc_lastm=-1; pc_lost=-1; pc_yield=0; pc_lastwhy[0]=0; } }
  if (ptimer_active()){
    if (!pc_yield){ logf_("precond-relay: the manual preconditioning timer is running - it overrides Maps; relay paused%s",
                          pc_on?" (no cancel: the timer's own 0x227 replaces ours)":""); pc_yield=1; }
    pc_on=0; pc_dest[0]=0; pc_lastm=-1; pc_lost=-1;
    if (ok) snprintf(g_pcsum,sizeof g_pcsum,"Maps preconditioning paused: the manual timer overrides it");
    return 0; }
  if (pc_yield){ pc_yield=0; pc_lastwhy[0]=0; logf_("precond-relay: the manual timer has ended"); }
  g_pcsum[0]=0;
  if (strcmp(why,pc_lastwhy)){ if (ok || pc_on || setting_int("AA_PRECOND",0)) { logf_("precond-relay: %s - %s",ok?"GO":"hold",why); write_status(why); } snprintf(pc_lastwhy,sizeof pc_lastwhy,"%s",why); }
  if (!ok){
    if (!pc_on) return 0;
    pc_tgt_t t0; int md=setting_int("AA_PRECOND",0); pc_target(&n,md,&t0);
    int off = md==0 || (md==1 && n.ok_rec && n.active && (t0.idx<0 || t0.ac_only) && (n.dest_name[0] || n.dests[0]));
    if (pc_lost<0) pc_lost=now;
    if ((off || now-pc_lost>=PC_GRACE_MS) && lockheld) pc_relay_cancel(off?"setting off / destination no longer a charger":"guidance ended or record stale > 10 s");
    return pc_on; }
  pc_lost=-1; if (!lockheld) return 1;
  pc_tgt_t t; pc_target(&n,setting_int("AA_PRECOND",0),&t);
  long km=(t.m+500)/1000; if (km>2047) km=2047;
  long mn=-1;
  if (t.s>=0) mn=(t.s+59)/60;
  else { time_t tt=(time_t)(wall_ms()/1000); struct tm tm; localtime_r(&tt,&tm); long d=(t.hh*60+t.mm)-(tm.tm_hour*60+tm.tm_min); if (d<0) d+=1440; mn=d; }
  if (mn>1023) mn=1023;
  /* new route / target: the charger changed, or its distance grew by > 3 km (a re-route to somewhere further) */
  int newroute = !pc_on || strcmp(t.name,pc_dest) || (pc_lastm>=0 && t.m > pc_lastm+3000);
  if (newroute){
    int cn = t.conn ? t.conn : setting_int("AA_PRECOND_CONN",3); if (cn<2||cn>3) cn=3;   /* never 1: the car treats AC as a cancel */
    uint8_t s8[8]; pc_st(s8,2,cn); char w[240];
    snprintf(w,sizeof w,"precond-relay 0x227 status 2 conn %d (%s '%.60s', %ld km / %ld min; %s)",cn,pc_on?"destination changed":"route to",t.name,km,mn,t.rule);
    if (tx(ID_PCST,s8,w,1)) return 1;
    pc_on=1; snprintf(pc_dest,sizeof pc_dest,"%s",t.name); pc_ldt=-100000; }
  pc_lastm=t.m;
  if (now-pc_ldt>=PC_PERIOD_MS){ uint8_t d8[8]; pc_dt(d8,(unsigned)km,(unsigned)mn); char w[120];
    snprintf(w,sizeof w,"precond-relay 0x558 %ld km %ld min (phone)",km,mn);
    if (!tx(ID_PCDT,d8,w,1)) pc_ldt=now; }
  snprintf(g_state,sizeof g_state,"precond relay: %ld km / %ld min",km,mn);
  return 1; }
static int nav_follow(int for_s){
  g_follow=1;
  if (!dry){ FILE *f=fopen(P_FOLLOWPID,"w"); if (f){ fprintf(f,"%d\n",(int)getpid()); fclose(f); } }
  logf_("nav-follow: START (AA turn-by-turn -> cluster; IDs 0x115/0x123/0x1E7 + TP 0x49B, route state 0x227->0x0C7; <= 2 Hz per ID; clear on stop%s)",
        for_s>0?"":"; runs until SIGTERM");
  long t0=mono_ms(), t115=-100000, t1E7=-100000, tst=-100000, tdn=-100000; int showing=0, sent=0, lockheld=0, pcheld=0, textoff=0;
  uint8_t l115[8]={0}, l123[8]={0}, l1E7[8]={0}; char lst[100]="", ldn[100]="", lastwhy[400]="";
  long w115=0, w1E7=0; int over_log=0;                  /* wall time of our last 0x115 / 0x1E7; overwrite log budget */
  long t_rs=-100000, w_rs=0;                            /* last time we sent the route state (0x0C7): mono / wall ms */
  int rs_over_log=0;
  uint8_t l63e[8]={0};                                  /* last 0x63E TBT-list frame we sent */
  unsigned long ldw=0; unsigned ldu=0, ldt=0;           /* the arrow distance as shown (list entry 1 = exactly this) */
  int rst=0, rst_off=0; long t_rst=0;                   /* AA_TBT_LIST=1: manoeuvre passed -> list clear, then the 09 reset */
  uint8_t llane[LANE_LEN]; memset(llane,0,sizeof llane); int lane_off=0;   /* AA_TBT_LANES=1: last lane frame sent; refused -> off */
  long w_lane=0; uint8_t plane[8]={0};                 /* wall ms of our last lane send; head of the one before (capture lag) */
  uint8_t lcard[84]; int lcardn=0, card_stage=0, card_off=0, rstart_sent=0; long t_card=0;   /* AA_TBT_CARDS / AA_TBT_4DF */
  smooth_t sm; memset(&sm,0,sizeof sm); long t_arrow=-100000, tstat=-100000; int arrow_up=0, holdlog=0, destlog=0;
  char lsum[200]=""; int pcbusy=0;
  long dest_last=-1, t_dest=0;                          /* AA destination step: its last distance (-1 = not one) */
  while (!g_stop && (for_s<=0 || mono_ms()-t0 < for_s*1000L)){
    long cyc=mono_ms(); aanav_t n; char why[400]; int ok=follow_ok(&n,why,sizeof why);
    int lmode = setting_int("AA_TBT_LIST",0)==1;
    int pcw = pc_relay_step(pcheld);                         /* Maps -> preconditioning (AA_PRECOND): its own PC lock */
    if (pcw && !pcheld){
      if (pclock_try()) pcheld=1;
      else if (!pcbusy){ pcbusy=1; logf_("precond-relay: BUSY - %s is held (a CAN TX page precond test?); not sending",P_LOCK_PC); } }
    if (pcheld) pcbusy=0;
    if (!pcw && !pc_on && pcheld){ pclock_release(); pcheld=0; }
    if (ok && !lockheld){
      if (lock_try()) lockheld=1;
      else { snprintf(g_fstate,sizeof g_fstate,"busy"); snprintf(g_fsum,sizeof g_fsum,"paused: a CAN TX page test is sending");
             if (strcmp(lastwhy,"BUSY")){ logf_("nav-follow: BUSY - another CANService holds %s (a CAN TX page test?); not sending",P_LOCK); snprintf(lastwhy,sizeof lastwhy,"BUSY"); }
             sleep_ms(500-(mono_ms()-cyc)); continue; } }
    if (ok){
      if (strncmp(lastwhy,"GO",2)){ logf_("nav-follow: GO - %s",why); snprintf(lastwhy,sizeof lastwhy,"GO"); textoff=0; destlog=0; }
      /* ROUTE STATE before the first arrow of this guidance: AppNavi sends 0x0C7 (status 1) at route start and the
         3D-High cluster treats the following TBT frames as belonging to a route only then. Re-asserted every 30 s in
         case it was missed (cluster asleep / another app's cancel). Skipped while the precond relay holds its own
         status-2 frame (AA_PRECOND), and off with AA_TBT_ROUTE_STATE=0. */
      /* ... and at once (>= 2 s apart) when another app's 0x0C7 replaced ours: 15-12, AppNavi sent "no route" 0.35 s after
         our ACTIVE at an AA reconnect and the cluster sat 17 s with arrows but no route (payload.sh captures 0x0C7). */
      int rs_over = 0; { uint8_t hb[8]; long hm; static const uint8_t RS_ON_W[8]={0xFF,0,0,0x20,0,0,0,0};
        if (g_rs_on && cyc-t_rs>=2000 && hu_last("c7",hb,&hm) && hm > w_rs+50 && memcmp(hb,RS_ON_W,8)){ rs_over=1;
          if (rs_over_log < 50){ rs_over_log++; logf_("nav-follow: another app sent route state 0x0C7 [%02X %02X %02X %02X %02X %02X %02X %02X] over ours - re-sending ours",
                                                      hb[0],hb[1],hb[2],hb[3],hb[4],hb[5],hb[6],hb[7]); } } }
      if (setting_int("AA_TBT_ROUTE_STATE",1)==1 && !pc_on && (!g_rs_on || rs_over || cyc-t_rs>=RS_REASSERT_MS)){
        char wr[200]; int re = g_rs_on;
        snprintf(wr,sizeof wr,"nav-follow route state %s (0x0C7 status 1 = route active, no station; as AppNavi at route start)",
                 rs_over?"RE-ASSERT: another app cleared it":re?"re-assert":"ACTIVE");
        if (!rs_frame(1,wr,1)){ t_rs=cyc; w_rs=wall_ms(); } }
      int rb_on = setting_int("AA_TBT_ROUNDABOUT",1)!=0;
      long refresh_ms = (long)setting_int("AA_TBT_REFRESH_S",2)*1000; /* : 2 s keep-alive (AppNavi overwrites) */ if (refresh_ms>60000) refresh_ms=60000;
      int dest_on = 0; if (setting_int("AA_TBT_DEST",1)==1){ il_t id_; interlock(&id_); dest_on = id_.car3d && !id_.fam2d; }
      arrow_t ar; int has = aa_arrow(&n,rb_on,dest_on,&ar) && n.dist>=0;
      if (has){ dest_last = ar.dest ? n.dist : -1; t_dest = cyc; }
      uint8_t f115[8], f123[8]; char w[200];
      if (has){
        long r=n.dist;
        if (!sm.have || sm.mv!=n.mv || sm.angle!=n.angle || strcmp(sm.road,n.road)){        /* a new step: start clean */
          memset(&sm,0,sizeof sm); sm.have=1; sm.mv=n.mv; sm.angle=n.angle; snprintf(sm.road,sizeof sm.road,"%s",n.road);
          sm.h=r; sm.up_since=-1; sm.near = r<NEAR_IN_M; }
        else if (r<=sm.h || r-sm.h > (sm.h/5>50?sm.h/5:50)){ sm.h=r; sm.up_since=-1; }
        else { if (sm.up_since<0) sm.up_since=cyc; if (cyc-sm.up_since>=SMOOTH_UP_MS){ sm.h=r; sm.up_since=-1; } }
        if (sm.near){ if (sm.h>=NEAR_OUT_M) sm.near=0; } else if (sm.h<NEAR_IN_M) sm.near=1;
        unsigned long dw; unsigned du, dt; const char *src;
        if (sm.h==r && phone_disp(&n,&dw,&du,&dt)){ src="as Maps shows it"; sm.dw=dw; sm.du=du; sm.dt=dt; sm.dvalid=1; }
        else if (sm.h!=r && sm.dvalid){ dw=sm.dw; du=sm.du; dt=sm.dt; src="held: small increase"; }
        else { own_disp((unsigned long)sm.h,&dw,&du,&dt); src=sm.h==r?"own rounding":"held: small increase"; sm.dw=dw; sm.du=du; sm.dt=dt; sm.dvalid=1; }
        follow_frames(&ar,sm.near,(unsigned long)sm.h,dw,du,dt,f115,f123); ldw=dw; ldu=du; ldt=dt; rst=0;
        char shown[24]; if (du) snprintf(shown,sizeof shown,"%lu.%u km",dw,dt); else snprintf(shown,sizeof shown,"%lu m",dw);
        snprintf(w,sizeof w,"nav-follow %s %ld m, shows %s (%s; %s; AA type %d)",ar.name,r,shown,src,sm.near?"near":"far",n.mv);
        t_arrow=cyc; arrow_up=1; holdlog=0; }
      else if (arrow_up && cyc-t_arrow < FOLLOW_GRACE_MS){
        memcpy(f115,l115,8); memcpy(f123,l123,8);                                   /* re-route / depart blip: keep it */
        if (!holdlog){ logf_("nav-follow: step without a cluster arrow (AA type %d '%s', distance %ld) - keeping the last arrow up to %d ms",
                             n.mv,n.road,n.dist,FOLLOW_GRACE_MS); holdlog=1; }
        snprintf(w,sizeof w,"nav-follow (held)"); }
      else {
        int noturn = setting_int("AA_TBT_NOTURN",1)!=0;
        memcpy(f115,noturn?NAV_NOTURN:NAV_CLEAR,8); memcpy(f123,BAR_IDLE,8);
        /* AA_TBT_LIST=1 (AppNavi's order): 02 now, the list clear right after it (below), the 09 reset >= 1 s later, then 09 stays */
        if (lmode && noturn && arrow_up){ rst=1; t_rst=cyc; }
        int reset_now = lmode && noturn && rst && !rst_off && cyc-t_rst>=1000;
        if (reset_now) memcpy(f115,NAV_RESET,8);
        int isrb = n.mv>=30 && n.mv<=35;
        snprintf(w,sizeof w,"nav-follow %s (AA type %d %s, distance %ld%s)",reset_now?"manoeuvre passed: reset (0x115 type 09, AppNavi's frame after the list clear)":noturn?"route active, no turn to show (0x115 type 02 as AppNavi)":"arrow OFF",n.mv,
                 isrb ? (rb_on ? "is a roundabout without the phone's exit angle" : "is a roundabout and AA_TBT_ROUNDABOUT=0")
                      : aa_to_man(n.mv)<0 ? "has no cluster arrow" : "has no distance",
                 n.dist,arrow_up?"; after the grace":"");
        if (arrow_up) lst[0]=0;                                                      /* street re-sent when an arrow returns */
        arrow_up=0; sm.have=0; }
      /* AA_TBT_LANES=1 (3D-High): the phone's lanes for this step from LANE_SHOW_M before the turn, as AppNavi: 0x640 bytes
         0-1 = metres to the turn (10 m steps, as AppNavi counts its lane point down) and the lane picture 0x680/0x681 */
      int lanes_on = setting_int("AA_TBT_LANES",0)==1 && !lane_off;
      if (lanes_on){ il_t li; interlock(&li); if (!li.car3d || li.fam2d){ lanes_on=0; lane_off=1; logf_("nav-follow: AA_TBT_LANES=1 but this is not an opted-in 3D-High car - lanes off for this run"); } }
      uint8_t lf[LANE_LEN]; char ld[120]=""; int lane_want=0;
      if (lanes_on && has && n.lanes[0] && sm.h>=1 && sm.h<=LANE_SHOW_M && lane_build(n.lanes,lf,ld,sizeof ld)){
        unsigned long lm = sm.h>=10 ? (unsigned long)(sm.h/10)*10 : (unsigned long)sm.h;
        f123[0]=(uint8_t)((lm>>8)&0xFF); f123[1]=(uint8_t)(lm&0xFF); f123[2]=0; lane_want=1; }
      else if (lanes_on && !has && arrow_up && g_lane_on && l123[0]!=0xFF){ memcpy(lf,llane,LANE_LEN); lane_want=1; }   /* grace hold: keep the lanes with the held arrow */
      /* AA_TBT_LIST=1: 0x642 "turn exists, no picture" before the arrow (AppNavi: ~1 s after its 09 reset, before the turn) */
      if (lmode && has && !g_pat_on && !tx(ID_PATTERN,PAT_TURN,"nav-follow junction pattern 0x642 (turn exists, no picture; as AppNavi before an arrow)",1)) g_pat_on=1;
      int changed = !showing || memcmp(f115,l115,8) || memcmp(f123,l123,8);
      /* another app (AppNavi) sent its own 0x115 / 0x123 after ours and it differs: the cluster shows theirs -> re-send ours */
      int over=0; { uint8_t hb[8]; long hm;
        (void)hm;
        if (showing && hu_over(0x115,l115,w115,hb)) over=0x115;
        else if (showing && hu_over(0x123,l123,w115,hb)) over=0x123;
        if (over && over_log < 200){ over_log++; logf_("nav-follow: another app sent 0x%03X [%02X %02X %02X %02X %02X %02X %02X %02X] over ours - re-sending ours",
                                                       over,hb[0],hb[1],hb[2],hb[3],hb[4],hb[5],hb[6],hb[7]); } }
      if (changed || over || (refresh_ms>0 && cyc-t115>=refresh_ms)){
        int r=tx(ID_NAV,f115,w,1);
        if (r==3 && !memcmp(f115,NAV_RESET,8)){ rst_off=1; logf_("nav-follow: the 09 reset was refused - not tried again in this run"); }
        if (r==4){ sleep_ms(500-(mono_ms()-cyc)); continue; }        /* interlock changed under us: next cycle decides */
        if (!r) r=tx(ID_BAR,f123,"nav-follow bar",1);
        if (!r){ memcpy(l115,f115,8); memcpy(l123,f123,8); t115=cyc; w115=wall_ms(); showing=1; sent=1; snprintf(g_state,sizeof g_state,"following: %.80s",w); } }
      if (lane_want && showing && !memcmp(l123,f123,8) && memcmp(lf,llane,LANE_LEN)){
        char wl[200]; snprintf(wl,sizeof wl,"nav-follow lanes %s, %lu m before the turn (AA_TBT_LANES)",ld,(unsigned long)sm.h);
        int r=tx_lane(lf,wl,1);
        if (!r){ memcpy(plane,llane,8); memcpy(llane,lf,LANE_LEN); g_lane_on=1; w_lane=wall_ms(); }
        else if (r==3 || r==8){ lane_off=1; logf_("nav-follow: lane frame refused (rc %d) - lanes off for this run",r); } }
      else if (!lane_want && g_lane_on){
        if (!tx_lane(LANE_CLEAR,"nav-follow lanes cleared (F1 + 00s; no lanes / passed / far)",1)){ g_lane_on=0; memset(llane,0,sizeof llane); } }
      /* 3D-High TBT list (0x63E, HUD experiment, AA_TBT_LIST=1), in AppNavi's shape (hud-63e-decode-20261215.md): entry 1 =
         exactly the arrow's distance as shown (metres, or T1 + whole km), entries 2/3 ff ff (AA gives only the current step),
         sent right after each 0x115 change; all-FF when the manoeuvre is passed with no next turn (then the 09 reset). */
      if (lmode){
        uint8_t fl[8]; int want=0; char wl[160];
        if (has){ memset(fl,0xFF,8); fl[0]=(uint8_t)(ldu?((ldt<<4)|1):0); fl[1]=(uint8_t)(ar.dest?0xFF:0); fl[2]=(uint8_t)(ldw&0xFF); fl[3]=(uint8_t)((ldw>>8)&0xFF); want=1;
          if (ldu) snprintf(wl,sizeof wl,"nav-follow TBT list 0x63E (this manoeuvre %lu.%u km, none after; AppNavi list shape)",ldw,ldt);
          else snprintf(wl,sizeof wl,"nav-follow TBT list 0x63E (this manoeuvre %lu m, none after; AppNavi list shape)",ldw); }
        else if (rst && g_list_on){ memcpy(fl,LIST_CLEAR,8); want=1; snprintf(wl,sizeof wl,"nav-follow TBT list cleared (0x63E all-FF, manoeuvre passed, as AppNavi)"); }
        if (want && memcmp(fl,l63e,8) && !tx(ID_LIST,fl,wl,1)){ memcpy(l63e,fl,8); g_list_on = memcmp(fl,LIST_CLEAR,8)!=0; }
        /* manoeuvre passed, no next turn: AppNavi clears 0x642 right after the list (then its 09 reset) */
        if (!has && rst && g_pat_on && !tx(ID_PATTERN,PAT_CLEAR,"nav-follow junction pattern cleared (0x642 all-FF, manoeuvre passed, as AppNavi)",1)) g_pat_on=0; }
      if (showing && n.dest_m>=0 && (n.eta_hh>=0 || n.eta_s>=0)){
        int hh=n.eta_hh, mm=n.eta_mm;
        if (hh<0){ time_t t=(time_t)(wall_ms()/1000+n.eta_s); struct tm tm; localtime_r(&t,&tm); hh=tm.tm_hour; mm=tm.tm_min; }
        uint8_t fd[8]; dest_frame_hm((unsigned long)n.dest_m,hh,mm,fd);
        int remain = setting_int("AA_TBT_ETA",2)==2 && n.eta_s>=0 && n.eta_s<100*3600L;   /* AppNavi on this car: remaining time */
        if (remain){ fd[1]=(uint8_t)(n.eta_s/3600); fd[2]=(uint8_t)((n.eta_s%3600)/60); fd[6]=0x0A; }
        int over7=0; { uint8_t hb[8]; long hm; (void)hm; if (l1E7[0] && hu_over(0x1E7,l1E7,w1E7,hb)) over7=1; }
        if (memcmp(fd,l1E7,8) || over7 || (refresh_ms>0 && cyc-t1E7>=(refresh_ms>3000?refresh_ms:3000))){ char wd[120];
          if (remain) snprintf(wd,sizeof wd,"nav-follow destination %ld m, %d:%02d to go (remaining-time mode, as AppNavi)",n.dest_m,fd[1],fd[2]);
          else snprintf(wd,sizeof wd,"nav-follow destination %ld m ETA %02d:%02d",n.dest_m,hh,mm);
          if (over7 && over_log < 200){ over_log++; logf_("nav-follow: another app sent its own 0x1E7 over ours - re-sending ours"); }
          if (!tx(ID_DEST,fd,wd,1)){ memcpy(l1E7,fd,8); t1E7=cyc; w1E7=wall_ms(); } } }
      else if (showing && !destlog){ destlog=1;
        logf_("nav-follow: destination page: no destination distance + ETA from the phone (dest_m %ld, eta_s %ld, ETA clock %s) -> 0x1E7 not sent, "
              "that page stays blank%s",n.dest_m,n.eta_s,n.eta_hh>=0?"yes":"none",
              n.dest_m<0?" (the old AAP 1.5 turn messages 0x8004/0x8005 carry no destination; it comes only in the rich 0x8006/0x8007 = AA_TBT_VER16)":""); }
      if (showing && !textoff && arrow_up && n.road[0] && (strcmp(n.road,lst) || (refresh_ms>0 && cyc-tst>=(refresh_ms>5000?refresh_ms:5000)))){
        uint8_t t[84]; int k=utf8_tp(t,1,n.road); int r=tx_tp(t,k,"nav-follow street (phone)",1);
        if (!r){ snprintf(lst,sizeof lst,"%s",n.road); tst=cyc; }
        else if (r!=4){ logf_("nav-follow: street text failed (rc %d) - text off for this guidance",r); textoff=1; } }
      /* AA_TBT_CARDS=1 (3D-High): AppNavi's TBT "card" (TP F2) - the cluster's turn card, which the HUD mirrors (15-12: the
         built-in nav sends it at every manoeuvre, we never did; the cluster showed "loading" for the whole AA drive). AppNavi
         sends F2 00 00 00 first and the card 0.2-0.5 s later; AA gives one step, so one card: the far arrow code + the road. */
      if (setting_int("AA_TBT_CARDS",0)==1 && !card_off && showing){
        uint8_t cw[84]; int cn=0;
        if (has && arrow_up) cn=card_tp(cw,ar.tf,n.road);
        int differs = cn ? (cn!=lcardn || memcmp(cw,lcard,(size_t)cn)) : g_card_on;
        if (!has && arrow_up) differs=0;                         /* grace hold: the card stays with the held arrow */
        if (!differs) card_stage=0;
        else if (card_stage==0 || !cn){                          /* step 1 (or a passed manoeuvre): the clear */
          int r=tx_tp(TP_CARD_EMPTY,4,cn?"nav-follow TBT card cleared before the next (F2 00 00 00, as AppNavi)":"nav-follow TBT card cleared (manoeuvre passed)",1);
          if (!r){ g_card_on=0; lcardn=0; card_stage=cn?1:0; t_card=cyc; }
          else if (r==3 || r==8){ card_off=1; logf_("nav-follow: TBT card refused (rc %d) - cards off for this run",r); } }
        else if (cyc-t_card>=200){                               /* step 2: the card */
          char wc[200]; snprintf(wc,sizeof wc,"nav-follow TBT card (F2: code %02X '%.60s', AA_TBT_CARDS)",ar.tf,n.road);
          int r=tx_tp(cw,cn,wc,1);
          if (!r){ memcpy(lcard,cw,(size_t)cn); lcardn=cn; g_card_on=1; card_stage=0;
            if (!rstart_sent && setting_int("AA_TBT_4DF",0)==1){ rstart_sent=1;
              tx(ID_RSTART,RSTART,"nav-follow route start 0x4DF (00 00 08 00 .., AppNavi after its first card; AA_TBT_4DF)",1); } }
          else if (r==3 || r==8){ card_off=1; logf_("nav-follow: TBT card refused (rc %d) - cards off for this run",r); } } }
      /* the follow summary for the hub (AA page / CAN TX log card): what the cluster is being shown right now */
      { char d[80]="";
        if (n.dest_m>=0) { char e[16]=""; if (n.eta_hh>=0) snprintf(e,sizeof e," arrive %02d:%02d",n.eta_hh,n.eta_mm); snprintf(d,sizeof d," · destination %.1f km%s",n.dest_m/1000.0,e); }
        if (!memcmp(l115,NAV_NOTURN,8)) { snprintf(g_fstate,sizeof g_fstate,"noturn"); snprintf(g_fsum,sizeof g_fsum,"route shown, no turn yet (phone: %s)%s",n.mv==1?"depart":"no arrow for this step",d); }
        else if (l115[0]==0x08) { snprintf(g_fstate,sizeof g_fstate,"noturn"); snprintf(g_fsum,sizeof g_fsum,"guiding, no arrow for this step (cleared)%s",d); }
        else { snprintf(g_fstate,sizeof g_fstate,"showing"); snprintf(g_fsum,sizeof g_fsum,"showing: %.70s%s",w[0]=='n'&&!strncmp(w,"nav-follow ",11)?w+11:"last arrow",d); } }
      if (showing && !textoff && n.dest_name[0] && (strcmp(n.dest_name,ldn) || (refresh_ms>0 && cyc-tdn>=(refresh_ms>5000?refresh_ms:5000)))){
        uint8_t t[84]; int k=utf8_tp(t,2,n.dest_name); int r=tx_tp(t,k,"nav-follow destination name (phone)",1);
        if (!r){ snprintf(ldn,sizeof ldn,"%s",n.dest_name); tdn=cyc; }
        else if (r!=4){ logf_("nav-follow: destination text failed (rc %d) - text off for this guidance",r); textoff=1; } }
    } else {
      char wk[400]; snprintf(wk,sizeof wk,"%s",why); { char *ra=strstr(wk," (record age"); if (ra) *ra=0; }   /* the age changes every cycle: not a new reason */
      if (strcmp(lastwhy,wk) || showing){ logf_("nav-follow: %s%s",showing?"STOP -> CLEAR: ":"idle, nothing sent: ",why); snprintf(lastwhy,sizeof lastwhy,"%s",wk);
                                 snprintf(g_state,sizeof g_state,"nav-follow idle"); write_status(why); }
      snprintf(g_fstate,sizeof g_fstate,"idle"); snprintf(g_fsum,sizeof g_fsum,"waiting: %s",!n.ok_rec?"no phone record (Android Auto not connected?)":!n.active?"no guidance in Maps":setting_on()?"car / record check failed":"switched off");
      /* guidance ended right after the destination step was close (AA: 50 m, then active=0): AppNavi's arrival sequence */
      int arrived = showing && l115[0]==NAV_DEST_CODE && dest_last>=0 && dest_last<=DEST_ARRIVE_M && cyc-t_dest<15000;
      if (showing || g_rs_on){ follow_clear(arrived?"arrived at the destination":"interlock lost",arrived); showing=0; dest_last=-1; lst[0]=ldn[0]=0; memset(l1E7,0,8); lcardn=0; card_stage=0; rstart_sent=0; }
      arrow_up=0; sm.have=0;
      if (lockheld){ lock_release(); lockheld=0; } }
    if (g_pcsum[0] && !strstr(g_fsum,"manual timer")){ size_t l=strlen(g_fsum); snprintf(g_fsum+l,sizeof g_fsum-l," · %s",g_pcsum); }
    if (strcmp(lsum,g_fsum) || cyc-tstat>=2000){ snprintf(lsum,sizeof lsum,"%s",g_fsum); tstat=cyc; write_status(g_follow_why); }   /* hub heartbeat */
    { int m=0; if (showing && setting_int("AA_NAVI_MUTE",0)==1){ il_t li; interlock(&li); m = li.car3d && !li.fam2d; }
      navi_mute(m); }
    /* Between cycles: the cluster shows the LAST frame it got, so another app's frame (AppNavi's no-route 0x4CC type 08
       "compass", its invalid 0x4E8) blanks our arrow until we send again. The record/CAN work above stays on a 500 ms
       cycle; here only the capture files are polled (every 100 ms) and ours is re-asserted the moment ours was replaced.
       Recovery = capture latency + <= 100 ms + the D-Bus call; was up to 500 ms (cycle) + a wasted slot each time a
       delayed copy of our own frame raised a false alarm. */
    { long left = 500-(mono_ms()-cyc); uint8_t hb[8];
      while (left > 30 && !g_stop){
        sleep_ms(left>50?50:left); left -= 50;
        if (!showing) break;
        if ((hu_over(0x115,l115,w115,hb) || hu_over(0x123,l123,w115,hb)) && react_ok()){
          g_react_n++; long t0=mono_ms(); g_fast=1;
          if (!tx(ID_NAV,l115,"nav-follow RE-ASSERT: another app's frame replaced ours on the cluster",1)){
            tx(ID_BAR,l123,"nav-follow RE-ASSERT bar",1); w115=wall_ms(); t115=mono_ms(); g_react_ms+=mono_ms()-t0; g_react_rec+=wall_ms()-g_over_hm; }
          g_fast=0; }
        else if (g_lane_on && lane_over(llane,plane,w_lane) && react_ok()){
          /* AppNavi's free-drive map matching sends its own lane picture (no recommended lane) and clears ours at junctions
             while AA guides (15-12: t=744.36 its clear, 0.26 s after our picture). payload.sh captures 0x680's first bytes. */
          g_react_n++; long t0=mono_ms(); g_fast=1;
          if (!tx_lane(llane,"nav-follow RE-ASSERT lanes: another app's lane frame replaced ours",1)){ w_lane=wall_ms(); g_react_ms+=mono_ms()-t0; g_react_rec+=wall_ms()-g_over_hm; }
          g_fast=0; }
        else if (l1E7[0] && hu_over(0x1E7,l1E7,w1E7,hb) && react_ok()){
          g_react_n++; long t0=mono_ms(); g_fast=1;
          if (!tx(ID_DEST,l1E7,"nav-follow RE-ASSERT destination: another app's frame replaced ours",1)){ w1E7=wall_ms(); g_react_ms+=mono_ms()-t0; g_react_rec+=wall_ms()-g_over_hm; }
          g_fast=0; } } } }
  navi_mute(0);
  if (showing || g_rs_on){ logf_("nav-follow: %s -> CLEAR",g_stop?"signal":"time limit"); follow_clear(g_stop?"SIGTERM":"end",0); }
  snprintf(g_fstate,sizeof g_fstate,"idle"); snprintf(g_fsum,sizeof g_fsum,"follower stopped");
  if (pc_on){ if (!pcheld && pclock_try()) pcheld=1; pc_relay_cancel(g_stop?"SIGTERM":"time limit"); }
  if (lockheld) lock_release();
  if (pcheld) pclock_release();
  { const char *wf=pcwant_path(); if (wf) unlink(wf); }
  if (!dry) unlink(P_FOLLOWPID);
  if (g_react_n || over_log) logf_("nav-follow: overwrites by another app: %d flagged, %d re-asserted (reactive, mean cost %ld ms; capture->re-assert mean %ld ms)",over_log,g_react_n,g_react_n?g_react_ms/g_react_n:0,g_react_n?g_react_rec/g_react_n:0);
  logf_("nav-follow: END (%s)",sent?"guidance was shown":"nothing was sent");
  if (pc_ldt>=0) sent=1;
  snprintf(g_state,sizeof g_state,"idle"); write_status(g_follow_why);
  return sent?0:4; }

/* ------------------------------------------------------------------ Inster preconditioning (vendor AppNavi 2D frames) */
static void pc_st(uint8_t d[8], int st, int cn){ memset(d,0,8); d[0]=0xFF; d[3]=(uint8_t)(st&7); d[4]=(uint8_t)((cn&7)<<5); }
static void pc_dt(uint8_t d[8], unsigned D, unsigned T){ memset(d,0,8); d[0]=0xFF; if (D>0x7FF) D=0x7FF; if (T>0x3FF) T=0x3FF;
  d[5]=(uint8_t)(D>>3); d[6]=(uint8_t)(((D&7)<<5)|((T>>5)&0x1F)); d[7]=(uint8_t)((T&0x1F)<<3); }
static int pc_cancel(int need_il){ /* AppNavi order (hu_can_tx): 0x558 invalid first, 0x227 0/0 ~160 ms later */
  int rc=tx(ID_PCDT,PC_DT_INV,"precond 0x558 invalid (7FF km / 3FF min)",need_il); sleep_ms(160);
  int r2=tx(ID_PCST,PC_CANCEL,"precond CANCEL (0x227 status 0 / connector 0 = AppNavi guidance-cancel)",need_il);
  return rc?rc:r2; }
/* AppNavi behaviour mirrored: ONE 0x227 status frame per event, then 0x558 every <period> s (vendor >= 5001 ms) while
   "guiding". Our extras: optional re-send of the status every <restat> s (0 = vendor: once), duration cap 30 min.
   LIVE UPDATE (night, the maintainer: "a START after another START ... updates the params being sent"): with a parameter
   dir (precond-params, the hub page) the run re-reads the page's picks once a second, exactly as AppNavi behaves on a route:
     - km / min changed      -> the NEXT 0x558 carries the new values (sent at once, >= 1 s rate limit); NO 0x227, NO cancel
                                (in AppNavi a changing distance/time is not a route event: 0x558 only)
     - status / connector    -> ONE new 0x227 (as AppNavi on a route change / new destination), no cancel in between;
                                status 1 (no station) -> 0x227 1/0 + ONE 0x558 invalid, no periodic 0x558 (vendor cs_previous)
     - START tapped again    -> the tap writes P_PCUPD instead of killing us: re-read everything incl. period + duration and
                                restart the duration timer (still capped at 30 min per update)
   Every frame still goes through tx(): hard allowlist, payload rules, PARKED interlock, rate limits, log. STOP = SIGTERM ->
   the vendor cancel, as before. */
static const char *P_PCUPD = "/tmp/.ndg_cantx.pc_update";
typedef struct { long st, cn, km, mn, per, dur, rs; } pcp_t;
static int newest(const char *dir, const char *pfx, char *out, size_t on);
static int pc_valid(long st, long cn, long km, long mn, long per, long rs){
  return (st==1||st==2) && cn>=0 && cn<=3 && !(st==1&&cn) && km>=0 && km<=2047 && mn>=0 && mn<=1023 && per>=1 && per<=60 && rs>=0 && rs<=600; }
static int pc_read(const char *dir, pcp_t *p){
  const char *gr[13]={"ps_","pc_","pk3_","pk2_","pk1_","pk0_","pt3_","pt2_","pt1_","pt0_","pp_","pd_","pr_"}; long g[13]; char x[16];
  for (int k=0;k<13;k++){ if (newest(dir,gr[k],x,sizeof x)<0) return -1; char *e; g[k]=strtol(x,&e,10); if (e==x||*e) return -1; }
  p->st=g[0]; p->cn=g[1]; p->km=g[2]*1000+g[3]*100+g[4]*10+g[5]; p->mn=g[6]*1000+g[7]*100+g[8]*10+g[9]; p->per=g[10]; p->dur=g[11]; p->rs=g[12];
  return pc_valid(p->st,p->cn,p->km,p->mn,p->per,p->rs) ? 0 : -2; }
/* the START-again token (written by 53-precond-start when a run is already active); "" = none / unchanged */
static int pc_upd_take(char *tok, size_t tn){
  const char *pu=P_PCUPD; if (dry){ if (!getenv("NDG_PCUPD")) return 0; pu=getenv("NDG_PCUPD"); }   /* dry-run touches no real file */
  FILE *f=fopen(pu,"r"); if (!f) return 0; char b[80]=""; if (!fgets(b,sizeof b,f)) b[0]=0; fclose(f); unlink(pu);
  b[strcspn(b,"\r\n")]=0; sanitize(b); snprintf(tok,tn,"%s",b[0]?b:"?"); return 1; }
static const char *CONN_NAME[4]={"none","AC","DC","ultra"};
static int pc_run(int st, int cn, unsigned km, unsigned mn, int period, int dur_s, int restat, const char *pdir){
  if (!pc_valid(st,cn,km,mn,period,restat)){ logf_("REFUSED precond: bad parameters"); return 8; }
  if (dur_s<10) dur_s=10; if (dur_s>1800) dur_s=1800;
  if (!dry){ FILE *f=fopen(P_HOLDPID,"w"); if (f){ fprintf(f,"%d\n",(int)getpid()); fclose(f); } }
  { char t[80]; pc_upd_take(t,sizeof t); }                 /* a stale token from an earlier run must not count */
  logf_("precond: status %d connector %d, %u km / %u min, 0x558 every %d s, status re-send %s, for %d s, then CANCEL%s", st, cn, km, mn, period, restat?"on":"off (vendor: once)", dur_s,
        pdir?"; live: km/min/connector/status re-read every 1 s, START again = update (no cancel)":"");
  long t0=mono_ms(), end=t0+dur_s*1000L, lst=-1000000, ldt=-1000000, nchk=t0+1000, nst=0; int rc=0, n=0, sent=0, need227=0, inv1=0, nupd=0;
  uint8_t s8[8], d8[8]; pc_st(s8,st,cn); pc_dt(d8,km,mn);
  while (!g_stop && mono_ms()<end){
    long now=mono_ms();
    if (pdir && now>=nchk){ nchk=now+1000; pcp_t p; char tok[80]=""; int upd=pc_upd_take(tok,sizeof tok); int r=pc_read(pdir,&p);
      if (r<0){ if (upd) logf_("precond live: UPDATE %s ignored: parameter files %s - the run keeps %u km / %u min",tok,r==-1?"missing":"out of range",km,mn); }
      else {
        if (p.st!=st || p.cn!=cn){ logf_("precond live: status %d conn %d -> %ld conn %ld (%s): ONE new 0x227, no cancel (AppNavi: route change)",st,cn,p.st,p.cn,CONN_NAME[p.cn&3]);
          st=(int)p.st; cn=(int)p.cn; pc_st(s8,st,cn); need227=1; inv1=0; }
        if ((unsigned)p.km!=km || (unsigned)p.mn!=mn){ logf_("precond live: 0x558 now %ld km / %ld min (was %u / %u): next 0x558 at once, no 0x227",p.km,p.mn,km,mn);
          km=(unsigned)p.km; mn=(unsigned)p.mn; pc_dt(d8,km,mn); ldt=-1000000; }
        if (upd){ int nd=(int)p.dur*60; if (nd<10) nd=10; if (nd>1800) nd=1800; period=(int)p.per; restat=(int)p.rs; end=now+nd*1000L; nupd++;
          logf_("precond live: UPDATE %s (START again #%d): status %d conn %d %u km / %u min, 0x558 every %d s, timer restarted: %d s more, then CANCEL",tok,nupd,st,cn,km,mn,period,nd); } } }
    if (n==0 || need227 || (restat && now-lst>=restat*1000L)){ lst=now; need227=0; char w[80]; snprintf(w,sizeof w,"precond 0x227 status %d conn %d #%d",st,cn,++n);
      if ((rc=tx(ID_PCST,s8,w,1))) break; sent=1; sleep_ms(130); }    /* AppNavi thread: 10 ms + 120 ms between queued frames */
    if (st==1){ if (!inv1){ inv1=1; if ((rc=tx(ID_PCDT,PC_DT_INV,"precond 0x558 invalid (status 1 = no station on route: vendor sends no km/min)",1))) break; sent=1; ldt=mono_ms(); } }
    else if (now-ldt>=period*1000L){ ldt=mono_ms(); char w[80]; snprintf(w,sizeof w,"precond 0x558 %u km %u min",km,mn); if ((rc=tx(ID_PCDT,d8,w,1))) break; sent=1; }
    snprintf(g_state,sizeof g_state,"precond %s %u km/%u min %ld/%d s",st==2?CONN_NAME[cn&3]:"no-station",km,mn,(mono_ms()-t0)/1000,(int)((end-t0)/1000));
    if (now>=nst){ nst=now+1000; write_status(il_last); }   /* the page shows "running" + the live values (status 1 sends no periodic frame) */
    sleep_ms(250);
  }
  int rc2;
  if (rc==4 && !sent){ logf_("not PARKED before any precond frame: nothing sent"); rc2=4; }
  else if (rc==4){ logf_("interlock lost: ONE vendor CANCEL frame (exempt), then stop"); tx(ID_PCST,PC_CANCEL,"precond CANCEL on leaving PARKED (1/1, interlock-exempt)",0); rc2=4; }
  else rc2=pc_cancel(1);
  if (!dry) unlink(P_HOLDPID);
  snprintf(g_state,sizeof g_state,"idle"); write_status(il_last);
  return rc?rc:rc2; }

/* ------------------------------------------------------------------ battery preconditioning timer (both builds) */
typedef struct { long cn, mn, km; char tok[48]; } ptreq_t;
static int pt_read(const char *f, ptreq_t *r){
  FILE *x=fopen(f,"r"); if (!x) return -1; char b[160]=""; if (!fgets(b,sizeof b,x)) b[0]=0; fclose(x);
  char tk[48]=""; if (sscanf(b,"%ld %ld %ld %47s",&r->cn,&r->mn,&r->km,tk)<4) return -1; sanitize(tk); snprintf(r->tok,sizeof r->tok,"%s",tk);
  return (r->cn>=0 && r->cn<=3 && r->mn>=1 && r->mn<=60 && r->km>=1 && r->km<=300) ? 0 : -2; }
/* the maintainer: when the manual timer ends and the AA/Maps relay still wants preconditioning, the relay takes over.
   Only if a live nav-follow refreshed its want file in the last 3 s. Returns 1 = the relay took the handoff (no cancel). */
static int pc_handback(const char *ppf){
  const char *wf=pcwant_path(), *hf=pchand_path(); if (!wf || !hf) return 0;
  /* the relay must be ALIVE and LOOPING: its want file has to be rewritten after this moment (it does so every 500 ms).
     At unplug every CANService gets SIGTERM at once; a dying follower stops refreshing -> no handoff -> we cancel. */
  long t0=wall_ms(); struct stat st; int fresh=0;
  for (int i=0;i<8 && !fresh;i++){ sleep_ms(100);
    if (stat(wf,&st)==0 && (long)st.st_mtim.tv_sec*1000L + st.st_mtim.tv_nsec/1000000 > t0) fresh=1; }
  if (!fresh || !pidfile_alive(wf,"nav-follow")) return 0;
  if (ppf) unlink(ppf);                                  /* the relay must see the timer gone */
  FILE *f=fopen(hf,"w"); if (!f) return 0; fprintf(f,"%d\n",(int)getpid()); fclose(f);
  pclock_release();                                      /* the relay sends under its own PC lock */
  for (int i=0;i<25;i++){ if (access(hf,F_OK)) return 1; sleep_ms(100); }
  if (unlink(hf)==0){ logf_("precond-timer: the Maps relay did not take the handoff within 2.5 s - withdrawn");
    if (lock_take_fd(&pclockfd,P_LOCK_PC,30)<0) logf_("precond-timer: PC lock busy after the withdrawn handoff - sending the cancel anyway (exempt)");
    return 0; }
  return 1; }                                            /* gone between the loop and unlink: taken */
static int pt_run(const char *reqf){
  ptreq_t q; int r=pt_read(reqf,&q);
  if (r<0){ logf_("REFUSED precond-timer: request %s %s (want: conn 0-3, min 1-60, km 1-300, token)",reqf,r==-1?"missing/unreadable":"out of range"); return 8; }
  g_ptimer=1;
  const char *ppf = !dry ? P_PTPID : getenv("NDG_PTPID");   /* dry-run writes a pid file only when a host test asks */
  if (ppf){ FILE *f=fopen(ppf,"w"); if (f){ fprintf(f,"%d\n",(int)getpid()); fclose(f); } }
  /* the PC channel only (turn-by-turn keeps the cluster). The pid file is written FIRST: a Maps relay holding the PC lock
     sees it within 500 ms and stands down (no cancel), then we get the lock. A CAN TX page test holds it longer -> BUSY. */
  if (lock_take_fd(&pclockfd,P_LOCK_PC,40)<0){ logf_("BUSY: %s is held (a CAN TX page precond test?) - stop it first",P_LOCK_PC); if (ppf) unlink(ppf); return 6; }
  logf_("precond-timer: %s connector, %ld km in %ld min, counting down; 0x558 every %.1f s; then the vendor CANCEL (request re-read every 1 s)",
        CONN_NAME[q.cn&3],q.km,q.mn,PC_PERIOD_MS/1000.0);
  long tsec = dry && getenv("NDG_PTSECS") ? atol(getenv("NDG_PTSECS")) : 0;   /* host tests only: total in s instead of min */
  int cn=(int)q.cn; long km0=q.km, tot=tsec>0?tsec*1000L:q.mn*60000L, t0=mono_ms(), ldt=-1000000, nchk=t0+1000, nst=0, capend=t0+3600000L;
  char tok[48]; snprintf(tok,sizeof tok,"%s",q.tok);
  int rc=0, sent=0, need227=1, nupd=0, done=0; unsigned lkm=0, lmn=0; uint8_t s8[8], d8[8];
  while (!g_stop){
    long now=mono_ms();
    if (now>=capend){ logf_("precond-timer: 60 min cap reached"); break; }
    if (now>=nchk){ nchk=now+1000; ptreq_t p; if (pt_read(reqf,&p)==0 && strcmp(p.tok,tok)){
        snprintf(tok,sizeof tok,"%s",p.tok); nupd++;
        if (p.cn!=cn){ cn=(int)p.cn; need227=1; }
        km0=p.km; tot=tsec>0?tsec*1000L:p.mn*60000L; t0=now; ldt=-1000000;
        logf_("precond-timer: RE-TARGET #%d (%s): %s, %ld km in %ld min, countdown restarted, no cancel%s",nupd,tok,CONN_NAME[cn&3],p.km,p.mn,need227?", ONE new 0x227 (connector changed)":""); } }
    long rem=tot-(now-t0); if (rem<=0){ done=1; logf_("precond-timer: countdown finished (arrived)"); break; }
    unsigned mn=(unsigned)((rem+59999)/60000), km=(unsigned)((km0*rem+tot/2)/tot); if (km<1) km=1;
    if (need227){ need227=0; pc_st(s8,2,cn); char w[80]; snprintf(w,sizeof w,"precond-timer 0x227 status 2 conn %d (%s)",cn,CONN_NAME[cn&3]);
      if ((rc=tx(ID_PCST,s8,w,1))) break; sent=1; sleep_ms(130); ldt=-1000000; }
    if (mono_ms()-ldt>=PC_PERIOD_MS){ ldt=mono_ms(); pc_dt(d8,km,mn); char w[80]; snprintf(w,sizeof w,"precond-timer 0x558 %u km %u min",km,mn);
      if ((rc=tx(ID_PCDT,d8,w,1))) break; sent=1; lkm=km; lmn=mn; }
    snprintf(g_state,sizeof g_state,"ptimer %s %u km %u min left %ld s of %ld s",CONN_NAME[cn&3],lkm,lmn,rem/1000,tot/1000);
    if (now>=nst){ nst=now+1000; write_status(il_last); }
    sleep_ms(250);
  }
  int rc2=0;
  if (!sent) logf_("precond-timer: nothing was sent (%s) -> no cancel needed",rc==4?"TIMER interlock refused the first frame":(g_stop?"stopped":"ended"));
  else if (rc!=4 && pc_handback(ppf)) logf_("precond-timer: %s -> handed back to the Maps relay (it still wants preconditioning): no cancel, it sends its own 0x227 + 0x558",done?"done":(g_stop?"STOP":"ended"));
  else { logf_("precond-timer: %s -> the vendor CANCEL (exempt)",done?"done":(g_stop?"STOP":(rc==4?"interlock lost":"ended"))); rc2=pc_cancel(0); }
  if (ppf) unlink(ppf);
  pclock_release();
  snprintf(g_state,sizeof g_state,"idle"); write_status(il_last);
  return rc==4&&!sent ? 4 : (rc?rc:rc2); }

/* ------------------------------------------------------------------ modes */
static void cl_frame(uint8_t d[8], unsigned value, unsigned tenths, unsigned unit, unsigned flag){
  memset(d,0,8); d[0]=(uint8_t)(((tenths&0xF)<<4)|(unit&0xF)); d[4]=value&0xFF; d[5]=(value>>8)&0xFF; d[6]=flag&0xF; }
static int do_clear(void){
  int rc=tx(ID_CLUSTER,CLUSTER_CLEAR,"cluster CLEAR (flag F, value 0) 1/2",1); if (rc) return rc;
  return tx(ID_CLUSTER,CLUSTER_CLEAR,"cluster CLEAR 2/2",1); }
/* display loop: value may change per second (countdown). Ends with CLEAR (if still parked). */
static int display(unsigned value, unsigned tenths, unsigned unit, unsigned flag, int hold_s, int countdown){
  if (hold_s<1) hold_s=1;
  if (hold_s>HOLD_MAX_S) hold_s=HOLD_MAX_S;
  long period=(long)(1000.0/rate_hz), t0=mono_ms(), end=t0+hold_s*1000L; int rc=0, n=0;
  if (!dry){ FILE *f=fopen(P_HOLDPID,"w"); if (f){ fprintf(f,"%d\n",(int)getpid()); fclose(f); } }
  logf_("cluster %s: value %u.%u unit %u flag %X, %d s at %.1f Hz, then CLEAR", countdown?"countdown":"hold", value, tenths, unit, flag, hold_s, rate_hz);
  while (!g_stop && mono_ms()<end){
    long cyc=mono_ms();
    unsigned v=value; if (countdown){ long el=(cyc-t0)/1000; v = el>=value?0:(unsigned)(value-el); }
    uint8_t d[8]; cl_frame(d,v,tenths,unit,flag);
    char w[64]; snprintf(w,sizeof w,"cluster %u.%u u%u f%X #%d",v,tenths,unit,flag,++n);
    snprintf(g_state,sizeof g_state,"holding %ld/%d s (value %u)",(cyc-t0)/1000,hold_s,v);
    if ((rc=tx(ID_CLUSTER,d,w,1))) break;
    if ((rc=tx(ID_ICON,ICON_REQ,"icon request 02",1))) break;
    sleep_ms(period-(mono_ms()-cyc));
  }
  if (g_stop) logf_("hold interrupted by signal -> CLEAR");
  /* the maintainer: on leaving PARKED mid-hold, send exactly ONE display-clear frame (0x4E8, value 0, flag F)
     without the interlock, then stop - leaves the cluster tidy. Only this fixed clear payload is exempt. */
  int rc2;
  if (rc==4 && n<=1){ logf_("not PARKED before any display frame was sent: nothing to clear, nothing sent"); rc2=4; }
  else if (rc==4){ logf_("interlock lost during hold: sending ONE cluster CLEAR (approved exception), then stopping");
              tx(ID_CLUSTER,CLUSTER_CLEAR,"cluster CLEAR on leaving PARKED (1/1, interlock-exempt)",0); rc2=4; }
  else rc2=do_clear();
  if (!dry) unlink(P_HOLDPID);
  snprintf(g_state,sizeof g_state,"idle"); write_status(il_last);
  return rc?rc:rc2; }
static int watch(int secs){
  for (int i=0;i<secs && !g_stop;i++){
    long a=-1, aj=-1; const char *pa=P_CANALL, *pj=P_CANJSON;
    if (dry){ if (getenv("NDG_CANALL")) pa=getenv("NDG_CANALL"); if (getenv("NDG_CANJSON")) pj=getenv("NDG_CANJSON"); }
    char *all=slurp(pa,&a), *j=slurp(pj,&aj); char o[1400]=""; double v;
    if (j){ if (jok(j,"HEATW")&&jnum(j,"HEATW",&v)) snprintf(o+strlen(o),sizeof o-strlen(o),"heater %.0f W; ",v);
            if (jok(j,"SOC")&&jnum(j,"SOC",&v)) snprintf(o+strlen(o),sizeof o-strlen(o),"SoC %.1f; ",v);
            if (jok(j,"AMB")&&jnum(j,"AMB",&v)) snprintf(o+strlen(o),sizeof o-strlen(o),"amb %.0f C; ",v); }
    static const int ids[][2]={{0,0x55E},{0,0x57E},{0,0x57D},{0,0x55D},{0,0x227},{0,0x558},{0,0x2AD},{0,0x2FC},{0,0x25D},
      {0,0x0C7},{0,0x4ED},{0,0x0E8},{1,0x594},{1,0x595},{1,0x598},{1,0x599},{1,0x5D8},{1,0x523},{1,0x5DE}};
    for (size_t k=0;k<sizeof ids/sizeof ids[0];k++){ frame_t f=row(all,a,ids[k][0],ids[k][1]); if (!f.ok) continue;
      snprintf(o+strlen(o),sizeof o-strlen(o),"%d:%03X=",ids[k][0],ids[k][1]);
      for (int b=0;b<f.len;b++) snprintf(o+strlen(o),sizeof o-strlen(o),"%02X",f.d[b]);
      if (ids[k][1]==0x57D && f.len>6) snprintf(o+strlen(o),sizeof o-strlen(o),"(winter %d)",(f.d[6]>>1)&3);
      if (ids[k][1]==0x55E && f.len>4) snprintf(o+strlen(o),sizeof o-strlen(o),"(mode %d ind %d)",f.d[1]&3,(f.d[4]>>4)&3);
      snprintf(o+strlen(o),sizeof o-strlen(o),"@%lds ",f.age/1000); }
    logf_("watch %d/%d: %s",i+1,secs,o[0]?o:"no data");
    free(all); free(j); sleep_ms(1000); }
  return 0; }
/* newest-atime file per group in <dir>: groups v3_ v2_ v1_ v0_ (value digits), t_ (tenths), u_ (unit), f_ (flag) */
static int newest(const char *dir, const char *pfx, char *out, size_t on){
  DIR *d=opendir(dir); if (!d) return -1; struct dirent *e; struct timespec best={0,0}; int found=0;
  while ((e=readdir(d))){ if (strncmp(e->d_name,pfx,strlen(pfx))) continue; char p[512]; snprintf(p,sizeof p,"%s/%s",dir,e->d_name);
    struct stat st; if (stat(p,&st)<0) continue;
    if (!found || st.st_atim.tv_sec>best.tv_sec || (st.st_atim.tv_sec==best.tv_sec && st.st_atim.tv_nsec>best.tv_nsec)){ best=st.st_atim; snprintf(out,on,"%s",e->d_name+strlen(pfx)); found=1; } }
  closedir(d); return found?0:-1; }
static long num(const char *s, int base, int *ok){ char *e; errno=0; long v=strtol(s,&e,base); *ok=(e!=s && !*e && !errno); return v; }

static void on_sig(int s){ (void)s; g_stop=1; }
static int usage(void){ fprintf(stderr,"usage: CANService [--dry-run] [--log F] [--status F] [--rate HZ] send <id> <b0..b7> | cluster <value> <tenths> <unit> <flag> [--hold S] |\n"
  "       countdown <from_s> <unit> <flag> | cluster-clear | stop-all | check | watch <secs> | cluster-params <dir> [--hold S]\n"
  "       Inster: nav|nav-demo <man0-9> <meters> <street0-3> <eta_off_min> <dest_m> <destname0-2> [--hold S] | nav-params|nav-demo-params <dir> | nav-clear\n"
  "               precond <status1|2> <conn0-3> <km> <min> <period_s> <dur_s> [status_resend_s] | precond-params <dir> | precond-stop\n"
                  "               precond-timer <reqfile: conn min km token>\n"
  "               nav-follow [--for S]   (AA turn-by-turn -> cluster; FOLLOW interlock)   |   --dry-run nav-follow-probe <id> <b0..b7>\n"); return 2; }

int main(int argc, char **argv){
  t_start=mono_ms(); int i=1, hold=-1;
  for (; i<argc && !strncmp(argv[i],"--",2); i++){
    if (!strcmp(argv[i],"--dry-run")) dry=1;
    else if (!strcmp(argv[i],"--log") && i+1<argc) logpath=argv[++i];
    else if (!strcmp(argv[i],"--status") && i+1<argc) p_status=argv[++i];
    else if (!strcmp(argv[i],"--rate") && i+1<argc){ rate_hz=atof(argv[++i]); if (rate_hz<2) rate_hz=2; if (rate_hz>5) rate_hz=5; }
    else return usage(); }
  if (i>=argc) return usage();
  if (logpath){ snprintf(g_stick,sizeof g_stick,"%s",logpath); char *sl=strrchr(g_stick,'/'); if (sl) *sl=0; else g_stick[0]=0;   /* <stick>[/NET_x] */
                sl=strrchr(g_stick,'/'); if (sl && !strncmp(sl+1,"NET_",4)) *sl=0; }
  /* trailing --hold S for cluster / cluster-params */
  for (int k=i;k<argc-1;k++) if (!strcmp(argv[k],"--hold")){ hold=atoi(argv[k+1]); argc=k; break; }
  int for_s=0; for (int k=i;k<argc-1;k++) if (!strcmp(argv[k],"--for")){ for_s=atoi(argv[k+1]); if (for_s<1) for_s=1; argc=k; break; }
  g_mode=argv[i]; const char *m=argv[i]; char **a=argv+i+1; int na=argc-i-1;
  struct sigaction sa; memset(&sa,0,sizeof sa); sa.sa_handler=on_sig; sigaction(SIGTERM,&sa,NULL); sigaction(SIGINT,&sa,NULL); sigaction(SIGHUP,&sa,NULL);
  signal(SIGPIPE,SIG_IGN);

  if (!strcmp(m,"check")){
    il_t il; interlock(&il);
    printf("interlock: %s\n  %s\n", il.ok?"PARKED (TX would be allowed)":"REFUSED", il.why);
    printf("SoC %s%.1f %%  ambient %s%.1f C  heater %s%.0f W  (info only)\n", il.soc_ok?"":"?", il.soc, il.amb_ok?"":"?", il.amb, il.heat_ok?"":"?", il.heatw);
    printf("TX allowlist: " ALLOWED_TXT " (Inster IDs need CARFAM 2D + CARCODE AX: %s; 0x0C7 removed)\n", il.inster?"yes":"NO");
    if (logpath) logf_("check: %s | %s", il.ok?"PARKED":"REFUSED", il.why);
    snprintf(g_state,sizeof g_state,"check: %s",il.ok?"PARKED":"NOT PARKED"); write_status(il.why);
    return il.ok?0:4; }
  if (!strcmp(m,"watch")){ if (na<1) return usage(); return watch(atoi(a[0])>600?600:atoi(a[0])); }
  /* nav-follow takes the exclusive TX lock itself, only while it shows guidance (idle = no lock, no TX) */
  if (!strcmp(m,"nav-follow")){ if (na!=0) return usage(); int rc=nav_follow(for_s); if (dfd>=0) close(dfd); return rc; }
  /* precond-timer takes only the PC channel lock itself (runs alongside nav-follow's cluster guidance) */
  if (!strcmp(m,"precond-timer")){ if (na!=1) return usage(); int rc=pt_run(dry&&getenv("NDG_PTREQ")?getenv("NDG_PTREQ"):a[0]);
    snprintf(g_state,sizeof g_state,"idle rc=%d",rc); write_status(il_last); if (dfd>=0) close(dfd); return rc; }
  if (!strcmp(m,"nav-follow-probe")){
    if (!dry || na!=9) return usage();
    int ok; long id=num(a[0],16,&ok); if (!ok || id<0 || id>0x7FF) return usage();
    uint8_t d[8]; for (int k=0;k<8;k++){ long b=num(a[1+k],16,&ok); if (!ok||b<0||b>255) return usage(); d[k]=(uint8_t)b; }
    g_follow=1; return tx((uint16_t)id,d,"nav-follow probe",1); }

  /* everything below may transmit: exclusive lock + rate state + D-Bus */
  if (take_lock()<0){ logf_("BUSY: another CANService holds %s or %s (stop it first)",P_LOCK,P_LOCK_PC); return 6; }
  rate_load();
  int rc=2;
  /* D-Bus is opened lazily by tx(), only once a frame has passed every check */
  if (!strcmp(m,"send")){
    if (na!=9) return usage(); int ok; long id=num(a[0],16,&ok); if (!ok) return usage();
    uint8_t d[8]; for (int k=0;k<8;k++){ long b=num(a[1+k],16,&ok); if (!ok||b<0||b>255) return usage(); d[k]=(uint8_t)b; }
    if (id<0 || id>0x7FF){ logf_("REFUSED id=0x%lX: not an 11-bit ID in the hard-coded allowlist " ALLOWED_TXT,id); rc=3; }
    else rc=tx((uint16_t)id,d,"send (manual)",1);
  } else if (!strcmp(m,"cluster") || !strcmp(m,"cluster-params")){
    unsigned v,t,u,f; int ok=1, o2;
    if (!strcmp(m,"cluster")){
      if (na!=4) return usage();
      v=(unsigned)num(a[0],10,&o2); ok&=o2; t=(unsigned)num(a[1],10,&o2); ok&=o2; u=(unsigned)num(a[2],10,&o2); ok&=o2; f=(unsigned)num(a[3],16,&o2); ok&=o2;
    } else {
      if (na!=1) return usage(); char s[16]; unsigned dg[4];
      const char *g[4]={"v3_","v2_","v1_","v0_"};
      for (int k=0;k<4;k++){ if (newest(a[0],g[k],s,sizeof s)<0){ ok=0; break; } dg[k]=(unsigned)atoi(s); }
      v= ok ? dg[0]*1000+dg[1]*100+dg[2]*10+dg[3] : 0;
      if (ok && newest(a[0],"t_",s,sizeof s)==0) t=(unsigned)atoi(s); else ok=0;
      if (ok && newest(a[0],"u_",s,sizeof s)==0) u=(unsigned)atoi(s); else ok=0;
      if (ok && newest(a[0],"f_",s,sizeof s)==0) f=(unsigned)strtoul(s,NULL,16); else ok=0;
      if (!ok){ logf_("REFUSED cluster-params: parameter files missing in %s (run the prepare tap)",a[0]); return 2; }
      logf_("cluster-params from %s: value %u tenths %u unit %u flag %X",a[0],v,t,u,f);
    }
    if (!ok || v>65535 || t>9 || u>4 || !(f<=4 || f==0xF)){ logf_("REFUSED cluster: bad values (value 0..65535, tenths 0..9, unit 0..4, flag 0..4|F)"); return 8; }
    rc=display(v,t,u,f,hold<0?3:hold,0);
  } else if (!strcmp(m,"countdown")){
    if (na!=3) return usage(); int o1,o2,o3; unsigned v=(unsigned)num(a[0],10,&o1), u=(unsigned)num(a[1],10,&o2), f=(unsigned)num(a[2],16,&o3);
    if (!o1||!o2||!o3||v>HOLD_MAX_S||u>4||!(f<=4||f==0xF)) return usage();
    rc=display(v,0,u,f,(int)v+1,1);
  } else if (!strcmp(m,"cluster-clear")) rc=do_clear();
  else if (!strcmp(m,"stop-all")){ il_t il; interlock(&il);   /* 3D-High (opted in): the translated nav clear + the Ioniq 5 test-display clear */
    if (il.inster) rc = nav_clear(1); else if (il.car3d){ rc = nav_clear(1); int r2 = do_clear(); if (!rc) rc = r2; }
    else { logf_("stop-all: nothing to clear (not an Inster / no opt-in for this car)"); rc = 0; } }   /* never cancels precond: a real nav route may own it */
  else if (!strcmp(m,"nav") || !strcmp(m,"nav-demo")){
    if (na!=6) return usage(); int o[6]; long v[6]; for (int k=0;k<6;k++) v[k]=num(a[k],10,&o[k]);
    for (int k=0;k<6;k++) if (!o[k]) return usage();
    rc=nav_run((int)v[0],(unsigned)v[1],(int)v[2],(int)v[3],(unsigned)v[4],(int)v[5],hold<0?10:hold,!strcmp(m,"nav-demo")); }
  else if (!strcmp(m,"nav-params") || !strcmp(m,"nav-demo-params")){
    if (na!=1) return usage(); char x[16]; int ok=1; long g[12];
    const char *gr[12]={"nm_","nd3_","nd2_","nd1_","nd0_","ns_","ne_","nk2_","nk1_","nk0_","nn_","nh_"};
    for (int k=0;k<12;k++){ if (newest(a[0],gr[k],x,sizeof x)<0){ if (k==11){ g[k]=-1; continue; } ok=0; break; } g[k]=atol(x); }
    if (!ok){ logf_("REFUSED %s: parameter files missing in %s (tap Prepare)",m,a[0]); return 2; }
    static const int ETA[5]={0,5,15,30,60};
    unsigned meters=(unsigned)(g[1]*1000+g[2]*100+g[3]*10+g[4]); int eo=(g[6]>=0&&g[6]<=4)?ETA[g[6]]:0;
    unsigned dm = g[6]>0 ? (unsigned)((g[7]*100+g[8]*10+g[9])*1000) : 0;
    int hs = g[11]>0 ? (int)g[11] : 10;
    logf_("%s from %s: maneuver %ld, %u m, street %ld, dest %u m eta +%d min name %ld, hold %d s",m,a[0],g[0],meters,g[5],dm,eo,g[10],hs);
    rc=nav_run((int)g[0],meters,(int)g[5],eo,dm,(int)g[10],hold<0?hs:hold,!strcmp(m,"nav-demo-params")); }
  else if (!strcmp(m,"nav-clear")) rc=nav_clear(1);
  else if (!strcmp(m,"precond")){
    if (na!=6 && na!=7) return usage(); int o[7]={1,1,1,1,1,1,1}; long v[7]={0};
    for (int k=0;k<na;k++){ v[k]=num(a[k],10,&o[k]); if (!o[k]) return usage(); }
    rc=pc_run((int)v[0],(int)v[1],(unsigned)v[2],(unsigned)v[3],(int)v[4],(int)v[5],na==7?(int)v[6]:0,NULL); }
  else if (!strcmp(m,"precond-params")){
    if (na!=1) return usage(); char x[16]; int ok=1; long g[13];
    const char *gr[13]={"ps_","pc_","pk3_","pk2_","pk1_","pk0_","pt3_","pt2_","pt1_","pt0_","pp_","pd_","pr_"};
    for (int k=0;k<13;k++){ if (newest(a[0],gr[k],x,sizeof x)<0){ ok=0; break; } g[k]=atol(x); }
    if (!ok){ logf_("REFUSED precond-params: parameter files missing in %s (tap Prepare)",a[0]); return 2; }
    unsigned km=(unsigned)(g[2]*1000+g[3]*100+g[4]*10+g[5]), mn=(unsigned)(g[6]*1000+g[7]*100+g[8]*10+g[9]);
    logf_("precond-params from %s: status %ld conn %ld %u km %u min period %ld s duration %ld min status-resend %ld s",a[0],g[0],g[1],km,mn,g[10],g[11],g[12]);
    rc=pc_run((int)g[0],(int)g[1],km,mn,(int)g[10],(int)g[11]*60,(int)g[12],a[0]); }
  else if (!strcmp(m,"precond-stop")) rc=pc_cancel(1);
  else if (!strcmp(m,"cond-start") || !strcmp(m,"cond-stop")){
    logf_("REFUSED %s: 0x0C7 battery-conditioning TX was removed (not an approved ID; preconditioning is dry-run only)",m); rc=3; }
  else return usage();
  snprintf(g_state,sizeof g_state,"idle rc=%d",rc); write_status(il_last);
  if (dfd>=0) close(dfd);
  return rc;
}
