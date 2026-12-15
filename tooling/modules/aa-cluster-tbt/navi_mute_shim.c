/*
 * navi_mute_shim.c -> bin/navi_mute.so : silence the factory navigation's cluster frames WHILE Android Auto guides
 * ------------------------------------------------------------------------------------------------------------------
 * 3D-High (IONIQ 6, firmware 260319). Loaded into the RUNNING AppNavi (/navi/Bin/AppNavi, sha256 c3f60473..) by
 * ndg_inject, like aa_nav.so into AppProjection. RAM-only: a reboot or an AppNavi restart removes it.
 *
 * WHY: with no route of its own, AppNavi keeps sending its free-drive cluster frames (compass 0x4CC type 08, invalid
 *   destination 0x4E8, the lane-point distance 0x640 and lane pictures 0x680/0x681 from its map matching, "no route"
 *   0x0C7) over the frames nav-follow sends for Android Auto. The cluster shows whichever came last: flicker. nav-follow
 *   re-sends ours when it sees theirs, but only after the capture lag, so theirs is still drawn for a moment.
 *
 * HOW: every CAN frame AppNavi sends goes through CNaviCanComm::SetCANMicomRecv / SetCANTPSENDMsg -> ONE import,
 *   QDBusAbstractInterface::call(CallMode, method, 8 x QVariant) (GOT 0x76d1cb8, PLT 0x144dfc0; call sites 0x2ba59a0 /
 *   0x2b955dc). We swap that GOT slot. The hook reads the method name and the QByteArray argument (Qt 5.4.1 layouts,
 *   read-only) and, ONLY while nav-follow says it is showing Android Auto guidance, returns an empty QDBusMessage instead
 *   of calling D-Bus for:
 *     SetCANMicomRecv   0x4CC 0x640 0x4E8 0x63E 0x642, and 0x0C7 exactly ff 00 00 00 00 00 00 00 ("no route")
 *     SetCANTPMicomRecv 0x680 0x681 0x6E7
 *   Every other call (all other IDs: speed cameras, ISLA/ISLW, ADAS map data, battery conditioning, any other method)
 *   goes to the original unchanged. Both call sites ignore the returned message (they only destroy it).
 * "SHOWING" = /tmp/.ndg_navi_mute (created by navi_mute.sh) has an mtime newer than 3 s and newer than this shim's arm
 *   time. CANService nav-follow touches it every cycle while it shows guidance with AA_NAVI_MUTE=1. CANService stops,
 *   crashes or the setting goes off -> AppNavi's frames flow again within 3 s.
 * This .so sends nothing itself: no CAN, no D-Bus call, no socket.
 *
 * VALIDATION (all before the swap, else inert): the main program is AppNavi with build-id f872477e..; dlsym of
 *   SetCANMicomRecv / SetCANTPSENDMsg = base + 0x2ba55d0 / 0x2b95380; both call sites are `call 0x144dfc0`; the PLT is
 *   `jmp *0x76d1cb8`; the slot holds libQt5DBus's QDBusAbstractInterface::call; QDBusMessage() resolves.
 * CONTROL (RAM): FIFO /tmp/navi_mute.cmd  status | arm | disarm      LOG /tmp/navi_mute.log (fallback /run/ndg_navimute/)
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))

/* ---------------------------------------------------------------- AppNavi landmarks (A = load base) */
#define A_GOT_CALL  0x76d1cb8UL   /* .got JUMP_SLOT QDBusAbstractInterface::call (BIND_NOW, RELRO) */
#define A_PLT_CALL  0x144dfc0UL   /* ff 25 <rel32> = jmp *A_GOT_CALL */
#define A_SITE_CAN  0x2ba59a0UL   /* CNaviCanComm::SetCANMicomRecv: call A_PLT_CALL */
#define A_SITE_TP   0x2b955dcUL   /* CNaviCanComm::SetCANTPSENDMsg: call A_PLT_CALL */
#define A_SETCAN    0x2ba55d0UL
#define A_SETTP     0x2b95380UL
static const char S_CALL[]   = "_ZN22QDBusAbstractInterface4callEN5QDBus8CallModeERK7QStringRK8QVariantS7_S7_S7_S7_S7_S7_S7_";
static const char S_SETCAN[] = "_ZN12CNaviCanComm15SetCANMicomRecvE10QByteArray";
static const char S_SETTP[]  = "_ZN12CNaviCanComm15SetCANTPSENDMsgE10QByteArray";
static const char S_MSGCTOR[]= "_ZN12QDBusMessageC1Ev";
static const unsigned char BUILD_ID[20]={0xf8,0x72,0x47,0x7e,0x61,0x8b,0x84,0x99,0x13,0x26,0xa7,0x55,0x40,0x01,0xa5,0x92,0xcc,0x59,0xf9,0xba};

