# AA → cluster turn-by-turn (Android Auto guidance on the factory instrument cluster)

**Status: 🧪 driven on-car once (city). It worked: arrows, distances, bar and street text were shown. The drive
showed flicker to the compass, jittery distances and a blank destination page. Causes found and fixed host-side (see "Drive 1"
below). The fixes are NOT yet deployed or driven.** Approved by the maintainer (late), see the scope below.

## What
While Android Auto (wired or wireless) is guiding, the cluster's navigation page shows what the phone says: turn arrow,
distance to the turn, approach bar, street name, destination distance + ETA, destination name. AA's own map still renders on
the head unit; the cluster only mirrors it. Reference: MurzzZ (`extras/gen5w_l-s5w_l/docs/PLAN.en.md` §5, §7, §8,
Appendix B/C; same 7 binary fingerprints as our 260128).

## Approval scope (AGENTS.md CAN rule, "AA → cluster turn-by-turn WHILE DRIVING")
- ONLY the four nav-display frames: `0x115` arrow/distance, `0x123` bar, `0x1E7` destination, ISO-TP `0x49B` text (via
  `SetCANTPMicomRecv`). Enforced in `bin/CANService` twice: the hard allowlist (unchanged) + a nav-follow guard that
  refuses every other allowlisted ID (0x4E8/0x4CC/0x558 → rc 3), tested.
- Since 2026-12-13 (owner-approved) the follower also mirrors AppNavi's **route-state** frame: `0x227` status 1 /
  connector 0 → on a 3D-High car `0x0C7 ff 00 00 20 00 00 00 00` at route start, status 0 (`ff 00 00 00 …`) at the end.
  That is the 5th frame, the one the factory nav sends at route start (see "Route state" below). `AA_TBT_ROUTE_STATE=0` turns it off.
- ONLY while AA navigation is active AND the stick setting `AA_CLUSTER_TBT=1` (and the car is the Inster: `CARFAM 2D`).
- Values ONLY from the phone's guidance (no presets, nothing invented: unknown distance / unsupported maneuver / missing ETA
  → that field is not shown).
- ≤ 2 Hz per ID (≥ 500 ms apart, enforced in the rate limiter, a signal cannot shorten it); clear on stop/disconnect/stale/SIGTERM.
- Every frame logged to `NET_<ts>/CANTX_*.log` with the interlock that allowed it.
- Hand tests (CAN TX page, taps 50–54) and preconditioning `0x227/0x558` stay **parked-only** (unchanged; re-tested).

