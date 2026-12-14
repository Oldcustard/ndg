/*
 * ev_aa_model_shim.c  --  Android Auto EV VehicleEnergyModel injector (RAM-only)
 * ---------------------------------------------------------------------------
 * Hyundai Inster EV, Gen5W S5W_L firmware 260128, x86-64, glibc-2.25.
 * Authorised research on the owner's own head unit.
 *
 * WHAT IT DOES
 *   Makes Google Maps on Android Auto do EV trip-range + charge-stop planning by
 *   feeding it a "VehicleEnergyModel" as SensorBatch field 23. Our GAL receiver
 *   (libreceiver-lib.so, AAP 1.5) predates that schema: SensorBatch stops at
 *   field 22 and SensorType_IsValid rejects type 23. RAM-only port of the
 *   egmp-aa-ev-feat receiver patch.
 *
 * HOW IT LOADS (v2)
 *   Primary: ndg_inject dlopen()s this .so into the ALREADY-RUNNING AppProjection
 *   (no restart). The on-car LD_PRELOAD route never worked: the app launcher
 *   ignores /tmp/session_appmgr.env. The constructor resolves libreceiver-lib,
 *   validates every landmark, then swaps 5 pointers. Each swap checks the
 *   current value first, keeps it, and can be undone ('disarm'):
 *
 *     slot (libreceiver-lib vaddr)          original                       hook
 *     GOT   0x416bd0 JUMP_SLOT              SensorType_IsValid   0x1146b0  hk_isvalid
 *     GOT   0x4181e0 JUMP_SLOT              SensorSource::handleSensorRequest 0xde9f0  hk_hsr
 *     vtbl  0x40a8e8 _ZTV12SensorSource[0]  ~SensorSource (D1)   0xe0ad0   hk_d1
 *     vtbl  0x40a8f0 _ZTV12SensorSource[1]  ~SensorSource (D0)   0xe0b60   hk_d0
 *     vtbl  0x40a920 _ZTV12SensorSource[7]  SensorSource::addDiscoveryInfo 0xdad10 hk_adi
 *
 *   Why these slots (validated against libreceiver-lib sha256 124796e1...):
 *     - handleSensorRequest has exactly ONE caller, SensorSource::routeMessage
 *       @0xe0117 `call ce680 <...@plt>` -> `jmp *0x4181e0`. Not virtual, not
 *       imported by any other DSO.
 *     - SensorType_IsValid is called only through its PLT (0x416bd0), from the
 *       three Merge*FromCodedStream parsers (SensorSourceService_Sensor @0x168ecd,
 *       SensorRequest @0x170ff2, SensorError @0x171624). Hooking the GOT means
 *       no text-page write at all (v1 patched `cmp $0x15` in .text).
 *     - addDiscoveryInfo is only reached via the vtable (no PLT reloc). It walks
 *       the supported-sensor std::set at this+0x28 and copies each int into
 *       SensorSourceService.sensors (no IsValid check). Hooking it lets us add 23
 *       to the set right BEFORE the discovery response is built, so the FIRST
 *       connection after load advertises it (v1 added it only after the first
 *       SensorRequest, which is after discovery -> needed a replug).
 *     - SensorSource is a single class (no subclasses). liblinux-head-unit builds
 *       it inline in CAndroidAutoMain::init (new 0x3b0, vptr = _ZTV+0x10 via its
 *       GOT 0x29ee58 -> our vtable). Hooking D0/D1 lets us forget the object
 *       before it is freed, so the sender never touches a dead SensorSource.
 *   GOT and vtable are in PT_GNU_RELRO (BIND_NOW) -> mapped r--. We mprotect
 *   the one page RW, do one aligned 8-byte store, then restore the page's
 *   original protection (read from /proc/self/maps).
 *
 *   LD_PRELOAD still works (same code path): with preload, libreceiver-lib is
 *   already mapped and relocated when our constructor runs; if not, the worker
 *   retries arming every second.
 *
 * WHAT THE HOOKS DO
 *   hk_isvalid : type 23 -> valid; everything else -> original.
 *   hk_adi     : (receiver thread, before discovery is built) insert 23 into the
 *                live supported-sensor set; optionally add FuelType ELECTRIC(10)
 *                and EV connector types if the head unit left them empty; then
 *                call the original. Remembers `this` as the live SensorSource.
 *   hk_hsr     : type 23 -> sendSensorResponse(this, SUCCESS) and return 0;
 *                everything else -> original.
 *   hk_d0/d1   : forget `this` if it is the live SensorSource, then original.
 *   worker     : every 5 s, while the sensor channel is open (this+0x08 != 0,
 *                the same gate sendSensorBatch uses), hand-marshal the energy
 *                model and push it via MessageRouter::queueOutgoing (copies the
 *                buffer; the caller frees -- same as sendSensorBatch).
 *
 * DATA: passive. SoC from session D-Bus
 *   com.lge.hkmc.avn.appfunc.appphev /PhevInterface get_bat_state  (dbus-send).
 *   current_energy_wh = SoC% * capacity. NO CAN, no MICOM, nothing written to disk.
 *
 * CONTROL (RAM): FIFO /tmp/ev_aa_model.cmd   status | arm | disarm | reload | soc N
 *   CONFIG: /tmp/ev_aa_model.conf (KEY=VALUE; env vars too, for the preload case)
 *     EV_AA_CAPACITY_WH  EV_AA_SOC  EV_AA_ROAD_A  EV_AA_OUTSIDE_TEMP
 *     EV_AA_DBUS_ADDR    EV_AA_DBUS_SEND  EV_AA_AUTOARM(1)  EV_AA_FUEL_FIX(1)
 *     EV_AA_CONNECTORS (default "2,5" = MENNEKES/Type2 + COMBO_2/CCS2, only
 *     used if the head unit advertises none; "0" disables)
 *   LOG: /tmp/ev_aa_model.log (fallback /run/ndg_ev/ev_aa_model.log)
 *
 * The .so is never dlclose()d: after 'disarm' it stays mapped but inert, so a
 * thread that was inside a hook at that moment still returns safely.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))

/* ------------------------------------------------ libreceiver-lib landmarks */
#define RVA_ISVALID   0x1146b0UL   /* _Z18SensorType_IsValidi                        */
#define RVA_SENDRESP  0x0de910UL   /* _ZN12SensorSource18sendSensorResponseEi        */
#define RVA_HSR       0x0de9f0UL   /* _ZN12SensorSource19handleSensorRequestERK13SensorRequest */
#define RVA_ADI       0x0dad10UL   /* _ZN12SensorSource16addDiscoveryInfoEP24ServiceDiscoveryResponse */
#define RVA_ROUTE     0x0e00b0UL   /* _ZN12SensorSource12routeMessageEhtRK10shared_ptrI8IoBufferE */
#define RVA_QOUT      0x0d33d0UL   /* _ZN13MessageRouter13queueOutgoingEhPvm          */
#define RVA_D1        0x0e0ad0UL   /* ~SensorSource complete (local, vtable[0])       */
#define RVA_D0        0x0e0b60UL   /* ~SensorSource deleting (local, vtable[1])       */
#define RVA_VTBL      0x40a8d8UL   /* _ZTV12SensorSource                              */
#define RVA_VPTR      (RVA_VTBL + 0x10)
#define SLOT_ISVALID  0x416bd0UL   /* .got JUMP_SLOT                                  */
#define SLOT_HSR      0x4181e0UL   /* .got JUMP_SLOT                                  */
#define SLOT_D1       0x40a8e8UL   /* vtable[0]                                       */
#define SLOT_D0       0x40a8f0UL   /* vtable[1]                                       */
#define SLOT_ROUTE    0x40a910UL   /* vtable[5]  (identity check only)                */
#define SLOT_ADI      0x40a920UL   /* vtable[7]                                       */

