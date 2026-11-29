/* fipset - put text on the UB820 front-panel display (FIP / 10-digit FL) while our player runs.
 *
 * How (findings/front-panel.md): apl_dispsrv (ADS, module 50101) owns the FIP. Non-DS apps put their own text on it
 * through ADS's "NONDS resource" request: EV message c:62 (resource request, reply c:63) f:67100 create/update,
 * f:67101 free. ACE (apl_acemgr) uses exactly this for "   HOME   " (console: "<50060 c:62f:67100 r50060 t1 b5 f0001
 * 000 nonds" -> "[ADS-NONDS] # NONDS fip [   HOME   ]"). ADS renders the text through its normal FIP path
 * (0xa8d3c -> FPC_FL_DisplayString -> fpcserver -> /dev/dtvrec/fpcd), so its own state stays consistent.
 *
 * Payload (0x40 bytes at data+0x20; ADS 0x36be8 copies it into its resource node, 0x36eec / 0xa8d3c read it):
 *   +0x00 u32 resource id   +0x04 u8 t (1 = keep)   +0x05 u8 b (banner ctl; 0 = NOP)   +0x08 u32 fip mode
 *   +0x0c/+0x10/+0x14 u32 0  +0x18 char[32] text   (mode & 0xf == 1 -> show text; 0x1000|0x40 = the play
 *   counter's indicator flags, identical to ADS's own counter FUN_000a4744)
 * ADS shows the OLDEST mode-1 resource, so when one exists (ACE's HOME: home screen, our 4K playback) we borrow it
 * (save its payload, change text, put it back on restore; see fip_set). Otherwise we use our own resource FIP_ID.
 * Counter text uses ADS's own formats ("  0:12.34 ", " 1:02.33 "), so it looks like Panasonic's play counter.
 *
 * Usage: fipset [-n dry run] [-v verbose] CMD
 *   play  T            counter, T = seconds or H:MM:SS
 *   pause [T]          "  PAUSE   " (no T) / counter (T)
 *   word  W            PLAY | PAUSE | STOP | READING (Panasonic's own 10-char strings)
 *   text  "STR" [MODE] raw text (10 chars shown), MODE default 1 (low nibble must be 1)
 *   restore            give the display back exactly as it was (idempotent)
 *   show               read-only: ADS's NONDS resource list + what the FIP shows now (from apl_dispsrv memory)
 *   watch [--pid P] [--status F] [--base F]
 *        1 Hz updater: reads /tmp/ub820play.status + /tmp/ub820run.base; "   PLAY   " for 2 s on start/resume, then
 *        the counter; paused: PAUSE / counter alternating every 2 s; player gone for 3 s -> restore (keeps watching);
 *        P (the ub820run.sh pid) gone or SIGTERM -> restore and exit.
 * Build: zig cc -target arm-linux-gnueabihf.2.20 -O2 -s fipset.c -o fipset -ldl
 */
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MID_ADS   50101u           /* apl_dispsrv */
#define FIP_ID    50790u           /* ours: unused module id (0xc666); resource id + reply queue */
#define EV_QID(m) (0x90000000u | ((uint32_t)(m) << 8))
#define C_RES_REQ 62u              /* c:62 resource request (reply c:63) */
#define F_NONDS_SET  67100u        /* 0x1061c create / update */
#define F_NONDS_FREE 67101u        /* 0x1061d free */
#define MODE_TEXT    0x0001u
#define MODE_COUNTER 0x1041u       /* text + the play counter's indicator flags */

static void w(const char* s){ write(2, s, strlen(s)); }
static int dry, verbose;

typedef int (*ev_send_t)(uint32_t, uint32_t, const void*, uint32_t);
typedef int (*ev_cq_t)(uint32_t, uint32_t, uint32_t, uint32_t);
typedef int (*ev_q_t)(uint32_t);
typedef int (*ev_get_t)(uint32_t, void*);
static ev_send_t ev_send; static ev_cq_t ev_cq; static ev_q_t ev_dq; static ev_get_t ev_get;
static int have_q;

