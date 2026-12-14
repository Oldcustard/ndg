/* ndg_canrx - RECEIVE-ONLY CAN listener + decoder + CAN Explorer feed for the Inster head unit
 * (receive-only use approved by the maintainer).
 *
 * POLICY / AUDIT PROPERTY: never transmit, never change interface state. The CAN sockets are only ever passed to
 * socket(), ioctl(SIOCGIFINDEX) (a read-only lookup), bind(), select(), recv() and close(). There is NO write(),
 * send(), sendto() or sendmsg() on any CAN socket, and NO link-changing ioctl. (write() exists in the static binary
 * only through stdio for the JSON / capture / recording FILES.) Same receive path the vendor's AppHomeScreen uses.
 * Re-check with: objdump -d bin/ndg_canrx | see build_ndg_canrx.sh (audit section).
 *
 * Usage:
 *   ndg_canrx <state_json> <capture_file|-> <capture_seconds>    live: listen on EVERY /sys/class/net/canN (N 0..3)
 *                                                                (payload.sh passes "- 0": the always-on recording below
 * replaced the separate 90 s can_capture.txt)
 *   ndg_canrx --replay <capture_file> <state_json>               offline: decode a capture in one go (host tests)
 *   ndg_canrx --replay-live <capture_file> <state_json> [loops]  paced replay (real time, loops, 0 = forever) through
 *                                                                the SAME live path: explorer JSON + recording (VM/UI tests)
 *   ndg_canrx --dump-db                                          print the compiled-in candidate DB as JSON
 *   - capture: every frame for the first N seconds -> "<t_ms> <if> <id> <len> <hex bytes>" (ID %03X, or %08X if 29-bit)
 *   - state:   rewritten ~2x/s (tmp + rename), see JSON below.
 *
 * FILES (tmpfs; paths overridable by env NDG_CANALL / NDG_CANDB / NDG_CANREC / NDG_SRCCONF):
 *   /tmp/.ndg_canall.json  CAN Explorer live table, ~2x/s:
 *       {"T":ms,"DBV":n,"NB":[can0_ids,can1_ids],"REC":{..},"R":[[bus,"ID",dlc,count,rate_hz,age_ms,"HEX",chg_mask,
 *        lastchange_ms,"best label","H|M|L",conflict,[decoded values in DB signal order, null = invalid]],...]}
 *       chg_mask bit k = data[k] changed in the last 2 s.
 *   /tmp/.ndg_candb.json   candidates for every ID seen so far (rewritten when a new ID appears; DBV increments):
 *       {"V":n,"K":{"bus:ID":{"g":label,"q":conf,"x":conflict,"c":[[src,conf,name,status,note],..],
 *        "s":[[name,unit,prov,cand_index,expr,factor,offset],..]}}}
 *   /tmp/.ndg_canrec       RECORDING flag: while it exists, ALL frames (every bus) are appended to the file named by its
 *       first line (must be under /media/ or /mnt/ = the USB stick). payload.sh writes it AT PLUG TIME (always-on recording,
 *): <USB>/recordings/can/<ts>/can_all.log. Format = capture format ("<t_ms> canN <ID> <dlc> <bytes>"), t_ms since the
 *       recording started (so --replay reads recordings; '#' lines are comments). Rotates to <path>.1, .2 ... at 50 MB.
 *       Removing the flag stops it.
 *   /tmp/.ndg_canrec.pause PAUSE flag (hub Explorer > Recording > Pause, tap 41; Resume = tap 40 removes it): while it
 *       exists the file is closed and frames are not written; t_ms keeps counting from the original start so the gap is
 *       visible. payload.sh removes it at every plug, so every plug records again.
 *   /tmp/.ndg_car.conf     CAR identity written by payload.sh at plug (KEY=VALUE): CARTYPE (MICOM "Car Type", e.g. AX),
 *       OPTCANDB (MICOM optCanDB / /sys/module/micom/parameters/optCanDBGen), ECO, CARSRC. Combined with the frame-based
 *       family into "CAR" (see car_eval()). Absent = frames only.
 *   /tmp/.ndg_src.conf     SOURCE SWITCH (re-read every second): CLIM_SRC=can1|can0|dbus|off, SPD_SRC=can0|can1,
 *       DTE_SRC=can0|can1|dbus, ODO_SRC=can0|can1. can1 = the 10 Hz I-CAN mirror (falls back to can0 when the can1
 *       value is older than 3 s), can0 = the on-change M-CAN gateway frames (the vendor's own decode). dbus/off = no CAN
 *       value for that key (the runner then uses its D-Bus source). Defaults when the file is absent (or a key is missing):
 * the can1 sources, CLIM_SRC=can1 SPD_SRC=can1 (permanent since d, the "new can1 sources" toggle is gone),
 *       DTE_SRC=can0 ODO_SRC=can0 (the same as that toggle set them). The *_SRC of each output field says which fed it.
 *   /tmp/.ndg_chg.json     CHARGING CURVE of the current/last charge session (NDG_CHGJSON), see chg_sample().
 *
 * DECODE (RE of AppHomeScreen 260128, see dev/features/power-charts/CAN-DECODE.md for the full table + confidence).
 * The vendor dispatcher picks ONE decoder family by a vehicle-coding field ("CAN generation"):
 *   2D   = onCAN_data_received2D   (CR_/CF_ names, EV-gateway IDs 0x5xx/0x1xx)   <- Inster (confirmed on-car)
 *   3DL  = onCAN_data_received3DLow
 *   3DH  = onCAN_data_received3DHigh (VCU_/MCU_/DATC_ names; IDs 0x2xx/0x3xx + 29-bit aliases like 0x9425003)
 * We decode every family and report which one fed each value. IDs that mean different things in different families
 * (0x1AB) are only decoded once the family is known from family-unique marker IDs (FAM in the JSON).
 * can1 extras + capacity/12 V SoC/energy counters: CAN-INVENTORY.md. Explorer signals: candb_gen.h (gen_candb.py).
 * Frame data: u = data[0..7] little-endian u64 (exactly how the vendor assembles it, then shifts/masks).
 *
 * State JSON: {"T":ms,"IDS":n,"FAM":"2D|3DL|3DH|?","FAMN":[n2D,n3DL,n3DH],"CAR":"Inster/2D|Ioniq 5/3DHigh|unknown",
 *        "CARFAM":"2D|3DL|3DH|?","CARCODE":"AX","CANDB":"2D|3DL|3DH|?","CARQ":"how it was decided",
 *        "SRCSEL":{..},"KW":x,"KW_OK":0|1,"KW_SRC":"..","KW_AGE":ms,
 *        <field>... , "F":{"if:id":"hex",...}}
 * <field>_OK = 1 once the value has been decoded since start (frames are on-change); <field>_AGE = ms since.
 * Battery keys (d, can-rx/FIELDS.md): BATT_KW (+ discharge / - charge), BATT_V, BATT_A, BT_MIN, BT_MAX, BT_INLET,
 * BT_OUTLET, BT_HEATER (W), BT_CHILLER (0/1), BT_CHILLW (W), CV_MIN, CV_MAX (cell V), KW1 (motor kW, can1), DRV_ONLY (0/1):
 * these are null (not 0) until first decoded.
 * Thermal/power keys (e, FIELDS.md): OTHER_KW (pack - sum of known consumers, 3 s smoothed), DLOSS_KW (modelled
 * drivetrain loss, the expected OTHER_KW while driving), AC_RPM (can1 0x5F6 B0B1), AC_ON / PTC_ON (0/1), COOL_ACT (can1 0x4DE
 * B0, battery coolant pump command, raw 0-255), COOL_T1 / COOL_T2 (0x4DE B1/B2 degC = BT_INLET / BT_OUTLET), also null until
 * seen; "TH" = 2 s cycling history strings (see th_sample()). Drive controls: REGEN_LVL (can1 0x202 B2>>4: 1-3, 4 = i-PEDAL,
 * 15 = Smart Cruise / not ready), DRIVE_MODE (can0 0x15D B7>>4 or the 0x05B event: 0 Normal 1 Sport 2 Eco 8 Eco+), MOTOR_NM
 * (can1 0x201 B3B4 signed x0.1).
 */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <fcntl.h>
#include <libgen.h>
#include <dirent.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <linux/can.h>
#include <linux/can/raw.h>

#define STALE_MS 15000L   /* only used for the 3DHigh MG1+MG2 sum */
#define C1_FRESH_MS 3000L /* a can1 (10 Hz) value older than this is stale -> fall back to can0 */

/* ---------------------------------------------------------------- clock (replay mode drives a virtual clock) */
static long vclock = -1;
static long now_ms(void){
  if (vclock >= 0) return vclock;
  struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec*1000L+t.tv_nsec/1000000; }

/* ---------------------------------------------------------------- decoded fields (state JSON keys) */
enum { KW, LDCW, ACW, PTCW, CLIMW, DATCW, BATW, HEATW, SOC, DTE, DTEC, SPD, SPDU, ODO,
       WFL, WFR, WRL, WRR, AMB, GEAR, SCUPOS, CHG, CHGQ, RTIME, RTIMEQ, TSOC, TSOCQ,
       /* additions (new keys only; the keys above keep their meaning) */
       ACW1, PTCW1, CAPWH, V12SOC, BMSSOC, SPD1, SPDU1, DTE1, ODO1, TSR, EMOT, EGEN, ECLIM,
       /* b: Energy-info counters (Electronics, Battery care) */
       ELDC, EHEAT,
       /* c: preconditioning state, learned from the on-car recording (PRECONDITIONING.md s4.1) */
       PCST, PCACT, PCIND,
       /* d (battery-data): pack power/voltage/current, temperatures, heater/chiller, driver-only. These keys are
          written as null (not 0) while unknown. Evidence + confidence: can-rx/FIELDS.md */
       BATT_KW, BATT_V, BATT_A, BT_MIN, BT_MAX, BT_INLET, BT_OUTLET, BT_HEATER, BT_CHILLER, BT_CHILLW, CV_MIN, CV_MAX,
       KW1, DRV_ONLY,
       /* e (thermal-power): power accounting, A/C compressor speed, battery coolant pump + temperatures (FIELDS.md) */
       OTHER_KW, DLOSS_KW, AC_RPM, AC_ON, PTC_ON, COOL_ACT, COOL_T1, COOL_T2,
       /* e: drive controls (drive-controls agent's analysis, dev/features/drive-controls/README.md) */
       REGEN_LVL, DRIVE_MODE, MOTOR_NM, NFLD };
#define FIRST_NULLKEY BATT_KW
static const char *fname[NFLD] = { "KW","LDCW","ACW","PTCW","CLIMW","DATCW","BATW","HEATW","SOC","DTE","DTEC",
  "SPD","SPDU","ODO","WFL","WFR","WRL","WRR","AMB","GEAR","SCUPOS","CHG","CHGQ","RTIME","RTIMEQ","TSOC","TSOCQ",
  "ACW1","PTCW1","CAPWH","V12SOC","BMSSOC","SPD1","SPDU1","DTE1","ODO1","TSR","EMOT","EGEN","ECLIM","ELDC","EHEAT","PCST","PCACT","PCIND",
  "BATT_KW","BATT_V","BATT_A","BT_MIN","BT_MAX","BT_INLET","BT_OUTLET","BT_HEATER","BT_CHILLER","BT_CHILLW","CV_MIN","CV_MAX",
  "KW1","DRV_ONLY","OTHER_KW","DLOSS_KW","AC_RPM","AC_ON","PTC_ON","COOL_ACT","COOL_T1","COOL_T2","REGEN_LVL","DRIVE_MODE","MOTOR_NM" };
static double fv[NFLD]; static long ft[NFLD]; static const char *fsrc[NFLD]; static int fset[NFLD];
static void put(int f, double v, const char *src){ fv[f]=v; ft[f]=now_ms(); fsrc[f]=src; fset[f]=1; }
static int ok(int f){ return fset[f]; }

/* 3DHigh drive power = MG1 + MG2 (AppPHEVModel adds both into pwrInstantDrivingKw) */
static int mg[2]; static long mgt[2] = {-1,-1};

/* ---------------------------------------------------------------- family detection
 * Each family has marker IDs that only its vendor decoder handles. We count DISTINCT markers seen per family (can0/can1
 * only) and pick the family with the most; a tie goes to the most recently evidenced one. : 0x227 is no longer
 * a 3DH marker - on 2D cars it is the HU's own preconditioning/setting TX (AppNavi/AppSetup, PRECONDITIONING.md), which
 * may be mirrored onto can0; one stray ID must not flip an Inster to 3DH. 29-bit IDs count as one 3DH marker. */
static long fam_t[3] = {-1,-1,-1};      /* last time a family marker was seen: 0=2D 1=3DL 2=3DH */
static int fam_n[3];                    /* distinct marker IDs seen per family */
static unsigned char fam_seen[3][2048], fam_eff;
static const char *famname[3] = {"2D","3DL","3DH"};
static int family(void){                 /* best-evidenced family, -1 if none */
  int b=-1; for (int i=0;i<3;i++){ if (fam_n[i]<=0) continue;
    if (b<0 || fam_n[i]>fam_n[b] || (fam_n[i]==fam_n[b] && fam_t[i]>fam_t[b])) b=i; }
  return b; }