## Design
```
phone ──AA──► AppProjection (factory) ── libreceiver-lib NavigationStatusEndpoint ──┐
                                   bin/aa_nav.so (injected, RAM)                   │ routeMessage hook: our bounded parser
                                                                                    ▼
                         /tmp/.ndg_aa_nav.json  (1 Hz heartbeat + every message; seq==end; M = CLOCK_MONOTONIC ms)
                                                                                    ▼
                bin/CANService nav-follow  (FOLLOW interlock, nav IDs only, ≤ 2 Hz)  ──D-Bus──► micommanager ──► MICOM ──► cluster
```
1. **Receiver** `tooling/modules/aa-cluster-tbt/aa_nav_shim.c` → `bin/aa_nav.so`, loaded into the running AppProjection by
   `ndg_inject` (same injector + validation discipline as `ev_aa_model.so`; a **sibling**, not an extension: separate failure
   domain and arm/disarm, no shared slots).
   - The factory head-unit library already builds a NavigationStatus endpoint in `CAndroidAutoMain::initOptionalServices`
     (`0x4b1b0`) — but only if `main+0x80831` is set, which only `setInstanceINavigationStatusServiceCB` does and AppProjection
     never calls. We hook the **GOT slot `0x29eb38`** (sole caller `CAndroidAutoMain::init` @`0x509f3` via PLT `0x21180`) and,
     for that one call, set the flag → call the original → put the flag back. The **factory** code then creates, registers and
     advertises the endpoint (`NavigationStatusService { minimum_interval_ms 1000, type ENUM }`). Refuses if the flag is
     already set, if `main+0x80128` holds an endpoint we did not make, or if the object's vptr is not `CAndroidAutoMain`.
   - Endpoint vtable `_ZTV24NavigationStatusEndpoint` (`0x40aa70`) slots: `[5] routeMessage` (our parser; the factory
     handlers are never called for 0x8003–0x8007 because they post into an AppProjection callback that was never registered —
     possible NULL), `[4] onChannelOpened` / `[2] onChannelClosed` (session state), `[0]/[1]` D1/D0 (forget before free).
     The routeMessage hook is **sticky**: `disarm` keeps swallowing nav messages while an endpoint our flag created is alive.
   - Optionally (`AA_NAV_START=1`, default) sends the factory's own `NavigationStatusEndpoint::start()` = `0x8001`
     (instrument-cluster start) once per session, 1 s after the channel opened, from the worker thread.
   - Parser `aa_nav_parse.h`: bounded protobuf reader (lengths/varints/nesting validated, unknown fields skipped, groups
     rejected, malformed = message dropped and state untouched), handles the old 0x8003/0x8004/0x8005 (field numbers read from
     libreceiver-lib's own `k*FieldNumber` constants) and the rich 0x8006/0x8007 (MurzzZ Appendix C). time −1 keeps the
     distance; a new maneuver invalidates the old distance; status ≠ ACTIVE clears everything. Strings → clean UTF-8.
   - No CAN, MICOM, D-Bus, socket, exec or fork inside AppProjection (audited by `build_aa_nav.sh`).
2. **Sender** `bin/CANService nav-follow` (`modules/can-tx/ndg_cantx.c`, the only transmitter). Every 0.5 s: FOLLOW interlock
   (`AA_CLUSTER_TBT=1` in `/tmp/.ndg_settings.conf` + record complete, ≤ 3 s old, `active=1` + `CARFAM 2D`). If OK, like the
   factory AppNavi: every frame is sent **only when it changes**. There is no keep-alive; `AA_TBT_REFRESH_S=N` re-sends every N s,
   as a test aid. That covers arrow + bar, `0x1E7` (only with a destination distance AND a phone ETA: the phone's local `HH:MM`,
   else now + `time_to_arrival`), and street (F0) / destination name (F4 00), UTF-8 → UTF-16LE, ≤ 80 B. Distance shown = **what
   Maps displays** (0x8005 `display_distance_e3` + unit). Without it, own rounding: metres up to 900 m, km with one decimal above.
   Near/far: near below 400 m, back to far only at ≥ 450 m. Bar = ceil(m×100/400) from the real metres, 0 far.
   Smoothing per step: decreases and jumps (> 50 m and > 20 %) are shown at once; a small increase (GPS jitter) only after 3 s.
   A step without a cluster arrow, or without a distance yet (depart / re-route blips), keeps the last arrow ≤ 2.5 s, then
   the arrow is cleared. If not OK and something is shown: `0x115 08 00 00 00 00 00 00 F0` ×2 + bar 0 (the approved nav-clear, exempt), then
   idle with no TX and no lock. SIGTERM (STOP / unplug watchdogs) → the same clear. Holds the exclusive TX lock only while
   showing (a CAN TX page test meanwhile gets BUSY).
3. **Glue**: `modules/aa-cluster-tbt/aa-cluster-tbt/arm.sh` (inject + start follower; `NDG_REVERT=1` = stop + disarm),
   `modules/can-tx/aa-cluster-tbt/follow.sh start|stop|status` (the follower process), hub toggle (key `AA_CLUSTER_TBT`,
   tap 62 → 86), `payload.sh` (86 at plug when the setting is 1), `76` (restart the follower after `PHONE_TCP_CONNECTED`),
   `81` / `57` (stop it), `99` (disarm the receiver).

## AA maneuver → cluster arrow (0x115)
AA types are normalised to the rich `NavigationType` numbering (androidx `Maneuver.TYPE_*`); old `NextTurnEvent` (event, side)
pairs are converted first (`nav_old_to_rich`). `aa_to_man()` in `ndg_cantx.c` is the only map to the MurzzZ table.

| AA rich type | old NextTurnEvent | cluster | near (<400 m) | far (≥400 m) | dir |
|---|---|---|---|---|---|
| 36 STRAIGHT | 14 STRAIGHT | straight | 0D | 41 | 00 |
| 5 TURN_SLIGHT_LEFT, 13 ON_RAMP_SLIGHT_LEFT* | 3 SLIGHT_TURN + L | slight left | 0D | 47 | 2A |
| 7 TURN_NORMAL_LEFT, 15 ON_RAMP_NORMAL_LEFT* | 4 TURN + L, 7 ON_RAMP + L* | left | 0D | 46 | 24 |
| 9 TURN_SHARP_LEFT, 17 ON_RAMP_SHARP_LEFT* | 5 SHARP_TURN + L | sharp left | 0D | 45 | 1E |
| 11 U_TURN_LEFT | 6 U_TURN + L | left U-turn | 1F | 48 | 24 |
| 3 KEEP_LEFT, 25 FORK_LEFT, 21/23 OFF_RAMP_SLIGHT/NORMAL_LEFT* | 9 FORK + L, 8 OFF_RAMP + L* | left fork | 19 | AE | 24 |
| 6 TURN_SLIGHT_RIGHT, 14 ON_RAMP_SLIGHT_RIGHT* | 3 SLIGHT_TURN + R | slight right | 0D | 42 | 06 |
| 8 TURN_NORMAL_RIGHT, 16 ON_RAMP_NORMAL_RIGHT* | 4 TURN + R, 7 ON_RAMP + R* | right | 0D | 43 | 0C |
| 10 TURN_SHARP_RIGHT, 18 ON_RAMP_SHARP_RIGHT* | 5 SHARP_TURN + R | sharp right | 0D | 44 | 12 |
| 4 KEEP_RIGHT, 26 FORK_RIGHT, 22/24 OFF_RAMP_SLIGHT/NORMAL_RIGHT* | 9 FORK + R, 8 OFF_RAMP + R* | right fork | 19 | AD | 0C |
| 32/33 roundabout clockwise (old ev 13 + side LEFT = left-hand traffic, IE/UK), 34/35 anti-clockwise (side RIGHT), 30/31 enter/exit with a side — **only with the phone's exit angle** (0x8004 field 6) | 13 ROUNDABOUT_ENTER_AND_EXIT | roundabout icon, exit k = clock position (0 straight on, 1 slight R, 3 R, 4 sharp R, 6 back, 8 sharp L, 9 L, 11 slight L) | 0xC0+k (CW) / 0x60+k (ACW), same near and far | ← | 00/06/0C/12/18/1E/24/2A |
| everything else: 0 unknown, 1 depart, 2 name change, **12 U-turn right** (MurzzZ rejects it), 19/20 ramp U-turns, 27–29 merges, roundabouts without an angle (or `AA_TBT_ROUNDABOUT=0`), 37/38 ferries, 39–42 destination; old events with side UNSPECIFIED | | last arrow kept ≤ 2.5 s, then **arrow cleared** (`08 00 00 00 00 00 00 F0` + bar 0). Never a substitute arrow | | | |

**Roundabout icons:** these come from the factory AppNavi 260127 `FrameCluster::ConvertRGIcoidToClusterID` (file 0x36deaf0).
Its RG roundabout ids 0x0F..0x16 map to `0x60+k` (right-hand traffic) or `0xC0+k` (left-hand). The same function returns exactly
MurzzZ's on-car-verified far codes for ordinary turns (41/46/43/47/42/45/44/48), so the icon space is the 0x115 type space.
Exit k from the angle: k = 6 ± angle/30, quantised to the 8 slots AppNavi uses. On the drive, 1st exit was 90° and 2nd exit 180°.
**Not yet seen on our cluster.** If an icon is wrong or blank, set `AA_TBT_ROUNDABOUT=0`; it restores the old behaviour.

`*` = our extension beyond MurzzZ's tested list (same arrow class: on-ramps as turns, off-ramps/keep as "forks or exits",
MurzzZ §7). Bytes 4–5 whole distance, byte 6 = unit<<4 (0 m / 1 km), byte 7 = tenth.
Examples (all in the tests): right 350 m `0D 00 00 0C 01 5E 00 00` + bar `…FF FF 00 58`; left 1.5 km `46 00 00 24 00 01 10 05`;
900 m `43 … 03 84 00 00`; 901 m `43 … 00 00 10 09`; destination 8.3 km ETA hh:mm `0x1E7 13 12 2E 00 00 08 09 00`.