/* ---------------------------------------------------------------- Qt 5.4.1 layouts (read-only) */
/* QArrayData { int ref; int size; uint alloc:31, capacityReserved:1; qptrdiff offset; } -> data at (char*)d + offset.
   QString / QByteArray = one pointer to it. QVariant { Data data (8 B); uint type:30, is_shared:1, is_null:1; };
   a QByteArray (QMetaType 12) is stored inline in data (movable, pointer-sized), is_shared = 0. */
#define QMT_QBYTEARRAY 12
static int qad(const void *d, const unsigned char **p, int *n){
  if (!d) return 0;
  int size = *(const int*)((const char*)d+4); long off = *(const long*)((const char*)d+16);
  if (size<0 || size>4096 || off<16 || off>64) return 0;
  *p=(const unsigned char*)d+off; *n=size; return 1; }
static int qstring_is(const void *qs, const char *want){            /* qs = const QString* */
  const unsigned char *p; int n; if (!qs || !qad(*(void*const*)qs,&p,&n)) return 0;
  int wl=(int)strlen(want); if (n!=wl) return 0;
  for (int i=0;i<n;i++) if (p[2*i]!=(unsigned char)want[i] || p[2*i+1]) return 0;
  return 1; }
static int qvariant_bytes(const void *qv, const unsigned char **p, int *n){   /* qv = const QVariant* */
  if (!qv) return 0;
  uint32_t f = *(const uint32_t*)((const char*)qv+8);
  if ((f & 0x3fffffffu)!=QMT_QBYTEARRAY || (f>>30 & 1)) return 0;
  return qad(*(void*const*)qv,p,n); }

/* ---------------------------------------------------------------- logging */
static FILE *g_log; static pthread_mutex_t g_log_mx = PTHREAD_MUTEX_INITIALIZER;
static void lg(const char *fmt, ...){
  if (!g_log) return;
  struct timespec ts; clock_gettime(CLOCK_REALTIME,&ts); struct tm tm; localtime_r(&ts.tv_sec,&tm);
  pthread_mutex_lock(&g_log_mx);
  if (ftell(g_log) < 2*1024*1024){
    fprintf(g_log,"[navi-mute %02d:%02d:%02d.%03ld] ",tm.tm_hour,tm.tm_min,tm.tm_sec,ts.tv_nsec/1000000);
    va_list ap; va_start(ap,fmt); vfprintf(g_log,fmt,ap); va_end(ap); fputc('\n',g_log); fflush(g_log); }
  pthread_mutex_unlock(&g_log_mx); }
static long mono_ms(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec*1000L+t.tv_nsec/1000000; }
static long wall_ms(void){ struct timespec t; clock_gettime(CLOCK_REALTIME,&t); return t.tv_sec*1000L+t.tv_nsec/1000000; }

/* ---------------------------------------------------------------- state */
typedef void *(*call_t)(void *ret, void *self, int mode, const void *m, const void *a1, const void *a2,
                        const void *a3, const void *a4, const void *a5, const void *a6, const void *a7, const void *a8);
typedef void (*ctor_t)(void *msg);
static uintptr_t A; static int g_valid; static volatile int g_armed;
static call_t o_call; static ctor_t p_msg_ctor; static uintptr_t g_real_call;
static const char *P_FLAG = "/tmp/.ndg_navi_mute";
static long g_arm_wall;                            /* flag mtimes before this never count */
static volatile int g_mute; static volatile long g_chk;
static const uint16_t MUTE_IDS[]  = { 0x4CC, 0x640, 0x4E8, 0x63E, 0x642, 0x0C7, 0x680, 0x681, 0x6E7 };
#define NM ((int)(sizeof MUTE_IDS/sizeof MUTE_IDS[0]))
static unsigned long g_drop[NM], g_pass, g_drop_logged;
static const unsigned char NOROUTE[8]={0xFF,0,0,0,0,0,0,0};

static int muting(void){
  long now=mono_ms();
  if (now-g_chk >= 100){ g_chk=now; struct stat st; int m=0;
    if (!stat(P_FLAG,&st)){ long mt=(long)st.st_mtim.tv_sec*1000L+st.st_mtim.tv_nsec/1000000, w=wall_ms();
      m = mt > g_arm_wall && w-mt < 3000 && mt-w < 3000; }
    g_mute=m; }
  return g_mute; }