static void fam_hit(int f, uint32_t id, int eff){
  fam_t[f]=now_ms();
  if (eff){ if (!fam_eff){ fam_eff=1; fam_n[f]++; } return; }
  if (!fam_seen[f][id&0x7ff]){ fam_seen[f][id&0x7ff]=1; fam_n[f]++; } }
static void mark_family(uint32_t id, int eff){
  if (eff) { fam_hit(2,id,1); return; }   /* 29-bit aliases exist only in the 3DHigh decoder */
  switch (id) {
    case 0x55D: case 0x55E: case 0x56A: case 0x56B: case 0x56D: case 0x57D: case 0x57E: case 0x56F:
    case 0x1AD: case 0x1DF: case 0x135: fam_hit(0,id,0); break;
    case 0x589: case 0x58D: case 0x591: case 0x593: case 0x52C: fam_hit(1,id,0); break;
    case 0x2FC: case 0x326: case 0x2B7: case 0x2B8: case 0x2D8: case 0x253: case 0x257: case 0x25D:
    case 0x147: case 0x1B2: case 0x316: case 0x333: case 0x334: case 0x382: case 0x2AD: fam_hit(2,id,0); break;
  }
}

/* ---------------------------------------------------------------- car identity (/tmp/.ndg_car.conf + frames) */
static const char *p_carconf = "/tmp/.ndg_car.conf";
static char car_code[16], car_candb[40], car_eco[16], car_src[40];
static void read_carconf(void){
  car_code[0]=car_candb[0]=car_eco[0]=car_src[0]=0;
  FILE *f=fopen(p_carconf,"r"); if (!f) return; char l[160];
  while (fgets(l,sizeof l,f)){
    char k[32], v[48]; if (sscanf(l," %31[A-Z_] = %47[A-Za-z0-9_.+ -]",k,v)!=2) continue;
    for (char *q=v+strlen(v)-1; q>=v && (*q==' '||*q=='\n'); q--) *q=0;
    if (!strcmp(k,"CARTYPE")) snprintf(car_code,sizeof car_code,"%s",v);
    else if (!strcmp(k,"OPTCANDB")) snprintf(car_candb,sizeof car_candb,"%s",v);
    else if (!strcmp(k,"ECO")) snprintf(car_eco,sizeof car_eco,"%s",v);
    else if (!strcmp(k,"CARSRC")) snprintf(car_src,sizeof car_src,"%s",v); }
  fclose(f); }
/* MICOM optCanDB ("Generation2" in dmesg) or optCanDBGen (numeric, vendor canDBGen 0/1/2/3) -> family index */
static int candb_fam(void){
  const char *c=car_candb; if (!c[0]) return -1;
  if (!strcmp(c,"0")) return 0;
  if (!strcmp(c,"1")) return 1;
  if (!strcmp(c,"2") || !strcmp(c,"3")) return 2;
  if (strstr(c,"2")) return 0;                                   /* Generation2 */
  if (strstr(c,"3") && (strstr(c,"High") || strstr(c,"high") || strstr(c,"H"))) return 2;
  if (strstr(c,"3") && (strstr(c,"Low") || strstr(c,"low") || strstr(c,"L"))) return 1;
  return -1; }
static const char *car_model(const char *code){
  static const char *map[][2]={{"AX","Inster"},{"NE","Ioniq 5"},{"CE","Ioniq 6"},{"CV","EV6"},{"JW","GV60"},{"MV","EV9"},
    {"ME","Ioniq 9"},{"SX2","Kona EV"},{"OS","Kona EV"},{"SG2","Niro EV"},{"DE","Niro EV"},{"AE","Ioniq"}};
  for (size_t i=0;i<sizeof map/sizeof map[0];i++) if (!strcmp(code,map[i][0])) return map[i][1];
  return NULL; }
static const char *famlong(int f){ return f==0?"2D":f==1?"3DLow":f==2?"3DHigh":"?"; }
/* CAR decision: frames first (what is really on the bus), optCanDB to confirm; if both are known and DISAGREE the car is
 * "unknown" (nothing actionable is shown). Name from the MICOM car-type code, "car <code>" if the code is unmapped,
 * and the generic "2D car"/"3DHigh car" if no code is known. */
static int car_fam; static char car_label[64], car_q[96];
static void car_eval(void){
  int ff=family(), cf=candb_fam(); const char *nm=car_code[0]?car_model(car_code):NULL; char nb[40];
  if (car_code[0] && !nm){ snprintf(nb,sizeof nb,"car %s",car_code); nm=nb; }
  if (ff>=0 && cf>=0 && ff!=cf){ car_fam=-1; snprintf(car_label,sizeof car_label,"unknown");
    snprintf(car_q,sizeof car_q,"CONFLICT frames %s vs optCanDB %s",famname[ff],car_candb); return; }
  car_fam = ff>=0 ? ff : cf;
  if (car_fam<0){ snprintf(car_label,sizeof car_label,"unknown");
    snprintf(car_q,sizeof car_q,"%s",car_code[0]?"no family markers yet, no optCanDB":"no CAN family markers yet, no MICOM car info"); return; }
  if (!nm){ snprintf(nb,sizeof nb,"%s car",famlong(car_fam)); nm=nb; snprintf(car_label,sizeof car_label,"%s",nm); }
  else snprintf(car_label,sizeof car_label,"%s/%s",nm,famlong(car_fam));
  snprintf(car_q,sizeof car_q,"%s%s%s", ff>=0?"frames":"", (ff>=0&&cf>=0)?"+":"", cf>=0?"optCanDB":"");
  if (ff<0) strncat(car_q," (no family frames seen yet)",sizeof car_q-strlen(car_q)-1); }

/* ---------------------------------------------------------------- ADAS monitor (receive-only)
 * can1 C-CAN mirror at 10 Hz, opendbc hyundai_2015_ccan layouts (fit the bytes; drive-checked: Smart Cruise
 * on/set/cancel, LFA steering, radar target all matched the drive). Live state -> /tmp/.ndg_adas.json (hub ADAS page);
 * every event also as a "# ADAS ..." comment line in the recording (can_all.log) so each session keeps its history. */
static const char *p_adas = "/tmp/.ndg_adas.json";
typedef struct { int ok; int acc_main, acc_mode, vset, gap, obj, objst, alert, info, stopreq, vsmw;
  double objdist, objrel, objlat; int ldws, syswarn, ldwl, ldwr, hba, fcwreq, act, toiflt; double lkastq;
  double drvtq; int mdpstoi; int crsw, crmain; uint8_t fca[8]; int fca_ok; long t_lfa_on; int lfa_n; long lfa_ms; } adas_t;
static adas_t A, A0; static int A0set;
/* FAST feed: chassis + ADAS numbers for the Speed/ADAS pages, written every 100 ms to a ~300-byte file so the
   QML (interpreter-only JS on the car) needs no big-JSON parse or row search. Decodes: drive-checked. */
static const char *p_fast = "/tmp/.ndg_fast.json";
static struct { double steer, w[4], lat, lon, yaw, spd; int ok_s, ok_w, ok_e, ok_v; int ap, brk, ok_ap, ok_brk, prnd, ok_prnd; } F;
static void fast_power(FILE *o);
static void other_sample(void); static void th_sample(void); static void th_json(FILE *o);
static void write_fast(void){
  char tmp[300]; snprintf(tmp,sizeof tmp,"%s.tmp",p_fast); FILE *o=fopen(tmp,"w"); if (!o) return;
  fprintf(o,"{\"T\":%ld,\"steer\":%.1f,\"sok\":%d,\"w\":[%.2f,%.2f,%.2f,%.2f],\"wok\":%d,\"lat\":%.2f,\"lon\":%.2f,\"yaw\":%.2f,\"eok\":%d,\"spd\":%.1f,"
            "\"acc\":%d,\"acc_main\":%d,\"vset\":%d,\"gap\":%d,\"obj\":%d,\"dist\":%.1f,\"rel\":%.1f,\"olat\":%.1f,\"lfa\":%d,\"lkastq\":%.2f,\"drvtq\":%.2f,\"ldwl\":%d,\"ldwr\":%d,\"phase\":%d,\"p\":",
          now_ms(), F.steer, F.ok_s, F.w[0],F.w[1],F.w[2],F.w[3],F.ok_w,F.lat,F.lon,F.yaw,F.ok_e,F.spd,
          A.acc_mode,A.acc_main,A.vset,A.gap,A.obj,A.obj?A.objdist:0.0,A.obj?A.objrel*3.6:0.0,A.obj?A.objlat:0.0,A.act,A.lkastq,A.drvtq,A.ldwl,A.ldwr,A.vsmw);
  fast_power(o); fputs("}\n",o);
  fclose(o); rename(tmp,p_fast); }
#define AEVN 80
static char aev[AEVN][120]; static int aev_n, aev_head;
static int vset_pend = -1; static long vset_pend_t;
static long replay_epoch = -1;   /* replay: wall clock = recording epoch + virtual ms (so event times match the drive) */
static void rec_note(const char *s);
static void jstr(FILE *o, const char *s);
static void adas_ev(const char *fmt, ...){
  char msg[100]; va_list ap; va_start(ap,fmt); vsnprintf(msg,sizeof msg,fmt,ap); va_end(ap);
  time_t now = replay_epoch >= 0 ? (time_t)(replay_epoch + now_ms()/1000) : time(NULL); struct tm tm; localtime_r(&now,&tm);
  snprintf(aev[aev_head],sizeof aev[0],"%02d:%02d:%02d %s",tm.tm_hour,tm.tm_min,tm.tm_sec,msg);
  aev_head=(aev_head+1)%AEVN; if (aev_n<AEVN) aev_n++;
  char l[140]; snprintf(l,sizeof l,"ADAS %s",msg); rec_note(l); }
static const char *accmode_txt(int m){ return m==0?"off":m==1?"engaged":m==2?"engaged (2)":m==3?"override":"?"; }
static void adas_diff(void){
  if (!A0set){ A0=A; A0set=1; return; }
  if (A.acc_main!=A0.acc_main) adas_ev("Smart Cruise main %s", A.acc_main?"ON":"OFF");
  if (A.acc_mode!=A0.acc_mode){
    if (A.acc_mode && !A0.acc_mode) adas_ev("Smart Cruise ENGAGED at %d km/h, gap %d", A.vset, A.gap);
    else if (!A.acc_mode && A0.acc_mode) adas_ev("Smart Cruise cancelled");
    else adas_ev("SCC mode %s -> %s", accmode_txt(A0.acc_mode), accmode_txt(A.acc_mode)); }
  if (A.vset!=A0.vset && A.vset!=255 && A0.vset!=255){ if (vset_pend<0) vset_pend=A0.vset; vset_pend_t=now_ms(); }
  if (A.gap!=A0.gap && A.gap && A0.gap) adas_ev("Following gap %d -> %d", A0.gap, A.gap);
  if (A.obj!=A0.obj) adas_ev(A.obj ? "Lead vehicle tracked (%.1f m)" : "Lead vehicle lost", A.objdist);
  if (A.alert!=A0.alert && A.alert) adas_ev("SCC driver alert display %d", A.alert);
  if (A.info!=A0.info) adas_ev("SCC info display %d -> %d", A0.info, A.info);
  if (A.stopreq!=A0.stopreq && A.stopreq) adas_ev("SCC stop request (standstill hold)");
  /* SCC12 bits 4-5 (opendbc "CF_VSM_Warn"): on the Inster drive it tracked the cruise phase: 3 off/standby, 0 after a
     set-speed increase, 1 holding, 2 after a decrease -> logged as an inferred phase, not as a warning */
  if (A.vsmw!=A0.vsmw){ static const char *ph[4]={"accelerating","holding","decelerating","standby"};
    adas_ev("Cruise phase %s -> %s (inferred)", ph[A0.vsmw&3], ph[A.vsmw&3]); }
  if (A.ldwl!=A0.ldwl && A.ldwl) adas_ev("Lane departure warning LEFT (%d)", A.ldwl);
  if (A.ldwr!=A0.ldwr && A.ldwr) adas_ev("Lane departure warning RIGHT (%d)", A.ldwr);
  if (A.ldws!=A0.ldws) adas_ev("Lane system state %d -> %d", A0.ldws, A.ldws);
  if (A.syswarn!=A0.syswarn) adas_ev("Lane system WARNING code %d -> %d", A0.syswarn, A.syswarn);
  if (A.hba!=A0.hba) adas_ev("High beam assist lamp %s", A.hba?"on":"off");
  if (A.fcwreq!=A0.fcwreq && A.fcwreq) adas_ev("FCW brake-assist request (LKAS11)");
  if (A.toiflt!=A0.toiflt && A.toiflt) adas_ev("Lane steering FAULT flag");
  if (A.act && !A0.act){ A.t_lfa_on=now_ms(); A.lfa_n++; }
  if (!A.act && A0.act && A.t_lfa_on) A.lfa_ms += now_ms()-A.t_lfa_on;
  if (A.fca_ok && A0.fca_ok){ int ch=0; for (int k=0;k<8;k++) if (k!=4 && k!=7 && A.fca[k]!=A0.fca[k]) ch=1;   /* b4/b7 = counter/checksum */
    if (ch) adas_ev("FCA11 0x38D state change %02X %02X %02X %02X . %02X %02X . (forward collision assist; layout unknown)",
                    A.fca[0],A.fca[1],A.fca[2],A.fca[3],A.fca[5],A.fca[6]); }
  if (A.crsw!=A0.crsw && A.crsw) adas_ev("Cruise button %d", A.crsw);
  A0=A; }