static const unsigned char PRO_HSR[16] = {0x41,0x55,0x41,0x54,0x55,0x48,0x89,0xf5,0x53,0x48,0x89,0xfb,0x48,0x81,0xec,0x58};
static const unsigned char PRO_ADI[16] = {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x55,0x48,0x89,0xfd,0x53,0x48,0x89,0xf3};
static const unsigned char PRO_ISV[26] = {0x48,0x83,0xec,0x18,0x83,0xef,0x01,0x64,0x48,0x8b,0x04,0x25,0x28,0x00,0x00,0x00,
                                          0x48,0x89,0x44,0x24,0x08,0x31,0xc0,0x83,0xff,0x15}; /* ..cmp $0x15,%edi */
static const unsigned char PRO_DTOR[16]= {0x53,0x48,0x89,0xfb,0x48,0x81,0xc7,0x88,0x03,0x00,0x00,0x48,0x83,0xec,0x10,0x64};
static const unsigned char PRO_SRESP[16]={0x41,0x54,0x41,0x89,0xf4,0x55,0x53,0x48,0x89,0xfb,0x48,0x83,0xec,0x50,0x64,0x48};
static const unsigned char PRO_QOUT[16] ={0x48,0x83,0xec,0x18,0x64,0x48,0x8b,0x04,0x25,0x28,0x00,0x00,0x00,0x48,0x89,0x44};

/* ------------------------------------------------------ SensorSource layout */
#define SS_OPEN_OFF     0x08   /* uint8 channel-open (ProtocolEndpointBase; onChannelClosed clears) */
#define SS_CHANNEL_OFF  0x09   /* uint8 channel id                                  */
#define SS_ROUTER_OFF   0x10   /* MessageRouter*                                    */
#define SS_SENSORS_HDR  0x28   /* std::set<int> header (root +8, leftmost +0x10, count +0x20) */
#define SS_FUEL_HDR     0x60   /* std::set<FuelType> header                         */
#define SS_CONN_VEC     0x88   /* std::vector<int> EV connector types (begin,end,cap) */
#define RBN_LEFT   0x10
#define RBN_RIGHT  0x18
#define RBN_VALUE  0x20
#define RB_NODE_SZ 0x28
#define HDR_ROOT   0x08
#define HDR_COUNT  0x20

#define SENSOR_VEHICLE_ENERGY_MODEL 23
#define FUEL_TYPE_ELECTRIC 10

/* ------------------------------------------------------------------ logging */
static FILE *g_log;
static char g_logpath[128];
static pthread_mutex_t g_log_mx = PTHREAD_MUTEX_INITIALIZER;
static void lg(const char *fmt, ...)
{
    if (!g_log) return;
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm; localtime_r(&ts.tv_sec, &tm);
    pthread_mutex_lock(&g_log_mx);
    if (ftell(g_log) > 512 * 1024) {               /* keep the RAM log bounded */
        if (ftruncate(fileno(g_log), 0) == 0) rewind(g_log);
        fprintf(g_log, "[log truncated at 512 KiB]\n");
    }
    fprintf(g_log, "[ev-aa %02d:%02d:%02d.%03ld] ", tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000);
    va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
    fputc('\n', g_log); fflush(g_log);
    pthread_mutex_unlock(&g_log_mx);
}

/* ---------------------------------------------------------------- tunables */
static int    g_cap_set = 0;          /* 1 = EV_AA_CAPACITY_WH given explicitly (wins over the car's BMS value) */
static int    g_curve_mode = -1;      /* EV_AA_CURVE: -1 auto (charging curve only on an Inster), 0 never, 1 always */
static int g_capacity_wh = 49000; /* energy per 100 DISPLAYED SoC % (level = displayed SoC x this). (thermal): was 46000
                                         (EVKX "0->100 % energy in"); measured on-car pack V x A per displayed % = ~500 Wh (55->49 %:
                                         2.996 kWh, 62->57.5 %: 2.274 kWh, edge to edge) and the BMS's own CR_Bms_EvEnergyCapa
                                         (can0 0x56D) = 48999 Wh -> 49000. With 46000 Maps under-stated the energy on board by ~6 %. */
static int    g_soc_override = -1;
static double g_road_a = 196.0, g_road_b = 0.0, g_road_c = 0.493;
static float  g_air_density = 1.225f, g_outside_temp = 15.0f;
static int    g_autoarm = 1, g_fuel_fix = 1;
static int    g_conn[8], g_nconn = 2;
static char   g_dbus_addr[256], g_dbus_send[128] = "dbus-send";

static void set_kv(const char *k, const char *v)
{
    if      (!strcmp(k, "EV_AA_CAPACITY_WH"))  { int x = atoi(v); if (x > 1000) { g_capacity_wh = x; g_cap_set = 1; } }
    else if (!strcmp(k, "EV_AA_CURVE"))        { g_curve_mode = !strcmp(v, "1") ? 1 : (!strcmp(v, "0") ? 0 : -1); }
    else if (!strcmp(k, "EV_AA_SOC"))          { int x = atoi(v); g_soc_override = (*v && x >= 0 && x <= 100) ? x : -1; }
    else if (!strcmp(k, "EV_AA_ROAD_A"))       g_road_a = atof(v);
    else if (!strcmp(k, "EV_AA_OUTSIDE_TEMP")) g_outside_temp = (float)atof(v);
    else if (!strcmp(k, "EV_AA_AUTOARM"))      g_autoarm = atoi(v);
    else if (!strcmp(k, "EV_AA_FUEL_FIX"))     g_fuel_fix = atoi(v);
    else if (!strcmp(k, "EV_AA_DBUS_ADDR"))    snprintf(g_dbus_addr, sizeof g_dbus_addr, "%s", v);
    else if (!strcmp(k, "EV_AA_DBUS_SEND"))    { if (*v) snprintf(g_dbus_send, sizeof g_dbus_send, "%s", v); }
    else if (!strcmp(k, "EV_AA_CONNECTORS")) {
        g_nconn = 0; const char *p = v;
        while (*p && g_nconn < 8) {
            int x = atoi(p);
            if ((x >= 1 && x <= 9) || x == 101) g_conn[g_nconn++] = x;
            while (*p && *p != ',') p++;
            if (*p == ',') p++;
        }
    }
}
static void load_config(void)
{
    static const char *keys[] = { "EV_AA_CAPACITY_WH","EV_AA_CURVE","EV_AA_SOC","EV_AA_ROAD_A","EV_AA_OUTSIDE_TEMP",
        "EV_AA_AUTOARM","EV_AA_FUEL_FIX","EV_AA_DBUS_ADDR","EV_AA_DBUS_SEND","EV_AA_CONNECTORS" };
    g_conn[0] = 2; g_conn[1] = 5; g_nconn = 2;     /* MENNEKES (Type 2) + COMBO_2 (CCS2) */
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) { const char *e = getenv(keys[i]); if (e) set_kv(keys[i], e); }
    if (!g_dbus_addr[0]) { const char *e = getenv("DBUS_SESSION_BUS_ADDRESS"); if (e) snprintf(g_dbus_addr, sizeof g_dbus_addr, "%s", e); }
    FILE *f = fopen("/tmp/ev_aa_model.conf", "r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            char *eq = strchr(line, '='); if (!eq || line[0] == '#') continue;
            *eq = 0; char *v = eq + 1;
            size_t n = strlen(v); if (n >= 2 && (v[0] == '\'' || v[0] == '"') && v[n-1] == v[0]) { v[n-1] = 0; v++; }
            set_kv(line, v);
        }
        fclose(f);
    }
    char cl[64] = "none"; size_t o = 0;
    for (int i = 0; i < g_nconn && o + 6 < sizeof cl; i++) o += snprintf(cl + o, sizeof cl - o, "%s%d", i ? "," : "", g_conn[i]);
    lg("config: capacity=%d Wh soc_override=%d road_a=%.1f N temp=%.1f C autoarm=%d fuel_fix=%d connectors_if_empty={%s} dbus_send=%s dbus_addr=%s",
       g_capacity_wh, g_soc_override, g_road_a, g_outside_temp, g_autoarm, g_fuel_fix, cl,
       g_dbus_send, g_dbus_addr[0] ? g_dbus_addr : "(inherited/none)");
}