static int ev_open(void){
    if(ev_send) return 0;
    void* h = dlopen("libev.so", RTLD_NOW); if(!h) h = dlopen("/usr/dtvrec/lib/libev.so", RTLD_NOW);
    if(!h){ w("fipset: dlopen libev.so failed\n"); return -1; }
    ev_send = (ev_send_t)dlsym(h, "EV_send_message"); ev_cq = (ev_cq_t)dlsym(h, "EV_create_queue");
    ev_dq = (ev_q_t)dlsym(h, "EV_destroy_queue"); ev_get = (ev_get_t)dlsym(h, "EV_get_message");
    if(!ev_send){ w("fipset: no EV_send_message\n"); return -1; }
    /* our reply queue: ADS answers c:63 to the requester; without a queue it would log a send error */
    if(ev_cq && ev_get){ int r = ev_cq(EV_QID(FIP_ID), 0x14, 0x800, 0); have_q = (r == 0 || r == 1); }
    return 0;
}
static void drain(int wait_ms){             /* read ADS's c:63 replies (they carry nothing we need) */
    if(!have_q) return;
    static uint32_t buf[0x1000 / 4];
    for(int t = 0; t <= wait_ms; t += 20){  /* EV_get_message: returns 0 also when empty; buf[0] = 0x80000000 then */
        int got = 0;
        for(int k = 0; k < 32 && ev_get(EV_QID(FIP_ID), buf) == 0 && buf[0] != 0x80000000u; k++) got = 1;
        if(got || wait_ms == 0) return;
        struct timespec ts = { 0, 20000000 }; nanosleep(&ts, 0);
    }
}
static void ev_close(void){ if(have_q && ev_dq){ drain(0); ev_dq(EV_QID(FIP_ID)); } have_q = 0; }

/* send ADS one NONDS request: f = 67100 (create/update, payload p) or 67101 (free resource id) */
static int send_req(uint32_t f, const uint8_t* p){
    uint32_t d[8 + 16]; memset(d, 0, sizeof d);
    d[0] = FIP_ID; d[1] = 1; d[2] = 0; d[3] = 1; d[4] = C_RES_REQ; d[5] = f; d[6] = 0; d[7] = 0;
    memcpy(&d[8], p, 0x40);
    uint32_t rid, mode; memcpy(&rid, p, 4); memcpy(&mode, p + 8, 4);
    char t[33]; memcpy(t, p + 0x18, 32); t[32] = 0;
    if(dry || verbose){ char b[160]; snprintf(b, sizeof b, "fipset: %s-> c:%u f:%u r%u t%u b%u f%04x [%s]\n", dry ? "(dry) " : "",
             C_RES_REQ, f, rid, p[4], p[5], mode, t); w(b); }
    if(dry) return 0;
    if(ev_open()) return -1;
    int r = ev_send(EV_QID(MID_ADS), sizeof d, d, FIP_ID);
    if(r){ char b[64]; snprintf(b, sizeof b, "fipset: EV_send_message = %d\n", r); w(b); }
    return r;
}
static void own_payload(uint8_t* p, const char* text, uint32_t mode){   /* our resource: r FIP_ID t1 b0 */
    memset(p, 0, 0x40); uint32_t rid = FIP_ID; memcpy(p, &rid, 4); p[4] = 1; p[5] = 0;
    memcpy(p + 8, &mode, 4); strncpy((char*)p + 0x18, text, 31);
}
static int free_own(void){ uint8_t p[0x40]; memset(p, 0, sizeof p); uint32_t rid = FIP_ID; memcpy(p, &rid, 4); return send_req(F_NONDS_FREE, p); }

/* ADS's own counter formats (apl_dispsrv FUN_000a4744, 10-digit FL table @0x1dcb0c) */
static void counter(char* s, size_t n, long t){
    if(t < 0) t = 0;
    if(t < 60) snprintf(s, n, "  0:00.%02ld ", t);
    else if(t < 3600) snprintf(s, n, "  0:%02ld.%02ld ", t / 60, t % 60);
    else if(t < 360000) snprintf(s, n, " %2ld:%02ld.%02ld ", t / 3600, (t / 60) % 60, t % 60);
    else snprintf(s, n, "  -:--.-- ");
}
static long parse_t(const char* a){         /* "SECS[.frac]" or "H:MM:SS" / "M:SS" */
    long v = 0, part = 0; int colon = 0;
    for(const char* c = a; *c && *c != '.'; c++){
        if(*c == ':'){ v = v * 60 + part; part = 0; colon = 1; }
        else if(*c >= '0' && *c <= '9') part = part * 10 + (*c - '0');
        else return -1;
    }
    return colon ? v * 60 + part : part;
}
static const char* word(const char* w0){
    if(!strcasecmp(w0, "PLAY")) return "   PLAY   ";
    if(!strcasecmp(w0, "PAUSE")) return "  PAUSE   ";
    if(!strcasecmp(w0, "STOP")) return "   STOP   ";
    if(!strcasecmp(w0, "READING")) return "  READING ";
    return 0;
}