## Drive 1: what went wrong, and why (evidence: `<private recordings>`)
Data: `RESULT_86-…195434/aa_nav.log` (814 phone messages; raw bytes for the first 200), `NET_boot3_up5s/CANTX_<time>.log`
(1134 × 0x115). The cluster frames are NOT on can0/can1 (cluster bus). `hu_can_tx.log` captured nothing, as in every session.
So the factory reference below comes from AppNavi RE, not a capture.
- **The phone sent only the old AAP 1.5 messages:** 0x8003 ×6, 0x8004 ×814, 0x8005 ×814, and no 0x8006/0x8007.
- **Flicker to the compass:** the arrow was CLEARED (type 08 = compass) on 233 ticks while guidance was ACTIVE. 182 were
  roundabouts (hh:mm:ss–hh:mm:ss, hh:mm:ss–hh:mm:ss, hh:mm:ss). 41 were merge/roundabout-exit (hh:mm:ss–hh:mm:ss, hh:mm:ss).
  The rest were the 0x8003 re-route "depart" blips in the car park (hh:mm:ss/36/43/54, ~1 s each), each one an arrow → compass
  → arrow flash. Keep-alive gaps were NOT a cause: the largest gap between 0x115 frames was 1.5 s; the record was never stale.
- **Jittery distances:** we showed the phone's raw `distance_meters`, which changes every second (82, 81, …, back up at
  standstill: 2 → 56 → 57 → 0 in the car park). Maps shows its own rounded `display_distance` (field 3/4 of the same 0x8005).
  At the hh:mm stop we showed 82 m while Maps showed 80 m, the "80 m towards R100" on the head unit. Our 1 s keep-alive
  also re-sent identical frames, which the factory never does. Junction re-renders are a plausible but unproven cause.