/* ================================================================ protobuf */
typedef struct { unsigned char *b; size_t len, cap; } buf_t;
static void buf_init(buf_t *o){ o->cap=256; o->len=0; o->b=(unsigned char*)malloc(o->cap); }
static void buf_need(buf_t *o, size_t n){ if (o->len+n <= o->cap) return; while (o->len+n > o->cap) o->cap *= 2; o->b=(unsigned char*)realloc(o->b,o->cap); }
static void buf_u8(buf_t *o, unsigned char v){ buf_need(o,1); o->b[o->len++]=v; }
static void buf_varint(buf_t *o, uint64_t v){ buf_need(o,10); do { unsigned char x=v&0x7f; v>>=7; if (v) x|=0x80; o->b[o->len++]=x; } while (v); }
static void buf_tag(buf_t *o, int field, int wire){ buf_varint(o, ((uint64_t)field<<3)|wire); }
static void buf_i32f(buf_t *o, int field, float f){
    uint32_t bits; memcpy(&bits,&f,4); buf_tag(o,field,5); buf_need(o,4);
    o->b[o->len++]=bits&0xff; o->b[o->len++]=(bits>>8)&0xff; o->b[o->len++]=(bits>>16)&0xff; o->b[o->len++]=(bits>>24)&0xff;
}
static void buf_vfield(buf_t *o, int field, uint64_t v){ buf_tag(o,field,0); buf_varint(o,v); }
static void buf_msg(buf_t *o, int field, const buf_t *sub){
    buf_tag(o,field,2); buf_varint(o,sub->len); buf_need(o,sub->len); memcpy(o->b+o->len,sub->b,sub->len); o->len+=sub->len;
}
static void buf_free(buf_t *o){ free(o->b); o->b=NULL; }
static void emit_quantity_i(buf_t *p, int field, int value){ buf_t q; buf_init(&q); buf_vfield(&q,1,(uint64_t)(uint32_t)value); buf_msg(p,field,&q); buf_free(&q); }
static void emit_fquantity(buf_t *p, int field, float value){ buf_t q; buf_init(&q); buf_i32f(&q,1,value); buf_msg(p,field,&q); buf_free(&q); }

/* ---------------------------------------------------------------------------------------------------------------
 * VehicleEnergyModel = Google "Vehicle energy model v1.2" (maps.automotive.vehicle_energy_model; field numbers from the
 * public proto copy kangrio/CarService-AOSP proto/energy_model.proto + Open-HMG projection-ev-routing docs/ENERGY-MODEL.md):
 *   1 VehicleInfo { 2 mass_kilograms IWU, 3 battery_level_wh IWU, 4 battery_capacity_wh IWU, 6 reference_air_density f,
 *                   7 external_temp_celsius f, 9 peak_motor_power_watts u32, 10 maximum_charging_rate_watts u32 }
 *   2 RoadLoadForce { 1 constant FWU, 2 linear FWU, 3 quadratic FWU }                    (IWU/FWU = {1 mean, 2 stddev})
 *   4 MaxRegenPower { 1 repeated { 1 energy_level_wh, 2 regeneration_rate_watts } }
 *   8 ChargingCurves { 1 repeated ChargingCurveAtPower { 1 input_power_watts, 2 repeated { 1 energy_to_full_wh, 2 time_to_full_secs } } }
 * fix ("Unknown charge time" in Maps on-car): the old frame (ported from the E-GMP mod) sent the Ioniq 5 DC curve as
 * field 4 - that is MAX REGEN POWER, not charging - had NO field 8 (the charge-time tables), and sent a reserve-Wh number
 * as field 1.2, which is MASS (kg). Now: Inster mass, Inster regen limit, Inster charge-time tables for 9 charger powers.
 * Table order = Open-HMG's car-verified one: headroom descending (100 % .. 0.5 %), no (0,0) point.
 * --------------------------------------------------------------------------------------------------------------- */
#define INSTER_MASS_KG    1500      /* ~1.4 t kerb (49 kWh) + driver */
#define INSTER_MOTOR_W    85000     /* 84.5 kW motor (Long Range) */
#define INSTER_DC_PEAK_W  80000     /* EVKX: 80 kW peak at 56-60 % (49 kWh Long Range, 310 V) */
#define INSTER_OBC_W      10500     /* 10.5 kW on-board charger (11 kW AC) */
/* DC charger output (kW) per display-SoC %, 0..100: EVKX "Hyundai INSTER Long Range" charging curve (estimated from
   manufacturer data; 10-80 % = 30 m 55 s, 0-100 % = 65 min, 46.0 kWh in). EVKX applies ~5 % loss -> battery power =
   output x 0.95. Pasted by the maintainer. Replaces my earlier hand-made curve. */
static const unsigned char EVKX_KW[101] = { 15,68,69,70,71,71,71,72,72,72,72,73,73,73,73,73,73,74,74,74,74,74,74,74,74,75,75,75,75,75,75,75,75,76,76,76,76,76,76,76,76,77,77,77,77,77,78,78,78,78,79,79,79,79,79,79,80,80,80,80,80,76,76,76,76,77,68,68,68,68,68,43,42,42,41,40,33,32,32,31,30,25,25,24,24,24,23,23,23,23,22,22,22,21,21,19,17,16,13,11,8 };
#define INSTER_REF_WH 49000         /* the pack the EVKX curve / peak belong to (Long Range); other capacities are scaled */
static float car_accept_w(float soc, int capacity_wh){
    int i = (int)soc; if (i < 0) i = 0; if (i > 100) i = 100;
    float f = soc - (float)i, a = EVKX_KW[i], b = EVKX_KW[i < 100 ? i + 1 : 100];
    return (a + f * (b - a)) * 1000.0f * (float)capacity_wh / (float)INSTER_REF_WH; }   /* curve is for the Long Range; other packs scaled (estimate) */