static void adas_tick(void){
  if (vset_pend>=0 && now_ms()-vset_pend_t > 1500){ if (A.vset!=vset_pend) adas_ev("Set speed %d -> %d km/h", vset_pend, A.vset); vset_pend=-1; }
  if (!A.ok) return;
  char tmp[300]; snprintf(tmp,sizeof tmp,"%s.tmp",p_adas); FILE *o=fopen(tmp,"w"); if (!o) return;
  long lfa = A.lfa_ms + (A.act && A.t_lfa_on ? now_ms()-A.t_lfa_on : 0);
  fprintf(o,"{\"T\":%ld,\"acc_main\":%d,\"acc_mode\":%d,\"vset\":%d,\"gap\":%d,\"obj\":%d,\"objdist\":%.1f,\"objrel\":%.1f,"
            "\"alert\":%d,\"info\":%d,\"vsmw\":%d,\"ldws\":%d,\"syswarn\":%d,\"ldwl\":%d,\"ldwr\":%d,\"hba\":%d,\"lfa\":%d,"
            "\"lkastq\":%.2f,\"drvtq\":%.2f,\"lfa_n\":%d,\"lfa_s\":%ld,\"ev\":[",
          (long)time(NULL),A.acc_main,A.acc_mode,A.vset,A.gap,A.obj,A.objdist,A.objrel*3.6,A.alert,A.info,A.vsmw,A.ldws,A.syswarn,A.ldwl,A.ldwr,
          A.hba,A.act,A.lkastq,A.drvtq,A.lfa_n,lfa/1000);
  for (int k=0;k<aev_n;k++){ int idx=(aev_head-1-k+AEVN)%AEVN; fputc(k?',':' ',o); jstr(o,aev[idx]); }
  fprintf(o,"]}\n"); fclose(o); rename(tmp,p_adas); }

static void chg_sample(void);
/* signed 10-bit as the vendor converts it (raw > 0x1FF -> raw - 0x400) */
static int s10(unsigned v){ return v > 0x1ff ? (int)v - 0x400 : (int)v; }
#define B(n) ((unsigned)((u >> (8*(n))) & 0xff))