/* which MUTE_IDS slot this call would put on the wire, or -1 (pass) */
static int mute_slot(const void *method, const void *a1){
  const unsigned char *p; int n, tp;
  if (qstring_is(method,"SetCANMicomRecv")) tp=0; else if (qstring_is(method,"SetCANTPMicomRecv")) tp=1; else return -1;
  if (!qvariant_bytes(a1,&p,&n) || n<3) return -1;
  uint16_t id=(uint16_t)(p[0]<<8|p[1]);
  for (int i=0;i<NM;i++){ if (MUTE_IDS[i]!=id) continue;
    int is_tp = id==0x680||id==0x681||id==0x6E7;
    if (is_tp!=tp) return -1;
    if (id==0x0C7 && (n!=11 || p[2]!=8 || memcmp(p+3,NOROUTE,8))) return -1;   /* only AppNavi's "no route" */
    return i; }
  return -1; }
static void *hk_call(void *ret, void *self, int mode, const void *m, const void *a1, const void *a2,
                     const void *a3, const void *a4, const void *a5, const void *a6, const void *a7, const void *a8){
  if (g_armed && muting()){
    int k=mute_slot(m,a1);
    if (k>=0){
      __atomic_add_fetch(&g_drop[k],1,__ATOMIC_RELAXED);
      if (__atomic_add_fetch(&g_drop_logged,1,__ATOMIC_RELAXED) <= 40){
        const unsigned char *p; int n=0; char hx[3*16+1]=""; if (qvariant_bytes(a1,&p,&n)) for (int i=0;i<n && i<16;i++) snprintf(hx+3*i,4,"%02x ",p[i]);
        lg("DROPPED AppNavi 0x%03X [%s%s] (Android Auto guidance on the cluster)",MUTE_IDS[k],hx,n>16?"..":""); }
      p_msg_ctor(ret); return ret; } }
  __atomic_add_fetch(&g_pass,1,__ATOMIC_RELAXED);
  return o_call(ret,self,mode,m,a1,a2,a3,a4,a5,a6,a7,a8); }

/* ---------------------------------------------------------------- validation */
static int base_cb(struct dl_phdr_info *i, size_t s, void *d){
  (void)s; (void)d;
  if (i->dlpi_name && i->dlpi_name[0]) return 0;           /* the main program has an empty name */
  for (int k=0;k<i->dlpi_phnum;k++){ const ElfW(Phdr) *ph=&i->dlpi_phdr[k]; if (ph->p_type!=PT_NOTE) continue;
    const unsigned char *q=(const unsigned char*)(i->dlpi_addr+ph->p_vaddr), *e=q+ph->p_memsz;
    while (q+12<=e){ uint32_t nn=*(const uint32_t*)q, dn=*(const uint32_t*)(q+4), ty=*(const uint32_t*)(q+8);
      const unsigned char *nm=q+12, *ds=nm+((nn+3)&~3u);
      if (ty==NT_GNU_BUILD_ID && nn==4 && !memcmp(nm,"GNU",4) && dn==20 && !memcmp(ds,BUILD_ID,20)){ A=i->dlpi_addr; return 1; }
      q=ds+((dn+3)&~3u); } }
  return 1; }
static int rel_target(uintptr_t at, unsigned char op0, int oplen, uintptr_t *t){
  const unsigned char *c=(const unsigned char*)at; if (c[0]!=op0) return 0;
  int32_t d; memcpy(&d,c+oplen,4); *t=at+(uintptr_t)(oplen+4)+(uintptr_t)(intptr_t)d; return 1; }