/* battery-side power from a charger of <input_w> at <soc>: DC = min(input, car curve) x 0.95 (EVKX loss); AC =
   min(input, OBC) x 0.90, limited by the DC curve near full */
static float charge_w(int input_w, float soc, int capacity_wh){
    float car = car_accept_w(soc, capacity_wh);
    if (input_w > 22000) { float p = (float)input_w < car ? (float)input_w : car; return p * 0.95f; }
    float p = (input_w < INSTER_OBC_W ? input_w : INSTER_OBC_W) * 0.90f;
    if (p > car * 0.95f) p = car * 0.95f;
    return p; }
static const int CHG_INPUT_W[] = { 350000, 150000, 100000, 50000, 25000, 11000, 7400, 3700, 2300 };
static void emit_iwu(buf_t *p, int field, int mean){ emit_quantity_i(p, field, mean); }
/* with_curve = 0 (another car): no charging tables (field 8) and no maximum charging rate (1.10). We have the
 * Inster's curve only; Maps then shows the charge time as unknown instead of the Inster's. */
static void build_frame(unsigned char **out, size_t *outlen, int current_wh, int capacity_wh, float outside_temp, double road_a, int with_curve)
{
    if (current_wh < 1) current_wh = 1;              /* Maps drops the model if 1.3 is 0 */
    buf_t vi; buf_init(&vi);
    emit_iwu(&vi, 2, INSTER_MASS_KG);
    emit_iwu(&vi, 3, current_wh);
    emit_iwu(&vi, 4, capacity_wh);
    buf_i32f(&vi, 6, g_air_density);
    buf_i32f(&vi, 7, outside_temp);
    buf_vfield(&vi, 9, INSTER_MOTOR_W);
    if (with_curve) buf_vfield(&vi, 10, (uint64_t)(INSTER_DC_PEAK_W * (long)capacity_wh / INSTER_REF_WH));
    buf_t road; buf_init(&road);
    emit_fquantity(&road, 1, (float)road_a);
    emit_fquantity(&road, 2, (float)g_road_b);
    emit_fquantity(&road, 3, (float)g_road_c);
    /* 4: regen limit vs stored energy. On-car we saw -43 kW; assume 60 kW, tapering to 10 kW at full */
    buf_t regen; buf_init(&regen);
    static const int RG[][2] = { {0,60000},{85,60000},{90,45000},{95,25000},{100,10000} };
    for (int i = 0; i < (int)(sizeof RG / sizeof RG[0]); i++) { buf_t r; buf_init(&r);
        buf_vfield(&r, 1, (uint64_t)((long)RG[i][0] * capacity_wh / 100)); buf_vfield(&r, 2, (uint64_t)RG[i][1]);
        buf_msg(&regen, 1, &r); buf_free(&r); }
    /* 8.1 charge-time tables: for each charger power, (Wh still to full, seconds to full) at headroom 100..10 % (5 %),
       9..1 % (1 %), 0.5 %. Time = integral over SoC of (capacity/100 Wh per %) / battery power. */
    buf_t curves; buf_init(&curves);
    static float H[29]; int nh = 0;
    for (int h = 100; h >= 10; h -= 5) H[nh++] = (float)h;
    for (int h = 9; h >= 1; h--) H[nh++] = (float)h;
    H[nh++] = 0.5f;
    for (size_t c = 0; with_curve && c < sizeof CHG_INPUT_W / sizeof CHG_INPUT_W[0]; c++) {
        int in_w = CHG_INPUT_W[c];
        /* time_to_full(h) = sum over soc in [100-h, 100] in 0.1 % steps */
        buf_t row; buf_init(&row); buf_vfield(&row, 1, (uint64_t)in_w);
        for (int k = 0; k < nh; k++) {
            float h = H[k], secs = 0.0f, wh_per_pct = capacity_wh / 100.0f, in_per_pct = wh_per_pct;   /* capacity = energy per 100 displayed % (~500 Wh/% measured) */
            for (float soc = 100.0f - h; soc < 100.0f; soc += 0.1f) { float p = charge_w(in_w, soc + 0.05f, capacity_wh); if (p < 100.0f) p = 100.0f; secs += in_per_pct * 0.1f / p * 3600.0f; }
            buf_t pt; buf_init(&pt);
            buf_vfield(&pt, 1, (uint64_t)(long)(h * wh_per_pct + 0.5f)); buf_vfield(&pt, 2, (uint64_t)(long)(secs + 0.5f));
            buf_msg(&row, 2, &pt); buf_free(&pt);
        }
        buf_msg(&curves, 1, &row); buf_free(&row);
    }
    buf_t vem; buf_init(&vem);
    buf_msg(&vem, 1, &vi); buf_msg(&vem, 2, &road); buf_msg(&vem, 4, &regen);
    /* field 8 = ChargingCurves; its field 1 entries are already the repeated ChargingCurveAtPower in <curves> */
    if (with_curve) buf_msg(&vem, 8, &curves);
    buf_free(&vi); buf_free(&road); buf_free(&regen); buf_free(&curves);
    buf_t frame; buf_init(&frame);
    buf_u8(&frame, 0x80); buf_u8(&frame, 0x03);
    buf_msg(&frame, SENSOR_VEHICLE_ENERGY_MODEL, &vem);
    buf_free(&vem);
    *out = frame.b; *outlen = frame.len;
}

/* ============================================== SoC via session D-Bus (passive) */
static int g_last_soc = -1;
/* b: CAN first. ndg_canrx (receive-only) publishes the cluster display SoC (2D 0x55D, 0.5 %) in
 * /tmp/.ndg_can.json as "SOC":x,"SOC_OK":1. On-car the D-Bus probe failed: the interface is
 * com.lge.hkmc.avn.appfunc.appphev.phevinterface, not ...appphev (fixed below too). */
static int read_soc_can(void)
{
    FILE *f = fopen("/tmp/.ndg_can.json", "r"); if (!f) return -1;
    static char buf[16384]; size_t n = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[n] = 0;
    if (!strstr(buf, "\"SOC_OK\":1")) return -1;
    char *q = strstr(buf, "\"SOC\":"); if (!q) return -1;
    double v = atof(q + 6); if (v < 0 || v > 100) return -1;
    return (int)v;      /* floor: the CAN value has 0.5 % resolution and the car's cluster truncates (79.5 % -> 79 %) */
}
/* : the pack size from the car's own BMS (2D 0x56D CR_Bms_EvEnergyCapa, Wh) when ndg_canrx has it. Used unless
 * EV_AA_CAPACITY_WH was set explicitly. Plausible range only (10..150 kWh). */