/* ---------------------------------------------------------------- the decoder */
static void decode(int ifi, uint32_t id, int eff, const uint8_t *d, int len){
  uint64_t u=0; for (int k=0;k<8;k++) u |= (uint64_t)(k<len?d[k]:0) << (8*k);
  if (ifi > 1) return;               /* can2+ : recorded + explorer only, no decode (no RE'd meaning yet) */
  mark_family(id, eff);
  int fam = family();
  unsigned v;

  /* ======================= can1 (I-CAN mirror, 10 Hz) - our decodes, CAN-INVENTORY.md s2/s5 ======================= */
  if (ifi == 1 && !eff) switch (id) {
  case 0x5F5: put(ACW1, B(2)*40, "can1:5F5"); return;                  /* E-compressor power, r=0.998 vs 0x56A (Med) */
  case 0x5F6: put(PTCW1, B(7)*40, "can1:5F6");                         /* PTC heater power, r=0.994 vs 0x56B (Med) */
              put(AC_RPM, B(0) | (B(1)<<8), "can1:5F6"); return;       /* A/C compressor speed rpm: 800 idle-on (~200 W) .. 2190 at 1.1 kW,
                                                                          0 exactly when 0x5F5 A/C power is 0 (r=0.94; FIELDS.md) */
  case 0x202: if (len < 3) return; v = B(2)>>4;                       /* regen level 1-3, 4 = i-PEDAL, 15 = Smart Cruise / not READY */
    put(REGEN_LVL, v, "can1:202"); return;                              /* (15 is published as-is; drive-controls README) */
  /* N Sound inputs (fast feed only; features/drive-controls/README.md): accelerator raw (0 foot off .. ~127 seen at full
     load, Low-Med) and TCS13 DriverBraking (opendbc, Med). break, not return: anything that handled these IDs before still does. */
  case 0x200: if (len >= 5){ F.ap = B(4); F.ok_ap = 1; } break;
  case 0x394: if (len >= 7){ F.brk = (B(6) >> 7) & 1; F.ok_brk = 1; } break;
  /* gear selector (THEORY from the drive: B2 high nibble 1 = P, 2 = R, 0 = D every time the car moved; N not
     caught, 3 by the pattern). Fast feed only, for N Sound's gear reaction. */
  case 0x490: if (len >= 3){ F.prnd = B(2) >> 4; F.ok_prnd = 1; } break;
  case 0x201: if (len < 5) return;                                      /* motor torque, signed LE x0.1 "Nm" (scale assumed), - = regen */
    put(MOTOR_NM, (int16_t)(B(3) | (B(4)<<8)) * 0.1, "can1:201"); return;
  case 0x4DE: if (len < 3) return;                                      /* on change. B0 = battery coolant pump command (raw; LDC load
                                                                          +85 W at 145, +33 W at 104 = cube law -> a pump), B1/B2 =
                                                                          == 0x598 B6 / 0x595 B0 coolant degC, B6 == 0x4E2 B7 */
    put(COOL_ACT, B(0), "can1:4DE"); put(COOL_T1, (int8_t)B(1), "can1:4DE"); put(COOL_T2, (int8_t)B(2), "can1:4DE"); return;
  case 0x594: put(BMSSOC, B(5)*0.5, "can1:594"); return;               /* BMS1 CR_Bms_Soc_Pc, x0.5 INFERRED */
  case 0x420: A.ok=1; A.acc_main=u&1; A.info=(u>>1)&7; A.vset=(u>>8)&0xff; A.obj=(u>>16)&1; A.alert=(u>>17)&3; A.gap=(u>>19)&7;
              A.objst=(u>>22)&3; A.objdist=((u>>33)&0x7ff)*0.1; A.objrel=((u>>44)&0xfff)*0.1-170.0; A.objlat=((u>>24)&0x1ff)*0.1-20.0;   /* m, m/s, m */ adas_diff(); return;   /* SCC11 */
  case 0x421: A.vsmw=(u>>4)&3; A.acc_mode=(u>>13)&3; A.stopreq=(u>>15)&1; adas_diff(); return;                             /* SCC12 */
  case 0x340: A.ldws=(u>>2)&15; A.syswarn=(u>>6)&15; A.ldwl=(u>>10)&3; A.ldwr=(u>>12)&3; A.hba=(u>>14)&1; A.fcwreq=(u>>15)&1;
              A.lkastq=((u>>16)&0x7ff)*0.0078125-8.0; A.act=(u>>27)&1; A.toiflt=(u>>28)&1; adas_diff(); return;          /* LKAS11 */
  case 0x251: A.drvtq=(u&0x7ff)*0.0078125-8.0; A.mdpstoi=(u>>13)&1; return;                                                /* MDPS12 */
  case 0x2B0: F.steer=(int16_t)(u&0xffff)*0.1; F.ok_s=1; return;                                                          /* SAS11 angle, +left */
  case 0x386: for (int k=0;k<4;k++) F.w[k]=((u>>(16*k))&0x3fff)*0.03125; F.ok_w=1; return;                                /* WHL_SPD11 FL FR RL RR */
  case 0x220: F.lat=(u&0x7ff)*0.01-10.23; F.lon=((u>>13)&0x7ff)*0.01-10.23; F.yaw=((u>>40)&0x1fff)*0.01-40.95; F.ok_e=1; return;  /* ESP12 */
  case 0x38D: for (int k=0;k<8;k++) A.fca[k]=d[k]; A.fca_ok=1; adas_diff(); return;                                        /* FCA11 raw */
  case 0x4F1: A.crsw=u&7; A.crmain=(u>>3)&1;
              F.spd=((unsigned)(u>>8)&0x1ff)*0.5; F.ok_v=1;
              put(SPD1, ((unsigned)(u>>8)&0x1ff)*0.5, "can1:4F1");     /* CLU11 CF_Clu_Vanz (opendbc layout, fits) */
              put(SPDU1, (u>>17)&1, "can1:4F1"); return;
  case 0x50C: put(DTE1, (u>>24)&0x3ff, "can1:50C"); return;            /* CLU13 CF_Clu_DTE (opendbc, == 0x56A B7) */
  case 0x5B0: v = u & 0xffffff; if (v != 0xffffff) put(ODO1, v*0.1, "can1:5B0"); return;  /* CLU12 odometer */
  case 0x53E: put(TSR, (u>>16)&0xff, "can1:53E"); return;              /* LKAS12 CF_Lkas_TsrSpeed_Display_Clu */
  /* preconditioning (on-car, one full cycle; PRECONDITIONING.md s4.1). 10 Hz, unlike the can0 0x55E/0x57E. */
  case 0x4E2: v = B(7);                                                /* 0x06 idle -> 0x19 armed (nav to charger) -> 0x59 heating */
              put(PCST, (v & 0x40) ? 2 : ((v & 0x18) == 0x18 ? 1 : 0), "can1:4E2"); return;
  case 0x599: put(PCACT, (B(0)>>2)&1, "can1:599"); return;             /* B0 bit2: 1 exactly while the battery heater ran */
  /* ---- battery (d, FIELDS.md). All fitted on the 63-min evening drive + a 90 s AC-charging capture. ---- */
  case 0x595: if (len < 8) return;                                      /* BMS fast, ~6 Hz */
    { unsigned vr = B(6) | (B(7)<<8); int ar = (int16_t)(B(4) | (B(5)<<8));
      if (vr == 0 || vr == 0xffff) return;                              /* never seen; treated as invalid */
      double V = vr*0.1, I = ar*0.1;                                    /* V x0.1 (== 0x524 B0B1 1 V, 0x5D8 B6B7); A x0.1, + = discharge */
      put(BATT_V, V, "can1:595"); put(BATT_A, I, "can1:595");
      put(BATT_KW, ((long)(V*I*0.1 + (V*I >= 0 ? 0.5 : -0.5)))/100.0, "can1:595");   /* V x A, 0.01 kW; = 1.065 x 0x57D motor kW + aux */
      put(CV_MIN, B(2)*0.02, "can1:595"); put(CV_MAX, B(3)*0.02, "can1:595");         /* cell V min/max x0.02 (B2 <= B3 always) */
      put(BT_OUTLET, (int8_t)B(0), "can1:595");                         /* 2nd coolant temp, lags 0x598 B6 when heating (Low) */
      chg_sample(); other_sample(); }
    return;
  case 0x5D6: if (len < 6) return;                                      /* BMS companion of 0x595, ~8 Hz */
    put(BT_MIN, (int8_t)B(4), "can1:5D6"); put(BT_MAX, (int8_t)B(5), "can1:5D6"); return;   /* module temp min/max degC */
  case 0x598: if (len < 7) return;                                      /* on change */
    put(BT_INLET, (int8_t)B(6), "can1:598");                            /* coolant inlet degC: first to rise when heating */
    put(BT_HEATER, B(3)*100, "can1:598"); return;                       /* == can0 0x57E B6 x100 W (heater power) */
  case 0x524: if (len < 8) return;                                      /* 10 Hz: B0B1 pack V (1 V), B6B7 s16 motor kW x1/64 */
    put(KW1, (int16_t)(B(6) | (B(7)<<8)) / 64.0, "can1:524"); return;   /* == can0 0x57D kW on every sample of the drive */
  }
  /* ======================= can0 extras (ours, CAN-INVENTORY.md s1/s5) ======================= */
  if (ifi == 0 && !eff) switch (id) {
  case 0x56D: put(CAPWH, B(6)*256 + B(7), "can0:56D"); break;          /* CR_Bms_EvEnergyCapa (VTMS name), Wh */
  case 0x19F: if (B(1) <= 100) put(V12SOC, B(1), "can0:19F"); return;  /* V2D signalBatt_SoC, 12 V battery % */
  case 0x56F: put(EMOT, B(0)*256 + B(1), "can0:56F");                  /* V2D CR_Mcu_Mot_Power_Wh */
              put(EGEN, B(2)*256 + B(3), "can0:56F");                  /* V2D CR_Mcu_Gen_Power_Wh */
              put(ECLIM, B(4)*256 + B(5), "can0:56F");                 /* V2D CR_Datc_ClimatePowSum_Wh */
              put(ELDC, B(6)*10, "can0:56F"); return;                  /* V2D CR_LDC_LoadPwrSum x10 (vendor-exact scale; unit Wh?) */
  case 0x157: if (B(1) && B(1) < 255) put(TSR, B(1), "can0:157"); return;  /* GW_WARNING_PE_02 TSR speed */
  case 0x15D: if (fam == 2 || len < 8) break; v = B(7)>>4;                 /* GW_HU_PE_00 DrivingModeState_New {7,4,4}, AppSetup 2D */
    if (v != 15) put(DRIVE_MODE, v, "can0:15D"); break;                     /* 0 Normal 1 Sport 2 Eco 8 Eco+ */
  case 0x05B: if (fam == 2) return; v = B(0) & 15;                         /* DriveModeState_New_Change event, then 0x0F */
    if (v != 15) put(DRIVE_MODE, v, "can0:05B"); return;
  }

  /* ======================= 2D family (onCAN_data_received2D) ======================= */
  if (!eff) switch (id) {
  case 0x57D: /* CR_Mcu_MotPwrAvn_Kw -> pwrInstantDrivingKw */
    v = ((unsigned)(u>>40)&0x1f)*32 + ((unsigned)(u>>51)&0x1f);
    if (v != 0x200) put(KW, s10(v), "2D:57D");              /* -512 = invalid (inferred) */
    return;
  case 0x56A:
    put(LDCW, B(0)*10, "2D:56A");                            /* CR_Ldc_PwrMon_W -> pwrInstantEclectric */
    v = ((unsigned)(u>>40)&0x1f)*32 + ((unsigned)(u>>51)&0x1f);
    if (v <= 800) put(ACW, v*10, "2D:56A");                /* CR_Datc_AcnCompPwrCon_W */
    put(DTE, ((unsigned)(u>>48)&3)*256 + B(7), "2D:56A");     /* CR_Vcu_DistEmpty_km */
    put(RTIMEQ, B(3)*256 + B(4), "2D:56A");                  /* CR_Bms_QcChgRemainedTime_min */
    put(CHGQ, (u>>46)&1, "2D:56A");                          /* CF_Bms_FstCha */
    return;
  case 0x56B:
    v = B(6) + (B(5)&3)*256;                                 /* CR_Datc_PTCPwrCon_W -> pwrInstantClimatePTCP */
    if (v <= 1000) put(PTCW, v*10, "2D:56B");
    return;
  case 0x57E:                                                /* CR_BMS_HeatPwrMonCon_W -> pwrInstantHeat */
    put(HEATW, B(6)*100, "2D:57E"); /* x100: on-car raw 31 while the car's Energy screen showed Battery care 3.00 kW */
    put(EHEAT, B(7)*100, "2D:57E");                          /* CR_BMS_HeatPwrSum_Wh {byte7,len8}: x100 Wh (on-car: 0->1 after ~98 Wh at 3.05 kW) */
    put(BT_HEATER, B(6)*100, "2D:57E");                      /* same value as can1 0x598 B3; whichever arrived last */
    return;
  case 0x135:                                                /* CR_Datc_BatteryCompPwrCon_W -> pwrInstantBattery */
    if (B(1) <= 200){ put(BATW, B(1)*40, "2D:135");
      put(BT_CHILLW, B(1)*40, "2D:135"); put(BT_CHILLER, B(1) > 0, "2D:135"); }   /* chiller = compressor share for the battery */
    return;
  case 0x132:                                                /* DATC_PE_03: driver-only display, vendor-exact: 2D table entry */
    if (ifi == 0 && fam != 2) put(DRV_ONLY, ((u>>34)&3) == 1, "2D:132"); /* 13 = {byte4,bit2,len2} -> AppClimateModel::setDriverOnlyDisp */
    return;
  case 0x55D:                                                /* CR_Bms_DisplaySoc, 0.5 % */
    if (B(6) <= 200) put(SOC, B(6)*0.5, "2D:55D");
    return;
  case 0x55E:
    put(CHG, (u>>13)&1, "2D:55E");                           /* CF_Bms_ChgSts (1 = charging) */
    put(PCIND, (B(4)>>4)&3, "2D:55E"); /* EVBattCondIndSta: 1 while conditioning (on-car, = heater on) */
    put(RTIME, B(6)*256 + B(7), "2D:55E");                   /* CR_Bms_ScChgRemainedTime_min */
    v = ((B(3)&0x3f)<<2) + (B(4)>>6);                        /* CR_Bms_TgSoc_ScChg, 0.5 % */
    if (v <= 200) put(TSOC, v*0.5, "2D:55E");
    if (B(5) <= 200) put(TSOCQ, B(5)*0.5, "2D:55E");         /* CR_Bms_TgSoc_QcChg */
    return;
  case 0x1D1:                                                /* CF_Clu_EVDTEDisp (2D and 3DLow, same layout) */
    put(DTEC, (B(0)&1)*256 + B(1), fam==1 ? "3DL:1D1" : "2D:1D1");
    return;
  case 0x56E:                                                /* 2D and 3DLow, same layout */
    put(SPD, (B(5)&1)*256 + B(6), fam==1 ? "3DL:56E" : "2D:56E");   /* CANSpeedValue (unit = SPDU) */
    put(SPDU, (u>>45)&3, fam==1 ? "3DL:56E" : "2D:56E");             /* CF_Clu_SPEED_UNIT */
    v = (B(1)<<16) | (B(2)<<8) | B(3);                               /* CF_Clu_Odometer, 0.1 */
    if (v != 0xffffff) put(ODO, v*0.1, fam==1 ? "3DL:56E" : "2D:56E");
    return;
  case 0x130:                                                /* WHL_SPD_xx, 14-bit; 0.03125 km/h inferred */
    if (ifi != 0) return; /* can1 carries an unrelated 10 Hz 0x130 on the Inster (on-car) */
    put(WFR, (((B(0)&0x3f)<<8) | B(1))*0.03125, "2D:130");
    put(WFL, (((B(2)&0x3f)<<8) | B(3))*0.03125, "2D:130");
    put(WRR, (((B(4)&0x3f)<<8) | B(5))*0.03125, "2D:130");
    put(WRL, (((B(6)&0x3f)<<8) | B(7))*0.03125, "2D:130");
    return;
  case 0x1DF:                                                /* signalAmbientTempC: degC = raw - 40 */
    if (B(0) >= 1 && B(0) <= 100) put(AMB, (int)B(0) - 40, "2D:1DF");
    return;
  case 0x531:                                                /* DATC_AmbientTemp_C (2D/3DL), same scale assumed */
    if (!(ok(AMB) && fsrc[AMB] && !strcmp(fsrc[AMB],"2D:1DF")) && B(0) >= 1 && B(0) <= 100)
      put(AMB, (int)B(0) - 40, fam==1 ? "3DL:531" : "2D:531");
    return;
  case 0x1AD:                                                /* GEAR_TYPE + SCU_POS_ACT (raw codes) */
    put(GEAR, (u>>48)&0xf, "2D:1AD");
    put(SCUPOS, (u>>3)&0x1f, "2D:1AD");
    return;
  }

  /* ======================= 3DLow family (onCAN_data_received3DLow) ======================= */
  if (!eff) switch (id) {
  case 0x591: v = B(6)*4 + (B(7)>>6);                        /* CLU_DisSpdVal 10-bit, 0x3FF error, 0.5 */
    put(SPDU, B(3)&3, "3DL:591");
    if (v != 0x3ff) put(SPD, v*0.5, "3DL:591");
    return;
  case 0x593: v = (B(1)<<16) | (B(2)<<8) | B(3);
    if (v != 0xffffff) put(ODO, v*0.1, "3DL:593");
    return;
  case 0x52C: put(DTEC, (B(3)&0xf)*64 + (B(4)>>2), "3DL:52C"); return;      /* CLU_EVDTEDisp */
  case 0x589: if (B(7) <= 200) put(SOC, B(7)*0.5, "3DL:589"); return;        /* xEV_SocDis */
  case 0x58D: put(CHG, ((u>>38)&3)==1, "3DL:58D"); return;                   /* CHRG_ChrgSta */
  }

  /* ======================= 3DHigh family (onCAN_data_received3DHigh) =======================
   * Each frame is accepted under its 11-bit ID and a 29-bit alias (same handler in the vendor code). */
  switch (id) {
  case 0x253: case 0x9425003:                                /* MCU_MG1PowerAvnKwValue */
  case 0x2D8: case 0xB42D503: {                              /* MCU_Mg2PwrAvnKwVal */
    int m = (id==0x2D8 || id==0xB42D503);
    v = B(5) + (B(6)&3)*256;
    if (v == 0x1ff) return;                                  /* slot: 0x1FF = invalid */
    mg[m] = s10(v); mgt[m] = now_ms();
    int s=0; for (int i=0;i<2;i++) if (mgt[i]>=0 && now_ms()-mgt[i] <= STALE_MS) s += mg[i];
    put(KW, s, "3DH:253+2D8");
    return; }
  case 0x257: case 0x9425502: put(LDCW, B(3)*10, "3DH:257"); return;        /* LDC_PwrMonVal */
  case 0x147: case 0x5014502: v = (B(4)&3)*256 + B(3);                       /* DATC_AcnECompCnsmptPwrVal */
    { if (v <= 800) put(ACW, v*20, "3DH:147"); } return;
  case 0x1B2: case 0x6C1B002: v = (B(0)>>6) + B(1)*4;                         /* DATC_PtcPwrCnsmptnVal */
    { if (v <= 1000) put(PTCW, v*10, "3DH:1B2"); } return;
  case 0x92: case 0x2409002:                                                  /* DATC_ClmtPwrCnsmptn_W */
    put(DATCW, ((B(5)&0x3f)*16 + (B(4)>>4))*20, "3DH:092"); return;
  case 0x382: case 0xE038201: put(BATW, B(7)*40, "3DH:382"); return;          /* DATC_BattCompPwrCnsmptn_W */
  case 0x25D: case 0x9425A03: put(HEATW, B(2)*100, "3DH:25D");               /* xEV_BatHeatPwrMonCon_W */
    /* THEORY (never seen on a car): EV_BatteryConditioning = d5>>6 (AppNavi Gen3High handler + Fidel10 read the
     * same bits). 2 = conditioning mode on -> PCST 2 like the Inster's "armed". */
    if (len >= 6){ unsigned m = B(5)>>6; put(PCST, m == 2 ? 2 : 0, "3DH:25D"); } return;
  case 0x2AD: if (len >= 2) put(PCIND, (B(1)>>4)&3, "3DH:2AD"); return;      /* THEORY: EVBattCondIndSta d1 b4-5 (Fidel10: 0x15 active) */
  case 0x2FC: case 0xBC2FA02: if (B(7) && B(7) <= 200) put(SOC, B(7)*0.5, "3DH:2FC"); return;  /* xEV_SocDis */
  /* SoC, 0.5 %/bit: the 29-bit form is on can1 at ~5 Hz for the whole drive, while 0x2FC (above) is change-driven
     and often absent for a whole drive (2026-12-14: 0 frames in 3.25 min -> Maps got the 50 % fallback).
     Verified against the car's own display: 79.5 % on 2026-12-14 (cluster showed 79 %), and on 2026-12-12 it changes
     to the same value within 100 ms of every 0x0BC2FA02 (display SoC) change. It reads 0 for ~0.4 s at bus events
     (2026-12-12 at 385 s and 544 s): 0 is rejected on both SoC IDs, or Maps would be told the pack is empty. */
  case 0xC832001: if (B(7) && B(7) <= 200) put(SOC, B(7)*0.5, "3DH:321"); return;
  case 0x2B7: case 0xAC2B502: put(DTE, (B(1)&7)*256 + B(0), "3DH:2B7"); return;      /* VCU_DteBaseVal */
  case 0x316: case 0xC431501: put(DTEC, (B(4)&0x3f)*16 + (B(3)>>4), "3DH:316"); return; /* CLU_EVDTEDisp */
  case 0x227: case 0x8822502: if (fam != 2) return;                          /* 2D: 0x227 = HU precond TX */
    v = (B(3)<<16) | (B(2)<<8) | B(1);                                          /* CLU_OdoVal, 0.1 */
    if (v != 0xffffff) put(ODO, v*0.1, "3DH:227"); return;
  case 0x326: case 0xC832501: put(CHG, (B(4)&3)==1, "3DH:326"); return;        /* CHRG_ChrgSta */
  case 0x333: case 0xCC33003: if (B(7) <= 200) put(TSOC, B(7)*0.5, "3DH:333"); return;  /* ScChgTargetSOCSync */
  case 0x334: case 0xCC33004: if (B(0) <= 200) put(TSOCQ, B(0)*0.5, "3DH:334"); return; /* QcChgTargetSOCSync */
  case 0x1F7: case 0x7C1F502: put(RTIMEQ, B(1)*256 + B(0), "3DH:1F7"); return; /* VCRM_QckChrgRmnTimeVal */
  case 0x1F8: case 0x7C1F503: put(RTIME, B(4)*256 + B(3), "3DH:1F8"); return;  /* VCRM_EuroStndChrgRmnTimeVal */
  case 0x1AB:                                                /* CLU_DisSpdVal - ONLY in 3DHigh (2D 0x1AB = VCU flags) */
    if (fam == 2) {                                          /* vendor-exact: byte6 + ((byte7&3)<<2), x0.5 */
      put(SPD, (B(6) + (unsigned)((u>>54)&0xc))*0.5, "3DH:1AB");
      put(SPDU, (u>>30)&3, "3DH:1AB");                       /* CF_Clu_SPEED_UNIT = table entry 1 (byte3 bit6 len2) */
    }
    return;
  }
}