static int validate(void){
  char exe[256]=""; ssize_t n=readlink("/proc/self/exe",exe,sizeof exe-1); if (n>0) exe[n]=0;
  const char *b=strrchr(exe,'/'); b=b?b+1:exe;
  if (strcmp(b,"AppNavi")){ lg("LANDMARK FAIL: this process is %s, not AppNavi",exe); return -1; }
  A=0; dl_iterate_phdr(base_cb,NULL);
  if (!A){ lg("LANDMARK FAIL: AppNavi build-id is not f872477e.. (another firmware) - nothing hooked"); return -1; }
  int ok=1; void *h=dlopen(NULL,RTLD_LAZY);
  if ((uintptr_t)dlsym(h,S_SETCAN)!=A+A_SETCAN){ lg("LANDMARK FAIL: SetCANMicomRecv not at base+%#lx",A_SETCAN); ok=0; }
  if ((uintptr_t)dlsym(h,S_SETTP)!=A+A_SETTP){ lg("LANDMARK FAIL: SetCANTPSENDMsg not at base+%#lx",A_SETTP); ok=0; }
  uintptr_t t;
  if (!rel_target(A+A_SITE_CAN,0xe8,1,&t) || t!=A+A_PLT_CALL){ lg("LANDMARK FAIL: SetCANMicomRecv call site"); ok=0; }
  if (!rel_target(A+A_SITE_TP,0xe8,1,&t) || t!=A+A_PLT_CALL){ lg("LANDMARK FAIL: SetCANTPSENDMsg call site"); ok=0; }
  { const unsigned char *pl=(const unsigned char*)(A+A_PLT_CALL); int32_t d; memcpy(&d,pl+2,4);
    if (pl[0]!=0xff || pl[1]!=0x25 || A_PLT_CALL+6+(long)d!=(long)A_GOT_CALL){ lg("LANDMARK FAIL: PLT is not jmp *GOT 0x76d1cb8"); ok=0; } }
  void *q=dlopen("libQt5DBus.so.5",RTLD_LAZY|RTLD_NOLOAD);
  if (!q){ lg("LANDMARK FAIL: libQt5DBus not mapped"); return -3; }
  g_real_call=(uintptr_t)dlsym(q,S_CALL); p_msg_ctor=(ctor_t)dlsym(q,S_MSGCTOR);
  if (!g_real_call || !p_msg_ctor){ lg("LANDMARK FAIL: Qt5DBus symbols"); ok=0; }
  uintptr_t cur=*(uintptr_t*)(A+A_GOT_CALL);
  if (cur!=g_real_call && cur!=(uintptr_t)hk_call){ lg("LANDMARK FAIL: GOT slot holds %#lx, not QDBusAbstractInterface::call %#lx",(unsigned long)cur,(unsigned long)g_real_call); ok=0; }
  if (!ok) return -3;
  lg("landmarks VALIDATED: AppNavi base=%#lx build-id f872477e.., GOT %#lx -> QDBusAbstractInterface::call %#lx",
     (unsigned long)A,(unsigned long)(A+A_GOT_CALL),(unsigned long)g_real_call);
  return 0; }

/* ---------------------------------------------------------------- slot patching (as aa_nav_shim.c) */
static int page_prot(uintptr_t a){
  FILE *f=fopen("/proc/self/maps","r"); if (!f) return -1; char line[512]; int prot=-1;
  while (fgets(line,sizeof line,f)){ unsigned long lo,hi; char pm[8]; if (sscanf(line,"%lx-%lx %7s",&lo,&hi,pm)!=3) continue;
    if (a>=lo && a<hi){ prot=(pm[0]=='r'?PROT_READ:0)|(pm[1]=='w'?PROT_WRITE:0)|(pm[2]=='x'?PROT_EXEC:0); break; } }
  fclose(f); return prot; }
static int write_slot(uintptr_t slot, uintptr_t val){
  long pg=sysconf(_SC_PAGESIZE); uintptr_t page=slot&~(uintptr_t)(pg-1); int prot=page_prot(slot);
  if (prot<0){ lg("  slot %#lx: not mapped",(unsigned long)slot); return -1; }
  if (!(prot&PROT_WRITE) && mprotect((void*)page,pg,prot|PROT_WRITE)){ lg("  slot %#lx: mprotect: %s",(unsigned long)slot,strerror(errno)); return -1; }
  __atomic_store_n((uintptr_t*)slot,val,__ATOMIC_SEQ_CST);
  if (!(prot&PROT_WRITE)) mprotect((void*)page,pg,prot);
  return 0; }
static int arm(void){
  if (!g_valid){ lg("arm: REFUSED (landmarks not validated)"); return -1; }
  uintptr_t s=A+A_GOT_CALL;
  if (*(uintptr_t*)s==(uintptr_t)hk_call){ g_armed=1; lg("arm: already armed"); return 0; }
  if (*(uintptr_t*)s!=g_real_call){ lg("arm: REFUSED slot holds %#lx",(unsigned long)*(uintptr_t*)s); return -1; }
  o_call=(call_t)g_real_call; g_arm_wall=wall_ms();
  if (write_slot(s,(uintptr_t)hk_call) || *(uintptr_t*)s!=(uintptr_t)hk_call){ lg("arm: FAILED writing the slot"); return -1; }
  g_armed=1;
  lg("ARMED: GOT %#lx -> hook; AppNavi's 0x4CC/0x640/0x4E8/0x63E/0x642/0x0C7(no route)/0x680/0x681/0x6E7 are dropped while %s is fresh",(unsigned long)s,P_FLAG);
  return 0; }