static int read_cap_can(void)
{
    FILE *f = fopen("/tmp/.ndg_can.json", "r"); if (!f) return -1;
    static char buf[16384]; size_t n = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[n] = 0;
    if (!strstr(buf, "\"CAPWH_OK\":1")) return -1;
    char *q = strstr(buf, "\"CAPWH\":"); if (!q) return -1;
    double v = atof(q + 8); return (v >= 10000 && v <= 150000) ? (int)(v + 0.5) : -1;
}
/* is this an Inster? (payload.sh writes CARTYPE=AX to /tmp/.ndg_car.conf) */
static int car_is_inster(void)
{
    FILE *f = fopen("/tmp/.ndg_car.conf", "r"); if (!f) return 0;
    char l[128]; int ax = 0; while (fgets(l, sizeof l, f)) if (!strncmp(l, "CARTYPE=AX", 10) && (l[10] == '\n' || l[10] == 0)) ax = 1;
    fclose(f); return ax;
}
static int read_soc_percent(void)
{
    if (g_soc_override >= 0) return g_soc_override;
    int cs = read_soc_can(); if (cs >= 0) return cs;
    char cmd[640];
    if (g_dbus_addr[0] && !strchr(g_dbus_addr, '\''))
        snprintf(cmd, sizeof cmd, "DBUS_SESSION_BUS_ADDRESS='%s' %s --session --print-reply --reply-timeout=2000 "
                 "--dest=com.lge.hkmc.avn.appfunc.appphev /PhevInterface com.lge.hkmc.avn.appfunc.appphev.phevinterface.get_bat_state 2>/dev/null",
                 g_dbus_addr, g_dbus_send);
    else
        snprintf(cmd, sizeof cmd, "%s --session --print-reply --reply-timeout=2000 "
                 "--dest=com.lge.hkmc.avn.appfunc.appphev /PhevInterface com.lge.hkmc.avn.appfunc.appphev.phevinterface.get_bat_state 2>/dev/null",
                 g_dbus_send);
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    char line[512]; int soc = -1;
    while (fgets(line, sizeof line, p)) {
        char *kw;
        if ((kw = strstr(line, "int32")) || (kw = strstr(line, "uint32")) || (kw = strstr(line, "int16")) ||
            (kw = strstr(line, "byte"))  || (kw = strstr(line, "double")) || (kw = strstr(line, "variant"))) {
            char *q = kw; while (*q && *q != ' ') q++;   /* skip the type word ("int32" holds digits itself) */
            while (*q && (*q < '0' || *q > '9') && *q != '-') q++;
            /* parse the whole number: on 3D-High (IONIQ 6, fw 260319) get_bat_state replies "double 5.16389e-314",
             * a non-double bit pattern that atoi() read as 5 %. Accept only a plain 0..100 value; reject
             * exponents and denormal junk (anything above 0 but below 0.5 %). */
            if (*q && soc < 0 && !strpbrk(q, "eE")) {
                char *end; double v = strtod(q, &end);
                if (end != q && v >= 0 && v <= 100 && !(v > 0 && v < 0.5)) soc = (int)(v + 0.5);
            }
        }
    }
    pclose(p);
    return soc;
}

/* ===================================================== resolution + validation */
typedef int  (*isvalid_t)(int);
typedef long (*hsr_t)(void *self, const void *req);
typedef void (*adi_t)(void *self, void *resp);
typedef void (*dtor_t)(void *self);
typedef void (*sendresp_t)(void *self, int status);
typedef void (*qout_t)(void *router, unsigned char ch, void *data, size_t len);
typedef void (*rb_insert_t)(int insert_left, void *z, void *p, void *header);
typedef void *(*opnew_t)(size_t);

static uintptr_t  B;                 /* libreceiver-lib load base */
static int        g_valid;
static sendresp_t p_sendresp;
static qout_t     p_qout;
static rb_insert_t p_rb_insert;
static opnew_t    p_opnew;

static int find_base_cb(struct dl_phdr_info *i, size_t s, void *d)
{
    (void)s; (void)d;
    const char *n = i->dlpi_name; if (!n) return 0;
    const char *sl = strrchr(n, '/'); const char *b = sl ? sl + 1 : n;
    if (!strcmp(b, "libreceiver-lib.so")) { B = i->dlpi_addr; return 1; }
    return 0;
}

static int resolve_and_validate(void)
{
    B = 0; dl_iterate_phdr(find_base_cb, NULL);
    if (!B) return -1;                                   /* not loaded (yet) */
    void *h = dlopen("libreceiver-lib.so", RTLD_LAZY | RTLD_NOLOAD);
    if (!h) { lg("LANDMARK FAIL: libreceiver-lib mapped at %#lx but dlopen(NOLOAD) failed: %s", (unsigned long)B, dlerror()); return -2; }
    struct { const char *n; uintptr_t rva; } sy[] = {
        { "_Z18SensorType_IsValidi", RVA_ISVALID },
        { "_ZN12SensorSource18sendSensorResponseEi", RVA_SENDRESP },
        { "_ZN12SensorSource19handleSensorRequestERK13SensorRequest", RVA_HSR },
        { "_ZN12SensorSource16addDiscoveryInfoEP24ServiceDiscoveryResponse", RVA_ADI },
        { "_ZN12SensorSource12routeMessageEhtRK10shared_ptrI8IoBufferE", RVA_ROUTE },
        { "_ZN13MessageRouter13queueOutgoingEhPvm", RVA_QOUT },
        { "_ZTV12SensorSource", RVA_VTBL },
    };
    int ok = 1;
    for (unsigned i = 0; i < sizeof sy / sizeof sy[0]; i++) {
        void *a = dlsym(h, sy[i].n);
        if ((uintptr_t)a != B + sy[i].rva) { lg("LANDMARK FAIL %s dlsym=%p expected=%#lx", sy[i].n, a, (unsigned long)(B + sy[i].rva)); ok = 0; }
    }
    dlclose(h);                                           /* drops only our NOLOAD ref */
    struct { const char *n; uintptr_t rva; const unsigned char *b; size_t len; } pro[] = {
        { "handleSensorRequest prologue", RVA_HSR, PRO_HSR, sizeof PRO_HSR },
        { "addDiscoveryInfo prologue",    RVA_ADI, PRO_ADI, sizeof PRO_ADI },
        { "SensorType_IsValid body (cmp $0x15)", RVA_ISVALID, PRO_ISV, sizeof PRO_ISV },
        { "~SensorSource D1 prologue",    RVA_D1, PRO_DTOR, sizeof PRO_DTOR },
        { "~SensorSource D0 prologue",    RVA_D0, PRO_DTOR, sizeof PRO_DTOR },
        { "sendSensorResponse prologue",  RVA_SENDRESP, PRO_SRESP, sizeof PRO_SRESP },
        { "MessageRouter::queueOutgoing prologue", RVA_QOUT, PRO_QOUT, sizeof PRO_QOUT },
    };
    for (unsigned i = 0; i < sizeof pro / sizeof pro[0]; i++)
        if (memcmp((void *)(B + pro[i].rva), pro[i].b, pro[i].len)) { lg("LANDMARK FAIL %s @%#lx bytes differ", pro[i].n, (unsigned long)(B + pro[i].rva)); ok = 0; }
    if (*(uintptr_t *)(B + SLOT_ROUTE) != B + RVA_ROUTE) { lg("LANDMARK FAIL vtable[5] routeMessage = %#lx", (unsigned long)*(uintptr_t *)(B + SLOT_ROUTE)); ok = 0; }
    p_rb_insert = (rb_insert_t)dlsym(RTLD_DEFAULT, "_ZSt29_Rb_tree_insert_and_rebalancebPSt18_Rb_tree_node_baseS0_RS_");
    p_opnew     = (opnew_t)dlsym(RTLD_DEFAULT, "_Znwm");
    if (!p_rb_insert || !p_opnew) { lg("LANDMARK FAIL libstdc++ rb_insert=%p operator new=%p", (void *)p_rb_insert, (void *)p_opnew); ok = 0; }
    if (!ok) return -3;
    p_sendresp = (sendresp_t)(B + RVA_SENDRESP);
    p_qout     = (qout_t)(B + RVA_QOUT);
    lg("landmarks VALIDATED: libreceiver-lib base=%#lx (IsValid=%#lx HSR=%#lx ADI=%#lx D1=%#lx D0=%#lx sendResp=%#lx queueOutgoing=%#lx vtable=%#lx)",
       (unsigned long)B, (unsigned long)(B + RVA_ISVALID), (unsigned long)(B + RVA_HSR), (unsigned long)(B + RVA_ADI),
       (unsigned long)(B + RVA_D1), (unsigned long)(B + RVA_D0), (unsigned long)(B + RVA_SENDRESP), (unsigned long)(B + RVA_QOUT),
       (unsigned long)(B + RVA_VTBL));
    return 0;
}