/* ---------------------------------------------------------------- source switch (/tmp/.ndg_src.conf) */
static const char *p_srcconf = "/tmp/.ndg_src.conf";
static char sel_clim[8]="can1", sel_spd[8]="can1", sel_dte[8]="can0", sel_odo[8]="can0";
static void read_srcconf(void){
  strcpy(sel_clim,"can1"); strcpy(sel_spd,"can1"); strcpy(sel_dte,"can0"); strcpy(sel_odo,"can0");
  FILE *f=fopen(p_srcconf,"r"); if (!f) return;
  char l[128];
  while (fgets(l,sizeof l,f)){
    char k[32], v[16]; if (sscanf(l," %31[A-Z_] = %15[a-z0-9]",k,v)!=2) continue;
    int okv = !strcmp(v,"can0")||!strcmp(v,"can1")||!strcmp(v,"dbus")||!strcmp(v,"off");
    if (!okv) continue;
    if (!strcmp(k,"CLIM_SRC")) strcpy(sel_clim,v);
    else if (!strcmp(k,"SPD_SRC")) strcpy(sel_spd,v);
    else if (!strcmp(k,"DTE_SRC")) strcpy(sel_dte,v);
    else if (!strcmp(k,"ODO_SRC")) strcpy(sel_odo,v);
  }
  fclose(f);
}
/* which stored field feeds output key f: returns field index or -1 (= not OK in the output) */
static int fresh(int f){ return ok(f) && now_ms()-ft[f] <= C1_FRESH_MS; }
static int pick(int c0, int c1, const char *sel){
  if (!strcmp(sel,"dbus") || !strcmp(sel,"off")) return -1;
  if (!strcmp(sel,"can1") && fresh(c1)) return c1;
  return ok(c0) ? c0 : -1;                       /* can0 selected, or can1 stale/absent -> fallback to can0 */
}
static int out_map(int f){
  switch (f){
  case ACW:  return pick(ACW, ACW1, sel_clim);
  case PTCW: return pick(PTCW, PTCW1, sel_clim);
  case SPD:  return pick(SPD, SPD1, sel_spd);
  case SPDU: return pick(SPDU, SPDU1, sel_spd);
  case DTE:  return pick(DTE, DTE1, sel_dte);
  case ODO:  return pick(ODO, ODO1, sel_odo);
  default:   return ok(f) ? f : -1;
  }
}

/* ---------------------------------------------------------------- latest-frame store (for "F") */
#define MAXID 2048
#define NBUS 4                       /* can0..can3 (enumerated from /sys/class/net at start) */
static unsigned char last[NBUS][MAXID][8]; static int lastlen[NBUS][MAXID]; static int seen[NBUS][MAXID];
static long busframes[NBUS];         /* frames received per bus since start */
#define MAXEFF 128
static uint32_t effid[MAXEFF]; static int effif[MAXEFF], efflen[MAXEFF]; static unsigned char effd[MAXEFF][8]; static int neff;

/* ---------------------------------------------------------------- explorer stats (11-bit IDs, both buses) */
#define RING 10
static long cnt[NBUS][MAXID], tfirst[NBUS][MAXID], tlast[NBUS][MAXID], tchg[NBUS][MAXID][8], tlastchg[NBUS][MAXID];
static long ring_t[RING], ring_c[RING][NBUS][MAXID]; static int ring_n, ring_i;   /* count snapshots each tick */
static int dbdirty = 1, dbv = 0;

static void store(int i, uint32_t id, int eff, const uint8_t *d, int len){
  if (i<0 || i>=NBUS) return;
  busframes[i]++;
  if (!eff) {
    long t=now_ms();
    if (!seen[i][id]) { tfirst[i][id]=t; dbdirty=1; for (int k=0;k<8;k++) tchg[i][id][k]=-1; tlastchg[i][id]=-1; }
    else for (int k=0;k<8;k++) if ((k<len?d[k]:0) != (k<lastlen[i][id]?last[i][id][k]:0)) { tchg[i][id][k]=t; tlastchg[i][id]=t; }
    memcpy(last[i][id], d, len); lastlen[i][id]=len; seen[i][id]=1; cnt[i][id]++; tlast[i][id]=t; return; }
  for (int k=0;k<neff;k++) if (effid[k]==id && effif[k]==i){ memcpy(effd[k],d,len); efflen[k]=len; return; }
  if (neff < MAXEFF){ effid[neff]=id; effif[neff]=i; memcpy(effd[neff],d,len); efflen[neff]=len; neff++; } }

/* ---------------------------------------------------------------- candidate DB (generated) + expression evaluator */
typedef struct { short bus; unsigned short id; const char *src, *conf, *name, *status, *note; } cand_t;
typedef struct { short bus; unsigned short id; short cand; const char *name, *expr; int sbits; double factor, offset;
                 const char *unit; long long inv_eq, inv_gt; int prov; } sig_t;
typedef struct { short bus; unsigned short id; const char *label, *conf; int conflict; } best_t;
#include "candb_gen.h"

/* tiny integer expression evaluator over u (LE u64 of data) and B0..B7: | & << >> + - * ( ) dec/hex literals */
static const char *ep; static uint64_t eu; static int eerr;
static void ws(void){ while (*ep==' ') ep++; }
static uint64_t e_or(void);
static uint64_t e_prim(void){
  ws();
  if (*ep=='('){ ep++; uint64_t v=e_or(); ws(); if (*ep==')') ep++; else eerr=1; return v; }
  if (*ep=='u'){ ep++; return eu; }
  if (*ep=='B' && ep[1]>='0' && ep[1]<='7'){ int n=ep[1]-'0'; ep+=2; return (eu>>(8*n))&0xff; }
  if (*ep>='0' && *ep<='9'){ char *e; uint64_t v=strtoull(ep,&e,0); ep=e; return v; }
  eerr=1; return 0; }
static uint64_t e_mul(void){ uint64_t v=e_prim(); for(;;){ ws(); if (*ep=='*'){ ep++; v*=e_prim(); } else return v; } }
static uint64_t e_add(void){ uint64_t v=e_mul(); for(;;){ ws(); if (*ep=='+'){ ep++; v+=e_mul(); } else if (*ep=='-'){ ep++; v-=e_mul(); } else return v; } }
static uint64_t e_sh(void){ uint64_t v=e_add(); for(;;){ ws();
    if (ep[0]=='>'&&ep[1]=='>'){ ep+=2; uint64_t s=e_add(); v = s<64 ? v>>s : 0; }
    else if (ep[0]=='<'&&ep[1]=='<'){ ep+=2; uint64_t s=e_add(); v = s<64 ? v<<s : 0; } else return v; } }
static uint64_t e_and(void){ uint64_t v=e_sh(); for(;;){ ws(); if (*ep=='&'){ ep++; v&=e_sh(); } else return v; } }
static uint64_t e_or(void){ uint64_t v=e_and(); for(;;){ ws(); if (*ep=='|'){ ep++; v|=e_and(); } else return v; } }
static int eval_sig(const sig_t *s, const uint8_t *d, int len, double *out){
  uint64_t u=0; for (int k=0;k<8;k++) u |= (uint64_t)(k<len?d[k]:0) << (8*k);
  ep=s->expr; eu=u; eerr=0; uint64_t r=e_or(); ws(); if (eerr || *ep) return 0;
  if (s->inv_eq >= 0 && r == (uint64_t)s->inv_eq) return 0;
  if (s->inv_gt >= 0 && r > (uint64_t)s->inv_gt) return 0;
  double v;
  if (s->sbits > 0 && s->sbits < 64){ uint64_t m=1ULL<<(s->sbits-1); r &= (m<<1)-1; v = (double)(int64_t)((r^m)-m); }
  else v = (double)r;
  *out = v*s->factor + s->offset; return 1; }

/* per seen key: indices into SIGS / CANDS (built at first sighting) */
#define MAXKS 48
#define MAXKC 40
static short ksig[NBUS][MAXID][MAXKS]; static unsigned char nksig[NBUS][MAXID];
static short kcand[NBUS][MAXID][MAXKC]; static unsigned char nkcand[NBUS][MAXID]; static short kbest[NBUS][MAXID]; static unsigned char kbuilt[NBUS][MAXID];
static void build_key(int b, int id){
  if (kbuilt[b][id]) return; kbuilt[b][id]=1; nksig[b][id]=0; nkcand[b][id]=0; kbest[b][id]=-1;
  for (int k=0;k<NCANDS && nkcand[b][id]<MAXKC;k++) if (CANDS[k].id==id && (CANDS[k].bus==b || CANDS[k].bus==-1)) kcand[b][id][nkcand[b][id]++]=k;
  for (int k=0;k<NSIGS && nksig[b][id]<MAXKS;k++) if (SIGS[k].id==id && SIGS[k].bus==b) ksig[b][id][nksig[b][id]++]=k;
  for (int k=0;k<NBEST;k++) if (BEST[k].id==id && BEST[k].bus==b){ kbest[b][id]=k; break; }
  if (kbest[b][id]<0) for (int k=0;k<NBEST;k++) if (BEST[k].id==id && BEST[k].bus==-1){ kbest[b][id]=k; break; } }
static void jstr(FILE *o, const char *s){ fputc('"',o); for (; s && *s; s++){ if (*s=='"'||*s=='\\') fputc('\\',o); if ((unsigned char)*s>=0x20) fputc(*s,o); } fputc('"',o); }

static void write_db(const char *path){
  char tmp[512]; snprintf(tmp,sizeof tmp,"%s.tmp",path); FILE *o=fopen(tmp,"w"); if (!o) return;
  dbv++; fprintf(o,"{\"V\":%d,\"K\":{",dbv); int first=1;
  for (int b=0;b<NBUS;b++) for (int id=0;id<MAXID;id++) if (seen[b][id]){
    build_key(b,id); short bi=kbest[b][id];
    fprintf(o,"%s\"%d:%03X\":{\"g\":",first?"":",",b,id); first=0;
    jstr(o, bi>=0?BEST[bi].label:"unknown (not in inventory / opendbc)");
    fprintf(o,",\"q\":"); jstr(o, bi>=0?BEST[bi].conf:"L"); fprintf(o,",\"x\":%d,\"c\":[", bi>=0?BEST[bi].conflict:0);
    for (int k=0;k<nkcand[b][id];k++){ const cand_t *c=&CANDS[kcand[b][id][k]];
      fprintf(o,"%s[",k?",":""); jstr(o,c->src); fputc(',',o); jstr(o,c->conf); fputc(',',o); jstr(o,c->name);
      fputc(',',o); jstr(o,c->status); fputc(',',o); jstr(o,c->note); fputc(']',o); }
    fprintf(o,"],\"s\":[");
    for (int k=0;k<nksig[b][id];k++){ const sig_t *s=&SIGS[ksig[b][id][k]]; int ci=-1;
      for (int j=0;j<nkcand[b][id];j++) if (kcand[b][id][j]==s->cand) ci=j;
      fprintf(o,"%s[",k?",":""); jstr(o,s->name); fputc(',',o); jstr(o,s->unit); fprintf(o,",%d,%d,",s->prov,ci);
      jstr(o,s->expr); fprintf(o,",%.10g,%.10g]",s->factor,s->offset); }
    fprintf(o,"]}"); }
  fprintf(o,"}}\n"); fclose(o); rename(tmp,path); }

static void dump_db(void){
  printf("{\"NCANDS\":%d,\"NSIGS\":%d,\"C\":[",NCANDS,NSIGS);
  for (int k=0;k<NCANDS;k++){ const cand_t *c=&CANDS[k]; printf("%s[%d,\"%03X\",",k?",":"",c->bus,c->id);
    jstr(stdout,c->src); putchar(','); jstr(stdout,c->conf); putchar(','); jstr(stdout,c->name); putchar(','); jstr(stdout,c->status); putchar(']'); }
  printf("],\"S\":[");
  for (int k=0;k<NSIGS;k++){ const sig_t *s=&SIGS[k]; printf("%s[%d,\"%03X\",%d,",k?",":"",s->bus,s->id,s->cand);
    jstr(stdout,s->name); putchar(','); jstr(stdout,s->expr); printf(",%d,%.10g,%.10g,",s->sbits,s->factor,s->offset); jstr(stdout,s->unit); printf(",%d]",s->prov); }
  printf("]}\n"); }

/* ---------------------------------------------------------------- recording (USB only) */
static const char *p_recflag = "/tmp/.ndg_canrec", *p_recpause = "/tmp/.ndg_canrec.pause";
static FILE *rec; static char recpath[400]; static char recerr[64];
static long rec_t0, rec_bytes, rec_frames, rec_partbytes, rec_busfr[NBUS]; static int rec_part, rec_paused, rec_active;
static long rec_max = 50L*1024*1024;   /* rotate size (env NDG_RECMAX for tests) */
static long rr_t, rr_b; static double rec_bps = -1;   /* measured write rate (bytes/s, ~60 s window) */
static long rec_free_mb = -1, rec_free_t = -100000, rec_lograte_t;
static int rec_path_ok(const char *p){
  return (!strncmp(p,"/media/",7) || !strncmp(p,"/mnt/",5) || !strncmp(p,"/run/media/",11)) && !strstr(p,"..") && strlen(p) < 380; }