static void disarm(const char *why){
  g_armed=0;                                     /* the hook passes everything from now on, even if the slot stays */
  uintptr_t s=A+A_GOT_CALL;
  if (g_valid && *(uintptr_t*)s==(uintptr_t)hk_call){
    if (!write_slot(s,g_real_call)) lg("HOOK REMOVED: GOT %#lx restored (%s)",(unsigned long)s,why);
    else lg("disarm: FAILED restoring the slot (hook stays, passing everything)"); }
  else lg("disarm (%s): slot not ours / not armed",why); }

/* ---------------------------------------------------------------- worker */
static void status(void){
  lg("STATUS pid=%d valid=%d armed=%d muting=%d passed=%lu dropped 4CC=%lu 640=%lu 4E8=%lu 63E=%lu 642=%lu 0C7=%lu 680=%lu 681=%lu 6E7=%lu",
     (int)getpid(),g_valid,g_armed,g_mute,g_pass,g_drop[0],g_drop[1],g_drop[2],g_drop[3],g_drop[4],g_drop[5],g_drop[6],g_drop[7],g_drop[8]); }
static void handle_cmd(char *c){
  while (*c && isspace((unsigned char)*c)) c++;
  c[strcspn(c,"\r\n")]=0; if (!*c) return;
  lg("cmd: %s",c);
  if (!strcmp(c,"status")) status();
  else if (!strcmp(c,"arm")){ if (!g_valid) g_valid=validate()==0; arm(); status(); }
  else if (!strcmp(c,"disarm")){ disarm("cmd"); status(); }
  else lg("cmd: unknown (status|arm|disarm)"); }
static void *worker(void *a){
  (void)a; const char *fifo="/tmp/navi_mute.cmd"; struct stat st;
  if (stat(fifo,&st)) { if (!mkfifo(fifo,0666)) chmod(fifo,0666); }
  int fd=open(fifo,O_RDWR|O_NONBLOCK|O_CLOEXEC);
  lg("worker: ready; commands -> %s (%s)",fifo,fd>=0?"open":strerror(errno));
  char acc[256]; size_t al=0; long last=mono_ms(); int was=0;
  for (;;){
    struct pollfd p={fd,POLLIN,0};
    if (fd>=0 && poll(&p,1,250)>0 && (p.revents&POLLIN)){
      ssize_t n=read(fd,acc+al,sizeof acc-1-al);
      if (n>0){ al+=(size_t)n; acc[al]=0; char *nl; while ((nl=strchr(acc,'\n'))){ *nl=0; handle_cmd(acc); size_t used=(size_t)(nl+1-acc); memmove(acc,nl+1,al-used+1); al-=used; }
                if (al>=sizeof acc-1) al=0; } }
    else if (fd<0) usleep(250000);
    if (g_armed){ int m=muting();
      if (m!=was){ was=m; lg("%s",m?"MUTING: nav-follow shows Android Auto guidance - AppNavi's cluster frames are dropped"
                                    :"UNMUTED: no Android Auto guidance on the cluster - AppNavi's frames pass again"); status(); } }
    if (mono_ms()-last>=60000){ last=mono_ms(); if (was) status(); } }
  return NULL; }

__attribute__((constructor)) static void navimute_init(void){
  const char *lp=getenv("NAVI_MUTE_LOG"); g_log=fopen(lp?lp:"/tmp/navi_mute.log","ae");
  if (!g_log){ mkdir("/run/ndg_navimute",0777); g_log=fopen("/run/ndg_navimute/navi_mute.log","ae"); }
  if (getenv("NAVI_MUTE_FLAG")) P_FLAG=getenv("NAVI_MUTE_FLAG");    /* host tests only (a path) */
  lg("=== navi_mute shim v1 LOADED into pid %d ===",(int)getpid());
  int r=validate();
  if (!r){ g_valid=1; arm(); } else lg("landmarks NOT validated -> NOTHING hooked (inert)");
  pthread_t t; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at,PTHREAD_CREATE_DETACHED);
  if (pthread_create(&t,&at,worker,NULL)) lg("ERROR: no worker thread");
  pthread_attr_destroy(&at);
  status(); }

/* host tests: the decision function on real Qt objects (no AppNavi needed) */
EXPORT int navi_mute_probe(const void *method, const void *qvariant){ return mute_slot(method,qvariant); }