- **Destination page blank:** 0x1E7 was never sent (0 in the log), because the old messages carry no destination
  distance or ETA. It needs the rich 0x8006/0x8007 (AAP 1.6). `AA_TBT_VER16` was not set (wireless session; `ndg_aa_native`
  `ver16`, unverified). The "0 m" in the photo is probably the cluster's empty destination field: our 0x115 at that moment
  was `0D 00 00 0C 00 52 00 00` = right, 82 m. **Unconfirmed.**
- **Factory reference (AppNavi 260127, Ghidra on the navi tar):**
  - `FrameCluster::ClusterUpdate` runs every ≥ 500 ms.
  - `sendClusterTurnData_Linux` builds 0x115 for 2D: [type, side-street u16, direction, dist BE u16, unit<<4|combined-street,
    bar-level<<4|tenth]. It sends via `SendILNaviCluster` → `SetCANMicomRecv` **only if the 8 bytes differ from the last frame**.
  - `sendClusterSubInfoData_Linux` builds 0x1E7 the same way, on change only: [unit<<4|tenth, HH, MM, next-turn direction,
    dist BE, time-type | clock-fmt<<2 | point-type<<4, 0]. MurzzZ's byte 6 `09` = ETA clock, 24 h, destination.
    Time-type 2 = remaining time. Byte 3 is the turn direction in AppNavi; we keep MurzzZ's tested `00`.
  - Text 0x49B is queued on change. Distances use the HU's display string (`ConvertGuidance::convertDistanceToString`);
    units are m 0 / km 1 / mi 2 / ft 3 / yd 4.
  - So MICOM holds the last frame, and repeats are unnecessary.

## AAP 1.6: rich navigation (destination page, lanes, waypoints), added night, NOT yet deployed
- **Version:** with the stick setting `AA_NAV_AAP16=1` (default), `aa_nav.so` sets the factory version request to 1.6 when it
  arms. This is the same one byte the wireless helper's `ver16` changes: libreceiver-lib `Controller::sendVersionRequest` 0xf2e73
  `c6 40 05 05` → `…06`, under an exact-bytes guard. Disarm or `aap16 off` restores 1.5. Because it is armed at plug, before the
  phone connects, it applies to **wired and wireless** sessions. MurzzZ ran 1.6 on these exact binaries.
- **What the phone answered** is logged by a log-only hook on the GOT slot of `Controller::handleVersionResponse` (0x419958):
  `AA VERSION: head unit asked for 1.6, the phone answered 1.x`. The record has `"aap":"1.x"`.
- **Parsed from 0x8006/0x8007 into the record:**
  - the maneuver, plus the roundabout exit number and angle (maneuver fields 2/3), which drive the same roundabout icons as above
  - the road, and the cue text when there is no road name
  - lanes for the first step: `lanes` = `shape[+shape]|…`, with `*` marking the highlighted lane
  - every destination address in order (`dests`, `ndest`); the last one is the final destination
  - per destination: metres / ETA / seconds (`wps`), plus `next_m` = metres to the first stop
  - the step distance as the phone displays it (display string + unit)