static void rec_close(const char *why){ if (rec){ fprintf(rec,"# ndg_canrx rec %s frames=%ld bytes=%ld t_ms=%ld\n",why,rec_frames,rec_bytes,now_ms()-rec_t0); fclose(rec); rec=NULL; } }
static void rec_open_part(const char *why){
  char p[420]; if (rec_part) snprintf(p,sizeof p,"%s.%d",recpath,rec_part); else snprintf(p,sizeof p,"%s",recpath);
  rec=fopen(p,"a"); rec_partbytes=0;
  if (!rec){ snprintf(recerr,sizeof recerr,"open failed (stick gone/RO?)"); return; }
  fseek(rec,0,SEEK_END); rec_partbytes=ftell(rec); if (rec_partbytes<0) rec_partbytes=0;
  fprintf(rec,"# ndg_canrx recording part %d %s epoch=%ld t_ms=%ld (t_ms since start, bus, id, dlc, bytes)\n",rec_part,why,(long)time(NULL),now_ms()-rec_t0);
  /* commit the new file's directory entry now: on 2026-12-14 a whole drive's recording (12008 frames logged) was
     missing from the stick afterwards - its FAT directory entry was never written before power-off */
  fflush(rec); fsync(fileno(rec));
  { char dc[420]; snprintf(dc,sizeof dc,"%s",p); int dfd=open(dirname(dc),O_RDONLY); if (dfd>=0){ fsync(dfd); close(dfd); } } }
static void rec_free(void){
  if (!recpath[0] || now_ms()-rec_free_t < 10000) return; rec_free_t=now_ms();
  char dir[400]; snprintf(dir,sizeof dir,"%s",recpath); char *sl=strrchr(dir,'/'); if (sl) *sl=0;
  struct statvfs v; rec_free_mb = statvfs(dir,&v)==0 ? (long)((double)v.f_bavail*v.f_frsize/1048576.0) : -1; }
static void rec_rate(void){                                     /* ~60 s window rate + a log line now and then */
  long t=now_ms();
  if (!rec){ rr_t=t; rr_b=rec_bytes; return; }
  if (t-rr_t >= 60000){ rec_bps = (rec_bytes-rr_b)*1000.0/(t-rr_t); rr_t=t; rr_b=rec_bytes;
    if (rec_lograte_t==0 || t-rec_lograte_t >= 600000){ rec_lograte_t=t;
      double mbh=rec_bps*3600/1048576.0;
      fprintf(stderr,"ndg_canrx rec: %.1f KB/s = %.1f MB/h measured; stick free %ld MB -> ~%.0f h left; %ld frames in %s(+%d parts)\n",
              rec_bps/1024, mbh, rec_free_mb, mbh>0&&rec_free_mb>0?rec_free_mb/mbh:-1.0, rec_frames, recpath, rec_part); } } }
static void rec_tick(void){
  struct stat st; char want[400]="";
  if (stat(p_recflag,&st)==0){ FILE *f=fopen(p_recflag,"r"); if (f){ if (fgets(want,sizeof want,f)) want[strcspn(want,"\r\n")]=0; fclose(f); } }
  if (!want[0]){ if (rec || recpath[0]) { rec_close("stop (flag removed)"); recpath[0]=0; rec_active=0; rec_paused=0; } return; }      /* flag removed -> stop */
  int pz = stat(p_recpause,&st)==0;
  if (recpath[0] && !strcmp(want,recpath) && rec_active) {                             /* running or paused */
    if (pz && !rec_paused){ rec_close("PAUSED (hub)"); rec_paused=1; return; }
    if (!pz && rec_paused){ rec_paused=0; recerr[0]=0; rec_open_part("RESUMED (hub)"); return; }
    { static long t_sync; if (rec && now_ms()-t_sync >= 10000){ t_sync=now_ms(); fflush(rec); fsync(fileno(rec)); } }   /* <= 10 s lost at power-off */
    if (rec){ fflush(rec); if (ferror(rec)){ snprintf(recerr,sizeof recerr,"write error (stick removed?)"); fclose(rec); rec=NULL; } }
    rec_free(); rec_rate();
    return; }
  rec_close("stop (new path)"); recerr[0]=0; rec_active=0;
  if (!rec_path_ok(want)){ snprintf(recpath,sizeof recpath,"%s",want); snprintf(recerr,sizeof recerr,"refused: path not on USB (/media or /mnt)"); return; }
  snprintf(recpath,sizeof recpath,"%s",want); rec_t0=now_ms(); rec_bytes=rec_frames=0; rec_part=0; rec_active=1;
  memset(rec_busfr,0,sizeof rec_busfr); rr_t=now_ms(); rr_b=0; rec_bps=-1; rec_lograte_t=0; rec_free_t=-100000;
  rec_paused=pz; if (!pz) rec_open_part("start"); rec_free(); }
static void rec_frame(int i, uint32_t id, int eff, const uint8_t *d, int len){
  if (!rec) return;
  char l[96]; int n = eff ? snprintf(l,sizeof l,"%ld can%d %08X %d",now_ms()-rec_t0,i,id,len) : snprintf(l,sizeof l,"%ld can%d %03X %d",now_ms()-rec_t0,i,id,len);
  for (int k=0;k<len;k++) n += snprintf(l+n,sizeof l-n," %02X",d[k]);
  l[n++]='\n'; l[n]=0;
  if (fputs(l,rec)<0){ snprintf(recerr,sizeof recerr,"write error"); fclose(rec); rec=NULL; return; }
  rec_bytes+=n; rec_partbytes+=n; rec_frames++; if (i>=0 && i<NBUS) rec_busfr[i]++;
  if (rec_partbytes > rec_max){ fprintf(rec,"# ndg_canrx rotate -> part %d\n",rec_part+1); fclose(rec); rec=NULL; rec_part++; rec_open_part("rotated"); } }

static void rec_note(const char *s){ if (rec){ fprintf(rec,"# %ld %s\n",now_ms()-rec_t0,s); } }

/* ---------------------------------------------------------------- outputs */
static void write_state(const char *state, long t){
  char tmp[512]; snprintf(tmp,sizeof tmp,"%s.tmp",state);
  FILE *o=fopen(tmp,"w"); if (!o) return;
  int nid=neff; for (int i=0;i<NBUS;i++) for (int id=0;id<MAXID;id++) nid+=seen[i][id];
  int fam=family(), cf=candb_fam();
  fprintf(o,"{\"T\":%ld,\"IDS\":%d,\"FAM\":\"%s\",\"FAMN\":[%d,%d,%d],\"CAR\":",t, nid, fam<0?"?":famname[fam], fam_n[0],fam_n[1],fam_n[2]);
  jstr(o,car_label); fprintf(o,",\"CARFAM\":\"%s\",\"CARCODE\":",car_fam<0?"?":famname[car_fam]); jstr(o,car_code);
  fprintf(o,",\"CANDB\":\"%s\",\"CARQ\":",cf<0?"?":famname[cf]); jstr(o,car_q);
  fprintf(o,",\"SRCSEL\":{\"CLIM\":\"%s\",\"SPD\":\"%s\",\"DTE\":\"%s\",\"ODO\":\"%s\"}", sel_clim, sel_spd, sel_dte, sel_odo);
  th_json(o);
  for (int f=0; f<NFLD; f++){
    int g = out_map(f);
    if (f == CLIMW){                                  /* A/C + PTC of the selected source(s); 3DH DATC total as last resort */
      int a=out_map(ACW), p=out_map(PTCW); static char cs[40];
      if (a>=0 || p>=0){
        double s=(a>=0?fv[a]:0)+(p>=0?fv[p]:0); long ag=-1;
        if (a>=0) ag=now_ms()-ft[a]; if (p>=0 && (ag<0 || now_ms()-ft[p]<ag)) ag=now_ms()-ft[p];
        snprintf(cs,sizeof cs,"%s+%s",a>=0?fsrc[a]:"-",p>=0?fsrc[p]:"-");
        fprintf(o,",\"CLIMW\":%.10g,\"CLIMW_OK\":1,\"CLIMW_SRC\":\"%s\",\"CLIMW_AGE\":%ld",s,cs,ag); continue; }
      g = -1;
    }
    if (f >= FIRST_NULLKEY && g < 0){ fprintf(o,",\"%s\":null,\"%s_OK\":0,\"%s_SRC\":\"\",\"%s_AGE\":-1",fname[f],fname[f],fname[f],fname[f]); continue; }
    fprintf(o,",\"%s\":%.10g,\"%s_OK\":%d,\"%s_SRC\":\"%s\",\"%s_AGE\":%ld", fname[f], g>=0?fv[g]:0.0, fname[f], g>=0,
            fname[f], g>=0&&fsrc[g]?fsrc[g]:"", fname[f], g>=0?now_ms()-ft[g]:-1L);
  }
  fprintf(o,",\"F\":{"); int first=1;
  for (int i=0;i<NBUS;i++) for (int id=0;id<MAXID;id++) if (seen[i][id]){
    fprintf(o,"%s\"%d:%03X\":\"",first?"":",",i,id); first=0;
    for (int k=0;k<lastlen[i][id];k++) fprintf(o,"%02X",last[i][id][k]); fputc('"',o); }
  for (int k=0;k<neff;k++){
    fprintf(o,"%s\"%d:%08X\":\"",first?"":",",effif[k],effid[k]); first=0;
    for (int j=0;j<efflen[k];j++) fprintf(o,"%02X",effd[k][j]); fputc('"',o); }
  fprintf(o,"}}\n"); fclose(o); rename(tmp,state);
}

static const char *p_all = "/tmp/.ndg_canall.json", *p_db = "/tmp/.ndg_candb.json";
static char bus_list[48];            /* "can0,can1,..." actually listening (live) or "replay" */
static void write_all(long t){
  long now=now_ms();
  /* rate ring: snapshot counts each tick */
  ring_t[ring_i]=now; for (int b=0;b<NBUS;b++) memcpy(ring_c[ring_i][b],cnt[b],sizeof cnt[b]);
  if (ring_n < RING) ring_n++;
  int old = (ring_n < RING) ? 0 : (ring_i+1)%RING;     /* oldest snapshot (~4.5 s ago once the ring is full) */
  ring_i=(ring_i+1)%RING;
  if (dbdirty){ write_db(p_db); dbdirty=0; }
  char tmp[512]; snprintf(tmp,sizeof tmp,"%s.tmp",p_all); FILE *o=fopen(tmp,"w"); if (!o) return;
  int nb[NBUS]={0}; for (int b=0;b<NBUS;b++) for (int id=0;id<MAXID;id++) nb[b]+=seen[b][id];
  fprintf(o,"{\"T\":%ld,\"DBV\":%d,\"NB\":[%d,%d,%d,%d],\"BUSES\":",t,dbv,nb[0],nb[1],nb[2],nb[3]);
  jstr(o,bus_list); fprintf(o,",\"BF\":[%ld,%ld,%ld,%ld]",busframes[0],busframes[1],busframes[2],busframes[3]);
  int cf=candb_fam();
  fprintf(o,",\"CAR\":{\"label\":"); jstr(o,car_label); fprintf(o,",\"fam\":\"%s\",\"code\":",car_fam<0?"?":famname[car_fam]); jstr(o,car_code);
  fprintf(o,",\"candb\":"); jstr(o,car_candb); fprintf(o,",\"candbfam\":\"%s\",\"framefam\":\"%s\",\"famn\":[%d,%d,%d],\"q\":",
          cf<0?"?":famname[cf], family()<0?"?":famname[family()], fam_n[0],fam_n[1],fam_n[2]); jstr(o,car_q);
  fprintf(o,",\"src\":"); jstr(o,car_src); fputc('}',o);
  fprintf(o,",\"REC\":{\"on\":%d,\"paused\":%d,\"active\":%d,\"path\":",rec!=NULL,rec_paused,rec_active);
  jstr(o,recpath); fprintf(o,",\"bytes\":%ld,\"frames\":%ld,\"secs\":%ld,\"part\":%d,\"bf\":[%ld,%ld,%ld,%ld],\"bps\":%.0f,\"free_mb\":%ld,\"err\":",
          rec_bytes,rec_frames,rec_active?(now-rec_t0)/1000:0,rec_part,rec_busfr[0],rec_busfr[1],rec_busfr[2],rec_busfr[3],rec_bps,rec_free_mb);
  jstr(o,recerr); fprintf(o,"},\"R\":["); int first=1;
  for (int b=0;b<NBUS;b++) for (int id=0;id<MAXID;id++) if (seen[b][id]){
    build_key(b,id);
    long dt = now - ring_t[old]; double rate;
    long dc = cnt[b][id] - ring_c[old][b][id];
    if (dt >= 1000) rate = dc*1000.0/dt;
    else rate = (now>tfirst[b][id]) ? (cnt[b][id]-1)*1000.0/(now-tfirst[b][id]+1) : 0;
    int mask=0; for (int k=0;k<8;k++) if (tchg[b][id][k]>=0 && now-tchg[b][id][k] <= 2000) mask|=1<<k;
    short bi=kbest[b][id];
    fprintf(o,"%s[%d,\"%03X\",%d,%ld,%.1f,%ld,\"",first?"":",",b,id,lastlen[b][id],cnt[b][id],rate,now-tlast[b][id]); first=0;
    for (int k=0;k<lastlen[b][id];k++) fprintf(o,"%02X",last[b][id][k]);
    fprintf(o,"\",%d,%ld,",mask,tlastchg[b][id]>=0?now-tlastchg[b][id]:-1L);
    jstr(o,bi>=0?BEST[bi].label:"unknown"); fputc(',',o); jstr(o,bi>=0?BEST[bi].conf:"L"); fprintf(o,",%d,[",bi>=0?BEST[bi].conflict:0);
    for (int k=0;k<nksig[b][id];k++){ double v; if (k) fputc(',',o);
      if (eval_sig(&SIGS[ksig[b][id][k]], last[b][id], lastlen[b][id], &v)) fprintf(o,"%.6g",v); else fputs("null",o); }
    fprintf(o,"]]"); }
  fprintf(o,"]}\n"); fclose(o); rename(tmp,p_all);
}