/* ---- watch mode ---- */
static volatile sig_atomic_t quit;
static void on_sig(int s){ (void)s; quit = 1; }
static int rdfile(const char* p, char* b, int n){
    int fd = open(p, O_RDONLY); if(fd < 0) return -1;
    int k = read(fd, b, n - 1); close(fd); if(k < 0) k = 0; b[k] = 0; return k;
}
static double numafter(const char* s, const char* key){
    const char* p = strstr(s, key); if(!p) return -1;
    p += strlen(key); double v = 0, f = 0.1; int any = 0;
    for(; *p >= '0' && *p <= '9'; p++){ v = v * 10 + (*p - '0'); any = 1; }
    if(*p == '.') for(p++; *p >= '0' && *p <= '9'; p++){ v += (*p - '0') * f; f /= 10; }
    return any ? v : -1;
}
static int is_comm(const char* pid, const char* comm){
    char b[48], c[32]; size_t n = strlen(comm);
    snprintf(b, sizeof b, "/proc/%s/comm", pid);
    return rdfile(b, c, sizeof c) > 0 && !strncmp(c, comm, n) && (c[n] == '\n' || !c[n]);
}
static int proc_find(const char* comm, char* last){ /* pid of a process with this comm (readdir /proc, no globbing), 0 = none */
    if(last[0] && is_comm(last, comm)) return atoi(last);   /* fast path: the pid found last time */
    last[0] = 0;
    DIR* d = opendir("/proc"); if(!d) return 0;
    struct dirent* e; int found = 0;
    while(!found && (e = readdir(d)))
        if(e->d_name[0] >= '0' && e->d_name[0] <= '9' && is_comm(e->d_name, comm)){
            found = atoi(e->d_name); strncpy(last, e->d_name, 15); }
    closedir(d); return found;
}
static int proc_has(const char* comm){ static char last[16]; return proc_find(comm, last) > 0; }

/* ---- read-only view of ADS's NONDS resource list (apl_dispsrv is ET_EXEC: fixed addresses) ----
 * 0x244818 list head (node 0x60 bytes: payload copy 0x40, +0x40 u8 keep, +0x48 banner, +0x4c fip mode in use, +0x5c next;
 * new nodes go to the head; the LAST node with (mode & 0xf) == 1 is what the FIP shows), 0x244820 winner's mode,
 * 0x256aac winner's text (apl_dispsrv 0x36be8 / 0x36eec). */
#define ADS_HEAD 0x244818u
#define ADS_MODE 0x244820u
#define ADS_TEXT 0x256aacu
typedef struct { uint8_t p[0x40]; uint8_t keep, pad[7]; uint32_t bnr, mode, r50, r54, r58, next; } node_t;
static int ads_mem = -1;
static int ads_rd(uint32_t a, void* b, size_t n){
    if(ads_mem < 0){ static char last[16]; int pid = proc_find("apl_dispsrv", last); if(!pid) return -1;
        char f[32]; snprintf(f, sizeof f, "/proc/%d/mem", pid); ads_mem = open(f, O_RDONLY); if(ads_mem < 0) return -1; }
    return pread(ads_mem, b, n, a) == (ssize_t)n ? 0 : -1;
}
/* walk the list; fill up to max nodes (+addresses); returns count or -1 */
static int ads_list(node_t* out, uint32_t* addr, int max){
    uint32_t a; if(ads_rd(ADS_HEAD, &a, 4)) return -1;
    int n = 0;
    while(a && n < max){ if(ads_rd(a, &out[n], sizeof(node_t))) return -1; addr[n] = a; a = out[n].next; n++; }
    return n;
}
static uint32_t nid(const node_t* x){ uint32_t v; memcpy(&v, x->p, 4); return v; }
static uint32_t nmode(const node_t* x){ uint32_t v; memcpy(&v, x->p + 8, 4); return v; }
static int sv_load(void);
#define ORIGF "/tmp/fipset.orig"
typedef struct { uint32_t magic, id; uint8_t orig[0x40]; char ours[32]; } saved_t;
static saved_t sv;
static int ads_show(void){
    node_t L[16]; uint32_t A[16]; int n = ads_list(L, A, 16);
    if(n < 0){ w("fipset: cannot read apl_dispsrv memory\n"); return 2; }
    char b[200];
    for(int i = 0; i < n; i++){
        char t[33]; memcpy(t, L[i].p + 0x18, 32); t[32] = 0;
        snprintf(b, sizeof b, "res %u t%u b%u f%04x keep %u inuse %04x [%s]%s\n", nid(&L[i]), L[i].p[4], L[i].p[5],
                 nmode(&L[i]), L[i].keep, L[i].mode, t, i == n - 1 ? "  (oldest)" : ""); w(b);
    }
    uint32_t m = 0; char t[33] = {0}; ads_rd(ADS_MODE, &m, 4); ads_rd(ADS_TEXT, t, 32); t[32] = 0;
    snprintf(b, sizeof b, "%d resource(s); FIP NONDS winner mode %04x text [%s]%s\n", n, m, t,
             (m & 0xf) == 1 ? "" : " (no NONDS text: ADS's own display)"); w(b);
    if(sv_load()){ snprintf(b, sizeof b, "borrowed: r%u (saved payload in " ORIGF ", our text [%.32s])\n", sv.id, sv.ours); w(b); }
    return 0;
}
/* ---- set / restore ----
 * ADS shows the OLDEST resource with fip mode 1. At the home screen (and during our 4K playback, which keeps the home
 * app alive underneath) that is ACE's own r50060 "   HOME   ", so a new resource of ours would never be shown. In that
 * case we "borrow" the winning resource: save its current 0x40-byte payload (ADS's copy, read from its memory) to
 * ORIGF, re-send that payload with only text + mode changed, and on restore send the saved payload back unchanged
 * (only if the text there is still ours: if the owner rewrote it meanwhile, its new text stays). Otherwise (no NONDS
 * text up, e.g. after a disc session) we use our own resource FIP_ID and free it on restore. */