/* ======================================================= live-object tracking */
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;   /* guards g_ss + set edits from our side */
static void *volatile g_ss;          /* live SensorSource* (set by hk_adi/hk_hsr, cleared by hk_d0/d1) */
static volatile int g_armed;
static volatile int g_req23;         /* phone sent SensorRequest(23) on g_ss */
static volatile unsigned long g_sent;
static volatile int g_session_logged_open;

static int is_sensorsource(void *p) { return p && *(uintptr_t *)p == B + RVA_VPTR; }

static void note_ss(void *self)
{
    if (!is_sensorsource(self)) return;
    pthread_mutex_lock(&g_mx);
    if (g_ss != self) { g_ss = self; g_req23 = 0; g_sent = 0; g_session_logged_open = 0; lg("live SensorSource = %p", self); }
    pthread_mutex_unlock(&g_mx);
}

/* std::set<int> helpers on a raw libstdc++ _Rb_tree header (header at hdr) */
static void rb_collect(void *n, int *out, int *k, int max)
{
    if (!n || *k >= max) return;
    rb_collect(*(void **)((char *)n + RBN_LEFT), out, k, max);
    if (*k < max) out[(*k)++] = *(int *)((char *)n + RBN_VALUE);
    rb_collect(*(void **)((char *)n + RBN_RIGHT), out, k, max);
}
static void set_fmt(unsigned char *hdr, char *s, size_t cap)
{
    int v[64], k = 0; rb_collect(*(void **)(hdr + HDR_ROOT), v, &k, 64);
    size_t o = 0; s[0] = 0;
    for (int i = 0; i < k && o + 8 < cap; i++) o += snprintf(s + o, cap - o, "%s%d", i ? "," : "", v[i]);
    if (!k) snprintf(s, cap, "(empty)");
}
/* returns 1 inserted, 0 already present, -1 error */
static int set_insert(unsigned char *hdr, int key)
{
    void *x = *(void **)(hdr + HDR_ROOT), *parent = hdr; int left = 1;
    while (x) {
        parent = x; int xv = *(int *)((char *)x + RBN_VALUE);
        if (key < xv)      { left = 1; x = *(void **)((char *)x + RBN_LEFT); }
        else if (key > xv) { left = 0; x = *(void **)((char *)x + RBN_RIGHT); }
        else return 0;
    }
    void *z = p_opnew(RB_NODE_SZ);                 /* freed by the set's own _M_erase via operator delete */
    if (!z) return -1;
    memset(z, 0, RB_NODE_SZ);
    *(int *)((char *)z + RBN_VALUE) = key;
    p_rb_insert(left, z, parent, hdr);
    *(size_t *)(hdr + HDR_COUNT) += 1;
    return 1;
}

/* =================================================================== hooks */
static isvalid_t o_isvalid; static hsr_t o_hsr; static adi_t o_adi; static dtor_t o_d1, o_d0;

static int hk_isvalid(int t)
{
    if (t == SENSOR_VEHICLE_ENERGY_MODEL) return 1;
    return o_isvalid(t);
}

static long hk_hsr(void *self, const void *req)
{
    note_ss(self);
    int type = *(const int *)((const unsigned char *)req + 0x28);
    if (type == SENSOR_VEHICLE_ENERGY_MODEL && g_armed) {
        g_req23 = 1;
        p_sendresp(self, 0 /* STATUS_SUCCESS */);
        lg("PHONE REQUESTED sensor 23 (VehicleEnergyModel) -> replied SUCCESS");
        return 0;
    }
    return o_hsr(self, req);
}

static void hk_adi(void *self, void *resp)
{
    if (g_armed && is_sensorsource(self)) {
        note_ss(self);
        unsigned char *ss = (unsigned char *)self;
        char before[256], fuel[128], after[256];
        set_fmt(ss + SS_SENSORS_HDR, before, sizeof before);
        int r = set_insert(ss + SS_SENSORS_HDR, SENSOR_VEHICLE_ENERGY_MODEL);
        set_fmt(ss + SS_SENSORS_HDR, after, sizeof after);
        if (g_fuel_fix) {
            int fr = set_insert(ss + SS_FUEL_HDR, FUEL_TYPE_ELECTRIC);
            if (fr == 1) lg("discovery: FuelType ELECTRIC(10) was missing -> added");
        }
        set_fmt(ss + SS_FUEL_HDR, fuel, sizeof fuel);
        int **vec = (int **)(ss + SS_CONN_VEC);       /* begin,end,cap */
        if (vec[0] == vec[1] && g_nconn > 0) {
            int *a = (int *)p_opnew(sizeof(int) * g_nconn);   /* vector dtor frees begin via operator delete */
            if (a) { memcpy(a, g_conn, sizeof(int) * g_nconn); vec[0] = a; vec[1] = a + g_nconn; vec[2] = a + g_nconn;
                     lg("discovery: no EV connector types advertised -> added %d type(s)", g_nconn); }
        }
        char conn[64]; size_t o = 0; conn[0] = 0;
        for (int *p = vec[0]; p && p < vec[1] && o + 6 < sizeof conn; p++) o += snprintf(conn + o, sizeof conn - o, "%s%d", p == vec[0] ? "" : ",", *p);
        lg("discovery: SensorSource %p sensors {%s} -> {%s} (%s); fuel {%s}; connectors {%s}",
           self, before, after, r == 1 ? "23 inserted" : r == 0 ? "23 already present" : "INSERT FAILED", fuel, conn[0] ? conn : "(empty)");
        o_adi(self, resp);
        lg("SENSOR 23 ADVERTISED in ServiceDiscoveryResponse (phone will see VehicleEnergyModel support)");
        return;
    }
    o_adi(self, resp);
}

static void forget_if_live(void *self)
{
    if (g_ss != self) return;
    pthread_mutex_lock(&g_mx);
    if (g_ss == self) { g_ss = NULL; lg("SensorSource %p destroyed (session ended); sent %lu model(s); sender idle", self, g_sent); }
    pthread_mutex_unlock(&g_mx);
}
static void hk_d1(void *self) { forget_if_live(self); o_d1(self); }
static void hk_d0(void *self) { forget_if_live(self); o_d0(self); }