/* ---------------------------------------------------------------- charging curve (d)
 * Kept here (not in QML) so the curve survives page changes and costs the car's interpreter-only JS nothing.
 * Charging = pack power < -0.5 kW (BATT_KW, + = discharge) for >= 20 s while not moving (speed <= 1 km/h or unknown).
 * A session ends 60 s after the last charging sample; a new session (bins cleared) starts if the previous one ended
 * more than 5 min ago. Per 0.5 % display-SoC bin: mean battery-side kW. -> /tmp/.ndg_chg.json (NDG_CHGJSON), written
 * at most every 2 s and only when something changed:
 *   {"T":ms,"ON":0|1,"SECS":s,"SOC0":%,"SOC":%,"KWH":kWh into the pack,"PK":peak kW,"N":bins,"P":[[soc,kW],...]}  */
static const char *p_chg = "/tmp/.ndg_chg.json";
#define CHGBINS 201
static struct { int on, any, dirty; long tneg, tlast, tstart, tprev, twrite; double soc0, wh, pk, sum[CHGBINS]; int n[CHGBINS]; } CH = { .tneg=-1, .tlast=-1000000, .tprev=-1 };
static void chg_sample(void){
  long t = now_ms(); if (!ok(SOC) || !ok(BATT_KW)) return;
  double p = fv[BATT_KW]; int sg = out_map(SPD); int moving = sg >= 0 && fv[sg] > 1.0;
  int cand = p < -0.5 && !moving;
  if (!cand){ CH.tneg = -1; if (CH.on && t - CH.tlast > 60000){ CH.on = 0; CH.dirty = 1; } CH.tprev = -1; return; }
  if (CH.tneg < 0) CH.tneg = t;
  if (!CH.on){
    if (t - CH.tneg < 20000) return;
    if (!CH.any || t - CH.tlast > 300000){ memset(CH.sum,0,sizeof CH.sum); memset(CH.n,0,sizeof CH.n);
      CH.tstart = CH.tneg; CH.soc0 = fv[SOC]; CH.wh = 0; CH.pk = 0; }
    CH.on = 1; CH.any = 1; }
  int b = (int)(fv[SOC]*2 + 0.5); if (b < 0) b = 0; if (b >= CHGBINS) b = CHGBINS-1;
  CH.sum[b] += -p; CH.n[b]++; if (-p > CH.pk) CH.pk = -p;
  if (CH.tprev >= 0){ long dt = t - CH.tprev; if (dt > 0 && dt < 5000) CH.wh += -p * dt / 3600.0; }
  CH.tprev = t; CH.tlast = t; CH.dirty = 1; }
static void chg_write(int force){
  long t = now_ms(); if (!CH.any || !CH.dirty || (!force && t - CH.twrite < 2000)) return;
  char tmp[300]; snprintf(tmp,sizeof tmp,"%s.tmp",p_chg); FILE *o=fopen(tmp,"w"); if (!o) return;
  int nb=0; for (int b=0;b<CHGBINS;b++) nb += CH.n[b]>0;
  fprintf(o,"{\"T\":%ld,\"ON\":%d,\"SECS\":%ld,\"SOC0\":%.1f,\"SOC\":%.1f,\"KWH\":%.2f,\"PK\":%.1f,\"N\":%d,\"P\":[",
          t, CH.on, (CH.tlast-CH.tstart)/1000, CH.soc0, ok(SOC)?fv[SOC]:-1.0, CH.wh/1000.0, CH.pk, nb);
  for (int b=0,k=0;b<CHGBINS;b++) if (CH.n[b]) fprintf(o,"%s[%.1f,%.2f]",k++?",":"",b*0.5,CH.sum[b]/CH.n[b]);
  fprintf(o,"]}\n"); fclose(o); rename(tmp,p_chg); CH.dirty=0; CH.twrite=t; }

/* FAST feed power block (d), appended to /tmp/.ndg_fast.json as "p":{...} (~150 B, written every 100 ms):
 *  ok 1 = pack values fresh (< 3 s) | kw pack kW (+ out / - in) | v V | a A | mkw motor kW (can1 0x524 10 Hz if fresh, else
 *  0x57D) | rkw regen kW (= -motor when < 0, else 0) | ckw charging kW into the pack (0 when not charging) | ct charge type
 *  0 none / 1 AC / 2 DC (DC = 0x56A CF_Bms_FstCha or > 12 kW) | clw climate W (A/C + PTC, selected source) | hw heater W |
 *  ldw 12 V system (LDC) W. Unknown numbers are 0 with ok/age telling freshness; the slow JSON keeps the _OK/_SRC detail.
 * ap accelerator raw (can1 0x200 B4) | brk driver braking 0/1 (can1 0x394 B6 bit 7); -1 = not seen yet (N Sound).
 *  prnd gear selector raw (can1 0x490 B2 >> 4: 1 P, 2 R, 0 D, 3 N by the pattern; theory), -1 = not seen. */
static double fv0(int f){ int g = out_map(f); return g >= 0 ? fv[g] : 0.0; }
static void fast_power(FILE *o){
  int pok = fresh(BATT_KW); double bkw = ok(BATT_KW) ? fv[BATT_KW] : 0.0;
  double mkw = fresh(KW1) ? fv[KW1] : fv0(KW);
  int sg = out_map(SPD); int moving = sg >= 0 && fv[sg] > 1.0;
  int chg = pok && !moving && bkw < -0.5 && (CH.on || (ok(CHG) && fv[CHG] == 1));
  int ct = chg ? ((ok(CHGQ) && fv[CHGQ] == 1) || bkw < -12.0 ? 2 : 1) : 0;
  double clw = fv0(ACW) + fv0(PTCW), hw = ok(BT_HEATER) ? fv[BT_HEATER] : 0.0;
  fprintf(o,"{\"ok\":%d,\"kw\":%.2f,\"v\":%.1f,\"a\":%.1f,\"mkw\":%.1f,\"rkw\":%.1f,\"ckw\":%.2f,\"ct\":%d,\"clw\":%.0f,\"hw\":%.0f,\"ldw\":%.0f,"
            "\"okw\":%.2f,\"ook\":%d,\"dlk\":%.2f,\"rgl\":%d,\"tq\":%.1f,\"ap\":%d,\"brk\":%d,\"prnd\":%d}",
          pok, bkw, ok(BATT_V)?fv[BATT_V]:0.0, ok(BATT_A)?fv[BATT_A]:0.0, mkw, mkw < 0 ? -mkw : 0.0, chg ? -bkw : 0.0, ct, clw, hw, fv0(LDCW),
          ok(OTHER_KW)?fv[OTHER_KW]:0.0, ok(OTHER_KW) && now_ms()-ft[OTHER_KW] <= C1_FRESH_MS, ok(DLOSS_KW)?fv[DLOSS_KW]:0.0,
          ok(REGEN_LVL)?(int)fv[REGEN_LVL]:-1, ok(MOTOR_NM)?fv[MOTOR_NM]:0.0, F.ok_ap?F.ap:-1, F.ok_brk?F.brk:-1, F.ok_prnd?F.prnd:-1); }

/* POWER ACCOUNTING (e, FIELDS.md "Power accounting"). At every 0x595 frame:
 *   known = motor kW (0x524, else 0x57D) + (A/C + PTC [selected source] + LDC + battery heater) / 1000
 *   (the chiller is NOT added: 0x135 is the battery's share of the same A/C compressor power, already in A/C)
 *   OTHER_KW = BATT_KW - known, smoothed (EMA, tau 3 s: 0x595 lags 0x524 by ~0.1 s and the can0 parts are on-change).
 * Measured over 8 recordings: parked / idle / battery heating = -0.02 kW (+-0.05): nothing is missing; driving it
 * grows with load and speed (drivetrain/inverter losses not in the motor figure). DLOSS_KW = that model, fitted on 4727 s of
 * driving (4273 s, 6 drives): 0.20 + 0.293*sqrt(motor+) + 0.0076*motor+ - 0.032*regen + 0.0148*km/h (0 when standing
 * still; rms 0.37 kW against the smoothed OTHER_KW), same smoothing, so OTHER_KW - DLOSS_KW
 * is what would hint at a genuinely missing consumer. While AC/DC charging OTHER_KW = -(charger power into the HV bus). */
static double oth_ema, dl_ema; static long oth_t = -1;
static void other_sample(void){
  long t = now_ms(); int a = out_map(ACW), p = out_map(PTCW);
  double m;
  if (fresh(KW1)) m = fv[KW1]; else if (ok(KW)) m = fv[KW]; else return;
  if (a < 0 || !ok(LDCW) || !ok(BATT_KW)) return;
  double known = m + (fv[a] + (p >= 0 ? fv[p] : 0.0) + fv[LDCW] + (ok(BT_HEATER) ? fv[BT_HEATER] : 0.0)) / 1000.0;
  double r = fv[BATT_KW] - known;
  int sg = out_map(SPD); double spd = sg >= 0 ? fv[sg] : 0.0;
  double dl = 0.0;
  if (spd > 0.5) { double mp = m > 0 ? m : 0.0, q = mp;               /* q = sqrt(mp), Newton (no libm) */
    if (mp > 0){ q = mp > 1 ? mp : 1; for (int k = 0; k < 20; k++) q = 0.5*(q + mp/q); }
    dl = 0.20 + 0.293*q + 0.0076*mp - 0.032*(m < 0 ? -m : 0.0) + 0.0148*spd; if (dl < 0) dl = 0; }
  long dt = t - oth_t;
  if (oth_t < 0 || dt > 5000 || dt < 0){ oth_ema = r; dl_ema = dl; }
  else { double al = dt / (3000.0 + dt); oth_ema += al*(r - oth_ema); dl_ema += al*(dl - dl_ema); }
  oth_t = t;
  put(OTHER_KW, ((long)(oth_ema*100 + (oth_ema >= 0 ? 0.5 : -0.5)))/100.0, "pack-minus-known");
  put(DLOSS_KW, ((long)(dl_ema*100 + 0.5))/100.0, "model"); }

/* CYCLING HISTORY (e) for the Climate page: one sample per 2 s slot (max level seen in the slot), last TH_N slots,
 * in "TH" of the state JSON as strings of '0'..'9', oldest first: {"dt":2,"n":k,"ac":"..","ptc":"..","bh":"..","pump":".."}
 * levels: ac = A/C compressor (0 off, 1 + W/500), ptc = cabin PTC (1 + W/700), bh = battery heater (1 + W/700),
 * pump = battery coolant pump COOL_ACT (1 + raw/32: 104 -> 4, 145 -> 5). Clamped to 9. ~500 B; costs the QML one parse. */
#define TH_N 120
#define TH_MS 2000L
static char th_s[4][TH_N]; static int th_n, th_head, th_cur[4]; static long th_slot = -1;
static int th_lvl(double v, double sc){ if (!(v > 0)) return 0; int l = 1 + (int)(v / sc); return l > 9 ? 9 : l; }
static void th_sample(void){
  long t = now_ms(), sl = t / TH_MS;
  int a = out_map(ACW), p = out_map(PTCW);
  int lv[4] = { th_lvl(a >= 0 ? fv[a] : 0.0, 500), th_lvl(p >= 0 ? fv[p] : 0.0, 700),
                th_lvl(ok(BT_HEATER) ? fv[BT_HEATER] : 0.0, 700), th_lvl(ok(COOL_ACT) ? fv[COOL_ACT] : 0.0, 32) };
  if (ok(AC_RPM) && fv[AC_RPM] > 0 && lv[0] == 0) lv[0] = 1;
  if (th_slot < 0) th_slot = sl;
  if (sl != th_slot){
    long gap = sl - th_slot; if (gap > TH_N || gap < 0) gap = TH_N;
    for (long k = 0; k < gap; k++){                      /* the finished slot, then '0' for slots without frames */
      for (int j = 0; j < 4; j++) th_s[j][th_head] = (char)('0' + (k == 0 ? th_cur[j] : 0));
      th_head = (th_head + 1) % TH_N; if (th_n < TH_N) th_n++; }
    for (int j = 0; j < 4; j++) th_cur[j] = 0;
    th_slot = sl; }
  for (int j = 0; j < 4; j++) if (lv[j] > th_cur[j]) th_cur[j] = lv[j];
  /* on/off flags, written when they change (or every 2 s) so _AGE stays meaningful */
  { static long tf; int acon = ok(AC_RPM) ? fv[AC_RPM] > 0 : (a >= 0 && fv[a] > 0), ptcon = p >= 0 && fv[p] > 0;
    if ((a >= 0 || ok(AC_RPM)) && (!ok(AC_ON) || (int)fv[AC_ON] != acon || t - tf >= 2000)) put(AC_ON, acon, ok(AC_RPM) ? "can1:5F6" : fsrc[a]);
    if (p >= 0 && (!ok(PTC_ON) || (int)fv[PTC_ON] != ptcon || t - tf >= 2000)) put(PTC_ON, ptcon, fsrc[p]);
    if (t - tf >= 2000) tf = t; } }