#define SAVED_MAGIC 0x46495031u
static int sv_ok = -1;
static int sv_load(void){
    if(sv_ok < 0){ sv_ok = 0; int fd = open(ORIGF, O_RDONLY);
        if(fd >= 0){ if(read(fd, &sv, sizeof sv) == (ssize_t)sizeof sv && sv.magic == SAVED_MAGIC) sv_ok = 1; close(fd); } }
    return sv_ok;
}
static void sv_store(void){
    if(dry) return;
    sv.magic = SAVED_MAGIC; sv_ok = 1;
    int fd = open(ORIGF ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644); if(fd < 0) return;
    write(fd, &sv, sizeof sv); close(fd); rename(ORIGF ".tmp", ORIGF);
}
static void sv_clear(void){ sv_ok = 0; if(!dry) unlink(ORIGF); }
static int fip_set(const char* text, uint32_t mode){
    node_t L[16]; uint32_t A[16]; int n = ads_list(L, A, 16), win = -1, own = -1;
    for(int i = 0; i < n; i++){ if((L[i].mode & 0xf) == 1) win = i; if(nid(&L[i]) == FIP_ID) own = i; }
    uint8_t p[0x40];
    if(win >= 0 && nid(&L[win]) != FIP_ID){
        uint32_t id = nid(&L[win]);
        if(!sv_load() || sv.id != id || strncmp((char*)L[win].p + 0x18, sv.ours, 32)){   /* new borrow / owner rewrote it */
            memset(&sv, 0, sizeof sv); sv.id = id; memcpy(sv.orig, L[win].p, 0x40);
            if(verbose){ char b[96]; snprintf(b, sizeof b, "fipset: borrowing r%u (saved its payload)\n", id); w(b); }
        }
        memcpy(p, L[win].p, 0x40); memcpy(p + 8, &mode, 4); memset(p + 0x18, 0, 32); strncpy((char*)p + 0x18, text, 31);
        memset(sv.ours, 0, 32); strncpy(sv.ours, text, 31); sv_store();
        if(own >= 0) free_own();                 /* a stale resource of ours behind it: drop */
        return send_req(F_NONDS_SET, p);
    }
    own_payload(p, text, mode);
    return send_req(F_NONDS_SET, p);
}
static int fip_restore(void){
    node_t L[16]; uint32_t A[16]; int n = ads_list(L, A, 16), r = 0, own = n < 0;
    for(int i = 0; i < n; i++) if(nid(&L[i]) == FIP_ID) own = 1;
    if(sv_load()){
        for(int i = 0; i < n; i++)
            if(nid(&L[i]) == sv.id && !strncmp((char*)L[i].p + 0x18, sv.ours, 32)){ r |= send_req(F_NONDS_SET, sv.orig); break; }
        sv_clear();
    }
    if(own) r |= free_own();
    return r;
}
static int watch(int ppid, const char* stf, const char* bsf){
    signal(SIGTERM, on_sig); signal(SIGINT, on_sig); signal(SIGHUP, on_sig); signal(SIGPIPE, SIG_IGN);
    if(!dry && ev_open()) return 3;
    char last[40] = "", cur[40], st[512], bs[64];
    int shown = 0, prev = -1 /* 0 play 1 pause */, phase = 0, gone = 0, resend = 0;
    while(!quit){
        if(ppid > 0 && kill(ppid, 0) != 0) break;
        int kind = -1; double pos = -1, base = 0;
        if(rdfile(stf, st, sizeof st) > 0){
            if(!strncmp(st, "state=playing-paused", 20)) kind = 1;
            else if(!strncmp(st, "state=playing", 13) || !strncmp(st, "state=prebuffer", 15) ||
                    !strncmp(st, "state=init", 10) || !strncmp(st, "state=draining", 14)) kind = 0;
            pos = numafter(st, " pos=");
        }
        if(rdfile(bsf, bs, sizeof bs) > 0){ double b = numafter(bs, ""); if(b > 0) base = b; }
        int pl = proc_has("ub820play");
        if(kind >= 0 && !pl) kind = -1;                           /* stale status file */
        if(verbose){ char b[160]; snprintf(b, sizeof b, "fipset: kind %d player %d pos %.1f base %.1f shown %d gone %d\n",
                     kind, pl, pos, base, shown, gone); w(b); }
        if(kind < 0){
            if(shown && ++gone >= 3){ fip_restore(); shown = 0; last[0] = 0; prev = -1; }
        } else {
            gone = 0;
            if(kind != prev){ phase = 0; prev = kind; }
            long t = (long)(base + (pos > 0 ? pos : 0));
            uint32_t mode;
            if(kind == 0 && phase < 2){ strcpy(cur, "   PLAY   "); mode = MODE_TEXT; }
            else if(kind == 1 && (phase / 2) % 2 == 0){ strcpy(cur, "  PAUSE   "); mode = MODE_TEXT; }
            else { counter(cur, sizeof cur, t); mode = MODE_COUNTER; }
            phase++;
            if(strcmp(cur, last) || ++resend >= 10){ fip_set(cur, mode); strcpy(last, cur); shown = 1; resend = 0; }
        }
        drain(0);
        for(int i = 0; i < 10 && !quit; i++){ struct timespec ts = { 0, 100000000 }; nanosleep(&ts, 0); }
    }
    if(shown || sv_load()) fip_restore();
    drain(300); ev_close();
    return 0;
}