/* ============================================================ slot patching */
typedef struct { const char *name; uintptr_t slot, orig_rva; void *hook; void **save; int on; } hookdef;
static hookdef H[] = {   /* arm order: IsValid, HSR, D1, D0, ADI (ADI last: advertise only once requests are handled) */
    { "GOT SensorType_IsValid",        SLOT_ISVALID, RVA_ISVALID, (void *)hk_isvalid, (void **)&o_isvalid, 0 },
    { "GOT handleSensorRequest",       SLOT_HSR,     RVA_HSR,     (void *)hk_hsr,     (void **)&o_hsr,     0 },
    { "vtbl[0] ~SensorSource(D1)",     SLOT_D1,      RVA_D1,      (void *)hk_d1,      (void **)&o_d1,      0 },
    { "vtbl[1] ~SensorSource(D0)",     SLOT_D0,      RVA_D0,      (void *)hk_d0,      (void **)&o_d0,      0 },
    { "vtbl[7] addDiscoveryInfo",      SLOT_ADI,     RVA_ADI,     (void *)hk_adi,     (void **)&o_adi,     0 },
};
#define NH ((int)(sizeof H / sizeof H[0]))

static int page_prot(uintptr_t a)
{
    FILE *f = fopen("/proc/self/maps", "r"); if (!f) return -1;
    char line[512]; int prot = -1;
    while (fgets(line, sizeof line, f)) {
        unsigned long lo, hi; char pm[8];
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, pm) != 3) continue;
        if (a >= lo && a < hi) { prot = (pm[0]=='r'?PROT_READ:0) | (pm[1]=='w'?PROT_WRITE:0) | (pm[2]=='x'?PROT_EXEC:0); break; }
    }
    fclose(f); return prot;
}
static int write_slot(uintptr_t slot, uintptr_t val)
{
    long pg = sysconf(_SC_PAGESIZE);
    uintptr_t page = slot & ~(uintptr_t)(pg - 1);
    int prot = page_prot(slot);
    if (prot < 0) { lg("  slot %#lx: not in /proc/self/maps", (unsigned long)slot); return -1; }
    if (!(prot & PROT_WRITE) && mprotect((void *)page, pg, prot | PROT_WRITE) != 0) { lg("  slot %#lx: mprotect RW failed: %s", (unsigned long)slot, strerror(errno)); return -1; }
    __atomic_store_n((uintptr_t *)slot, val, __ATOMIC_SEQ_CST);
    if (!(prot & PROT_WRITE)) mprotect((void *)page, pg, prot);
    return 0;
}

static void disarm(const char *why);
static int arm(void)
{
    if (!g_valid) { lg("arm: REFUSED (landmarks not validated)"); return -1; }
    int already = 1; for (int i = 0; i < NH; i++) if (!H[i].on) already = 0;
    if (already) { lg("arm: already armed"); return 0; }
    /* validate every slot BEFORE touching any */
    for (int i = 0; i < NH; i++) {
        if (H[i].on) continue;
        uintptr_t cur = *(uintptr_t *)(B + H[i].slot), want = B + H[i].orig_rva;
        if (cur != want) { lg("arm: REFUSED %s slot %#lx holds %#lx, expected original %#lx (someone else hooked it?)",
                              H[i].name, (unsigned long)(B + H[i].slot), (unsigned long)cur, (unsigned long)want); return -1; }
    }
    g_armed = 1;
    for (int i = 0; i < NH; i++) {
        if (H[i].on) continue;
        uintptr_t s = B + H[i].slot, orig = *(uintptr_t *)s;
        *H[i].save = (void *)orig;
        if (write_slot(s, (uintptr_t)H[i].hook) != 0 || *(uintptr_t *)s != (uintptr_t)H[i].hook) {
            lg("arm: FAILED writing %s - rolling back", H[i].name); disarm("arm failure"); return -1;
        }
        H[i].on = 1;
        lg("HOOK INSTALLED %-28s slot %#lx: %#lx -> %#lx (original kept)", H[i].name, (unsigned long)s, (unsigned long)orig, (unsigned long)(uintptr_t)H[i].hook);
    }
    lg("ARMED: sensor 23 will be advertised on the NEXT Android Auto service discovery (phone connect)");
    return 0;
}

static void disarm(const char *why)
{
    g_armed = 0;
    for (int i = NH - 1; i >= 0; i--) {
        if (!H[i].on) continue;
        uintptr_t s = B + H[i].slot, cur = *(uintptr_t *)s;
        if (cur != (uintptr_t)H[i].hook) { lg("disarm: %s slot %#lx holds %#lx (not our hook) - left alone", H[i].name, (unsigned long)s, (unsigned long)cur); H[i].on = 0; continue; }
        if (write_slot(s, (uintptr_t)*H[i].save) == 0) { H[i].on = 0; lg("HOOK REMOVED %-28s slot %#lx restored to %#lx", H[i].name, (unsigned long)s, (unsigned long)(uintptr_t)*H[i].save); }
        else lg("disarm: FAILED restoring %s", H[i].name);
    }
    if (g_ss) lg("disarm (%s): live SensorSource %p keeps 23 in its set until the session ends (harmless: requests for 23 now get the stock error reply)", why, g_ss);
    else      lg("disarm (%s): done, no live session", why);
}

/* ============================================================ worker thread */
static void status(void)
{
    void *ss = g_ss; int open = ss ? *(volatile unsigned char *)((char *)ss + SS_OPEN_OFF) : -1;
    lg("STATUS pid=%d armed=%d hooks=%d%d%d%d%d base=%#lx ss=%p channel_open=%d ch=%d phone_requested_23=%d models_sent=%lu last_soc=%d",
       (int)getpid(), g_armed, H[0].on, H[1].on, H[2].on, H[3].on, H[4].on, (unsigned long)B, ss, open,
       ss ? *(unsigned char *)((char *)ss + SS_CHANNEL_OFF) : -1, g_req23, g_sent, g_last_soc);
}