static void th_json(FILE *o){
  static const char *nm[4] = {"ac","ptc","bh","pump"};
  fprintf(o,",\"TH\":{\"dt\":%ld,\"n\":%d", TH_MS/1000, th_n);
  for (int j = 0; j < 4; j++){ fprintf(o,",\"%s\":\"",nm[j]);
    for (int k = 0; k < th_n; k++) fputc(th_s[j][(th_head - th_n + k + TH_N) % TH_N], o);
    fputc('"', o); }
  fputc('}', o); }

/* FAST feed timing (N Sound latency): besides the 100 ms timer, the feed is rewritten as soon as a drive-input
   frame arrives (can1 0x200 pedal, 0x201 torque, 0x202 regen, 0x394 brake, 0x4F1 speed; all 10 Hz), at most every 25 ms,
   so a reader sees a new value ~0-25 ms after the frame instead of 0-100 ms. */
static long g_fast_last = -1000;
static void handle(int i, uint32_t id, int eff, const uint8_t *d, int len){
  store(i,id,eff,d,len); rec_frame(i,id,eff,d,len); decode(i,id,eff,d,len); th_sample();
  if (i == 1 && !eff && (id == 0x200 || id == 0x201 || id == 0x202 || id == 0x394 || id == 0x4F1)){
    long t = now_ms(); if (t - g_fast_last >= 25){ g_fast_last = t; write_fast(); } } }
static void tick(const char *state, long t){ read_srcconf(); read_carconf(); car_eval(); rec_tick(); write_state(state,t); write_all(t); adas_tick(); chg_write(0); }

/* ---------------------------------------------------------------- capture-file parsing (replay modes) */
static int parse_line(const char *line, long *t, int *i, uint32_t *id, int *eff, uint8_t *d, int *len){
  char ifn[16]; char idh[16]; int n=0;
  if (line[0]=='#') return 0;
  if (sscanf(line,"%ld %15s %15s %d%n",t,ifn,idh,len,&n) < 4) return 0;
  if (*len<0||*len>8) return 0;
  memset(d,0,8); const char *p=line+n; int k;
  for (k=0;k<*len;k++){ unsigned b; int m; if (sscanf(p," %2x%n",&b,&m)!=1) break; d[k]=(uint8_t)b; p+=m; }
  if (k!=*len) return 0;
  *id=(uint32_t)strtoul(idh,NULL,16); *eff = strlen(idh)>3 || *id>0x7ff;
  *i = (!strncmp(ifn,"can",3) && ifn[3]>='0' && ifn[3]<='9' && !ifn[4]) ? ifn[3]-'0' : 0;   /* canN -> N */
  if (*i >= NBUS) return 0;
  return 1; }

static int replay(const char *capf, const char *state){
  FILE *in=fopen(capf,"r"); if (!in){ perror(capf); return 1; }
  char line[512]; long t=0; vclock=0;
  long t_; int i; uint32_t id; int eff, len; uint8_t d[8];
  long last_at=0;
  while (fgets(line,sizeof line,in)){
    if (line[0]=='#' && replay_epoch<0){ char *e=strstr(line,"epoch="); if (e) replay_epoch=atol(e+6); }
    if (!parse_line(line,&t_,&i,&id,&eff,d,&len)) continue;
    t=t_; vclock=t; store(i,id,eff,d,len); decode(i,id,eff,d,len); th_sample();
    if (t-last_at>=250){ last_at=t; adas_tick(); }
  }
  adas_tick();
  fclose(in); snprintf(bus_list,sizeof bus_list,"replay"); read_srcconf(); read_carconf(); car_eval(); write_state(state,t); write_all(t); chg_write(1); write_fast(); return 0;
}

/* --timeline: offline analysis (host only). Same decoder; prints one TSV row per <step_ms> of capture time with every
 * field's value (blank if never seen, value+"~" if older than 3 s = stale). Never opens a socket. */
static int timeline(const char *capf, long step){
  FILE *in=fopen(capf,"r"); if (!in){ perror(capf); return 1; }
  char line[512]; long t_, next=0; int i; uint32_t id; int eff, len; uint8_t d[8]; vclock=0;
  printf("t_s"); for (int f=0;f<NFLD;f++) printf("\t%s",fname[f]); printf("\n");
  while (fgets(line,sizeof line,in)){
    if (!parse_line(line,&t_,&i,&id,&eff,d,&len)) continue;
    while (t_ >= next){ vclock=next; printf("%.1f",next/1000.0);
      for (int f=0;f<NFLD;f++){ if (!fset[f]) { printf("\t"); continue; }
        printf("\t%g%s",fv[f], next-ft[f] > 3000 ? "~" : ""); }
      printf("\n"); next += step; }
    vclock=t_; decode(i,id,eff,d,len); th_sample();
  }
  fclose(in); return 0; }

static void msleep(long ms){ if (ms<=0) return; struct timespec r={ms/1000,(ms%1000)*1000000L}; nanosleep(&r,NULL); }
static int replay_live(const char *capf, const char *state, long loops){
  long t0=now_ms(), lastw=0, base=0;
  snprintf(bus_list,sizeof bus_list,"replay");
  tick(state, 0);
  for (long L=0; loops==0 || L<loops; L++){
    FILE *in=fopen(capf,"r"); if (!in){ perror(capf); return 1; }
    char line[512]; long t_, tmax=0; int i; uint32_t id; int eff, len; uint8_t d[8];
    while (fgets(line,sizeof line,in)){
      if (!parse_line(line,&t_,&i,&id,&eff,d,&len)) continue;
      if (t_>tmax) tmax=t_;
      for (;;){ long due = t0 + base + t_; long now=now_ms();
        if (now-lastw >= 500){ lastw=now; tick(state, now-t0); }
        { static long lastf; if (now-lastf >= 100){ lastf=now; write_fast(); } }   /* replay-live: fast feed too (VM tests) */
        if (now >= due) break; msleep(due-now < 50 ? due-now : 50); }
      handle(i,id,eff,d,len);
    }
    fclose(in); base += tmax + 100;
  }
  tick(state, now_ms()-t0); return 0;
}

/* ---------------------------------------------------------------- live receive-only path */
static int open_rx(const char *ifn){
  int s = socket(PF_CAN, SOCK_RAW, CAN_RAW); if (s < 0) return -1;
  struct ifreq ifr; memset(&ifr,0,sizeof ifr); strncpy(ifr.ifr_name, ifn, IFNAMSIZ-1);
  if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) { close(s); return -1; }          /* GET index only (read-only ioctl) */
  struct sockaddr_can a; memset(&a,0,sizeof a); a.can_family = AF_CAN; a.can_ifindex = ifr.ifr_ifindex;
  if (bind(s, (struct sockaddr*)&a, sizeof a) < 0) { close(s); return -1; }
  return s;
}

/* every receive-capable CAN interface present: /sys/class/net/canN, N = 0..NBUS-1 (read-only directory listing) */
static int enum_buses(int fd[NBUS]){
  int n=0; for (int i=0;i<NBUS;i++) fd[i]=-1;
  DIR *d=opendir("/sys/class/net"); struct dirent *e;
  if (d){ while ((e=readdir(d))){
      const char *nm=e->d_name;
      if (strncmp(nm,"can",3) || nm[3]<'0' || nm[3]>'9' || nm[4]) continue;
      int i=nm[3]-'0'; if (i>=NBUS || fd[i]>=0) continue;
      fd[i]=open_rx(nm);
      fprintf(stderr,"ndg_canrx: %s %s\n", nm, fd[i]>=0?"listening (rx-only)":"unavailable");
      if (fd[i]>=0){ n++; snprintf(bus_list+strlen(bus_list),sizeof bus_list-strlen(bus_list),"%s%.8s",bus_list[0]?",":"",nm); } }
    closedir(d); }
  if (!n) for (int i=0;i<2;i++){                     /* no sysfs listing: fall back to the two known names */
    char nm[8]; snprintf(nm,sizeof nm,"can%d",i); fd[i]=open_rx(nm);
    fprintf(stderr,"ndg_canrx: %s %s (fallback)\n", nm, fd[i]>=0?"listening (rx-only)":"unavailable");
    if (fd[i]>=0){ n++; snprintf(bus_list+strlen(bus_list),sizeof bus_list-strlen(bus_list),"%s%.8s",bus_list[0]?",":"",nm); } }
  return n; }

int main(int argc, char **argv){
  if (getenv("NDG_CANALL")) p_all=getenv("NDG_CANALL");
  if (getenv("NDG_CANDB")) p_db=getenv("NDG_CANDB");
  if (getenv("NDG_CANREC")) p_recflag=getenv("NDG_CANREC");
  if (getenv("NDG_SRCCONF")) p_srcconf=getenv("NDG_SRCCONF");
  if (getenv("NDG_CARCONF")) p_carconf=getenv("NDG_CARCONF");
  if (getenv("NDG_CANRECPAUSE")) p_recpause=getenv("NDG_CANRECPAUSE");
  if (getenv("NDG_RECMAX")) rec_max=atol(getenv("NDG_RECMAX"));
  if (getenv("NDG_CHGJSON")) p_chg=getenv("NDG_CHGJSON");
  if (getenv("NDG_FAST")) p_fast=getenv("NDG_FAST");
  if (argc == 2 && !strcmp(argv[1],"--dump-db")) { dump_db(); return 0; }
  if (argc == 4 && !strcmp(argv[1],"--replay")) return replay(argv[2], argv[3]);
  if (argc == 4 && !strcmp(argv[1],"--timeline")) return timeline(argv[2], atol(argv[3]));
  if ((argc == 4 || argc == 5) && !strcmp(argv[1],"--replay-live")) return replay_live(argv[2], argv[3], argc==5?atol(argv[4]):0);
  if (argc < 4) { fprintf(stderr,"usage: %s state.json capture|- secs\n       %s --replay capture state.json\n"
                  "       %s --replay-live capture state.json [loops]\n       %s --dump-db\n",argv[0],argv[0],argv[0],argv[0]); return 2; }
  const char *state=argv[1], *capf=argv[2]; long capsec=atol(argv[3]);
  int fd[NBUS];
  if (enum_buses(fd) == 0) return 1;
  fprintf(stderr,"ndg_canrx: buses %s\n", bus_list);
  FILE *cap = (strcmp(capf,"-") && capsec>0) ? fopen(capf,"w") : NULL;
  long t0=now_ms(), lastw=0;
  tick(state, 0);                                    /* start the always-on recording before the first frame */
  for(;;){
    fd_set r; FD_ZERO(&r); int mx=-1;
    for (int i=0;i<NBUS;i++) if (fd[i]>=0){ FD_SET(fd[i],&r); if (fd[i]>mx) mx=fd[i]; }
    struct timeval tv={0,100000}; /* c: 250 ms state cadence (live steering on the Speed page) */
    if (select(mx+1,&r,NULL,NULL,&tv) > 0){
      for (int i=0;i<NBUS;i++){
        if (fd[i]<0 || !FD_ISSET(fd[i],&r)) continue;
        struct can_frame f; ssize_t n = recv(fd[i], &f, sizeof f, 0);
        if (n != (ssize_t)sizeof f) continue;
        if (f.can_id & (CAN_RTR_FLAG|CAN_ERR_FLAG)) continue;
        int eff = (f.can_id & CAN_EFF_FLAG) != 0;
        uint32_t id = eff ? (f.can_id & CAN_EFF_MASK) : (f.can_id & CAN_SFF_MASK);
        int len = f.can_dlc>8?8:f.can_dlc;
        if (cap && now_ms()-t0 < capsec*1000){
          if (eff) fprintf(cap,"%ld can%d %08X %d", now_ms()-t0, i, id, len);
          else     fprintf(cap,"%ld can%d %03X %d", now_ms()-t0, i, id, len);
          for (int k=0;k<len;k++) fprintf(cap," %02X", f.data[k]); fputc('\n',cap);
        } else if (cap){ fclose(cap); cap=NULL; }
        handle(i, id, eff, f.data, len);
      }
    }
    long t=now_ms();
    if (t-lastw >= 250){ lastw=t; tick(state, t-t0); }
    if (t - g_fast_last >= 100){ g_fast_last = t; write_fast(); }
  }
}