int main(int argc, char** argv){
    int i = 1;
    for(; i < argc && argv[i][0] == '-' && argv[i][1] && !argv[i][2]; i++){
        if(argv[i][1] == 'n') dry = 1; else if(argv[i][1] == 'v') verbose = 1; else break; }
    if(i >= argc){ w("usage: fipset [-n] [-v] play T | pause [T] | word W | text STR [MODE] | restore | show | watch [--pid P]\n"); return 1; }
    const char* cmd = argv[i++]; char s[40]; int r;
    if(!strcmp(cmd, "watch")){
        int ppid = 0; const char* stf = "/tmp/ub820play.status"; const char* bsf = "/tmp/ub820run.base";
        for(; i < argc; i++){
            if(!strcmp(argv[i], "--pid") && i + 1 < argc) ppid = atoi(argv[++i]);
            else if(!strcmp(argv[i], "--status") && i + 1 < argc) stf = argv[++i];
            else if(!strcmp(argv[i], "--base") && i + 1 < argc) bsf = argv[++i];
        }
        return watch(ppid, stf, bsf);
    }
    if(!strcmp(cmd, "show")) return ads_show();
    if(!strcmp(cmd, "restore")) r = fip_restore();
    else if(!strcmp(cmd, "play") && i < argc){ long t = parse_t(argv[i]); if(t < 0) return 1; counter(s, sizeof s, t); r = fip_set(s, MODE_COUNTER); }
    else if(!strcmp(cmd, "pause")){
        if(i < argc){ long t = parse_t(argv[i]); if(t < 0) return 1; counter(s, sizeof s, t); r = fip_set(s, MODE_COUNTER); }
        else r = fip_set("  PAUSE   ", MODE_TEXT); }
    else if(!strcmp(cmd, "word") && i < argc){ const char* x = word(argv[i]); if(!x){ w("fipset: unknown word\n"); return 1; } r = fip_set(x, MODE_TEXT); }
    else if(!strcmp(cmd, "text") && i < argc){ uint32_t m = i + 1 < argc ? strtoul(argv[i + 1], 0, 0) : MODE_TEXT;
        if((m & 0xf) != 1){ w("fipset: MODE low nibble must be 1\n"); return 1; } r = fip_set(argv[i], m); }
    else { w("fipset: bad command\n"); return 1; }
    if(!dry){ drain(500); ev_close(); }
    return r ? 3 : 0;
}