static void send_tick(void)
{
    if (!g_armed || !p_qout) return;
    void *router; unsigned char ch; void *ss;
    pthread_mutex_lock(&g_mx);
    ss = g_ss;
    if (!ss || !is_sensorsource(ss) || !*(volatile unsigned char *)((char *)ss + SS_OPEN_OFF)) { pthread_mutex_unlock(&g_mx); return; }
    router = *(void **)((char *)ss + SS_ROUTER_OFF);
    ch = *(unsigned char *)((char *)ss + SS_CHANNEL_OFF);
    pthread_mutex_unlock(&g_mx);
    if (!router) return;
    if (!g_session_logged_open) { g_session_logged_open = 1; lg("sensor channel %u OPEN on %p -> sending energy model every 5 s", (unsigned)ch, ss); }

    /* SoC: refresh at most every 30 s (each read forks dbus-send out of AppProjection) */
    static time_t soc_at; static int soc_cached = -1, soc_known = -1;
    if (g_soc_override >= 0) soc_cached = g_soc_override;
    else if (!soc_at || time(NULL) - soc_at >= 30) {
        soc_at = time(NULL); soc_cached = read_soc_percent();
        if (soc_cached >= 0) soc_known = soc_cached;
        else lg("WARN: SoC read via D-Bus failed (%s); using %s", g_dbus_send, soc_known >= 0 ? "last known SoC" : "50 percent placeholder");
    }
    static int cap_can = -1, curve_on = -1, cap_logged = -2, curve_logged = -1;
    if (!g_cap_set && (cap_can < 0 || g_sent % 12 == 0)) cap_can = read_cap_can();
    if (curve_on < 0 || g_sent % 12 == 0) curve_on = g_curve_mode >= 0 ? g_curve_mode : car_is_inster();
    int soc = soc_cached, cap = (!g_cap_set && cap_can > 0) ? cap_can : g_capacity_wh;
    if (cap_logged != cap) { lg("capacity %d Wh (%s)", cap, g_cap_set ? "EV_AA_CAPACITY_WH" : (cap_can > 0 ? "car BMS via CAN 0x56D" : "default: the Inster's")); cap_logged = cap; }
    if (curve_logged != curve_on) { lg("charging curve %s (%s)", curve_on ? "SENT (the Inster's EVKX curve)" : "NOT sent: none known for this car, Maps shows charge time as unknown",
                                       g_curve_mode >= 0 ? "EV_AA_CURVE" : "auto: Inster only"); curve_logged = curve_on; }
    int eff = soc >= 0 ? soc : (soc_known >= 0 ? soc_known : 50);
    int cur = (int)((long)eff * cap / 100);
    if (cur < 1) cur = 1;
    unsigned char *frame; size_t flen;
    build_frame(&frame, &flen, cur, cap, g_outside_temp, g_road_a, curve_on);
    /* re-check right before the call: the session may have ended while we read SoC */
    pthread_mutex_lock(&g_mx);
    int still = (g_ss == ss) && g_armed && *(volatile unsigned char *)((char *)ss + SS_OPEN_OFF);
    pthread_mutex_unlock(&g_mx);
    if (still) {
        p_qout(router, ch, frame, flen);            /* copies; we free (sendSensorBatch idiom) */
        g_sent++;
        if (g_sent == 1 || soc != g_last_soc || g_sent % 12 == 0)
            lg("ENERGY MODEL SENT #%lu: %d Wh of %d Wh (soc=%d%%%s) ch=%u len=%zu phone_requested_23=%d",
               g_sent, cur, cap, eff, soc < 0 ? " [D-Bus read failed: fallback]" : "", (unsigned)ch, flen, g_req23);
        g_last_soc = soc;
    }
    free(frame);
}

static void handle_cmd(char *c)
{
    while (*c && isspace((unsigned char)*c)) c++;
    c[strcspn(c, "\r\n")] = 0;
    if (!*c) return;
    lg("cmd: %s", c);
    if (!strcmp(c, "status")) status();
    else if (!strcmp(c, "arm")) { if (!g_valid) g_valid = resolve_and_validate() == 0; arm(); status(); }
    else if (!strcmp(c, "disarm")) { disarm("cmd"); status(); }
    else if (!strcmp(c, "reload")) load_config();
    else if (!strncmp(c, "soc ", 4)) { set_kv("EV_AA_SOC", c + 4); lg("soc override now %d (-1 = live D-Bus)", g_soc_override); }
    else lg("cmd: unknown (status|arm|disarm|reload|soc N|soc -1)");
}

static void *worker(void *arg)
{
    (void)arg;
    const char *fifo = "/tmp/ev_aa_model.cmd";
    struct stat st;
    if (stat(fifo, &st) != 0) { if (mkfifo(fifo, 0666) == 0) chmod(fifo, 0666); }
    int fd = open(fifo, O_RDWR | O_NONBLOCK | O_CLOEXEC);   /* O_RDWR: never sees EOF, never blocks */
    lg("worker: ready; commands -> %s (%s)", fifo, fd >= 0 ? "open" : strerror(errno));
    char acc[512]; size_t al = 0;
    time_t last_send = 0, last_try = 0; int gave_up = 0;
    for (;;) {
        if (!g_valid && !gave_up && time(NULL) != last_try) {   /* preload case: lib may appear later */
            last_try = time(NULL);
            int r = resolve_and_validate();
            if (r == 0) { g_valid = 1; if (g_autoarm) arm(); status(); }
            else if (r < -1) { lg("worker: landmarks invalid -> staying inert"); gave_up = 1; }
        }
        struct pollfd p = { fd, POLLIN, 0 };
        if (fd >= 0 && poll(&p, 1, 1000) > 0 && (p.revents & POLLIN)) {
            ssize_t n = read(fd, acc + al, sizeof acc - 1 - al);
            if (n > 0) {
                al += n; acc[al] = 0; char *nl;
                while ((nl = strchr(acc, '\n'))) { *nl = 0; handle_cmd(acc); memmove(acc, nl + 1, al - (nl + 1 - acc) + 1); al -= nl + 1 - acc; }
                if (al >= sizeof acc - 1) al = 0;
            }
        } else if (fd < 0) sleep(1);
        if (time(NULL) - last_send >= 5) { last_send = time(NULL); send_tick(); }
    }
    return NULL;
}

/* ============================================================= constructor */
__attribute__((constructor))
static void ev_init(void)
{
    /* preload case: keep the shim out of the dbus-send/sh children we popen() */
    const char *pre = getenv("LD_PRELOAD");
    if (pre && strstr(pre, "ev_aa_model")) {
        char keep[512] = ""; char tmp[512]; snprintf(tmp, sizeof tmp, "%s", pre);
        for (char *sv, *t = strtok_r(tmp, ": ", &sv); t; t = strtok_r(NULL, ": ", &sv))
            if (!strstr(t, "ev_aa_model") && strlen(keep) + strlen(t) + 2 < sizeof keep) { if (keep[0]) strcat(keep, ":"); strcat(keep, t); }
        if (keep[0]) setenv("LD_PRELOAD", keep, 1); else unsetenv("LD_PRELOAD");
    }
    const char *lp = getenv("EV_AA_LOG");
    snprintf(g_logpath, sizeof g_logpath, "%s", lp ? lp : "/tmp/ev_aa_model.log");
    g_log = fopen(g_logpath, "ae");
    if (!g_log) { mkdir("/run/ndg_ev", 0777); snprintf(g_logpath, sizeof g_logpath, "/run/ndg_ev/ev_aa_model.log"); g_log = fopen(g_logpath, "ae"); }
    char exe[256] = ""; ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1); if (n > 0) exe[n] = 0;
    lg("=== ev_aa_model shim v2 LOADED into pid %d (%s) ===", (int)getpid(), exe);
    load_config();
    int r = resolve_and_validate();
    if (r == 0) { g_valid = 1; if (g_autoarm) arm(); else lg("autoarm=0: send 'arm' to arm"); }
    else if (r == -1) lg("libreceiver-lib.so not mapped yet; worker will retry each second");
    else lg("landmarks NOT validated -> NOTHING hooked (inert)");
    pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, worker, NULL) != 0) lg("ERROR: could not start worker thread");
    pthread_attr_destroy(&a);
    status();
}

/* For host tests: lets a harness read state without parsing the log. */
EXPORT int ev_aa_model_state(void) { return (g_valid ? 1 : 0) | (g_armed ? 2 : 0) | (g_req23 ? 4 : 0) | (g_ss ? 8 : 0); }

#ifdef EV_AA_SELFTEST
int main(int argc, char **argv)
{
    unsigned char *f; size_t n;   /* selftest [0] = without the charging curve (another car) */
    build_frame(&f, &n, 32830, 49000, 15.0f, 196.0, !(argc > 1 && argv[1][0] == '0'));
    fwrite(f, 1, n, stdout);
    return 0;
}
#endif