- **Sent from that data:** CANService sends `0x1E7` (final destination distance + the phone's ETA clock, byte 6 `09`) and the
  destination name (TP `F4 00`), **on change only**, like AppNavi. ETA mode is the clock (AppNavi time-type 1). AppNavi's
  remaining-time mode (type 2, byte 6 `0A`) has never been tried on our cluster.
- **Discovery dump:** every 0x8006/0x8007 message, and any other 0x8008–0x80FF message on the nav channel, is logged as a decoded
  field tree, unknown fields included, e.g. `DUMP #n 0x8006 len=..: 1{1{1:32 2:2 3:180} 2{1:'M00'} 3{1{1:1 2:1}}} 2{1:'Home'}`.
  Repeats of the same body are skipped, and the dump stops at `AA_NAV_DUMP` lines (4000). The log rotates once at 3 MiB to
  `aa_nav.log.1`; 86 copies both to the stick.
- **Can we tell the destination is a charger? Yes, on AA 1.6+** (corrected; see `AA-CHARGER-SIGNALS.md`).
  In 0x8006 each destination carries **field 2 = a charging-station sub-message**: departure energy (Wh), the charger's rated
  power (W), and the planned charge time (s, −1 = none). Maps fills it for a charger destination and for every charging stop it
  plans. The parser records it per destination (`dchg` = `kW/Wh/s|…`, `next_charger`). The Maps → preconditioning relay arms on
  the **first stop with that field** (connector from kW: < 50 never armed, 50–149 → 2, ≥ 150 → 3). The only other source is a
  destination **you marked** with the AA page button "This destination is a charger" (tap 87; whole-name match). **No keyword,
  whitelist or site-list matching** (removed at the maintainer's request). The earlier statement here
  ("only an address string") was wrong.
- **Lanes on the cluster: not possible within the approved IDs.** On the Inster (2D), AppNavi sends lane guidance as ISO-TP
  **0x4E1 and 0x4CF** (81-byte payloads; `NaviDrivingAssistManager::sendClusterLaneInfoData_Linux` 0x223ec40; 3DH uses
  0x680/0x681). We only record lanes. Sending them would need the maintainer to approve these two TP IDs. The lane icons in the drive-1
  photo were not sent by us.

## Round 3 (night drive, `<recording>`): why the cluster showed nothing, and the fixes (NOT yet deployed)
Evidence: `NET_<time>/hu_can_tx.log` now records every SetCANMicomRecv call, including AppNavi's and ours.
`CANTX_<time>.log` and `RESULT_86-…235050/{log.txt,aa_nav_record.json}` complete it. The receiver's `aa_nav.log` on
the stick is **0 bytes** (see below).
- **Nothing on the cluster while AA guided:** the phone's step stayed **`depart` with no distance** the whole time. That is
  "head towards Parkway Park Green"; proto3 omits a 0 m distance. The car was barely moving: 79.5 → 78.6 km to go. With no
  arrow, we sent the **compass clear** `08 … F0` (hh:mm:ss). After that, only 0x1E7 went out, once a minute as the ETA minute
  changed, plus the destination name. The cluster only draws the nav page when 0x115 carries a route state.
- **What AppNavi does on this car** (car's own nav to 4 chargers, hh:mm–hh:mm, hu_can_tx):
  - route start: `0x115 09 FF FF 00 FF FF FF FF` → `0x1E7 FF FF FF 00 FF FF FF 00` → `0x1E8 00 00 FF FF FF FF 00 00` →
    `0x115 08 00 00 21 00 00 00 F0` → `0x1E7 FF FF FF 21 …` → `0x1E8 FF…` → `0x227` → **`0x115 02 00 00 0F 00 00 00 F0`**
    (route active, no turn; byte 3 = AppNavi's bearing) → **`0x1E7 12 00 0F 0F 00 0E 0A 00`** (14.2 km, **0:15 to go**:
    byte 6 `0A` = remaining-time mode) → TP `F4 00` + "Circle K".
  - cancel: `0x115 09 FF…`, `0x1E7 FF FF FF 00 FF FF FF 00`, **TP `F4 00 00 00` (empty name)**, `0x1E8`, `0x115 08 … F0`.
  - Everything is sent once, on change. No 0x123 while parked. **0x1E8 is outside the approved set.** Our arrows showed on drive 1
    without it, so it is not needed to show guidance. It is reported, not used.
- **Why the CAN TX page showed nothing:** during AA guidance every hand test was **BUSY**, because the follower holds the sender
  (hh:mm:ss–hh:mm:ss, rc 6). After AA stopped (hh:mm:ss clear), the hand test at hh:mm:ss ran. The cluster briefly showed
  "Co. Middle": **our destination name, cached** in the cluster since hh:mm:ss, because we never cleared it. The test's own
  name followed 0.6 s later.
- **Fixes in CANService:**
  - A step without an arrow now sends AppNavi's route frame `0x115 02 00 00 00 00 00 00 F0`. We use direction 00: we have no
    bearing, and we invent none. `AA_TBT_NOTURN=0` restores the clear.
  - 0x1E7 uses the remaining-time mode `0A` (H:MM to go from the phone's seconds), as AppNavi does here. `AA_TBT_ETA=1` gives
    the ETA clock `09`.
  - Every stop (follower and hand tests) now also sends **0x1E7 invalid + the empty destination name**, as AppNavi does, so no
    stale destination comes back.
  - The follower writes a heartbeat + one-line summary (`fstate`/`follow`) for the hub.
  - Precond relay: the phone's charging-station field, or a destination you marked with the button (no keywords/lists);
    connector 1 never sent; vendor cancel order.
- **The empty `aa_nav.log`:** the receiver negotiated fine (`AAP16 … now 1.6`; the phone answered **1.7**, record `"aap":"1.7"`;
  767 × 0x8006/0x8007 parsed). The log was lost by the old **3 MiB rotation**: `rename()` in sticky `/tmp`, and on failure it
  **truncated the file in place**. A file the receiver re-created would also carry AppProjection's SMACK label, which the
  stick copy may not read. Fixed:
  - The receiver alternates between two files that 86 pre-creates (`aa_nav.log` / `.1`, 0666, SMACK `*`) at 4 MiB, and never
    truncates in place.
  - 86 copies through a temp file and never replaces the stick copy with an empty one.
  - Every nav message type is dumped: 0x8004/0x8005 too; 0x8005/0x8007 at most every 15 s.
  - Malformed messages are logged raw (`BAD #n`, 50 max; the record showed bad=17).
  - A `MINUTE:` line per minute: messages per type, version, bad count.
- **0x123 is vendor HU_CLU_PE_07** (`CLUSTER-MESSAGES.md`). Bytes 0–2 are `Remained_Distance` to the **lane-guidance point**.
  MurzzZ's template `00 00 00 00 FF FF 00 LL` told the cluster "lane point valid, 0 m", which is the stray **"0 m" box** in the
  drive-1 photo.
  - While showing: `FF FF FF 00 FF FF 00 LL` (no lane point, bar in byte 7; byte 3 kept at our tested 00).
  - Every stop/clear: AppNavi's idle frame `FF FF FF C0 FF FF FF 00` (InitSendData 0x36dc980).
  - Payload rule, tests and audit updated: the old template is now refused.
  - **Parked hand test still open:** byte 3 `00` vs `C0` on our cluster.
- **0x1E8 not implemented** (decision: junction-diagram frame, not needed, AA can't fill it).
- **Ioniq 5 test IDs blocked on the Inster:** 0x4E8/0x4CC are refused (rc 3) when ndg_canrx reports CARFAM 2D, because TP 0x4E8
  is the Inster's live radio-text ID. The CAN TX page greys out "Other cars" on the Inster.
- **0x8007 pairing fixed:** entry i belongs to 0x8006 destination i. On a route with a stop, Maps sends only the next one. The
  cluster destination page then shows **the next stop with its own name** (`dest_kind` "next stop"), never the next stop's
  distance under the final destination's name. With every entry present it shows the final destination.

## Route state: `0x0C7` (3D-High) = `0x227` status 1 (2D)

The 3D-High cluster appears to need a "a route is active" frame before it draws the arrow frames at all. Evidence from
two of the car's own captures on the IONIQ 6 (`nu_can_tx.log`, AppNavi = the sender):

| frame | built-in nav **routing** (2026-12-12 065102) | AA driving, **no** built-in route (2026-12-13 061519) |
|---|---|---|
| `0x0C7` | `ff 00 00 20 00 00 00 00` once, at route start (149.7 s; first `0x4CC` type 02 at 149.2) | `ff 00 00 00 00 00 00 00` (x2) |
| `0x4DF` | `00 00 08 00 00 00 00 00` once, 14 s in | never |
| `0x63E` / `0x642` | present | `0x641` instead |

`0x0C7` is `0x227` translated by `to3g()` (`d3 = status<<5`); the round-3 route-start sequence above lists `0x227` in the
same place. Without it the follower's `0x4CC/0x640/0x4E8` frames reach the MICOM (every call answers `method_return`) and
nothing is drawn — the 17:15 drive shipped 1115 such frames and the cluster stayed blank.

Implementation (`ndg_cantx.c`, nav-follow): the route state is sent **first**, before the first arrow of a guidance
(`rs_frame()` + `g_rs`, which makes the `0x227` call use the NAV interlock instead of the precond relay's), re-asserted
every 30 s (`RS_REASSERT_MS`, in case the cluster missed it), and cancelled together with the other clears. Skipped while
the precond relay holds its own `0x227` status 2, and off with `AA_TBT_ROUTE_STATE=0`. Dry-run verified: `ay=[00 C7 08 FF
00 00 20 00 00 00 00]` at t+2 ms, arrow at t+43 ms, `ay=[00 C7 08 FF 00 00 00 00 00 00 00]` on the clear; with the setting
off there is no `0x0C7` at all. **Not yet driven** — if the arrow still does not appear, the next candidates are `0x4DF` and
the `0x4A3` value changes.

## Lane guidance on the cluster (approved): icon numbering found, mapping NOT confirmed, so nothing is sent yet
AppNavi RE (AppNavi 260127, Ghidra; decompiles in `tmp/ghidra_navcluster/out/`):
- The lane JSON that becomes TP **0x4E1** is built by **`FrameRG::updateClusterLaneInfoUpdate(DBusGuidanceLaneInfoTypeSE&)`**
  (file 0x367c450). Per lane, `individualDirection[i].icon[k]` = the direction item's byte +9. That byte is named **`img`** in
  `DBusGuidanceLaneDirectionTypeSE::GetData` (0x362e380), alongside `dir` (+8) and `vald` (+0xc).
- `possibility[k]` comes from `vald`: 0 → 0, 1 → 1 (possible), **3 → 2 (recommended)**, 2 → 3.
- So the **cluster icon code = AppNavi's lane image number** (the `Navi/map/lane/arrow_{a,b,c}/lane_arrow_{a,b,c}_<N>`
  resources). These come from `ConvertGuidance::getLaneItemImageID` (0x376d6c0).
  - Single-arrow lanes: `arImageNumber1[angleCode]` = **1 2 3 4 5 6 7 8 34** for angle codes 0..8.
  - Combined arrows: 9×9 tables, `arImageNumber2/3/31[Left|Right]`, image numbers 9–57.
  - Angle code from the engine's lane direction: `convertLaneDirectionToAngleCode` 0x376d900 (dir 0 → 0, 1/2 → 1, 3 → 3,
    4/5 → 5, 6 → 7|8, 7/8 → 6, 9 → 4, 10/11 → 2).
- **What is missing:** which arrow each image number shows. The order suggests clockwise from straight (1 straight, 2 slight
  right, 3 right, 4 sharp right, 5 U-turn, 6 sharp left, 7 left, 8 slight left, 34 the other U-turn). That is an
  inference: the PNGs are packed in `oem_std5_*.npkg` (not decoded), and the engine's direction enum has no names in the binary.
  The AGENTS.md rule says icon codes must come from AppNavi's numbering, not guesses. So **AA → 0x4E1 sending is not
  implemented**. 0x123 bytes 0–2 stay `FF FF FF` (no lane point).
- **Capture request for the maintainer (minimal):** full build, stick in (hu_can_tx records SetCANTPMicomRecv). Use the **car's own
  navigation**, with a short route through one or two multi-lane junctions that show the lane strip (e.g. the R100 / M00
  approaches). At each lane strip, take a photo of the cluster. AppNavi's TP 0x4E1/0x4CF payloads in `hu_can_tx.log`, paired
  with the photos, give the image-number → arrow table. Then the AA shape → image number map and the sender are a small step.

## Next drive: what to look for
- `aa_nav.log`: `AAP16: AA version request now 1.6` at arm, then `AA VERSION: … the phone answered 1.6`, then `NAV 0x8006/0x8007`
  lines and `DUMP` lines. If the phone answers 1.5, or AA fails to start, set `AA_NAV_AAP16=0` and report it.
- Cluster page 2 shows destination km + ETA. CANTX: `nav-follow destination … m ETA HH:MM` plus the `F4 00` name.
- Roundabouts show a roundabout icon pointing to the right exit (IE: 1st exit = icon C9, exit on the left). If the icon is
  wrong or blank, set `AA_TBT_ROUNDABOUT=0` and report the CANTX lines (`roundabout (clockwise) N deg -> …`).
- No compass flash at re-routes or car-park "depart" steps. Merges/destination still clear after 2.5 s (by design).
- Distances match the head unit ("80 m", "1.3 km"). CANTX says `shows … (as Maps shows it …)`.
- If the arrow **disappears on a long static stretch** (e.g. a red light with nothing changing), MICOM is not holding our
  frame. Set `AA_TBT_REFRESH_S=2` and report it.
- Destination page: CANTX logs once `destination page: no destination distance + ETA from the phone …` while the phone
  sends old messages. To test it, set `AA_TBT_VER16=1` (aa-launch, wireless). With rich messages, `nav-follow destination … m
  ETA HH:MM` lines should appear.
- `aa_nav.log` now prints `angle= exit= disp=` per message. Raise `AA_NAV_RAWLOG` (it was 200, which only covered the first ~2 min).

## How to enable
1. Stick: deploy the files below (the maintainer wires `deploy-to-stick.sh`).
2. Hub › Android Auto › **Turn-by-turn on the cluster** → ON (writes `AA_CLUSTER_TBT=1` to the stick via 62, then 86 runs).
   From then on every plug starts it (payload.sh), **before** the phone connects.
3. Connect AA (wired, or wireless via 77), start guidance in Google Maps, select the **navigation page on the cluster**, and
   have no factory-navigation route active (one output owner, MurzzZ §4).
4. OFF: the toggle (immediate clear; the follower re-reads the setting every 0.5 s), tap 81, tap 57 STOP ALL, or unplug.

## Files (to add to the stick)
- `bin/aa_nav.so` (new) and `bin/CANService` (rebuilt; `_cantx.sh` `EXP_CANSERVICE` updated by `build_cantx.sh`)
- `payloads/aa-cluster-tbt/arm.sh` (new, from `modules/aa-cluster-tbt/`)
- `payloads/aa-cluster-tbt/follow.sh` (new, from `modules/can-tx/`; add to `CANTX_FILES`)
- changed: `payload.sh`, `payloads/_cantx.sh`, `payloads/57-…`, `payloads/62-…`, `payloads/76-…`, `payloads/81-…`, `payloads/99-…`,
  `homescreen-pages/NdgAA.qml`, `ndg-settings.default.conf`
- source/tests (repo only): `modules/aa-cluster-tbt/{aa_nav_shim.c,aa_nav_parse.h,build_aa_nav.sh,test_aa_nav.sh,test/}`

## Build / test (host)
`modules/aa-cluster-tbt/build_aa_nav.sh` (jessie; audit: ≤ GLIBC_2.25, exports only `aa_nav_state`, no socket/exec imports,
no CAN/MICOM strings) · `test_aa_nav.sh` (22 parser fixtures; 30 in-process checks with the real 260128 `libreceiver-lib` +
`liblinux-head-unit` under the car's `ld-linux` — the factory `initOptionalServices` really creates the endpoint through our
flag, a second session really replaces it, foreign endpoint / wrong vptr refused, disarm sticky then complete; 6 end-to-end
checks fixture → parser → record → `CANService nav-follow --dry-run` bytes) · `modules/can-tx/build_cantx.sh` (audit +
nav-follow refusals), `test_cantx.sh` (131 checks. §7c = the drive-1 fixes: roundabout icons incl. the on-car bytes, Maps display distance, no repeats,
refresh setting, 2.5 s grace, smoothing, hysteresis, a real-speed replay of the drive's car-park flip-flops = no compass flash;
section 7, nav-follow: incl. while MOVING on the real capture, refusals
without the setting / stale / torn / inactive / not 2D, clear on stale / inactive / SIGTERM, toggle off→on→off, ≤ 2 Hz,
encoder edge cases), `test_dbus_mock.sh` (follower through tap 58 on a mock micommanager: byte-exact frames, BUSY vs hand tests,
clear on guidance end, 57/58 stop, USB log lines).

## Unverified on-car (honest)
- **That `LinuxNavigationStatusEndpoint::init` → `GalReceiver::registerService` succeeds on the car.** If it returns false,
  the factory `initOptionalServices` returns false and **that AA connection may fail to start** (our host test has no
  GalReceiver). MurzzZ ran this exact path on the same build. First check on-car: AA still connects after 86.
- That `CAndroidAutoMain::init` runs per connection (so a plug-time injection is in time). If AA was already initialised before
  the inject, the first session has no nav service → replug/toggle once (86 says so).
- Google Maps on AAP 1.5 sends 0x8004/0x8005 (confirmed on drive 1). **Destination distance/ETA/name only come in the rich
  0x8006/0x8007** → AAP 1.6 (`AA_NAV_AAP16=1`, now in the receiver itself, wired + wireless; see the AAP 1.6 section). Not yet
  driven: whether Maps then sends 0x8006/0x8007, and whether it stops sending 0x8004/0x8005 (the parser handles both).
- Cluster rendering of each field (MurzzZ: street visible in near mode only; destination on a different cluster page), that
  `CANService` (not `AppEngineerMode`) is accepted for `SetCANTPMicomRecv`, ETA timezone when the phone gives only seconds.
- SMACK: AppProjection must be able to write the pre-created `/tmp/.ndg_aa_nav.json` (`chsmack '*'`, the EV shim log pattern
  that worked on-car). If not, no record → follower stays idle (safe).

## On-car test plan
**A. Parked, no phone (hand tests — prove the frames on THIS cluster first, CAN TX page):** P, EPB on, READY, cluster on the
navigation page, no factory route. Tap 59, then 50 with: right 300 m (near) → arrow+300 m+bar; left 1500 m (far) → 1.5 km, no
bar; street preset → near-mode street; destination + ETA preset → check the destination page; 51 approach demo (bar fills);
52 clear. Compare `CANTX_*.log` with `hu_can_tx.log` (factory AppNavi) for one real factory route if possible.
**B. Parked, phone:** toggle ON (or tap 86 by hand), check `RESULT_86-*/log.txt`: `RECEIVER ARMED`, `FOLLOWER RUNNING`, `READY`.
Connect AA (wired first: simplest). Confirm **AA still starts normally** (the registerService risk). `aa_nav.log`:
`NAV ENDPOINT CREATED` → `NAV CHANNEL OPENED` → `sent NavigationStatusStart`. Start Maps guidance to a nearby address:
`NAV 0x8003 … active=1`, `NAV 0x8004/0x8005` (or 0x8006/0x8007) and `RAW #n` hex lines (keep them: they become fixtures).
Cluster nav page: arrow + distance (+ bar when < 400 m). `CANTX_*.log`: `nav-follow: GO`, `SENT id=0x115 … | follow: …`.
Cancel guidance in Maps → cluster clears within ~1 s (`STOP -> CLEAR: … guidance inactive`). Toggle OFF → clears. Unplug the
phone cable mid-guidance → clears within ≤ 3 s.
**C. Short drive (passenger reads the hub/logs, driver drives):** a 5–10 min loop with ~6 turns of different kinds
(right/left, a fork/exit, a roundabout = arrow must disappear, not be wrong). Check: arrow matches AA at each turn, near/far
switch at 400 m, km above 900 m, street text in near mode, destination distance/ETA if the phone sends rich messages. End of
route / destination reached → clear. Afterwards: `aa_nav.log` (`DROPPED` count should be 0), `CANTX_*.log` (frame rate ≤ 2 Hz
per ID; no ID other than 115/123/1E7/TP 49B), `can_all.log` / DTCs: no new cluster/gateway faults.
Stop criteria: any wrong arrow, AA session failure, cluster fault or stuck display → toggle OFF / tap 57 / unplug and report.
