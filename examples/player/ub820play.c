/* ub820play - native MPEG-TS player for the Panasonic DP-UB820 (rooted CFW), through the stock vcavsrv decode server.
 *
 *   ub820play [options] <file.ts | ->
 *
 * Build:  zig cc -target arm-linux-gnueabihf.2.20 -O2 -s ub820play.c -o ub820play -ldl
 * Docs:   ub820play.md (usage, control protocol, launcher example).
 *
 * Proven recipe this implements (~/UB820-cfw/native-access/LOG.md and findings/vcav-*.md):
 *   - stream type 0: raw 188-byte TS, plain VcAvWrite, no chunk list; TDAV demuxes the video PID itself;
 *   - big writes: every VcAvWrite becomes one kernel FeedDec transfer and a vcavsrv session only ever delivers
 *     300 of them (findings/vcav-ts-40mb.md section 5), so the player writes 4 MiB blocks (~1.26 GB per session);
 *   - MOC routing by the player (vcavsrv never routes its decoder to the monitor): 4KOTT (SW_VIDEODL 0x13 + play
 *     mode 8) for UHD, DIVX (SW_DIVX 0x12 + play mode 7) for <= 1080p; home restore (play mode 9 + OSD preset);
 *   - open order video0->video1, stream0->stream1, then audio0->audio1 (the audio OPEN reopens AVD in DVR mode);
 *   - audio (findings/vcav-audio.md, static RE, NOT yet verified live): A/V demux mode (VIDEO + AUDIO property type
 *     2, start on AUDIO PLAY), AC-3 / E-AC-3 / AAC / MPEG audio on a TS PID; --apid none = proven video-only start.
 *
 * Hard rules kept here:
 *   - no stdio at all (zig static / ld-2.20 crashed on the stdout/stderr data symbols): write(2) only;
 *   - never block forever in VcAvWrite (libvcavif retries -ENOSPC every 10 ms with no limit): the player writes
 *     only while the PCR lead is below target AND the FeedDec in-flight count is low, and a forked watchdog kills
 *     a wedged player and restores the home screen;
 *   - never kill vcavsrv: after a clean teardown it exits by itself;
 *   - no window/OSD (flipwin) handling: that is the launcher's job.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dlfcn.h>
#include <signal.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
extern int rename(const char* oldpath, const char* newpath);   /* declared by hand: no <stdio.h> in this program */

/* ======================================================================================================== */
/* exit codes                                                                                               */
/* ======================================================================================================== */
enum {
    RC_OK      = 0,   /* end of stream, or "stop" on the control FIFO */
    RC_USAGE   = 1,
    RC_INPUT   = 2,   /* input missing / unreadable / not 188-byte TS */
    RC_LIB     = 3,   /* dlopen/dlsym of libpthread / libvcavif / libmoc / librpc failed */
    RC_MOC     = 4,   /* MOC routing failed (nothing was opened on vcavsrv) */
    RC_CONNECT = 5,   /* vcavsrv not reachable */
    RC_OPEN    = 6,   /* video/stream/audio handle open failed */
    RC_PROP    = 7,   /* STREAM/VIDEO SETPROPERTY failed */
    RC_NOAVD   = 8,   /* unmute health probe failed: stale AVD state, REBOOT the player before the next run */
    RC_PLAY    = 9,   /* VIDEO PLAY failed */
    RC_WRITE   = 10,  /* VcAvWrite failed (vcavsrv died?) */
    RC_HALT    = 11,  /* decoder halted (elapsed frozen with data pending) or never started presenting */
    RC_LIMIT   = 12,  /* per-session transfer budget used up: input truncated (the log gives the resume offset) */
    RC_ASWFAIL = 13,  /* audio-fix 2026-11-29: an audio track switch failed and so did the switch back; status audio= is
                       * the track to restart on (the launcher restarts at the position instead of going home) */
    RC_REOPEN  = 14,  /* seek-polish: an in-session seek (ctl "reopen") failed after the old feed was stopped; the
                       * launcher restarts at /tmp/ub820run.base (the seek target) the classic way */
    RC_SIGNAL  = 128  /* + signal number: stopped cleanly by SIGINT/SIGTERM/SIGHUP */
};

/* ======================================================================================================== */
/* logging and small helpers: write(2) only                                                                 */
/* ======================================================================================================== */
typedef struct { char b[1024]; int n; } sbuf;

static void sb_c(sbuf* s, char c){ if(s->n < (int)sizeof s->b - 2) s->b[s->n++] = c; }
static void sb_s(sbuf* s, const char* t){ while(*t) sb_c(s, *t++); }
static void sb_u(sbuf* s, unsigned long long u, int mindig){
    char t[24]; int i = 0;
    do { t[i++] = (char)('0' + u % 10); u /= 10; } while(u || i < mindig);
    while(i) sb_c(s, t[--i]);
}
static void sb_i(sbuf* s, long long v){
    if(v < 0){ sb_c(s, '-'); sb_u(s, (unsigned long long)(-(v + 1)) + 1, 1); } else sb_u(s, (unsigned long long)v, 1);
}
static void sb_x(sbuf* s, unsigned v){
    static const char H[] = "0123456789abcdef"; int started = 0;
    sb_s(s, "0x");
    for(int i = 28; i >= 0; i -= 4){ int d = (int)((v >> i) & 15); if(d || started || i == 0){ sb_c(s, H[d]); started = 1; } }
}
static void sb_t45(sbuf* s, long long t){            /* 45 kHz ticks -> seconds, 3 decimals */
    if(t < 0){ sb_c(s, '-'); t = -t; }
    long long ms = t / 45;
    sb_u(s, (unsigned long long)(ms / 1000), 1); sb_c(s, '.'); sb_u(s, (unsigned long long)(ms % 1000), 3);
}
static void write_all(int fd, const char* p, size_t n){
    while(n){ ssize_t r = write(fd, p, n); if(r < 0){ if(errno == EINTR) continue; return; } p += r; n -= (size_t)r; }
}

enum { LV_DBG, LV_INFO, LV_WARN, LV_ERR };
static int g_loglevel = LV_INFO;
static const char* g_logtag = "ub820play: ";
static sbuf L;                                       /* the log line being built */
static void lo(const char* s){ sb_s(&L, s); }
static void lo_i(long long v){ sb_i(&L, v); }
static void lo_x(unsigned v){ sb_x(&L, v); }
static void lo_t(long long t45){ sb_t45(&L, t45); }
static void lend(int lvl){
    if(lvl >= g_loglevel){
        sbuf o; o.n = 0;
        sb_s(&o, g_logtag);
        {   /* seek-polish 2026-11-29: UB820_LOGTS=1 -> "[wall ms % 1e8] " (same clock as mocpoll's 2nd column) */
            static int ts = -1; if(ts < 0){ const char* e = getenv("UB820_LOGTS"); ts = e && *e == '1'; }
            if(ts){ struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
                    sb_c(&o, '['); sb_i(&o, (t.tv_sec * 1000LL + t.tv_nsec / 1000000) % 100000000LL); sb_s(&o, "] "); } }
        if(lvl == LV_WARN) sb_s(&o, "WARNING: ");
        if(lvl == LV_ERR)  sb_s(&o, "ERROR: ");
        L.b[L.n] = 0; sb_s(&o, L.b); o.b[o.n++] = '\n';
        write_all(2, o.b, (size_t)o.n);
    }
    L.n = 0;
}
#define LOG1(lvl, s) do{ lo(s); lend(lvl); }while(0)

static long long now_ms(void){
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static void sleep_ms(long ms){
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while(nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}
static int env_int(const char* name, int dflt){
    const char* v = getenv(name); return (v && *v) ? (int)strtol(v, 0, 0) : dflt;
}
static void put32(uint8_t* p, int off, uint32_t v){ memcpy(p + off, &v, 4); }
static void put16(uint8_t* p, int off, uint16_t v){ memcpy(p + off, &v, 2); }
static uint32_t get32(const uint8_t* p, int off){ uint32_t v; memcpy(&v, p + off, 4); return v; }

/* ======================================================================================================== */
/* vcavsrv client API (libvcavif.so.0) and device ioctls.  [C] = confirmed in code or live, see findings      */
/* ======================================================================================================== */
typedef int  (*connect_t)(int);
typedef int  (*create_t)(void);
typedef int  (*open_t)(const char*, int);
typedef int  (*ioctl_t)(int, unsigned, void*, int, const char*, int);   /* trailing (file, line): server log only */
typedef int  (*ioctlr_t)(int, unsigned, int, const char*, int);
typedef int  (*write_t)(int, void*, int);
typedef int  (*ctrl_t)(int);
typedef int  (*close_t)(int);
typedef void (*delete_t)(void);
static connect_t VcAvConnect; static create_t VcAvCreate; static open_t VcAvOpen; static ioctl_t VcAvIoctl_func;
static ioctlr_t VcAvIoctl_funcR; static write_t VcAvWrite; static ctrl_t VcAvCtrl; static close_t VcAvClose;
static delete_t VcAvDelete;

#define VCAV_CTRL_RESUME   1          /* susp=0 (boot state) */
#define VCAV_CTRL_RELEASE  5          /* close TDAV, stop+close all AVD (omplayer close) */

#define VIDEO_IOCOPENQRY        0x8054d601u  /* 0x54 */
#define VIDEO_IOCCONTROL        0x8008d602u  /* {u32 sub, u32 param} */
#define VIDEO_IOCSETPROPERTY    0x8044d603u  /* 0x44 */
#define VIDEO_IOCGETPROPERTY    0x4044d604u  /* 0x44 */
#define VIDEO_IOCWAITSTATE      0x4004d605u  /* 4: 2 = AVAILABLE, 1 = LOST */
#define STREAM_IOCOPENQRY       0x4004d601u  /* 0x48 */
#define STREAM_IOCSETPROPERTY   0x8004d602u  /* 0x40: byte0 = stream type */
#define STREAM_IOCGETPROPERTY   0x4004d603u  /* 0x40 */
#define STREAM_IOCPLAY          0x8004d606u  /* 0x80, contents ignored by the server */
#define STREAM_IOCRESET         0x0000d608u  /* funcR(fd, cmd, 0): after open and before close */
#define STREAM_IOCELAPSED       0x4004d610u  /* 8: w0 = display PTS in 45 kHz (AVD_GetPlayINF +8); 0 until the first
                                                picture, frozen while paused [C] */
#define STREAM_IOCFEEDSTAT      0x8004d617u  /* 8: {0x46800, FeedDecs in flight 0..3} (vcavsrv 0x1aa90) [C live] */
#define AUDIO_IOCOPENQRY        0x4030d701u  /* 0x30 */
#define AUDIO_IOCCONTROL        0x8008d702u  /* {u32 sub, u32 param}: 0 PLAY (= A/V start), 1 STOP (= A/V stop), 3 no-op */
#define AUDIO_IOCSETPROPERTY    0x8020d703u  /* 0x20, plain memcpy on the server: consumed at the next A/V start */
#define AUDIO_IOCGETPROPERTY    0x4020d704u  /* 0x20 */
enum { ACTL_PLAY = 0, ACTL_STOP = 1, ACTL_UNMUTE = 3 };

/* VIDEO_IOCCONTROL sub-commands (vcavsrv table @0x182fc) [C]. Pause = do_pause_on/off -> AVD_ControlMode. */
enum { VCTL_PLAY = 0, VCTL_STOP = 1, VCTL_MUTE = 2, VCTL_UNMUTE = 3, VCTL_PAUSE_ON = 4, VCTL_PAUSE_OFF = 5 };

/* VIDEO property +0x11 codec ids (get_avd_video_codec @0x16d94) [C] */
enum { VC_MPEG2 = 0, VC_H264 = 2, VC_VC1 = 3, VC_HEVC = 4, VC_VP9 = 5 };
/* --- DivX agent block: MPEG-4 Part 2 (DivX/Xvid SP/ASP) = AVD video codec 5. Stock vcavsrv has no mapping; vcavsrv.m4
 * returns (vcav - 0x20) from get_avd_video_codec's default case, so vcav 0x25 -> AVD 5, and fills the AVD codec info on
 * the play-only start (findings/divx-hw-and-encode.md 1.10-1.13). With a stock vcavsrv 0x25 plays as H.264: no picture. */
enum { VC_MPEG4 = 0x25 };
static const struct { const char* name; int id; } g_codecs[] = {
    { "mpeg2", VC_MPEG2 }, { "h264", VC_H264 }, { "vc1", VC_VC1 }, { "hevc", VC_HEVC }, { "vp9", VC_VP9 },
    { "mpeg4", VC_MPEG4 } };
/* --- end DivX agent block --- */
static const char* codec_name(int id){
    for(unsigned i = 0; i < sizeof g_codecs / sizeof g_codecs[0]; i++) if(g_codecs[i].id == id) return g_codecs[i].name;
    return "?";
}

/* AUDIO property +0x02 = vcav audio codec -> AVD codec (vcav_avd_get_avd_audiocodec @0x16590) [C]; names from
 * apl_bdv's BD coding_type table and omplayer dumpts (findings/vcav-audio.md 3). DTS, DTS-HD, TrueHD and LPCM are
 * NOT reachable through vcavsrv: transcode them (ffmpeg -c:a eac3 -b:a 640k). WMA (12) needs an ASF header ioctl
 * that is not implemented here. */
enum { AC_AAC = 0, AC_AC3 = 1, AC_MPEG = 2, AC_HEAAC = 7, AC_EAC3 = 8 };
static const struct { const char* name; int id; } g_acodecs[] = {
    { "aac", AC_AAC }, { "ac3", AC_AC3 }, { "eac3", AC_EAC3 }, { "ddp", AC_EAC3 }, { "mpeg", AC_MPEG }, { "mp2", AC_MPEG },
    { "mp3", AC_MPEG }, { "heaac", AC_HEAAC } };
static const char* acodec_name(int id){
    for(unsigned i = 0; i < sizeof g_acodecs / sizeof g_acodecs[0]; i++) if(g_acodecs[i].id == id) return g_acodecs[i].name;
    return "raw";
}
static int parse_acodec(const char* s){             /* name or number 0..255; -1 = invalid */
    for(unsigned i = 0; i < sizeof g_acodecs / sizeof g_acodecs[0]; i++) if(!strcmp(s, g_acodecs[i].name)) return g_acodecs[i].id;
    char* e; long v = strtol(s, &e, 0);
    return (e != s && !*e && v >= 0 && v < 256) ? (int)v : -1;
}

#define STREAM_TYPE_TS188  0          /* raw 188-byte TS ring mode [C live] */
#define PID_DEFAULT        0x1011     /* video and PCR PID of `ffmpeg -streamid 0:4113` */

/* Limits [C: findings/vcav-ts-40mb.md, vcav-hevc-tiles.md, LOG 2026-11-27 ~22:40 and ~23:25] */
#define TS_PKT        188
#define BLOCK_MAX     (4L * 1024 * 1024 / TS_PKT * TS_PKT)    /* 4194280; one write must stay <= ~4.37 MB */
#define BLOCK_DEF     (1L * 1024 * 1024 / TS_PKT * TS_PKT)    /* 1048476; smaller writes = smoother 4K (2026-11-28 test) */
#define BLOCK_MIN     (TS_PKT * 512L)
#define PREBUF_MAX    (2L * 1024 * 1024 / TS_PKT * TS_PKT)    /* before PLAY the type-0 ring takes only a few MB */
#define RING_EST      (9L * 1024 * 1024)                       /* type-0 rtsc ring, >= ~9.3 MB live [I] */
#define SESSION_XFERS 300                                      /* FeedDec transfers per vcavsrv session [C live] */
#define SESSION_WARN  290
#define PARTIAL_MIN   (256L * 1024)                           /* smallest early (starving-input) write */

static int ioc(int fd, unsigned cmd, void* arg, int sz){
    int r = VcAvIoctl_func(fd, cmd, arg, sz, "ub820play", __LINE__);
    if(g_loglevel <= LV_DBG){ lo("  ioctl "); lo_x(cmd); lo(" -> "); lo_i(r); lend(LV_DBG); }
    return r;
}
static int vctl(int vfd, unsigned sub){
    uint32_t a[2] = { sub, 0 };
    int r = ioc(vfd, VIDEO_IOCCONTROL, a, 8);
    if(r < 0){ lo("VIDEO_IOCCONTROL sub "); lo_i(sub); lo(" failed: "); lo_i(r); lend(LV_WARN); }
    return r;
}

/* ======================================================================================================== */
/* options                                                                                                  */
/* ======================================================================================================== */
static struct {
    const char* input;
    int codec;            /* -1 = from the PMT */
    int route4k;          /* 1 = 4KOTT routing, 0 = DIVX routing */
    int vpid, pcrpid;     /* -1 = from the PMT, else PID_DEFAULT */
    int apid, acodec;     /* apid: -1 = first playable audio track in the PMT, -2 = none (video-only);
                             acodec: vcav audio codec, -1 = from the PMT */
    int afs;              /* audio sampling rate in Hz (AUDIO property +0x1c; 0 also means 48 kHz) */
    double lead;          /* seconds of PCR lead over the display clock */
    const char* ctl;      /* control FIFO, "" = none */
    const char* status;   /* status file, "" = none */
    long block;           /* bytes per VcAvWrite */
    int max_writes;       /* stop feeding after this many writes (session transfer budget) */
    int max_inflight;     /* write only while FeedDecs in flight <= this */
    int inflight_set;     /* --max-inflight given: no automatic clamp */
    int watchdog;         /* seconds without main-loop progress before the watchdog fires; 0 = off */
    int width, height, fps1000;
    int vfpre;            /* --vf CODE: MOC_VideoFormat to report before PLAY (HDMI mode set ahead, like the disc path) */
} O;

static const char USAGE[] =
"usage: ub820play [options] <file.ts | ->\n"
"  --codec mpeg2|h264|vc1|hevc|vp9|mpeg4  video codec (default: from the PMT; mpeg4 needs vcavsrv.m4)\n"
"  --4k | --hd                      4KOTT routing (UHD; the home UI is torn down) | DIVX routing (<=1080p, default)\n"
"  --vpid PID  --pcrpid PID         video / PCR PID (default: from the PMT, else 0x1011)\n"
"  --apid PID|none                  audio PID (default: first playable audio track in the PMT; none = video only)\n"
"  --acodec aac|ac3|eac3|mpeg|heaac|N  vcav audio codec (default: from the PMT)\n"
"  --afs HZ                         audio sampling rate (default 48000)\n"
"  --lead SECONDS                   PCR lead kept ahead of the display clock (default 3)\n"
"  --ctl PATH                       control FIFO (default /tmp/ub820play.ctl; \"\" = off)\n"
"  --status PATH                    status file (default /tmp/ub820play.status; \"\" = off)\n"
"  --block BYTES                    bytes per write, 96256..4194280 (default 1048476)\n"
"  --max-writes N                   writes per vcavsrv session (default 300 = the FeedDec limit)\n"
"  --max-inflight N                 write only while FeedDecs in flight <= N, 0..2 (default 2)\n"
"  --watchdog SECONDS               kill + home restore if the player is wedged (default 20; 0 = off)\n"
"  --size WxH  --fps F              VIDEO property size / rate (default 1920x1080, 24)\n"
"  --quiet | -v                     warnings and errors only | debug log\n";

static int parse_num(const char* s, long* out){
    char* e; errno = 0; long v = strtol(s, &e, 0);
    if(errno || e == s || *e) return -1;
    *out = v; return 0;
}
static int parse_args(int argc, char** argv){
    O.codec = -1; O.vpid = -1; O.pcrpid = -1; O.apid = -1; O.acodec = -1; O.afs = 48000; O.lead = 3.0;
    O.ctl = "/tmp/ub820play.ctl"; O.status = "/tmp/ub820play.status";
    O.block = BLOCK_DEF; O.max_writes = 2147483647;   /* unlimited: draining the server's per-transfer events
                                                              * (drain_events) removes the old 300-transfer stall;
                                                              * UB820_DRAIN=0 restores the 300 cap */
    if(getenv("UB820_DRAIN") && !atoi(getenv("UB820_DRAIN"))) O.max_writes = SESSION_XFERS; O.max_inflight = 2; O.watchdog = 20;
    O.width = 1920; O.height = 1080; O.fps1000 = 24000; O.vfpre = -1;
    for(int i = 1; i < argc; i++){
        const char* a = argv[i];
        if(a[0] != '-' || !strcmp(a, "-")){
            if(O.input){ LOG1(LV_ERR, "more than one input given"); return -1; }
            O.input = a; continue;
        }
        if(!strcmp(a, "--")){
            if(i + 1 >= argc || O.input || i + 2 < argc){ LOG1(LV_ERR, "exactly one input after --"); return -1; }
            O.input = argv[++i]; continue; }
        if(!strcmp(a, "-h") || !strcmp(a, "--help")){ write_all(1, USAGE, sizeof USAGE - 1); exit(0); }
        if(!strcmp(a, "--4k")){ O.route4k = 1; continue; }
        if(!strcmp(a, "--hd")){ O.route4k = 0; continue; }
        if(!strcmp(a, "--quiet") || !strcmp(a, "-q")){ g_loglevel = LV_WARN; continue; }
        if(!strcmp(a, "-v") || !strcmp(a, "--verbose")){ g_loglevel = LV_DBG; continue; }
        /* options with a value: "--opt value" or "--opt=value" */
        const char* val = 0; char name[32]; const char* eq = strchr(a, '=');
        if(eq){ size_t n = (size_t)(eq - a); if(n >= sizeof name) n = sizeof name - 1; memcpy(name, a, n); name[n] = 0; val = eq + 1; }
        else { size_t n = strlen(a); if(n >= sizeof name) n = sizeof name - 1; memcpy(name, a, n); name[n] = 0;
               if(i + 1 < argc) val = argv[++i]; }
        if(!val){ lo("option "); lo(name); lo(" needs a value"); lend(LV_ERR); return -1; }
        long n = 0;
        if(!strcmp(name, "--codec")){
            O.codec = -2;
            for(unsigned k = 0; k < sizeof g_codecs / sizeof g_codecs[0]; k++) if(!strcmp(val, g_codecs[k].name)) O.codec = g_codecs[k].id;
            if(O.codec == -2){ lo("unknown codec '"); lo(val); lo("'"); lend(LV_ERR); return -1; }
        }
        else if(!strcmp(name, "--vpid")   && !parse_num(val, &n) && n > 0 && n < 0x1fff) O.vpid = (int)n;
        else if(!strcmp(name, "--pcrpid") && !parse_num(val, &n) && n > 0 && n < 0x1fff) O.pcrpid = (int)n;
        else if(!strcmp(name, "--apid") && !strcmp(val, "none")) O.apid = -2;
        else if(!strcmp(name, "--apid")   && !parse_num(val, &n) && n > 0 && n < 0x1fff) O.apid = (int)n;
        else if(!strcmp(name, "--acodec") && (O.acodec = parse_acodec(val)) >= 0) {}
        else if(!strcmp(name, "--afs") && !parse_num(val, &n) && n >= 0 && n <= 192000) O.afs = (int)n;
        else if(!strcmp(name, "--lead")){ char* e; double d = strtod(val, &e);
            if(e == val || *e || d < 0.5 || d > 30){ LOG1(LV_ERR, "--lead must be 0.5..30 seconds"); return -1; } O.lead = d; }
        else if(!strcmp(name, "--ctl")) O.ctl = val;
        else if(!strcmp(name, "--status")) O.status = val;
        else if(!strcmp(name, "--block") && !parse_num(val, &n)){
            if(n < BLOCK_MIN) n = BLOCK_MIN;
            if(n > BLOCK_MAX) n = BLOCK_MAX;
            O.block = n / TS_PKT * TS_PKT; }
        else if(!strcmp(name, "--max-writes") && !parse_num(val, &n) && n >= 1 && n <= 100000) O.max_writes = (int)n;
        else if(!strcmp(name, "--max-inflight") && !parse_num(val, &n) && n >= 0 && n <= 2){ O.max_inflight = (int)n; O.inflight_set = 1; }
        else if(!strcmp(name, "--watchdog") && !parse_num(val, &n) && n >= 0 && n <= 3600) O.watchdog = (int)n;
        else if(!strcmp(name, "--size")){ char* e; long w = strtol(val, &e, 10), h = (*e == 'x' || *e == 'X') ? strtol(e + 1, &e, 10) : 0;
            if(w < 16 || h < 16 || w > 8192 || h > 8192 || *e){ LOG1(LV_ERR, "--size wants WxH"); return -1; }
            O.width = (int)w; O.height = (int)h; }
        else if(!strcmp(name, "--fps")){ char* e; double d = strtod(val, &e);
            if(e == val || *e || d < 1 || d > 240){ LOG1(LV_ERR, "--fps must be 1..240"); return -1; } O.fps1000 = (int)(d * 1000 + 0.5); }
        else if(!strcmp(name, "--vf") && !parse_num(val, &n) && n > 0 && n < 0x40) O.vfpre = (int)n;
        else { lo("bad option or value: "); lo(name); lo(" "); lo(val); lend(LV_ERR); return -1; }
    }
    if(!O.input){ write_all(2, USAGE, sizeof USAGE - 1); return -1; }
    /* default: in-flight blocks + the new one must fit the ~9 MiB type-0 ring (gate: written - consumed + len <= ring).
     * An explicit --max-inflight is taken as given (2 = the server's own gate). */
    if(!O.inflight_set){
        if(O.max_inflight >= 1 && 2 * O.block > RING_EST - 512 * 1024) O.max_inflight = 0;
        if(O.max_inflight == 2 && 3 * O.block > RING_EST - 512 * 1024) O.max_inflight = 1;
    }
    return 0;
}

/* ======================================================================================================== */
/* signals: handled only inside pselect() (blocked everywhere else, so no VcAv call is ever interrupted)    */
/* ======================================================================================================== */
static volatile sig_atomic_t g_sig;
static sigset_t g_waitmask, g_origmask;                     /* mask used while waiting in pselect: termination signals open */
static void on_signal(int s){ if(!g_sig) g_sig = s; }

static void signals_setup(void){
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal; sigemptyset(&sa.sa_mask); sa.sa_flags = 0;       /* no SA_RESTART */
    sigaction(SIGINT, &sa, 0); sigaction(SIGTERM, &sa, 0); sigaction(SIGHUP, &sa, 0);
    signal(SIGPIPE, SIG_IGN);       /* a dead vcavsrv / closed pipe must give -1, not kill us mid-teardown */
    sigset_t blk; sigemptyset(&blk); sigaddset(&blk, SIGINT); sigaddset(&blk, SIGTERM); sigaddset(&blk, SIGHUP);
    sigprocmask(SIG_BLOCK, &blk, &g_waitmask);
    g_origmask = g_waitmask;
    sigdelset(&g_waitmask, SIGINT); sigdelset(&g_waitmask, SIGTERM); sigdelset(&g_waitmask, SIGHUP);
}

/* ======================================================================================================== */
/* MPEG-TS input: 188-byte packets, resync on a lost 0x47, PCR / PTS / PSI tracking                         */
/* ======================================================================================================== */
/* Read-ahead buffer. Large (default 24 MiB, UB820_RBUF=MiB) so the producer (ffmpeg) runs ahead of the decoder and its
 * periodic ~0.5 s output gaps (live audio transcode, 2026-11-28) never reach the feed. Ring-less: data lives at
 * r[ro .. ro+rlen), compacted when ro passes half the buffer. */
static long RBUF_CAP = 24L * 1024 * 1024;
static struct {
    int fd, eof, is_stdin;
    uint8_t* r; long rlen, ro;            /* raw read buffer: valid bytes at r[ro .. ro+rlen) */
    int synced, m2ts_checked;
    long long in_pos;                     /* input bytes moved out of the read buffer (packets + skipped) */
    long long skipped; long resyncs;
} IN;

static struct {
    uint8_t* b; long len, cap;            /* the next VcAvWrite block (whole packets) */
    int pcr_valid; uint32_t pcr_last;     /* last PCR (45 kHz) inside the block */
} BLK;

static struct {
    int vpid, pcrpid;                     /* PIDs used for tracking (final after the prebuffer) */
    int track;                            /* 0 = PSI only (prebuffer scan), 1 = PCR/PTS */
    int pcr_first_valid; uint32_t pcr_first;
    int pcr_any_valid;   uint32_t pcr_any;            /* last PCR appended to any block */
    int pts_first_valid; uint32_t pts_first;
    int pts_max_valid;   uint32_t pts_max;            /* max video PTS (45 kHz) appended */
    /* PSI auto-detection */
    int pmt_pid, pmt_seen, pmt_vpid, pmt_vtype, pmt_pcrpid;
    int n_audio; struct { int pid, stype, desc, acodec; } audio[8];   /* acodec -1 = not playable via vcavsrv */
    int other_pcr_pid;                                 /* a PID that carries PCR but is not the PCR PID */
} TS;

static int stream_type_codec(int st){
    switch(st){ case 0x01: case 0x02: return VC_MPEG2; case 0x1b: return VC_H264; case 0x24: return VC_HEVC;
                case 0xea: return VC_VC1;
                case 0x10: return VC_MPEG4;   /* DivX agent: MPEG-4 Visual (ffmpeg mpegts writes 0x10) */
                default: return -1; }
}
/* PMT audio stream -> vcav audio codec: 1 = audio but not playable, -2 = not audio. `desc` = AC-3 (0x6a), E-AC-3
 * (0x7a) or DTS (0x7b) descriptor tag for DVB-style private streams (stream_type 0x06), else 0. */
static int stream_type_acodec(int st, int desc){
    switch(st){
    case 0x0f: return AC_AAC;                      /* ADTS AAC: what vcavsrv itself feeds AVD */
    case 0x81: return AC_AC3;
    case 0x87: return AC_EAC3;                     /* ffmpeg mpegts writes E-AC-3 as 0x87 */
    case 0x03: case 0x04: return AC_MPEG;
    case 0x06: return desc == 0x6a ? AC_AC3 : desc == 0x7a ? AC_EAC3 : desc == 0x7b ? -1 : -2;
    case 0x11: case 0x80: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86: case 0x8a: case 0xa1: case 0xa2:
        return -1;                                 /* LATM, LPCM, DTS*, TrueHD, BD DD+ secondary: not reachable */
    default: return -2;
    }
}
static const char* stream_type_name(int st, int desc){
    switch(st){
    case 0x03: case 0x04: return "mpeg-audio"; case 0x0f: return "aac"; case 0x11: return "aac-latm";
    case 0x80: return "lpcm"; case 0x81: return "ac3"; case 0x87: case 0x84: case 0xa1: return "eac3";
    case 0x82: case 0x8a: return "dts"; case 0x83: return "truehd"; case 0x85: case 0x86: case 0xa2: return "dts-hd";
    case 0x06: return desc == 0x6a ? "ac3" : desc == 0x7a ? "eac3" : desc == 0x7b ? "dts" : "private";
    default: return "?";
    }
}
/* PSI section start inside one packet; sections spanning packets are ignored (ffmpeg never does that for PAT/PMT) */
static const uint8_t* psi_section(const uint8_t* p, int* len){
    if(!(p[1] & 0x40)) return 0;                                  /* PUSI */
    int off = 4;
    if(p[3] & 0x20) off += 1 + p[4];                              /* adaptation field */
    if(!(p[3] & 0x10) || off >= TS_PKT) return 0;
    off += 1 + p[off];                                            /* pointer field */
    if(off + 3 > TS_PKT) return 0;
    int sl = ((p[off + 1] & 0x0f) << 8) | p[off + 2];
    if(off + 3 + sl > TS_PKT || sl < 9) return 0;
    *len = 3 + sl; return p + off;
}
static void ts_psi(const uint8_t* p, int pid){
    int sl; const uint8_t* s = psi_section(p, &sl); if(!s) return;
    if(pid == 0 && s[0] == 0x00 && !TS.pmt_pid){
        for(int i = 8; i + 4 <= sl - 4; i += 4){
            int prog = (s[i] << 8) | s[i + 1], ppid = ((s[i + 2] & 0x1f) << 8) | s[i + 3];
            if(prog != 0){ TS.pmt_pid = ppid; break; }
        }
    } else if(pid == TS.pmt_pid && s[0] == 0x02 && !TS.pmt_seen){
        TS.pmt_seen = 1;
        TS.pmt_pcrpid = ((s[8] & 0x1f) << 8) | s[9];
        int pil = ((s[10] & 0x0f) << 8) | s[11];
        for(int i = 12 + pil; i + 5 <= sl - 4; ){
            int st = s[i], epid = ((s[i + 1] & 0x1f) << 8) | s[i + 2], eil = ((s[i + 3] & 0x0f) << 8) | s[i + 4];
            if(!TS.pmt_vpid && stream_type_codec(st) >= 0){ TS.pmt_vpid = epid; TS.pmt_vtype = st; }
            int desc = 0;
            for(int d = i + 5; d + 2 <= i + 5 + eil && d + 2 <= sl - 4; d += 2 + s[d + 1])
                if(s[d] == 0x6a || s[d] == 0x7a || s[d] == 0x7b){ desc = s[d]; break; }
            if(TS.n_audio < 8 && stream_type_acodec(st, desc) != -2){
                TS.audio[TS.n_audio].pid = epid; TS.audio[TS.n_audio].stype = st; TS.audio[TS.n_audio].desc = desc;
                TS.audio[TS.n_audio].acodec = stream_type_acodec(st, desc); TS.n_audio++;
            }
            i += 5 + eil;
        }
    }
}
static void ts_packet(const uint8_t* p){
    int pid = ((p[1] & 0x1f) << 8) | p[2];
    int afc = (p[3] >> 4) & 3;
    if(!TS.track){ if(pid == 0 || (TS.pmt_pid && pid == TS.pmt_pid)) ts_psi(p, pid); return; }
    if((afc & 2) && p[4] >= 7 && (p[5] & 0x10)){                 /* PCR: 33-bit base / 2 = 45 kHz, fits u32 */
        uint32_t base_hi = ((uint32_t)p[6] << 24) | ((uint32_t)p[7] << 16) | ((uint32_t)p[8] << 8) | p[9];
        uint32_t pcr45 = base_hi;                                 /* = (33-bit base) >> 1 */
        if(pid == TS.pcrpid){
            BLK.pcr_valid = 1; BLK.pcr_last = pcr45;
            TS.pcr_any_valid = 1; TS.pcr_any = pcr45;
            if(!TS.pcr_first_valid){ TS.pcr_first_valid = 1; TS.pcr_first = pcr45; }
        } else if(!TS.other_pcr_pid) TS.other_pcr_pid = pid;
    }
    if(pid == TS.vpid && (p[1] & 0x40) && (afc & 1)){           /* PES header: take the PTS */
        int off = 4 + ((afc & 2) ? 1 + p[4] : 0);
        if(off + 14 <= TS_PKT && p[off] == 0 && p[off + 1] == 0 && p[off + 2] == 1 && (p[off + 7] & 0x80)){
            const uint8_t* h = p + off + 9;
            uint32_t pts45 = ((uint32_t)(h[0] & 0x0e) << 28) | ((uint32_t)h[1] << 21) | ((uint32_t)(h[2] >> 1) << 14)
                           | ((uint32_t)h[3] << 6) | (uint32_t)(h[4] >> 2);   /* (33-bit PTS) >> 1 */
            if(!TS.pts_first_valid){ TS.pts_first_valid = 1; TS.pts_first = pts45; }
            if(!TS.pts_max_valid || (int32_t)(pts45 - TS.pts_max) > 0){ TS.pts_max_valid = 1; TS.pts_max = pts45; }
        }
    }
}

/* Move whole packets from the read buffer into the block, up to `cap` bytes. Returns -1 on unsupported input. */
static int packetize(long cap){
    long i = 0;
    if(!IN.m2ts_checked && IN.rlen >= 2 * 192 + 8){
        IN.m2ts_checked = 1;
        const uint8_t* r = IN.r + IN.ro;
        if(r[0] != 0x47 && r[4] == 0x47 && r[196] == 0x47 && r[388] == 0x47){
            LOG1(LV_ERR, "input looks like 192-byte M2TS/TTS packets; remux to plain 188-byte MPEG-TS (-f mpegts)");
            return -1;
        }
    }
    while(IN.rlen - i >= TS_PKT && BLK.len + TS_PKT <= cap){
        const uint8_t* q = IN.r + IN.ro + i;
        if(q[0] == 0x47){
            if(!IN.synced){                                       /* lock only on two sync bytes in a row */
                if(IN.rlen - i < 2 * TS_PKT && !IN.eof) break;    /* need more data to confirm */
                if(IN.rlen - i >= 2 * TS_PKT && q[TS_PKT] != 0x47){ i++; IN.skipped++; continue; }
                IN.synced = 1;
                if(IN.skipped){ lo("TS sync (re)acquired at input byte "); lo_i(IN.in_pos + i); lo(" after skipping ");
                                lo_i(IN.skipped); lo(" bytes in total"); lend(IN.resyncs <= 10 ? LV_WARN : LV_DBG); }
            }
            memcpy(BLK.b + BLK.len, q, TS_PKT);
            ts_packet(BLK.b + BLK.len);
            BLK.len += TS_PKT; i += TS_PKT;
        } else {
            if(IN.synced){ IN.synced = 0; IN.resyncs++;
                if(IN.resyncs <= 10){ lo("TS sync lost at input byte "); lo_i(IN.in_pos + i); lo(", resyncing"); lend(LV_WARN); } }
            i++; IN.skipped++;
        }
    }
    if(i){ IN.ro += i; IN.rlen -= i; IN.in_pos += i;
           if(IN.rlen == 0) IN.ro = 0;
           else if(IN.ro > RBUF_CAP / 2 || IN.rlen < 4096){ memmove(IN.r, IN.r + IN.ro, (size_t)IN.rlen); IN.ro = 0; } }
    if(IN.eof && IN.rlen > 0 && IN.rlen < TS_PKT){             /* trailing partial packet */
        lo("dropping "); lo_i(IN.rlen); lo(" trailing bytes (partial TS packet)"); lend(LV_WARN);
        IN.in_pos += IN.rlen; IN.rlen = 0;
    }
    return 0;
}
/* One read() into the read buffer (the caller made sure the fd is readable or regular). */
static int input_read(void){
    if(IN.eof || IN.rlen >= RBUF_CAP) return 0;
    if(IN.ro + IN.rlen >= RBUF_CAP){ memmove(IN.r, IN.r + IN.ro, (size_t)IN.rlen); IN.ro = 0; }
    long room = RBUF_CAP - IN.ro - IN.rlen; if(room > 1024 * 1024) room = 1024 * 1024;
    ssize_t r = read(IN.fd, IN.r + IN.ro + IN.rlen, (size_t)room);
    if(r < 0){
        if(errno == EINTR || errno == EAGAIN) return 0;
        lo("input read error: "); lo(strerror(errno)); lo(" (treated as end of input)"); lend(LV_ERR);
        IN.eof = 1; return -1;
    }
    if(r == 0){ IN.eof = 1; return 0; }
    IN.rlen += r;
    return 0;
}
static int input_done(void){ return IN.eof && IN.rlen < TS_PKT; }

/* ======================================================================================================== */
/* control FIFO and status file                                                                             */
/* ======================================================================================================== */
static int g_ctl_fd = -1, g_ctl_created;
static char g_ctl_line[256]; static int g_ctl_len, g_ctl_overflow;

static void ctl_open(void){
    if(!O.ctl || !*O.ctl) return;
    struct stat st;
    if(stat(O.ctl, &st) == 0){
        if(S_ISREG(st.st_mode) && unlink(O.ctl) == 0){        /* e.g. "echo stop > ctl" with no player running */
            lo(O.ctl); lo(" was a regular file: replaced by the control FIFO"); lend(LV_WARN);
            if(mkfifo(O.ctl, 0666) == 0) g_ctl_created = 1;
            else { lo("mkfifo "); lo(O.ctl); lo(": "); lo(strerror(errno)); lo(": control disabled"); lend(LV_WARN); return; }
        } else if(!S_ISFIFO(st.st_mode)){ lo(O.ctl); lo(" exists and is not a FIFO: control disabled"); lend(LV_WARN); return; }
    } else if(mkfifo(O.ctl, 0666) == 0) g_ctl_created = 1;
    else { lo("mkfifo "); lo(O.ctl); lo(": "); lo(strerror(errno)); lo(": control disabled"); lend(LV_WARN); return; }
    /* O_RDWR: we are a writer too, so a client closing its end never leaves us at a permanent EOF */
    g_ctl_fd = open(O.ctl, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if(g_ctl_fd < 0){ lo("open "); lo(O.ctl); lo(": "); lo(strerror(errno)); lend(LV_WARN); }
}
static void ctl_close(void){
    if(g_ctl_fd >= 0) close(g_ctl_fd);
    g_ctl_fd = -1;
    if(g_ctl_created) unlink(O.ctl);
    g_ctl_created = 0;
}

typedef enum { ST_INIT, ST_PREBUF, ST_PLAYING, ST_DRAINING, ST_STOPPING, ST_DONE } pstate;
static const char* const g_state_name[] = { "init", "prebuffer", "playing", "draining", "stopping", "done" };

static struct {
    pstate state; int paused, rc;
    int connected, routed;
    int v, s, au;                          /* vcavsrv handles */
    int started;                           /* PLAY sent */
    int presenting;                        /* elapsed has been nonzero */
    uint32_t elapsed; long long el_change_ms; long long t_play;
    int inflight;
    long long bytes;                       /* bytes written to vcavsrv */
    long long written_in_pos;              /* input offset just after the last written packet */
    int writes;
    int wpcr_valid; uint32_t wpcr;         /* last PCR written */
    int want_stop, want_status;
    const char* reason;
    int av, apid, acodec;                  /* A/V mode (VIDEO type 2) and the current audio track */
    int sw_pending; uint32_t sw_old; long long sw_t;   /* audio switch: AVD restarted, waiting for a new picture */
    uint32_t sw_base;                                  /* audio switch: pacing clock base (45 kHz) at sw_t */
    /* audio-fix BEGIN (2026-11-29): a switch that fails (no picture, a halt, a failed ioctl) within the guard window
     * goes back to the previous track instead of ending playback; a failed switch back -> RC_ASWFAIL */
    int sw_prev_pid, sw_prev_codec, sw_reverting; long long sw_guard_until;
    /* audio-fix END */
    int seek_gen; const char* seek_res;    /* seek-polish: last ctl "reopen" generation and its result (status seek=) */
    int reopens, reopen_wait; long long reopen_t;
    /* sync hold (2026-11-29): the session's first picture switches HDMI to the film's mode; the TV is black ~5 s
     * while it re-syncs, so the film started unseen (user: the picture appeared at 0:05). Warm-up start: a silent
     * first session takes the switch, then an in-session restart at the start position (warmup_fire), timed so its
     * picture comes UB820_SYNCHOLD ms (5000) after the last 0xef change. (Pausing failed: PAUSE_OFF -1 there.) */
    int sync_on, ef_last; long long ef_change_ms, sync_t0, ef_poll_ms;
    int warm, warm_apid, warm_acodec, warm_fired; long long warm_due, warm_fired_t;   /* warm-up start (see warmup_*) */
    int slow_s, slow_partials, slow_done, partials; long long slow_t;   /* slow-input hint (slow_check) */              /* reopen_wait: the first new picture after a reopen is still to come */
} P;
enum { STG_INIT, STG_CONNECT, STG_OPEN, STG_FEED, STG_TEARDOWN };   /* watchdog stages */
static void hb(int stage);

static long long lead45(void){
    if(!P.wpcr_valid) return -1;
    uint32_t ref = P.elapsed ? P.elapsed : TS.pcr_first;     /* before the first picture: lead from the first PCR */
    if(P.sw_pending)                                          /* after an A/V restart: the clock as it would have run */
        ref = P.sw_base + (uint32_t)((now_ms() - P.sw_t) * 45);
    return (long long)(int32_t)(P.wpcr - ref);
}

static void status_write(void){
    if(!O.status || !*O.status) return;
    sbuf s; s.n = 0;
    sb_s(&s, "state="); sb_s(&s, g_state_name[P.state]); if(P.paused) sb_s(&s, "-paused");
    uint32_t start = TS.pts_first_valid ? TS.pts_first : TS.pcr_first;
    sb_s(&s, " pos="); sb_t45(&s, (P.presenting && (TS.pts_first_valid || TS.pcr_first_valid)) ? (long long)(int32_t)(P.elapsed - start) : 0);
    sb_s(&s, " elapsed="); sb_t45(&s, (long long)P.elapsed);
    sb_s(&s, " bytes="); sb_i(&s, P.bytes);
    sb_s(&s, " in="); sb_i(&s, IN.in_pos);
    sb_s(&s, " writes="); sb_i(&s, P.writes); sb_c(&s, '/'); sb_i(&s, O.max_writes);
    long long ld = lead45();
    sb_s(&s, " lead="); if(!P.wpcr_valid) sb_s(&s, "?"); else sb_t45(&s, ld);
    sb_s(&s, " inflight="); sb_i(&s, P.inflight);
    sb_s(&s, " codec="); sb_s(&s, codec_name(O.codec));
    sb_s(&s, " route="); sb_s(&s, O.route4k ? "4k" : "hd");
    sb_s(&s, " audio="); if(P.av){ sb_x(&s, (unsigned)P.apid); sb_c(&s, '/'); sb_s(&s, acodec_name(P.acodec)); } else sb_s(&s, "none");
    sb_s(&s, " rc="); if(P.state == ST_DONE) sb_i(&s, P.rc); else sb_c(&s, '-');
    if(P.reason){ sb_s(&s, " reason="); sb_s(&s, P.reason); }
    if(P.seek_res){ sb_s(&s, " seek="); sb_i(&s, P.seek_gen); sb_c(&s, ':'); sb_s(&s, P.seek_res); }   /* seek-polish */
    if(P.sync_on) sb_s(&s, " sync=1");                       /* sync hold: subovl shows "Loading..." meanwhile */
    sb_c(&s, '\n');
    char tmp[512]; size_t n = strlen(O.status);
    if(n + 5 > sizeof tmp) return;
    memcpy(tmp, O.status, n); memcpy(tmp + n, ".tmp", 5);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if(fd < 0) return;
    write_all(fd, s.b, (size_t)s.n); close(fd);
    rename(tmp, O.status);
}

/* ======================================================================================================== */
/* AUDIO: raw-TS A/V demux mode (findings/vcav-audio.md, static RE; NOT yet run live)                      */
/*  - VIDEO property +0x00 = 2 and AUDIO property type 2: the A/V decode starts on AUDIO PLAY (tdav_start_av */
/*    + AVD_Start TY=1 + AVD_Play); VIDEO PLAY is then an ack-only no-op [C];                               */
/*  - AUDIO property (0x20, GET -> fill -> SET like omplayer mmf_audio_set_demux_property): +0x00 type 2,    */
/*    +0x02 vcav codec, +0x04 PID (TDAV filter), +0x0e PCR PID (unused), +0x10 inport 5, +0x14 bit 2 clear,  */
/*    +0x1c fs Hz. No channel field: AVD takes the layout from the bitstream. Bitstream vs PCM on HDMI is    */
/*    decided by mocserver from the user's Setup menu, never by the client;                                 */
/*  - track switch: vcavsrv has no PID-change ioctl, so AUDIO STOP (TDAV filters off + AVD_Stop of audio AND */
/*    video) -> new property -> AUDIO PLAY. The feed keeps running (no new STREAM_IOCPLAY); expect a freeze   */
/*    of up to one GOP while video re-syncs at the next IRAP [I].                                           */
/* --apid none keeps the proven video-only start (VIDEO property 5, AUDIO property untouched).              */
/* ======================================================================================================== */
static int actl(unsigned sub){
    uint32_t a[2] = { sub, 0 };
    int r = ioc(P.au, AUDIO_IOCCONTROL, a, 8);
    if(r < 0){ lo("AUDIO_IOCCONTROL sub "); lo_i(sub); lo(" failed: "); lo_i(r); lend(LV_WARN); }
    return r;
}
static int set_audio_prop(int pid, int acodec){
    uint8_t ap[0x20]; memset(ap, 0, sizeof ap);
    ioc(P.au, AUDIO_IOCGETPROPERTY, ap, 0x20);
    ap[0x00] = 2;                                   /* demux A/V: PLAY/STOP start/stop the A/V decode */
    ap[0x02] = (uint8_t)acodec;
    put16(ap, 0x04, (uint16_t)pid);
    put16(ap, 0x06, 0);                             /* streamid */
    put16(ap, 0x0e, (uint16_t)O.pcrpid);            /* pcr: passed along, never used by the server */
    ap[0x10] = 5;                                   /* inport, as omplayer */
    put32(ap, 0x14, get32(ap, 0x14) & ~4u);         /* extention_mask: omplayer clears bit 2 for TS input */
    put32(ap, 0x1c, (uint32_t)O.afs);
    int r = ioc(P.au, AUDIO_IOCSETPROPERTY, ap, 0x20);
    if(r < 0){ LOG1(LV_ERR, "AUDIO_IOCSETPROPERTY failed"); return -1; }
    lo("audio: PID "); lo_x((unsigned)pid); lo(", codec "); lo(acodec_name(acodec)); lo(" ("); lo_i(acodec); lo("), fs ");
    lo_i(O.afs); lend(LV_INFO);
    return 0;
}
/* codec of a PMT audio track, -1 if unknown/unplayable */
static int pmt_acodec(int pid){
    for(int i = 0; i < TS.n_audio; i++) if(TS.audio[i].pid == pid) return TS.audio[i].acodec;
    return -1;
}
static void audio_switch_do(int pid, int acodec, int revert);
static void audio_switch(int pid, int acodec){ audio_switch_do(pid, acodec, 0); }
/* audio-fix BEGIN: OSD message (subovl shows /tmp/ub820osd.msg for 4 s) + the launcher's "current track" line */
static void osd_msg(const char* t){
    const char* p = getenv("UB820_OSDMSG"); if(!p) p = "/tmp/ub820osd.msg"; if(!*p) return;
    char k[256]; size_t n = strlen(p); if(n + 3 > sizeof k) return; memcpy(k, p, n); memcpy(k + n, ".k", 3);
    int fd = open(k, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if(fd < 0) return;
    write_all(fd, t, strlen(t)); write_all(fd, "\n", 1); close(fd); rename(k, p);
}
/* /tmp/ub820run.cur line 2 = the audio track index (PID - 0x1100) a seek restarts on: ub820keys / media.cgi write the
 * new index before the switch is known to work; put the track that really plays back */
static void cur_track_fix(int pid){
    const char* p = getenv("UB820_CURFILE"); if(!p) p = "/tmp/ub820run.cur"; if(!*p || pid < 0x1100 || pid > 0x1107) return;
    char b[2048]; int fd = open(p, O_RDONLY | O_CLOEXEC); if(fd < 0) return;
    int n = (int)read(fd, b, sizeof b - 1); close(fd); if(n <= 0) return; b[n] = 0;
    char* l1 = strchr(b, '\n'); char* l2 = l1 ? strchr(l1 + 1, '\n') : 0; if(!l2) return;
    sbuf o; o.n = 0; *l1 = 0; sb_s(&o, b); sb_c(&o, '\n'); sb_i(&o, pid - 0x1100); *l2 = 0;
    char* rest = l2 + 1; sb_c(&o, '\n'); sb_s(&o, rest);
    char k[256]; size_t m = strlen(p); if(m + 3 > sizeof k) return; memcpy(k, p, m); memcpy(k + m, ".k", 3);
    fd = open(k, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if(fd < 0) return;
    write_all(fd, o.b, (size_t)o.n); close(fd); rename(k, p);
}
/* the switch to P.apid failed: go back to the previous track (once); returns 0 if playback goes on */
static int audio_switch_revert(const char* why){
    if(!P.sw_prev_pid || P.sw_reverting){
        lo("audio switch back failed too ("); lo(why); lo("): stopping for a restart on PID "); lo_x((unsigned)P.apid);
        lend(LV_ERR); return -1; }
    int bad = P.apid, prev = P.sw_prev_pid, pc = P.sw_prev_codec;
    lo("AUDIO SWITCH FAILED ("); lo(why); lo(") on PID "); lo_x((unsigned)bad); lo(" ("); lo(acodec_name(P.acodec));
    lo("): back to PID "); lo_x((unsigned)prev); lend(LV_ERR);
    { char m[160]; snprintf(m, sizeof m, "Audio track %d cannot be played here: back to audio track %d", bad - 0x1100 + 1, prev - 0x1100 + 1);
      osd_msg(m); }
    audio_switch_do(prev, pc, 1);
    if(P.want_stop) return -1;
    cur_track_fix(prev);
    return 0;
}
/* audio-fix END */
static void audio_switch_do(int pid, int acodec, int revert){
    if(!P.av){ LOG1(LV_WARN, "audio switch ignored: playing video-only (--apid none or no playable audio track); "
                              "A/V needs a restart"); return; }
    if(acodec < 0) acodec = pmt_acodec(pid);
    if(acodec < 0){ lo("audio switch to PID "); lo_x((unsigned)pid); lo(" ignored: codec unknown, give it (audio <pid> <codec>)");
                    lend(LV_WARN); return; }
    if(pid == P.apid && acodec == P.acodec){ LOG1(LV_INFO, "audio switch: already on that track"); return; }
    if(!P.started){ P.apid = pid; P.acodec = acodec; set_audio_prop(pid, acodec); return; }
    lo(revert ? "audio switch BACK to PID " : "audio switch to PID "); lo_x((unsigned)pid); lo(" ("); lo(acodec_name(acodec)); lo(")"); lend(LV_INFO);
    hb(STG_FEED);
    /* audio-fix: remember where we came from (not for the switch back); a failed ioctl -> switch back, else stop */
    int from_pid = P.apid, from_codec = P.acodec;
    if(!revert){ P.sw_reverting = 0; } else P.sw_reverting = 1;
    if(actl(ACTL_STOP) < 0 || set_audio_prop(pid, acodec) < 0 || (vctl(P.v, VCTL_UNMUTE), actl(ACTL_PLAY) < 0)){
        P.apid = pid; P.acodec = acodec;
        if(!revert){ P.sw_prev_pid = from_pid; P.sw_prev_codec = from_codec; if(audio_switch_revert("ioctl") == 0) return; }
        P.want_stop = 1; P.rc = RC_ASWFAIL; P.reason = "audio-switch-failed";
        if(revert){ P.apid = pid; P.acodec = acodec; }   /* the launcher restarts on this (the previous) track */
        return; }
    vctl(P.v, VCTL_UNMUTE);
    P.apid = pid; P.acodec = acodec;
    if(!revert){ P.sw_prev_pid = from_pid; P.sw_prev_codec = from_codec; }
    {   const char* g = getenv("UB820_ASWGUARD"); long gs = g ? atol(g) : 45;   /* s; 0 = old behaviour (halt = exit) */
        P.sw_guard_until = gs > 0 ? now_ms() + gs * 1000 : 0; }
    /* AVD restarted: elapsed may read 0 or stay frozen at the old value until the next IRAP is shown. Until it
     * moves to something new, pace on the old value advanced by wall clock and re-arm the start-up grace. */
    /* A switch while an earlier one still waits for its first picture (2026-11-29): continue the wall-clock pacing
     * clock instead of restarting it at the frozen elapsed. Restarting it moved the clock back by the time since the
     * earlier switch: the lead rose above the target, feeding stopped, the next IRAP never arrived and the picture
     * stayed frozen for good (Cujo, AUDIO pressed every 5 s: frozen from the 2nd switch on). sw_old stays the frozen
     * elapsed: the new picture is detected as elapsed moving away from it. */
    long long swt = now_ms();
    uint32_t clk = P.sw_pending ? P.sw_base + (uint32_t)((swt - P.sw_t) * 45) : P.elapsed;
    P.sw_pending = 1; P.sw_old = P.elapsed; P.sw_base = clk; P.sw_t = swt;
    P.presenting = 0; P.t_play = P.sw_t; P.el_change_ms = P.sw_t;
    P.want_status = 1;
}

/* ======================================================================================================== */
/* control commands                                                                                         */
/* ======================================================================================================== */
/* seek-polish: pending ctl "reopen" (set by ctl_command, run by the main loop) */
static char g_reopen_path[200]; static int g_reopen, g_reopen_gen, g_reopen_apid = -1, g_reopen_acodec = -1;
static void do_pause(int on){
    if(!P.started || P.v < 0){ LOG1(LV_WARN, "pause/resume ignored: not playing yet"); return; }
    (void)0;   /* sync hold: a pause during the warm-up start is simply applied (the restart clears it) */
    if(on == P.paused) return;
    /* VIDEO sub 4/5 = do_pause_on/off -> AVD_ControlMode [C code]; UNTESTED live on the raw-TS path */
    if(vctl(P.v, on ? VCTL_PAUSE_ON : VCTL_PAUSE_OFF) < 0) return;
    P.paused = on;
    P.el_change_ms = now_ms();            /* freeze timers restart on every pause transition */
    LOG1(LV_INFO, on ? "paused" : "resumed");
    P.want_status = 1;
}
static void ctl_command(char* c){
    while(*c == ' ' || *c == '\t') c++;
    char* e = c + strlen(c); while(e > c && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
    if(!*c) return;
    lo("control: "); lo(c); lend(LV_DBG);
    if(!strcmp(c, "stop") || !strcmp(c, "quit")){ P.want_stop = 1; P.reason = "stop-command"; }
    else if(!strcmp(c, "pause")) do_pause(1);
    else if(!strcmp(c, "resume") || !strcmp(c, "play")) do_pause(0);
    else if(!strcmp(c, "status")) P.want_status = 1;
    else if(!strncmp(c, "audio", 5) && (c[5] == ' ' || c[5] == '\t')){
        char *a = c + 6, *e1;
        long pid = strtol(a, &e1, 0);
        while(*e1 == ' ' || *e1 == '\t') e1++;
        int codec = *e1 ? parse_acodec(e1) : -1;
        if(e1 == a || pid <= 0 || pid >= 0x1fff || (*e1 && codec < 0)){ LOG1(LV_WARN, "usage: audio <pid> [codec]"); return; }
        audio_switch((int)pid, codec);
    }
    /* seek-polish BEGIN: "reopen <fifo|file> <gen> [<apid> <acodec>]" = in-session seek: stop the A/V decode, drop
     * what is queued, read the new input (a new ffmpeg started at the target) and restart the decode, with the
     * vcavsrv session, MOC routing and so the HDMI mode kept. Done in the main loop (g_reopen). */
    else if(!strncmp(c, "reopen ", 7)){
        char* a = c + 7; while(*a == ' ') a++;
        char* e1 = a; while(*e1 && *e1 != ' ') e1++;
        size_t n = (size_t)(e1 - a);
        if(!n || n >= sizeof g_reopen_path){ LOG1(LV_WARN, "usage: reopen <path> <gen> [<apid> <acodec>]"); return; }
        memcpy(g_reopen_path, a, n); g_reopen_path[n] = 0;
        g_reopen_gen = (int)strtol(e1, &e1, 0); g_reopen_apid = -1; g_reopen_acodec = -1;
        while(*e1 == ' ') e1++;
        if(*e1){ long ap = strtol(e1, &e1, 0); while(*e1 == ' ') e1++; int ac = *e1 ? parse_acodec(e1) : -1;
                 if(ap > 0 && ap < 0x1fff && ac >= 0){ g_reopen_apid = (int)ap; g_reopen_acodec = ac; } }
        g_reopen = 1;
    }
    /* seek-polish END */
    else { lo("unknown control command '"); lo(c); lo("'"); lend(LV_WARN); }
}
static void ctl_poll(void){
    if(g_ctl_fd < 0) return;
    char buf[256];
    for(;;){
        ssize_t r = read(g_ctl_fd, buf, sizeof buf);
        if(r <= 0) return;
        for(ssize_t i = 0; i < r; i++){
            if(buf[i] == '\n'){
                g_ctl_line[g_ctl_len] = 0;
                if(!g_ctl_overflow) ctl_command(g_ctl_line);
                g_ctl_len = 0; g_ctl_overflow = 0;
            } else if(g_ctl_len < (int)sizeof g_ctl_line - 1) g_ctl_line[g_ctl_len++] = buf[i];
            else g_ctl_overflow = 1;
        }
    }
}

/* ======================================================================================================== */
/* MOC (mocserver) video routing + home restore. findings/vcav-video-visible.md, vcav-ui-restore.md.         */
/* All libmoc calls take a trailing (func, file, line) used only for mocserver logging.                     */
/* ======================================================================================================== */
#define MOC_MON0                0
#define MOC_DEC0                0
#define AVDEV_NONE              0x00
#define AVDEV_STREAM_WIDGET     0x0e
#define AVDEV_SW_DIVX           0x12      /* stock USB/MKV player: use case DIVX, home survives */
#define AVDEV_SW_VIDEODL        0x13      /* VC engine / Cobalt: with play mode 8 -> use case 4KOTT (home Final'd) */
#define MOCA_ChangePlayMode_Ch0 0x12
#define MOC_PLAYMODE_NAVI       1
#define MOC_PLAYMODE_DIVX       7
#define MOC_PLAYMODE_VIERACAST  8
#define MOC_PLAYMODE_HOME       9
#define FBIO_CHECK_MEM_POOL_ATTACH 0x800446a5u   /* _IOR on /dev/fb6, as apl_mgr 0x20cf4 */
typedef int  (*moc2_t)(int, int, const char*, const char*, int);
typedef int  (*moc1_t)(int, const char*, const char*, int);
typedef int  (*mocsz_t)(int, uint16_t*, int, const char*, const char*, int);
typedef int  (*mocattr_t)(uint16_t*, int, const char*, const char*, int);
typedef int  (*rpcs_t)(int, int, void**);
typedef void (*rpce_t)(void*);
static moc2_t MOC_SetMonitorSelect, MOC_BindDecoder, MOC_MapStreamWidget;
static moc1_t MOC_UnmapStreamWidget; static mocsz_t MOC_ChangeSizeStreamWidget;
static mocattr_t MOC_SetMonitorAttributes, MOC_SetOSDAttributes;
static rpcs_t RPC_start_; static rpce_t RPC_end_;
static mocattr_t MOC_GetMonitorAttributes;
typedef int (*mocrep_t)(int, int, uint16_t*, int, const char*, const char*, int);
static mocrep_t MOC_ReportStreamAttributes;
/* (mon, dec, dev, fn, file, line): apl_dispsrv's DIVX play start (0x2f4b4) calls (0, dec, 0xe) = DEC0 on the stream
 * widget input of monitor 0. Without it the DIVX use case's compositor never blends our video (2026-12-01). */
typedef int (*mocdecsel_t)(int, int, int, const char*, const char*, int);
static mocdecsel_t MOC_SetMonitorDecoderSelect;
static int moc_mapped, moc_pm_set;
/* DIVX use case picture geometry (VMOCDIVXVID, 2026-12-01, findings/hd-route-2026-12-01/README.md).
 * On SW_DIVX mocserver takes the video from the (dec 0, type 0x16) stream-attribute table [C hd-route.md]. Only 0x98
 * and 0x10 (vf preset) ever reach it from us, so after a reboot its geometry is the idle default the console prints
 * as "fm5 ... 576-720-0-0" (SHsize 576x720, SDEsize 0x0) [M cc_hd/cc_ds], and the picture stays black. The 4K route,
 * the stock player (libmpc mpc_AVO_Open -> BindDecoder, then mpc_AVO_SetAttribute) had real sizes there [M]. We
 * report them the way vcavsrv does for 0x19 (avd_drive.c:0x5cd: 0x1b/0x1c SHsize V/H, 0x1d/0x1e SDEsize V/H, 0x13
 * aspect) right after BindDecoder, and put the idle default back at the unroute (also from the watchdog child, which
 * has no moc_divx_type: it goes by VMOCDIVXVID + play mode 7). moc_divx_type = the type reported (0 = none). */
static int moc_divx_type;
static void moc_divx_geometry(int on){
    if(!MOC_ReportStreamAttributes) return;
    int type = (on || !moc_divx_type) ? env_int("VMOCDIVXTYPE", 0x16) : moc_divx_type; if(type <= 0 || type > 0xff) return;
    int w = 720, h = 576, dw = 0, dh = 0, asp = 0, r;             /* off: the idle default seen after a reboot [M] */
    if(on){
        const char* e = getenv("VMOCDIVXVID"); char* p; long vw = 0, vh = 0;
        if(e){ vw = strtol(e, &p, 10); if(*p == 'x' || *p == 'X') vh = strtol(p + 1, &p, 10); else vw = 0; }
        w = O.width; h = O.height;                                 /* VMOCDIVXVID=1: --size (default 1920x1080) */
        if(vw >= 16 && vw <= 4096 && vh >= 16 && vh <= 2160){ w = (int)vw; h = (int)vh; }
        if(w < 16 || h < 16){ LOG1(LV_WARN, "MOC DIVX geometry: no picture size (jukebox?): not reported"); return; }
        dw = w; dh = h; asp = env_int("VMOCDIVXASP", 1);           /* 1 = 16:9, as vcavsrv/stock report (asp1) */
    }
    uint16_t a[5][2] = { {0x1b, (uint16_t)h}, {0x1c, (uint16_t)w}, {0x1d, (uint16_t)dh}, {0x1e, (uint16_t)dw},
                         {0x13, (uint16_t)asp} };
    int n = (on && asp < 0) ? 4 : 5;                               /* VMOCDIVXASP=-1: leave the aspect alone */
    r = MOC_ReportStreamAttributes(MOC_DEC0, type, &a[0][0], n, on ? "moc_route" : "moc_restore", "ub820play", __LINE__);
    lo("  MOC DIVX geometry "); lo(on ? "set" : "reset"); lo(" (type "); lo_x((unsigned)type); lo(") SH ");
    lo_i(w); lo("x"); lo_i(h); lo(" SDE "); lo_i(dw); lo("x"); lo_i(dh); lo(" asp "); lo_i(n == 5 ? asp : -1);
    lo(" -> "); lo_x((unsigned)r); lend(r ? LV_WARN : LV_INFO);
    moc_divx_type = (on && !r) ? type : 0;
}

static void moclog(const char* what, int rc){
    lo("  MOC "); lo(what); lo(" -> "); lo_x((unsigned)rc); lend(rc ? LV_WARN : LV_DBG);
}
static int moc_load(void){
    void* m = dlopen("libmoc.so", RTLD_NOW | RTLD_GLOBAL);
    if(!m) m = dlopen("/usr/dtvrec/lib/libmoc.so", RTLD_NOW | RTLD_GLOBAL);
    if(!m){ lo("dlopen libmoc: "); lo(dlerror()); lend(LV_ERR); return -1; }
    MOC_SetMonitorSelect       = (moc2_t)   dlsym(m, "_MOC_SetMonitorSelect");
    MOC_BindDecoder            = (moc2_t)   dlsym(m, "_MOC_BindDecoder");
    MOC_MapStreamWidget        = (moc2_t)   dlsym(m, "_MOC_MapStreamWidget");
    MOC_UnmapStreamWidget      = (moc1_t)   dlsym(m, "_MOC_UnmapStreamWidget");
    MOC_ChangeSizeStreamWidget = (mocsz_t)  dlsym(m, "_MOC_ChangeSizeStreamWidget");
    MOC_SetMonitorAttributes   = (mocattr_t)dlsym(m, "_MOC_SetMonitorAttributes");
    MOC_SetOSDAttributes       = (mocattr_t)dlsym(m, "_MOC_SetOSDAttributes");
    MOC_GetMonitorAttributes   = (mocattr_t)dlsym(m, "_MOC_GetMonitorAttributes");   /* sync hold (optional) */
    MOC_ReportStreamAttributes = (mocrep_t) dlsym(m, "_MOC_ReportStreamAttributes"); /* --vf pre-set (optional) */
    MOC_SetMonitorDecoderSelect = (mocdecsel_t) dlsym(m, "_MOC_SetMonitorDecoderSelect"); /* DIVX route (optional) */
    void* rp = dlopen("librpc.so", RTLD_NOW | RTLD_GLOBAL);      /* libmoc's DT_NEEDED: already loaded */
    RPC_start_ = (rpcs_t)dlsym(rp ? rp : RTLD_DEFAULT, "RPC_start");
    RPC_end_   = (rpce_t)dlsym(rp ? rp : RTLD_DEFAULT, "RPC_end");
    if(!MOC_SetMonitorSelect || !MOC_BindDecoder || !MOC_MapStreamWidget || !MOC_UnmapStreamWidget ||
       !MOC_ChangeSizeStreamWidget || !MOC_SetMonitorAttributes || !MOC_SetOSDAttributes || !RPC_start_ || !RPC_end_){
        LOG1(LV_ERR, "libmoc/librpc: missing symbols"); return -1; }
    return 0;
}
/* sync hold: mocserver's HDMI output video format (monitor attribute 0xef: 0x44 = 4K24P, 0x41 = 4K60P ...), -1 = n/a */
static int moc_hdmi_format(void){
    if(!MOC_GetMonitorAttributes || !RPC_start_) return -1;
    void* ctx = 0; RPC_start_(0, 0, &ctx);
    uint16_t a[2] = { 0xef, 0xffff };
    int r = MOC_GetMonitorAttributes(a, 1, "sync_hold", "ub820play", __LINE__);
    RPC_end_(ctx);
    return r ? -1 : (int)(int16_t)a[1];
}
/* The MOC RPC blocks for seconds while mocserver switches the HDMI mode (seen: 4.5 s), so 0xef is watched by a child
 * process (no fds but stderr) that writes the value and the time each change came back into shared memory. */
static struct efmon { volatile int ef, stop; volatile long long change_ms; } *EFM; static pid_t g_efm_pid = -1;
static void efmon_start(int ef0){
    EFM = mmap(0, sizeof *EFM, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if(EFM == MAP_FAILED){ EFM = 0; return; }
    EFM->ef = ef0; EFM->change_ms = 0; EFM->stop = 0;
    pid_t parent = getpid(), c = fork();
    if(c < 0){ munmap((void*)EFM, sizeof *EFM); EFM = 0; return; }
    if(c > 0){ g_efm_pid = c; return; }
    for(int fd = 0; fd < 1024; fd++) if(fd != 2) close(fd);
    signal(SIGINT, SIG_IGN); signal(SIGHUP, SIG_IGN);
    long long t0 = now_ms(); int last = ef0;
    while(!EFM->stop && getppid() == parent && now_ms() - t0 < 120000){
        long long tq = now_ms(); int ef = moc_hdmi_format(); long long dq = now_ms() - tq;
        /* a call that blocked (> 800 ms) spanned a mode switch, even if it returns the mode it started in (the
         * 4K60P -> 4K24P -> 4K60P flash at the vcavsrv start with UB820_24P=0 took 3.6 s) */
        if(ef >= 0 && (ef != last || dq > 800)){ EFM->change_ms = now_ms(); last = ef; EFM->ef = ef; }
        usleep(100000);
    }
    _exit(0);
}
static void efmon_stop(void){
    if(EFM) EFM->stop = 1;
    if(g_efm_pid > 0 && waitpid(g_efm_pid, 0, WNOHANG) == g_efm_pid) g_efm_pid = -1;
}
/* ACE memory pool as apl_mgr sees it: 1 attached (home can draw), 0 detached (home gets Final'd), -1 unknown */
static int moc_pool_attached(void){
    if(!env_int("VPOOLCHK", 1)) return -2;
    int fd = open("/dev/fb6", O_RDWR | O_CLOEXEC); uint32_t v = 0xffffffffu;
    if(fd < 0) return -1;
    int r = ioctl(fd, FBIO_CHECK_MEM_POOL_ATTACH, &v); close(fd);
    return r < 0 ? -1 : (int)v;
}
static void moc_pool_log(const char* when){
    int a = moc_pool_attached(); if(a == -2) return;
    lo("  ACE mem pool ("); lo(when); lo("): ");
    lo(a == 1 ? "attached" : a == 0 ? "DETACHED (home will be Final'd)" : "unknown"); lend(LV_DBG);
}
/* Play mode first, then monitor select / widget size / map / bind, as apl_meda_plynv (DIVX) and netlauncher
 * (Cobalt) do. Env overrides: VMOCAVDEV (0xf..0x17), VMOCPLAYMODE (>0). */
static int moc_route(int avdev, int playmode){
    int r; void* ctx = 0;
    avdev = env_int("VMOCAVDEV", avdev); if(avdev < 0x0f || avdev > 0x17) avdev = AVDEV_SW_DIVX;
    playmode = env_int("VMOCPLAYMODE", playmode);
    lo("MOC route: avdev "); lo_x((unsigned)avdev); lo(", play mode "); lo_i(playmode); lend(LV_INFO);
    RPC_start_(0, 0, &ctx);
    if(playmode > 0){
        uint16_t a[2] = { MOCA_ChangePlayMode_Ch0, (uint16_t)playmode };
        r = MOC_SetMonitorAttributes(a, 1, "moc_route", "ub820play", __LINE__); moclog("Set ChangePlayMode_Ch0", r);
        moc_pm_set = playmode;              /* even on error: the restore then forces a real change back to 9 */
    }
    r = MOC_SetMonitorSelect(MOC_MON0, AVDEV_STREAM_WIDGET, "moc_route", "ub820play", __LINE__);
    moclog("SetMonitorSelect(0, STREAM_WIDGET)", r);
    if(r){ RPC_end_(ctx); return -1; }
    { uint16_t sz[5][2] = { {0,0}, {1,0}, {2,0}, {3,0}, {8,1} };   /* full size, KeepAspect_PinP = 1 */
      r = MOC_ChangeSizeStreamWidget(MOC_MON0, &sz[0][0], 5, "moc_route", "ub820play", __LINE__);
      moclog("ChangeSizeStreamWidget(0, full)", r); }
    r = MOC_MapStreamWidget(MOC_MON0, avdev, "moc_route", "ub820play", __LINE__);
    moclog("MapStreamWidget(0, avdev)", r);
    if(r == 0) moc_mapped = 1;
    r = MOC_BindDecoder(MOC_DEC0, avdev, "moc_route", "ub820play", __LINE__);
    moclog("BindDecoder(0, avdev)", r);
    /* DIVX use case: connect DEC0 to monitor 0's stream-widget input, as apl_dispsrv does (VMOCDECSEL=1, experiment) */
    if(!r && env_int("VMOCDECSEL", 0) && MOC_SetMonitorDecoderSelect){
        int r2 = MOC_SetMonitorDecoderSelect(MOC_MON0, MOC_DEC0, AVDEV_STREAM_WIDGET, "moc_route", "ub820play", __LINE__);
        lo("MOC SetMonitorDecoderSelect(0, DEC0, 0xe) rc "); lo_i(r2); lend(LV_INFO); }
    /* DIVX use case: give the (dec 0, 0x16) table a real picture geometry (VMOCDIVXVID=1 or WxH, experiment) */
    if(!r && avdev == AVDEV_SW_DIVX){ const char* e = getenv("VMOCDIVXVID"); if(e && *e && strcmp(e, "0")) moc_divx_geometry(1); }
    RPC_end_(ctx);
    moc_pool_log("after route");
    return r ? -1 : 0;
}
/* Unmap -> SetMonitorSelect(NONE) -> play mode 9 as a REAL change (9 -> 9 is skipped by mocserver, so go via 1
 * when we never changed it) -> home OSD preset {0,0x222},{7,0},{0x1f,0} + {0x27,1} (apl_pre_setting_home).
 * After a 4KOTT run the home is already Final'd: this restores the pool and ACEMGR Run, not the home's ADS
 * resources (open issue, see LOG 2026-11-27 ~17:40). VMOCHOMEOSD=0 skips the OSD preset. */
static void moc_restore(void){
    void* ctx = 0; int r;
    LOG1(LV_INFO, "MOC unroute + home restore");
    RPC_start_(0, 0, &ctx);
    if(moc_mapped){ r = MOC_UnmapStreamWidget(MOC_MON0, "moc_restore", "ub820play", __LINE__);
                    moclog("UnmapStreamWidget(0)", r); moc_mapped = 0; }
    r = MOC_SetMonitorSelect(MOC_MON0, AVDEV_NONE, "moc_restore", "ub820play", __LINE__);
    moclog("SetMonitorSelect(0, NONE)", r);
    {   /* VMOCDIVXVID: back to the idle default, after the unbind (no ChgMode). The watchdog child has no moc_divx_type. */
        const char* e = getenv("VMOCDIVXVID");
        if(moc_divx_type || (moc_pm_set == MOC_PLAYMODE_DIVX && e && *e && strcmp(e, "0"))) moc_divx_geometry(0); }
    if(moc_pm_set <= 0 || moc_pm_set == MOC_PLAYMODE_HOME){
        uint16_t a[2] = { MOCA_ChangePlayMode_Ch0, MOC_PLAYMODE_NAVI };
        r = MOC_SetMonitorAttributes(a, 1, "moc_restore", "ub820play", __LINE__); moclog("Set ChangePlayMode_Ch0=1", r);
        RPC_end_(ctx); sleep_ms(500); ctx = 0; RPC_start_(0, 0, &ctx);     /* AjaxCeplay waits 500 ms too */
    }
    { uint16_t a[2] = { MOCA_ChangePlayMode_Ch0, MOC_PLAYMODE_HOME };
      r = MOC_SetMonitorAttributes(a, 1, "moc_restore", "ub820play", __LINE__); moclog("Set ChangePlayMode_Ch0=9", r);
      moc_pm_set = 0; }
    if(env_int("VMOCHOMEOSD", 1)){
        uint16_t o[3][2] = { {0, 0x222}, {7, 0}, {0x1f, 0} };
        r = MOC_SetOSDAttributes(&o[0][0], 3, "moc_restore", "ub820play", __LINE__); moclog("SetOSDAttributes(home)", r);
        uint16_t e[2] = { 0x27, 1 };
        r = MOC_SetOSDAttributes(e, 1, "moc_restore", "ub820play", __LINE__); moclog("SetOSDAttributes({0x27,1})", r);
    }
    RPC_end_(ctx);
    for(int i = 0; i < 6; i++){ int a = moc_pool_attached(); if(a == 1 || a == -2 || a == -1) break; sleep_ms(500); }
    moc_pool_log("after restore");
}

/* ======================================================================================================== */
/* watchdog: a forked child that never touches vcavsrv.                                                    */
/*  - main loop wedged (e.g. inside VcAvWrite / a VcAv ioctl) for --watchdog s -> SIGKILL the player; the   */
/*    closed sockets make vcavsrv clean up exactly as after the TIMEOUT kills seen live;                    */
/*  - player gone while MOC is still routed (killed -9, crashed) -> restore the home routing;               */
/*  - either way it removes our FIFO and writes a final status line, then exits.                            */
/* ======================================================================================================== */
static struct wdshm {
    volatile long long hb_ms;
    volatile int armed, routed, pm, stage;
    volatile int done, ctl_created;
} *WD;
static const char* const g_stage_name[] = { "init", "connect", "open", "feed", "teardown" };
static void hb(int stage){ if(WD){ WD->hb_ms = now_ms(); WD->stage = stage; } }

static void watchdog_child(pid_t parent, int in_fd){
    g_logtag = "ub820play[watchdog]: ";
    signal(SIGINT, SIG_IGN); signal(SIGTERM, SIG_IGN); signal(SIGHUP, SIG_IGN);
    sigset_t none; sigemptyset(&none); sigprocmask(SIG_SETMASK, &none, 0);
    if(in_fd >= 0) close(in_fd);                     /* do not hold the input pipe open */
    { int nul = open("/dev/null", O_RDWR); if(nul >= 0){ dup2(nul, 0); dup2(nul, 1); if(nul > 2) close(nul); } }
    const char* why = 0; int rc = 0;
    for(;;){
        sleep_ms(250);
        if(getppid() != parent){ if(WD->done || !WD->routed) _exit(0); why = "crashed"; rc = -1; break; }
        if(WD->armed && O.watchdog > 0 && now_ms() - WD->hb_ms > (long long)O.watchdog * 1000){
            lo("no progress for "); lo_i(O.watchdog); lo(" s in stage '"); lo(g_stage_name[WD->stage]);
            lo("': killing the player (SIGKILL); vcavsrv cleans up on the closed sockets"); lend(LV_ERR);
            kill(parent, SIGKILL);
            for(int i = 0; i < 40 && getppid() == parent; i++) sleep_ms(100);
            why = "watchdog"; rc = 128 + SIGKILL; break;
        }
    }
    if(rc < 0) LOG1(LV_ERR, "player exited without restoring the home routing; restoring it now");
    if(WD->routed){
        sleep_ms(2000);                             /* let vcavsrv release AVD before the path is torn down */
        if(moc_load() == 0){ moc_mapped = 1; moc_pm_set = WD->pm; moc_restore(); }
    }
    if(WD->ctl_created) unlink(O.ctl);
    if(O.status && *O.status){                      /* our copy of the player state is stale: minimal line */
        sbuf s; s.n = 0;
        sb_s(&s, "state=done rc="); sb_i(&s, rc); sb_s(&s, " reason="); sb_s(&s, why); sb_c(&s, '\n');
        int fd = open(O.status, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if(fd >= 0){ write_all(fd, s.b, (size_t)s.n); close(fd); }
    }
    _exit(0);
}
static void watchdog_start(void){
    WD = mmap(0, sizeof *WD, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if(WD == MAP_FAILED){ WD = 0; LOG1(LV_WARN, "watchdog: mmap failed, running without it"); return; }
    memset((void*)WD, 0, sizeof *WD);
    hb(STG_INIT);
    pid_t parent = getpid(), c = fork();
    if(c < 0){ LOG1(LV_WARN, "watchdog: fork failed, running without it"); return; }
    if(c == 0) watchdog_child(parent, IN.is_stdin ? -1 : IN.fd);   /* stdin: replaced by /dev/null in the child */
}

/* ======================================================================================================== */
/* vcavsrv session                                                                                          */
/* ======================================================================================================== */
static int vcav_load(void){
    /* libvcavif uses pthread_sigmask etc. without DT_NEEDing libpthread on this glibc: preload it globally */
    if(!dlopen("libpthread.so.0", RTLD_NOW | RTLD_GLOBAL)){ lo("dlopen libpthread: "); lo(dlerror()); lend(LV_ERR); return -1; }
    void* h = dlopen("libvcavif.so.0", RTLD_NOW | RTLD_GLOBAL);
    if(!h) h = dlopen("/usr_root/lib/libvcavif.so.0", RTLD_LAZY | RTLD_GLOBAL);
    if(!h){ lo("dlopen libvcavif: "); lo(dlerror()); lend(LV_ERR); return -1; }
    VcAvConnect     = (connect_t)dlsym(h, "VcAvConnect");
    VcAvCreate      = (create_t) dlsym(h, "VcAvCreate");
    VcAvOpen        = (open_t)   dlsym(h, "VcAvOpen");
    VcAvIoctl_func  = (ioctl_t)  dlsym(h, "VcAvIoctl_func");
    VcAvIoctl_funcR = (ioctlr_t) dlsym(h, "VcAvIoctl_funcR");
    VcAvWrite       = (write_t)  dlsym(h, "VcAvWrite");
    VcAvCtrl        = (ctrl_t)   dlsym(h, "VcAvCtrl");
    VcAvClose       = (close_t)  dlsym(h, "VcAvClose");
    VcAvDelete      = (delete_t) dlsym(h, "VcAvDelete");
    if(!VcAvConnect || !VcAvOpen || !VcAvIoctl_func || !VcAvIoctl_funcR || !VcAvWrite || !VcAvCtrl || !VcAvClose || !VcAvDelete){
        LOG1(LV_ERR, "libvcavif: missing symbols"); return -1; }
    return 0;
}
/* video0 -> OPENQRY -> videoN, wait for AVAILABLE, STOP {1,0} (omplayer decoder_mmf) [C] */
static int open_video(void){
    int v0 = VcAvOpen("/dev/dtv/video0", 0x80002);
    if(v0 < 0){ LOG1(LV_ERR, "VcAvOpen(video0) failed"); return -1; }
    uint8_t q[0x54]; memset(q, 0, sizeof q);
    put32(q, 0x04, 0); put32(q, 0x08, 1); put32(q, 0x0c, 1);   /* prio 0, unit 1, vmode 1 (VC engine; no Ctrl(11)) */
    q[0x10] = 2;
    int r = ioc(v0, VIDEO_IOCOPENQRY, q, 0x54), no = (int)get32(q, 0);
    if(r < 0 || no < 0 || no > 9){ VcAvClose(v0); LOG1(LV_ERR, "VIDEO_IOCOPENQRY failed"); return -1; }
    char name[] = "/dev/dtv/video0"; name[sizeof name - 2] = (char)('0' + no);
    int v = VcAvOpen(name, 0x80002);
    VcAvClose(v0);
    if(v < 0){ lo("VcAvOpen("); lo(name); lo(") failed"); lend(LV_ERR); return -1; }
    for(int tries = 0; tries < 50; tries++){                    /* server pushes 4 bytes: 2 = AVAILABLE */
        hb(STG_OPEN);
        fd_set rf; FD_ZERO(&rf); FD_SET(v, &rf);
        struct timeval tv = { 0, 200000 };
        int sr = select(v + 1, &rf, 0, 0, &tv);
        if(sr <= 0) continue;
        uint32_t st = 0;
        if(ioc(v, VIDEO_IOCWAITSTATE, &st, 4) < 0) break;
        if(st == 2){ vctl(v, VCTL_STOP); lo("opened "); lo(name); lend(LV_DBG); return v; }
    }
    LOG1(LV_ERR, "video handle never became AVAILABLE");
    VcAvClose(v); return -1;
}
static int open_stream(void){
    int s0 = VcAvOpen("/dev/dtv/stream0", 0x80002);
    if(s0 < 0){ LOG1(LV_ERR, "VcAvOpen(stream0) failed"); return -1; }
    uint8_t q[0x48]; memset(q, 0, sizeof q);
    q[0x0a] = 2;
    int r = ioc(s0, STREAM_IOCOPENQRY, q, 0x48), no = (int)get32(q, 0);
    if(r < 0 || no < 0 || no > 9){ VcAvClose(s0); LOG1(LV_ERR, "STREAM_IOCOPENQRY failed"); return -1; }
    char name[] = "/dev/dtv/stream0"; name[sizeof name - 2] = (char)('0' + no);
    int s = VcAvOpen(name, 0x80002);
    VcAvClose(s0);
    if(s < 0){ lo("VcAvOpen("); lo(name); lo(") failed"); lend(LV_ERR); return -1; }
    VcAvIoctl_funcR(s, STREAM_IOCRESET, 0, "ub820play", __LINE__);
    lo("opened "); lo(name); lend(LV_DBG);
    return s;
}
/* audio0 -> OPENQRY -> audioN AFTER video+stream: makes vcavsrv reopen AVD in DVR mode (findings/vdec-acquire.md) */
static int open_audio(void){
    int a0 = VcAvOpen("/dev/dtv/audio0", 0x80002);
    if(a0 < 0){ LOG1(LV_ERR, "VcAvOpen(audio0) failed"); return -1; }
    uint8_t q[0x30]; memset(q, 0, sizeof q);
    put32(q, 0x04, 0); put32(q, 0x08, 1); q[0x10] = 0; q[0x11] = 1; q[0x12] = 3;
    int r = ioc(a0, AUDIO_IOCOPENQRY, q, 0x30), no = (int)get32(q, 0);
    if(r < 0 || no < 1 || no > 5){ VcAvClose(a0); LOG1(LV_ERR, "AUDIO_IOCOPENQRY failed"); return -1; }
    char name[] = "/dev/dtv/audio0"; name[sizeof name - 2] = (char)('0' + no);
    int a = VcAvOpen(name, 0x80002);
    VcAvClose(a0);
    if(a < 0){ lo("VcAvOpen("); lo(name); lo(") failed"); lend(LV_ERR); return -1; }
    lo("opened "); lo(name); lo(" (AVD DVR mode)"); lend(LV_DBG);
    return a;
}
static int set_properties(void){
    uint8_t sp[0x40]; memset(sp, 0, sizeof sp);
    ioc(P.s, STREAM_IOCGETPROPERTY, sp, 0x40);
    sp[0] = STREAM_TYPE_TS188; sp[1] = 0;                       /* must be set before the first write */
    if(ioc(P.s, STREAM_IOCSETPROPERTY, sp, 0x40) < 0){ LOG1(LV_ERR, "STREAM_IOCSETPROPERTY failed"); return -1; }

    uint8_t vp[0x44]; memset(vp, 0, sizeof vp);
    ioc(P.v, VIDEO_IOCGETPROPERTY, vp, 0x44);
    vp[0x00] = P.av ? 2 : 5;                                    /* 5 video-only: start on VIDEO PLAY; 2 A/V: on AUDIO PLAY */
    put16(vp, 0x02, (uint16_t)O.vpid);                          /* stream type <= 1: the real TS PID [C] */
    put16(vp, 0x06, (uint16_t)O.pcrpid);
    vp[0x10] = 5;
    vp[0x11] = (uint8_t)O.codec;
    put32(vp, 0x18, (uint32_t)O.height);                        /* size class only (SD / 720 / above) [C] */
    put32(vp, 0x1c, (uint32_t)O.width);
    put32(vp, 0x24, 1000);                                      /* pixel aspect x1000 */
    put32(vp, 0x28, (uint32_t)O.fps1000);                       /* rate x1000; > 50000 picks size class 6 [C] */
    put32(vp, 0x30, 0);
    put32(vp, 0x34, 0);                                         /* 0 = do_avd_start (AVD_Start + AVD_Play) */
    /* --- DivX agent block: MPEG-4 Part 2 must start through vcavsrv's play-only path (+0x34 = 1 -> 0x1748c,
     * AVD_Play only). libavd's AVD_Start leaves the VID codec-info pointer NULL for AVD codecs 5 and 10
     * (FUN_2915e530) and its start worker dereferences it -> vcavsrv SIGSEGV (E-M1). vcavsrv.m4 fills the info
     * {1, 2*fps*1000, width, height} on the play-only path, from VIDEO prop +0x28/+0x1c/+0x18: pass --size/--fps.
     * UB820_PLAYONLY=0|1 overrides for any codec (experiments). */
    { const char* po = getenv("UB820_PLAYONLY");
      if(po ? atoi(po) : O.codec == VC_MPEG4) put32(vp, 0x34, 1); }
    /* --- end DivX agent block --- */
    if(ioc(P.v, VIDEO_IOCSETPROPERTY, vp, 0x44) < 0){ LOG1(LV_ERR, "VIDEO_IOCSETPROPERTY failed"); return -1; }
    if(P.av && set_audio_prop(P.apid, P.acodec) < 0) return -1;   /* read by the A/V start (0x12dbc) */
    return 0;
}
static void poll_clock(long long now){
    uint32_t et[2] = { 0, 0 };
    if(VcAvIoctl_func(P.s, STREAM_IOCELAPSED, et, 8, "ub820play", __LINE__) < 0) return;
    {   /* UB820_ELLOG=path: one line per poll "wall_ms elapsed45 et1 writes inflight" (stutter analysis) */
        static int elfd = -2;
        if(elfd == -2){ const char* pth = getenv("UB820_ELLOG"); elfd = pth ? open(pth, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0644) : -1; }
        if(elfd >= 0){ char t[96]; int n = snprintf(t, sizeof t, "%lld %u %ld %ld %d\n", now, et[0], IN.rlen, (long)P.writes, P.inflight);
                       if(n > 0) (void)!write(elfd, t, (size_t)n); }
    }
    if(P.sw_pending){
        if(!et[0] || et[0] == P.sw_old) return;
        /* seek-polish: after a reopen, only a PTS of the new input counts (a stale value of the old one read as
         * "picture again" 51 ms after a reopen once) */
        if(P.reopen_wait && TS.pts_first_valid && ((int32_t)(et[0] - TS.pts_first) < -90000 ||
           (TS.pts_max_valid && (int32_t)(et[0] - TS.pts_max) > 90000))) return;
        P.reopen_wait = 0;
        if(P.sync_on){ P.sync_on = 0; efmon_stop(); lo("warm-up start done: picture "); lo_i(now - P.sync_t0);
                       lo(" ms after the first one"); lend(LV_INFO); }
        P.sw_pending = 0; P.presenting = 1; P.elapsed = et[0]; P.el_change_ms = now;
        lo("picture again "); lo_i(now - P.sw_t); lo(P.sw_guard_until ? " ms after the audio switch" : " ms after the start/seek"); lend(LV_INFO);
        return;
    }
    if(et[0] != P.elapsed){
        if(!P.presenting && et[0]){ P.presenting = 1; lo("first picture after "); lo_i(now - P.t_play); lo(" ms"); lend(LV_INFO);
            /* warm-up start: this first picture (of a silent session, see main) switched HDMI to the film's mode, or
             * not. Restart in-session at the start position with the real audio track once HDMI has been stable
             * long enough that the restart's own picture (~2 s after it) lands on a TV that has locked. */
            if(P.warm && !P.warm_fired){
                static long hold = -2, est = -2;
                if(hold == -2){ const char* e = getenv("UB820_SYNCHOLD"); hold = e ? atol(e) : 5000; }
                if(est == -2){ const char* e = getenv("UB820_SYNCEST"); est = e ? atol(e) : 1000; }   /* restart -> picture: ~0.9 s measured */
                int ef = EFM ? EFM->ef : -1;
                /* any change counts, also one that came back to the starting mode (the stale-mode flash at the
                 * vcavsrv start, e.g. 4K60P -> 4K24P -> 4K60P with UB820_24P=0): the TV re-synced for it too */
                if(EFM && EFM->change_ms){ P.ef_last = ef; P.ef_change_ms = EFM->change_ms; }
                long long due = P.ef_change_ms ? P.ef_change_ms + hold - est : now;
                P.warm_due = due > now ? due : now; P.sync_t0 = now;
                lo("warm-up start: first picture (HDMI 0xef="); lo_x((unsigned)ef);
                if(P.ef_change_ms){ lo(", changed "); lo_i(now - P.ef_change_ms); lo(" ms ago"); } else lo(", unchanged");
                lo("): restart from the start position in "); lo_i(P.warm_due - now); lo(" ms"); lend(LV_INFO); }
        }
        P.elapsed = et[0]; P.el_change_ms = now;
    }
}
static int query_inflight(void){
    uint32_t fq[2] = { 0, 0 };
    if(VcAvIoctl_func(P.s, STREAM_IOCFEEDSTAT, fq, 8, "ub820play", __LINE__) < 0) return -1;
    P.inflight = (int)fq[1];
    return P.inflight;
}
/* EXPERIMENT (UB820_DRAIN=1): vcavsrv may push unsolicited event bytes onto the client sockets (libvcavif reads some
 * "client-local" ioctls straight from the fd). If nobody reads them, the socket buffer fills and the server's next
 * send blocks -> its stream thread stalls (candidate cause of the 300-transfer limit). Between our synchronous
 * requests any readable bytes are events, so drain them (and log a sample). */
static long g_drained[3];
static void drain_events(void){
    static int on = -1; if(on < 0) on = getenv("UB820_DRAIN") ? (atoi(getenv("UB820_DRAIN")) ? 1 : 0) : 1;   /* default ON */
    if(!on) return;
    int fds[3] = { P.s, P.v, P.au };
    for(int k = 0; k < 3; k++){
        int fd = fds[k]; if(fd < 0) continue;
        for(;;){
            int avail = 0; if(ioctl(fd, FIONREAD, &avail) < 0 || avail <= 0) break;
            unsigned char buf[4096]; int want = avail < (int)sizeof buf ? avail : (int)sizeof buf;
            ssize_t r = read(fd, buf, (size_t)want); if(r <= 0) break;
            if(g_drained[k] == 0 || (g_drained[k] < 4096 && g_loglevel <= LV_INFO)){
                lo("drain fd "); lo_i(fd); lo(k==0?" (stream)":k==1?" (video)":" (audio)"); lo(": "); lo_i((long)r); lo(" bytes:");
                for(int i = 0; i < r && i < 24; i++){ static const char hx[] = "0123456789abcdef"; char t[4] = { ' ', hx[buf[i]>>4], hx[buf[i]&15], 0 }; lo(t); }
                lend(LV_INFO); }
            g_drained[k] += r;
        }
    }
}

static int write_block(void){
    drain_events();
    hb(STG_FEED);
    int n = (int)BLK.len;
    if(BLK.len + TS_PKT <= BLK.cap && !input_done()) P.partials++;   /* early write of a block the input did not fill */
    int r = VcAvWrite(P.s, BLK.b, n);
    hb(STG_FEED);
    if(r != n){ lo("VcAvWrite("); lo_i(n); lo(") -> "); lo_i(r); lo(" (vcavsrv gone?)"); lend(LV_ERR); return -1; }
    P.writes++; P.bytes += n;
    P.written_in_pos = IN.in_pos;               /* the block held everything consumed from the input so far */
    if(BLK.pcr_valid){ P.wpcr_valid = 1; P.wpcr = BLK.pcr_last; }
    if(g_loglevel <= LV_DBG){ lo("write #"); lo_i(P.writes); lo(" "); lo_i(n); lo(" bytes, pcr "); lo_t(P.wpcr);
                              lo(", lead "); lo_t(lead45()); lend(LV_DBG); }
    BLK.len = 0; BLK.pcr_valid = 0;
    if(P.writes == SESSION_WARN && O.max_writes == SESSION_XFERS){
        lo_i(P.writes); lo(" writes: approaching the "); lo_i(SESSION_XFERS);
        lo("-transfer vcavsrv session limit; feeding stops at "); lo_i(O.max_writes); lend(LV_WARN);
    }
    return 0;
}
static int start_playback(void){
    /* omplayer mmf_play order: video unmute, PLAY (type 5 -> AVD_Start + AVD_Play; A/V: ack only), [audio unmute,
     * AUDIO PLAY], STREAM_IOCPLAY, video unmute again */
    if(vctl(P.v, VCTL_UNMUTE) < 0){ LOG1(LV_ERR, "unmute failed before PLAY"); return RC_NOAVD; }
    if(vctl(P.v, VCTL_PLAY) < 0){ LOG1(LV_ERR, "VIDEO PLAY failed (if vcavsrv died: dmesg | grep vcavsrv)"); return RC_PLAY; }
    if(P.av){                                      /* A/V: the real start (tdav_start_av + AVD_Start TY=1 + AVD_Play) */
        actl(ACTL_UNMUTE);                         /* server no-op, kept for omplayer's order */
        if(actl(ACTL_PLAY) < 0){ LOG1(LV_ERR, "AUDIO PLAY (A/V start) failed"); return RC_PLAY; }
    }
    { uint8_t pa[0x80]; memset(pa, 0, sizeof pa); pa[0] = 2; ioc(P.s, STREAM_IOCPLAY, pa, 0x80); }
    vctl(P.v, VCTL_UNMUTE);
    P.started = 1; P.t_play = now_ms(); P.el_change_ms = P.t_play;
    LOG1(LV_INFO, P.av ? "PLAY (A/V)" : "PLAY (video only)");
    return 0;
}

/* ======================================================================================================== */
/* main loop helpers                                                                                        */
/* ======================================================================================================== */
/* Wait up to `ms` for input data, a control command or a signal. Signals are only deliverable in here. */
static void wait_events(int want_input, long ms){
    fd_set rf; FD_ZERO(&rf); int maxfd = -1;
    if(want_input){ FD_SET(IN.fd, &rf); maxfd = IN.fd; }
    if(g_ctl_fd >= 0){ FD_SET(g_ctl_fd, &rf); if(g_ctl_fd > maxfd) maxfd = g_ctl_fd; }
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    int r = pselect(maxfd + 1, &rf, 0, 0, &ts, &g_waitmask);
    if(r <= 0) return;
    if(want_input && FD_ISSET(IN.fd, &rf)) input_read();
    if(g_ctl_fd >= 0 && FD_ISSET(g_ctl_fd, &rf)) ctl_poll();
}

/* ---- slow-input hint BEGIN (2026-11-30): the input cannot keep up (high-bitrate film over a slow link: lead stuck
 * near or below 0, partial early writes, ABB underflows; ROADMAP "high-bitrate 4K over Wi-Fi"). Once per film, an
 * on-screen hint through the OSD message file (subovl shows it 4 s). Sampled once a second while playing: a second
 * counts when the lead is < 0.5 s and the block is still filling from the input (not the decoder's in-flight gate);
 * any other second clears the count. Fires after UB820_SLOWSECS (8) such seconds in a row with >= 2 early partial
 * writes among them. (A high-bitrate 4K film on a good link sits at lead 1.3-2 s, bounded by the decoder's ~9 MiB
 * ring, with ~1 MB writes: that must not count.) Not in the first 15 s after PLAY / a reopen (seek, warm-up restart) / an audio switch, not while paused or
 * at the end of the input. While the subtitle extractor runs, 60 s in a row are needed (sub_extracting). Once per film: the marker UB820_SLOWMARK (/tmp/ub820run.slowwarn), which the launcher
 * clears at each film start (renewals and seek restarts keep it). UB820_SLOWMSG = the text ("" = off). */
/* the subtitle extractor (ub820sub.sh -> subdump) is running: it reads the same file, up to 3x real time for its first
 * ~45 s (90 s ahead of the playhead), so a high-bitrate film starves for that long on any link (2026-11-30: Oppenheimer
 * 4K + PGS, old and new smbfs alike). That burst must not count as "network too slow". */
static int sub_extracting(void){
    char b[64]; int fd = open("/tmp/ub820sub.pid", O_RDONLY | O_CLOEXEC); if(fd < 0) return 0;
    int n = (int)read(fd, b, sizeof b - 1); close(fd); if(n <= 0) return 0; b[n] = 0;
    int pid = atoi(b); if(pid <= 1) return 0;
    char p[48]; snprintf(p, sizeof p, "/proc/%d/comm", pid);
    fd = open(p, O_RDONLY | O_CLOEXEC); if(fd < 0) return 0;
    n = (int)read(fd, b, sizeof b - 1); close(fd); if(n <= 0) return 0; b[n] = 0;
    return !strncmp(b, "subdump", 7);
}
static void slow_check(long long now){
    if(now - P.slow_t < 1000) return;
    P.slow_t = now;
    if(P.slow_done || P.state != ST_PLAYING || P.paused || !P.presenting || P.warm || P.sync_on || P.sw_pending ||
       input_done() || now - P.t_play < 15000 || !P.wpcr_valid){ P.slow_s = 0; return; }
    long long ld = lead45();
    int filling = BLK.len + TS_PKT <= BLK.cap;
    if(ld < 45000 / 2 && filling){ if(!P.slow_s) P.slow_partials = P.partials; P.slow_s++; }
    else { P.slow_s = 0; return; }
    int secs = 8; { const char* e = getenv("UB820_SLOWSECS"); if(e && atoi(e) > 0) secs = atoi(e); }
    if(P.slow_s >= secs && secs < 60 && sub_extracting()) secs = 60;   /* subtitle extraction burst: 60 s in a row */
    if(P.slow_s < secs || P.partials - P.slow_partials < 2) return;
    P.slow_done = 1;
    const char* m = getenv("UB820_SLOWMSG"); if(!m) m = "Network too slow for this file";
    const char* mk = getenv("UB820_SLOWMARK"); if(!mk) mk = "/tmp/ub820run.slowwarn";
    lo("SLOW INPUT: lead "); lo_t(ld); lo(" s, below 0.5 s for "); lo_i(P.slow_s); lo(" s, "); lo_i(P.partials - P.slow_partials);
    lo(" early partial writes");
    if(!*m){ lo(" (hint off)"); lend(LV_WARN); return; }
    if(*mk && access(mk, F_OK) == 0){ lo(" (hint already shown for this film)"); lend(LV_WARN); return; }
    lo(": on-screen hint"); lend(LV_WARN);
    osd_msg(m);
    if(*mk){ int fd = open(mk, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if(fd >= 0) close(fd); }
}
/* ---- slow-input hint END ---- */

/* Should the current block go out now? Implements PCR pacing + the in-flight gate. */
static int ready_to_write(void){
    if(BLK.len == 0 || P.paused) return 0;
    int full = BLK.len + TS_PKT > BLK.cap;
    int last = input_done();
    long long ld = lead45(), target = (long long)(O.lead * 45000);
    if(P.wpcr_valid && ld >= target) return 0;                  /* far enough ahead: wait, do not write small */
    if(!full && !last){
        /* early (partial) write only when a slow input is about to starve the decoder; each costs a transfer */
        long long low = target / 3 < 45000 ? target / 3 : 45000;
        if(!P.wpcr_valid) return 0;
        if(!((ld < low && BLK.len >= PARTIAL_MIN) || ld < 45000 / 4)) return 0;
    }
    if(O.max_writes - P.writes <= 0) return 0;
    int inf = query_inflight();
    if(inf > O.max_inflight) return 0;                          /* -1 (query failed) falls through: write */
    return 1;
}

/* ---- seek-polish BEGIN: in-session seek (ctl "reopen"), 2026-11-29, findings/seek-polish.md ----
 * The classic seek tears the whole session down (VcAvCtrl release, MOC unroute, vcavsrv exit) and starts a new one:
 * 3-15 s of gap and, with 24p, two HDMI re-syncs (24 -> 59.94 at the teardown, -> 24 at the new first picture).
 * An audio track switch showed that AUDIO STOP/PLAY (= AVD stop/start of A and V) keeps the HDMI mode (0xef stays
 * 4K24P). So a seek does the same here: A/V stop, the stream ring reset (STREAM 0xd608, as at open), the new input,
 * a fresh prebuffer, then A/V start + STREAM PLAY, exactly like the first start. Returns 0 ok, 1 refused (nothing
 * changed: playback goes on), -1 failed after the old feed was stopped (-> RC_REOPEN). */
/* warm-up start, the restart: ub820run.sh --seek base <real apid> <codec> (the launcher's in-session seek helper; it
 * reads the start position from /tmp/ub820run.base), detached */
static void warmup_fire(long long now){
    P.warm_fired = 1; P.warm_fired_t = now;
    char ap[16], ac[8]; snprintf(ap, sizeof ap, "0x%x", (unsigned)P.warm_apid); snprintf(ac, sizeof ac, "%d", P.warm_acodec);
    pid_t c = fork();
    if(c == 0){
        sigset_t e; sigemptyset(&e); sigprocmask(SIG_SETMASK, &e, 0);
        for(int fd = 3; fd < 1024; fd++) close(fd);
        int dn = open("/dev/null", O_RDWR); if(dn >= 0){ dup2(dn, 0); dup2(dn, 1); }
        setsid();
        char* av[] = { "/bin/busybox", "sh", "/tmp/ub820run.sh", "--seek", "base", ap, ac, 0 };
        char* envp[] = { "PATH=/sbin:/bin:/usr/sbin:/usr/bin",
            "LD_LIBRARY_PATH=/usr_root/lib:/lib:/usr/lib:/usr/X11R6/lib:/usr/dtvrec/lib:/usr/local/lib", 0 };
        execve(av[0], av, envp); _exit(127); }
    lo("warm-up start: restart requested (helper pid "); lo_i(c); lo(", audio "); lo(ap); lo(")"); lend(LV_INFO);
}
static int reopen_now(void){
    long long t0 = now_ms();
    P.seek_gen = g_reopen_gen;
    if(!P.started || !P.av){ LOG1(LV_WARN, "reopen refused: not playing A/V"); P.seek_res = "refused"; P.want_status = 1; return 1; }
    int fd = open(g_reopen_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if(fd < 0){ lo("reopen refused: open "); lo(g_reopen_path); lo(": "); lo(strerror(errno)); lend(LV_WARN);
                P.seek_res = "refused"; P.want_status = 1; return 1; }
    lo("seek (reopen #"); lo_i(g_reopen_gen); lo("): "); lo(g_reopen_path); lend(LV_INFO);
    P.seek_res = "busy"; status_write();
    hb(STG_FEED);
    if(P.paused){ vctl(P.v, VCTL_PAUSE_OFF); P.paused = 0; }
    if(actl(ACTL_STOP) < 0) LOG1(LV_WARN, "reopen: A/V stop failed (going on)");
    {   long long tw = now_ms(); int inf;            /* let in-flight FeedDecs complete before the ring reset */
        while((inf = query_inflight()) > 0 && now_ms() - tw < 1000){ drain_events(); usleep(20000); hb(STG_FEED); }
        if(inf > 0){ lo("reopen: "); lo_i(inf); lo(" transfers still in flight after 1 s (resetting anyway)"); lend(LV_WARN); } }
    drain_events();
    {   const char* rm = getenv("UB820_REOPEN_RESET");     /* 0 = no ring reset (experiment) */
        if(!rm || atoi(rm)){
            VcAvIoctl_funcR(P.s, STREAM_IOCRESET, 0, "ub820play", __LINE__);
            uint8_t sp[0x40]; memset(sp, 0, sizeof sp); ioc(P.s, STREAM_IOCGETPROPERTY, sp, 0x40);
            sp[0] = STREAM_TYPE_TS188; sp[1] = 0;
            if(ioc(P.s, STREAM_IOCSETPROPERTY, sp, 0x40) < 0){ LOG1(LV_ERR, "reopen: STREAM_IOCSETPROPERTY failed"); close(fd); return -1; }
        } }
    lo("reopen: decode stopped + ring reset in "); lo_i(now_ms() - t0); lo(" ms"); lend(LV_INFO);
    {   /* the display clock as it reads now (stopped): "picture again" = moving away from THIS value */
        uint32_t et[2] = { 0, 0 };
        if(VcAvIoctl_func(P.s, STREAM_IOCELAPSED, et, 8, "ub820play", __LINE__) >= 0) P.elapsed = et[0]; }
    /* the new input replaces the old one (closing it ends the old ffmpeg with EPIPE) */
    close(IN.fd); IN.fd = fd; IN.is_stdin = 0; IN.eof = 0; IN.rlen = 0; IN.ro = 0; IN.synced = 0; IN.m2ts_checked = 0;
    IN.in_pos = 0; IN.skipped = 0; IN.resyncs = 0;
    BLK.len = 0; BLK.pcr_valid = 0; BLK.cap = O.block;
    TS.pcr_first_valid = TS.pcr_any_valid = TS.pts_first_valid = TS.pts_max_valid = 0;
    P.wpcr_valid = 0; P.written_in_pos = 0; P.sw_pending = 0; P.sw_guard_until = 0; P.presenting = 0;
    /* an audio switch done as a reopen: the same guard as a live switch (no picture / halt -> back to this track) */
    if(g_reopen_apid > 0 && (g_reopen_apid != P.apid || g_reopen_acodec != P.acodec)){
        P.sw_prev_pid = P.apid; P.sw_prev_codec = P.acodec; P.sw_reverting = 0;
        P.apid = g_reopen_apid; P.acodec = g_reopen_acodec;
        lo("reopen: audio track -> PID "); lo_x((unsigned)P.apid); lo(" ("); lo(acodec_name(P.acodec)); lo(")"); lend(LV_INFO);
        P.sw_guard_until = -1;                             /* armed below, once PLAY is sent */
    }
    if(set_audio_prop(P.apid, P.acodec) < 0) return -1;
    /* prebuffer like the first start: 2 MB of packets, then a short read-ahead (UB820_REOPEN_PREREAD MiB, default 4,
     * max 1.5 s). No data within 20 s (ffmpeg not started / NAS stalled) = failed. A FIFO without a writer reads as
     * EOF: EOF counts only after some data came in or after 20 s. */
    long long tp = now_ms(); long long got_t = 0;
    while(!g_sig && BLK.len + TS_PKT <= PREBUF_MAX && now_ms() - tp < 20000){
        hb(STG_FEED);
        if(IN.eof && IN.in_pos + IN.rlen == 0 && BLK.len == 0){ IN.eof = 0; usleep(50000); }   /* no writer yet */
        if(input_done()) break;
        wait_events(1, 100);
        if(packetize(PREBUF_MAX) < 0) return -1;
        if(!got_t && BLK.len){ got_t = now_ms(); lo("reopen: first data after "); lo_i(got_t - tp); lo(" ms"); lend(LV_INFO); }
    }
    if(g_sig || BLK.len == 0){ LOG1(LV_ERR, "reopen: no MPEG-TS data from the new input"); return -1; }
    {   long pre = 4L * 1024 * 1024; const char* e = getenv("UB820_REOPEN_PREREAD"); if(e) pre = atol(e) * 1024L * 1024;
        if(pre > RBUF_CAP - 1024 * 1024) pre = RBUF_CAP - 1024 * 1024;
        long long tr = now_ms();
        while(!g_sig && pre > 0 && !IN.eof && IN.rlen < pre && now_ms() - tr < 1500){ hb(STG_FEED); wait_events(1, 50); } }
    hb(STG_FEED);
    if(write_block() < 0) return -1;
    vctl(P.v, VCTL_UNMUTE);
    if(actl(ACTL_PLAY) < 0){ LOG1(LV_ERR, "reopen: AUDIO PLAY (A/V start) failed"); return -1; }
    { uint8_t pa[0x80]; memset(pa, 0, sizeof pa); pa[0] = 2; ioc(P.s, STREAM_IOCPLAY, pa, 0x80); }
    vctl(P.v, VCTL_UNMUTE);
    /* pacing until the first new picture: the new first PCR advanced by wall clock (as after an audio switch) */
    long long now = now_ms();
    P.sw_pending = 1; P.sw_old = P.elapsed; P.sw_base = TS.pcr_first_valid ? TS.pcr_first : P.wpcr; P.sw_t = now;
    P.t_play = now; P.el_change_ms = now; P.state = ST_PLAYING; P.reopens++; P.reopen_wait = 1; P.reopen_t = now;
    if(P.sw_guard_until < 0){ const char* g = getenv("UB820_ASWGUARD"); long gs = g ? atol(g) : 45; P.sw_guard_until = gs > 0 ? now + gs * 1000 : 0; }
    P.seek_res = "ok"; P.want_status = 1;
    if(P.warm){ P.warm = 0; P.sw_guard_until = 0; }   /* warm-up restart: not an audio-switch guard; sync=1 until the picture */
    lo("reopen: PLAY after "); lo_i(now - t0); lo(" ms (prebuffer "); lo_i(P.bytes); lo(" bytes total)"); lend(LV_INFO);
    return 0;
}
/* ---- seek-polish END ---- */
/* ======================================================================================================== */
/* JUKEBOX mode (2026-11-30, findings/jukebox.md): audio-only playback of raw PCM without vcavsrv.           */
/*   ub820play --jukebox [--ctl P] [--status P] [--rate 48000|44100] <pcm-fifo | file | ->                   */
/* Input: s16le stereo PCM. What the stock USB player does for WAV (libmpc mpc_fmd_Start_lpcm / _wav and     */
/* fmpsrv's MP3 player), done by this process:                                                               */
/*   libavd: AVD_Init, AVD_Open(ch0, JUKEBOX 0x20), AVD_InitFS(fs), AVD_SetEndianType({1,1} = WAV),          */
/*           AVD_StartJukebox(h, {a_type 0x14 = LPCM, fs, course, fs, ch code 2, quant code 1}, NORMAL, 100); */
/*   transport (vcavsrv's vc_rtsc ioctls, ES unit type 5 = 0x800 B as the stock FLAC rtsc path):            */
/*           rtsc bufN (alloc type {0,0,5,0,0}) -> chN path -> stout00 -> /dev/dtv/tdavav0 (0x301 -> 0x501)  */
/*           -> AVD ch0 audio bit buffer; completions come back on an EV queue;                              */
/*   pause / resume = AVD_ControlJukebox(h, 1 / 0, 100); a "reopen" (next / seek) drops the queued audio     */
/*   (TermPortWrite + ClearBuffer + Stop/StartJukebox) and keeps the process, MOC binding and HDMI mode.     */
/* Same ctl / status protocol as the film path (state= pos= seek=G:ok rc=), so ub820music.sh, media.cgi and  */
/* the admin CGI see a normal "ub820play". Exit codes: 0 end/stop, 3 libs, 20 AVD open, 21 jukebox start,    */
/* 22 rtsc/TDAV setup, 23 no drain (the decoder never took the audio: the caller falls back), 24 input.      */
/* 2026-12-01 hi-res (findings/flac-lossless.md): --rate 44100|48000|88200|96000|176400|192000, --bits 16|24|32 */
/* (s16le / packed s24le / s32le, quant codes 1/3/4), --channels 1|2 (ch codes 0/2), the stock WAV jukebox    */
/* limits. --framed: the input carries a 64-byte header "#UB820-PCM-FMT1 R B C" before each track; the same   */
/* format is dropped (gapless), a new one drains the old, then Stop / InitFS (+2 s settle on an fs change) /   */
/* Start with the clock carried on. MOC: the PCM attributes go to type 0x1d AND 0x16 (the DIVX route's table). */
/* ======================================================================================================== */
#define AVD_OK            0xa0010000u
#define JB_UNIT           0x800              /* rtsc unit for ES type 5 */
#define RTSC_BUF_ALLOC    0x4014d001u
#define RTSC_BUF_INFO     0x4008d003u
#define RTSC_BUF_WRITE    0x4030d006u
#define RTSC_BUF_CLEAR    0x401cd007u
#define RTSC_CH_OPEN      0xc008d202u
#define RTSC_CH_START     0x0000d201u
#define RTSC_CH_PATH0     0x4008d204u
#define RTSC_CH_PATH      0x4014d206u
#define RTSC_STOUT_OPEN   0xc008d302u
#define RTSC_STOUT_MODE   0x400cd303u
#define RTSC_STOUT_FEED   0x4024d307u
#define RTSC_STOUT_TERM   0x0000d308u
#define TDAV_GETPROP      0x400c5d01u
#define TDAV_SETPROP      0x800c5d02u
#define TDAV_CONTROLPS    0x800c5d0bu
typedef int (*jb_v_t)(void);
typedef int (*jb_open_t)(int*, int, int);
typedef int (*jb_h_t)(int);
typedef int (*jb_hi_t)(int, int);
typedef int (*jb_hp_t)(int, void*);
typedef int (*jb_start_t)(int, void*, int, int);
typedef int (*jb_ctl_t)(int, int, int);
typedef int (*jb_poll_t)(int, int, int, int, int, void*);
typedef int (*ev_create_t)(int*, int, int, int);
typedef int (*ev_fd_t)(int, int*);
typedef int (*ev_msg_t)(int, void*);
typedef int (*ev_q_t)(int);
typedef int (*pth_create_t)(void*, void*, void* (*)(void*), void*);
typedef int (*pth_join_t)(unsigned long, void**);
static struct {
    jb_v_t Init; jb_open_t Open; jb_h_t Close, StopJukebox; jb_hi_t InitFS, SendFinish; jb_hp_t GetInitFS, SetEndianType,
    GetRWPointer, GetABBSize, ResourceAlloc_p; jb_start_t StartJukebox; jb_ctl_t ControlJukebox; jb_poll_t PollEvent;
    jb_h_t ResourceFree; ev_create_t EvCreate; ev_fd_t EvFd; ev_msg_t EvMsg; ev_q_t EvDestroy;
    pth_create_t PthCreate; pth_join_t PthJoin;
} AV;
static struct {
    int h, ch, opened, started, paused, rate, fsenum, evid, ev_on;
    int buf, ch_fd, stout, tdav, q, qfd;    /* fds; q = EV queue id */
    uint32_t bufid, stoutid, chid, ring; uint32_t tdav_orig[3]; int tdav_set;
    unsigned long long written, submitted, consumed;     /* bytes, absolute ring positions */
    unsigned long long gen_base;                         /* ring position where the current generation starts */
    int inflight; uint32_t qlen[8]; int qh, qt;
    int in_fd, in_eof, gen, finish_sent, done_ok;
    uint8_t* stage; int slen;                            /* input staging (multiple of JB_UNIT before it goes in) */
    long long t_first, play_ms_acc, play_t0;             /* wall clock of the current generation while running */
    uint32_t rp_last, rp_base; int rp_ok, rp_idx, rp_moved, calibrated; uint32_t abb_size;
    long long last_status, last_log, last_progress, t_start, t_gen;
    const char* seek_res; int seek_gen; const char* reason; int rc, moc_routed; long long xfers;
    volatile uint32_t ev_w[3]; volatile int ev_cnt, ev_quit;
    int lead_ms;
    /* format (2026-12-01, findings/flac-lossless.md): any of 44.1/48/88.2/96/176.4/192 kHz, 16/24/32 bit, mono/stereo */
    int bits, chn, bpf; long long bps;                   /* bytes per frame, bytes per second */
    unsigned long long seg_base; long long seg_ms;       /* the current format segment: ring position + generation ms */
    long long cal_ms; int clock_wait;                    /* clock anchor base (ms) and "start the clock at t_first" */
    /* --framed: in-band format headers (JB_HDR_LEN bytes, JB_MAGIC "R B C") before each track's PCM */
    int framed, scan, pend, pend_at, nr, nb, nc, sw_finish; long long sw_t;
    int moc_on, rtypes[4], nrtypes, rep16;
} J;
#define JB_HDR_LEN 64
static const char JB_MAGIC[16] = { '#','U','B','8','2','0','-','P','C','M','-','F','M','T','1',' ' };
/* AVD fs enum (libmpc mpc_avd_ConvFs2AvdFs [C]); the jukebox LPCM register table (libavd 0x29232f80) takes 2 3 5 6 8 9 10 */
static int jb_avdfs(int r){ switch(r){ case 192000: return 2; case 176400: return 3; case 96000: return 5; case 88200: return 6;
    case 48000: return 8; case 44100: return 9; case 32000: return 10; default: return -1; } }
/* MOC fs code (libmpc mpc_avo_AVDFs2MOCFs [C]; mocserver table 32 44 48 88 96 176 192) */
static int jb_mocfs(int r){ switch(r){ case 32000: return 0; case 44100: return 1; case 88200: return 3; case 96000: return 4;
    case 176400: return 5; case 192000: return 6; default: return 2; } }
static int jb_fmt_ok(int r, int b, int c){ return jb_avdfs(r) >= 0 && (b == 16 || b == 24 || b == 32) && (c == 1 || c == 2); }
static void jb_fmt_set(int r, int b, int c){
    J.rate = r; J.bits = b; J.chn = c; J.fsenum = jb_avdfs(r);
    J.bpf = c * (b / 8); J.bps = (long long)r * J.bpf;
}
/* generation time (ms) at ring position pos: segments of different formats are summed */
static long long jb_ms_at(unsigned long long pos){
    if(pos < J.seg_base || J.bps <= 0) return J.seg_ms;
    return J.seg_ms + (long long)((pos - J.seg_base) * 1000ULL / (unsigned long long)J.bps);
}
static long long jb_clock_ms(void){ return J.play_ms_acc + ((J.play_t0 && !J.paused) ? now_ms() - J.play_t0 : 0); }

static void jb_path(char* o, const char* pre, int i){ size_t n = strlen(pre); memcpy(o, pre, n); if(i >= 10) o[n++] = (char)('0' + i / 10); o[n++] = (char)('0' + i % 10); o[n] = 0; }
static int jb_ioc(int fd, unsigned cmd, void* arg, const char* what){
    int r = ioctl(fd, cmd, arg);
    if(r != 0){ lo("jukebox: "); lo(what); lo(" ioctl "); lo_x(cmd); lo(" failed: "); lo_i(r); lo(" errno "); lo_i(errno); lend(LV_WARN); }
    return r;
}
static int jb_load(void){
    if(!dlopen("libpthread.so.0", RTLD_NOW | RTLD_GLOBAL)){ lo("dlopen libpthread: "); lo(dlerror()); lend(LV_ERR); return -1; }
    void* a = dlopen("libavd.so", RTLD_NOW | RTLD_GLOBAL);
    if(!a) a = dlopen("/usr/dtvrec/lib/libavd.so", RTLD_NOW | RTLD_GLOBAL);
    if(!a){ lo("dlopen libavd: "); lo(dlerror()); lend(LV_ERR); return -1; }
    void* e = dlopen("libev.so", RTLD_NOW | RTLD_GLOBAL);
    if(!e) e = dlopen("/usr/dtvrec/lib/libev.so", RTLD_NOW | RTLD_GLOBAL);
    if(!e){ lo("dlopen libev: "); lo(dlerror()); lend(LV_ERR); return -1; }
#define JBSYM(f, h, n) do{ *(void**)&f = dlsym(h, n); if(!f){ lo("dlsym "); lo(n); lend(LV_ERR); return -1; } }while(0)
    JBSYM(AV.Init, a, "AVD_Init"); JBSYM(AV.Open, a, "AVD_Open"); JBSYM(AV.Close, a, "AVD_Close");
    JBSYM(AV.InitFS, a, "AVD_InitFS"); JBSYM(AV.GetInitFS, a, "AVD_GetInitFS"); JBSYM(AV.SetEndianType, a, "AVD_SetEndianType");
    JBSYM(AV.StartJukebox, a, "AVD_StartJukebox"); JBSYM(AV.StopJukebox, a, "AVD_StopJukebox");
    JBSYM(AV.ControlJukebox, a, "AVD_ControlJukebox"); JBSYM(AV.SendFinish, a, "AVD_SendFinish");
    JBSYM(AV.GetRWPointer, a, "AVD_GetRWPointer"); JBSYM(AV.GetABBSize, a, "AVD_GetABBSize");
    JBSYM(AV.ResourceAlloc_p, a, "AVD_Resource_Alloc"); JBSYM(AV.ResourceFree, a, "AVD_Resource_Free");
    JBSYM(AV.PollEvent, a, "AVD_PollEvent");
    JBSYM(AV.EvCreate, e, "EV_create_queue_auto_id"); JBSYM(AV.EvFd, e, "EV_get_queue_fd");
    JBSYM(AV.EvMsg, e, "EV_get_message"); JBSYM(AV.EvDestroy, e, "EV_destroy_queue");
    JBSYM(AV.PthCreate, RTLD_DEFAULT, "pthread_create"); JBSYM(AV.PthJoin, RTLD_DEFAULT, "pthread_join");
#undef JBSYM
    /* libavd printf()s its [AVD STATE] lines: line-buffer libc's stdout so they reach the log as they happen */
    { void** so = (void**)dlsym(RTLD_DEFAULT, "stdout"); int (*sv)(void*, char*, int, size_t) = (int (*)(void*, char*, int, size_t))dlsym(RTLD_DEFAULT, "setvbuf");
      if(so && *so && sv) sv(*so, 0, 1 /* _IOLBF */, 0); }
    return 0;
}
/* AVD event thread (as vcavsrv's VCAMSC_AEV): blocks in AVD_PollEvent, only stores the event words */
static unsigned long g_jb_thr;
static void* jb_ev_thread(void* arg){
    (void)arg; uint32_t ev[4];
    while(!J.ev_quit){
        memset(ev, 0, sizeof ev);
        int r = AV.PollEvent(J.ch, J.evid, 0, 0, 0, ev);
        if((unsigned)r == 0xa0010004u || J.ev_quit) break;
        if((unsigned)r != AVD_OK){ sleep_ms(50); continue; }
        J.ev_w[0] = ev[0]; J.ev_w[1] = ev[1]; J.ev_w[2] = ev[2]; J.ev_cnt++;
    }
    return 0;
}
static void jb_status(void){
    if(!O.status || !*O.status) return;
    sbuf s; s.n = 0;
    const char* st = J.done_ok ? "done" : J.finish_sent ? "draining" : J.started ? "playing" : "prebuffer";
    sb_s(&s, "state="); sb_s(&s, st); if(J.paused) sb_s(&s, "-paused");
    long long pms = jb_clock_ms();
    long long avail = jb_ms_at(J.consumed);
    if(pms > avail) pms = avail;                         /* starved input: the clock cannot run ahead of the data */
    if(pms < 0) pms = 0;
    sb_s(&s, " pos="); sb_t45(&s, pms * 45);
    sb_s(&s, " elapsed="); sb_t45(&s, pms * 45);
    sb_s(&s, " bytes="); sb_i(&s, (long long)J.written);
    sb_s(&s, " lead="); sb_t45(&s, (jb_ms_at(J.written) - jb_ms_at(J.consumed)) * 45);
    sb_s(&s, " inflight="); sb_i(&s, J.inflight);
    sb_s(&s, " codec=pcm route=jukebox audio=pcm/"); sb_i(&s, J.rate);
    if(J.framed){ sb_c(&s, '/'); sb_i(&s, J.bits); sb_c(&s, '/'); sb_i(&s, J.chn); }
    sb_s(&s, " rc="); if(J.done_ok || J.rc) sb_i(&s, J.rc); else sb_c(&s, '-');
    if(J.reason){ sb_s(&s, " reason="); sb_s(&s, J.reason); }
    if(J.seek_res){ sb_s(&s, " seek="); sb_i(&s, J.seek_gen); sb_c(&s, ':'); sb_s(&s, J.seek_res); }
    sb_c(&s, '\n');
    char tmp[512]; size_t n = strlen(O.status);
    if(n + 5 > sizeof tmp) return;
    memcpy(tmp, O.status, n); memcpy(tmp + n, ".tmp", 5);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if(fd < 0) return;
    write_all(fd, s.b, (size_t)s.n); close(fd);
    rename(tmp, O.status);
}
/* ---- rtsc / TDAV transport ---- */
static int jb_rtsc_open(void){
    uint32_t a[16];
    if(AV.EvCreate(&J.q, 0xff, 0x40, 0) != 0 || AV.EvFd(J.q, &J.qfd) != 0){ LOG1(LV_ERR, "jukebox: EV queue"); J.q = -1; return -1; }
    char p[48];
    for(int i = 0; i < 32 && J.buf < 0; i++){ jb_path(p, "/dev/dtvrec/rtsc/buf", i); J.buf = open(p, O_RDWR | O_CLOEXEC); }
    if(J.buf < 0){ LOG1(LV_ERR, "jukebox: no free rtsc buf"); return -1; }
    memset(a, 0, sizeof a); a[2] = 5;                                         /* {0,0,5,0,0}: ES, 0x800 units */
    if(jb_ioc(J.buf, RTSC_BUF_ALLOC, a, "buf alloc")) return -1;
    uint32_t info[80]; memset(info, 0, sizeof info);
    memset(a, 0, sizeof a); a[0] = 3; a[1] = (uint32_t)(uintptr_t)info;
    if(jb_ioc(J.buf, RTSC_BUF_INFO, a, "buf info 3")) return -1;
    J.ring = info[0];
    uint32_t id = 0; memset(a, 0, sizeof a); a[0] = 2; a[1] = (uint32_t)(uintptr_t)&id;
    if(jb_ioc(J.buf, RTSC_BUF_INFO, a, "buf info 2")) return -1;
    J.bufid = id;
    J.stout = open("/dev/dtvrec/rtsc/stout00", O_RDWR | O_CLOEXEC);
    if(J.stout < 0){ LOG1(LV_ERR, "jukebox: open stout00"); return -1; }
    id = 0; memset(a, 0, sizeof a); a[0] = 2; a[1] = (uint32_t)(uintptr_t)&id;
    if(jb_ioc(J.stout, RTSC_STOUT_OPEN, a, "stout open")) return -1;
    J.stoutid = id;
    for(int i = 0; i < 42 && J.ch_fd < 0; i++){ jb_path(p, "/dev/dtvrec/rtsc/ch", i); J.ch_fd = open(p, O_RDWR | O_CLOEXEC); }
    if(J.ch_fd < 0){ LOG1(LV_ERR, "jukebox: no free rtsc ch"); return -1; }
    id = 0; memset(a, 0, sizeof a); a[0] = 1; a[1] = (uint32_t)(uintptr_t)&id;
    if(jb_ioc(J.ch_fd, RTSC_CH_OPEN, a, "ch open")) return -1;
    J.chid = id;
    if(ioctl(J.ch_fd, RTSC_CH_START, 0) != 0){ lo("jukebox: ch start errno "); lo_i(errno); lend(LV_WARN); return -1; }
    memset(a, 0, sizeof a);
    if(jb_ioc(J.ch_fd, RTSC_CH_PATH0, a, "ch path0")) return -1;
    memset(a, 0, sizeof a); a[0] = J.bufid; a[1] = J.stoutid; a[2] = 0; a[3] = (uint32_t)env_int("UB820_JB_PATHMODE", 5); a[4] = 0;
    if(jb_ioc(J.ch_fd, RTSC_CH_PATH, a, "ch path")) return -1;
    memset(a, 0, sizeof a); a[0] = 1; a[1] = 0; a[2] = 1;
    if(jb_ioc(J.stout, RTSC_STOUT_MODE, a, "stout mode")) return -1;
    lo("jukebox: rtsc buf id "); lo_x(J.bufid); lo(" ring "); lo_i(J.ring); lo(" stout id "); lo_x(J.stoutid); lo(" ch id "); lo_x(J.chid);
    lo(" EV q "); lo_i(J.q); lend(LV_INFO);
    if(J.ring < 64 * 1024 || J.ring > 256u * 1024 * 1024){ LOG1(LV_ERR, "jukebox: implausible ring size"); return -1; }
    return 0;
}
static int jb_tdav_open(void){
    uint32_t a[3];
    J.tdav = open("/dev/dtv/tdavav0", O_RDWR | O_CLOEXEC);
    if(J.tdav < 0){ lo("jukebox: open tdavav0: "); lo(strerror(errno)); lend(LV_ERR); return -1; }
    a[0] = 0xffffffffu; a[1] = a[2] = 0;
    if(jb_ioc(J.tdav, TDAV_GETPROP, a, "tdav get")) return -1;
    J.tdav_orig[0] = a[0]; J.tdav_orig[1] = a[1]; J.tdav_orig[2] = a[2];
    lo("jukebox: tdavav0 property was "); lo_x(a[1]); lo(" -> "); lo_x(a[2]); lend(LV_INFO);
    a[0] = 0xffffffffu; a[1] = 0x301; a[2] = 0x501;                               /* stout00 (DMA 0) -> AV out 0 */
    if(jb_ioc(J.tdav, TDAV_SETPROP, a, "tdav set")) return -1;
    J.tdav_set = 1;
    return 0;
}
static void jb_tdav_ps(int v){ uint32_t a[3] = { 0xffffffffu, (uint32_t)v, (uint32_t)v }; if(J.tdav >= 0) jb_ioc(J.tdav, TDAV_CONTROLPS, a, "tdav controlps"); }
static void jb_flush_transport(void){
    if(J.stout >= 0 && ioctl(J.stout, RTSC_STOUT_TERM, 0) != 0){ lo("jukebox: term port write errno "); lo_i(errno); lend(LV_WARN); }
    /* drain completions of what was in flight (they come back as cancelled), then clear the whole ring */
    long long t = now_ms();
    while(J.inflight > 0 && now_ms() - t < 500){
        fd_set rf; FD_ZERO(&rf); FD_SET(J.qfd, &rf); struct timeval tv = { 0, 50000 };
        if(select(J.qfd + 1, &rf, 0, 0, &tv) > 0){ uint8_t m[4096]; if(AV.EvMsg(J.q, m) == 0) J.inflight--; }
    }
    uint32_t a[7] = { 0, 0, 0, 0, 0, 0, 4 };
    if(J.buf >= 0) jb_ioc(J.buf, RTSC_BUF_CLEAR, a, "clear all");
    J.inflight = 0; J.qh = J.qt = 0;
    J.written = J.submitted = J.consumed = (J.written + JB_UNIT - 1) / JB_UNIT * JB_UNIT;
}
static void jb_rtsc_close(void){
    if(J.stout >= 0){ ioctl(J.stout, RTSC_STOUT_TERM, 0); }
    if(J.buf >= 0){ uint32_t a[7] = { 0, 0, 0, 0, 0, 0, 4 }; ioctl(J.buf, RTSC_BUF_CLEAR, a); }
    if(J.ch_fd >= 0){ close(J.ch_fd); J.ch_fd = -1; }
    if(J.stout >= 0){ close(J.stout); J.stout = -1; }
    if(J.buf >= 0){ close(J.buf); J.buf = -1; }
    if(J.q >= 0){ AV.EvDestroy(J.q); J.q = -1; }
    if(J.tdav >= 0){
        if(J.tdav_set){ uint32_t a[3] = { 0xffffffffu, J.tdav_orig[1], J.tdav_orig[2] };
                        if(a[1] && a[2]) jb_ioc(J.tdav, TDAV_SETPROP, a, "tdav restore"); }
        close(J.tdav); J.tdav = -1;
    }
}
/* ---- AVD jukebox ---- */
static int jb_start_dec(void){
    uint32_t en[2] = { 1, (uint32_t)env_int("UB820_JB_ENDIAN", 1) };      /* {1,1} = WAV (little endian); {1,0} = libmpc "lpcm" */
    int r = AV.SetEndianType(J.h, en);
    if((unsigned)r != AVD_OK){ lo("jukebox: AVD_SetEndianType "); lo_x((unsigned)r); lend(LV_WARN); }
    uint32_t cfg[16]; memset(cfg, 0, sizeof cfg);
    cfg[1] = (uint32_t)env_int("UB820_JB_ATYPE", 0x14);                           /* 0x14 = LPCM (libmpc WAV/LPCM) */
    cfg[2] = (uint32_t)J.fsenum;
    cfg[3] = (uint32_t)J.ch;
    cfg[4] = (uint32_t)J.fsenum;                                                   /* LPCM extras: fs, channels, quantisation */
    /* libmpc mpc_fmd_SetAudioInf_wav [C]: channels 1 -> 0, 2 -> 2 (nothing else); bits 8/16/24/32 -> 0/1/3/4 */
    cfg[5] = (uint32_t)env_int("UB820_JB_CHCODE", J.chn == 1 ? 0 : 2);
    cfg[6] = (uint32_t)env_int("UB820_JB_QCODE", J.bits == 24 ? 3 : J.bits == 32 ? 4 : 1);
    r = AV.StartJukebox(J.h, cfg, 0, 100);
    lo("jukebox: AVD_StartJukebox(a_type "); lo_x(cfg[1]); lo(", fs "); lo_i(J.fsenum); lo(", ch code "); lo_i(cfg[5]); lo(", quant code "); lo_i(cfg[6]);
    lo(" = "); lo_i(J.rate); lo(" Hz "); lo_i(J.bits); lo(" bit "); lo_i(J.chn); lo(" ch) = "); lo_x((unsigned)r); lend((unsigned)r == AVD_OK ? LV_INFO : LV_ERR);
    if((unsigned)r != AVD_OK) return -1;
    J.started = 1;
    return 0;
}
static void jb_stop_dec(void){
    if(!J.started) return;
    int r = AV.StopJukebox(J.h);
    if((unsigned)r != AVD_OK){ lo("jukebox: AVD_StopJukebox "); lo_x((unsigned)r); lend(LV_WARN); }
    J.started = 0;
}
static void jb_teardown(void){
    jb_tdav_ps(2);
    if(J.stout >= 0) ioctl(J.stout, RTSC_STOUT_TERM, 0);
    jb_stop_dec();
    if(J.ev_on){ J.ev_quit = 1; AV.ResourceFree(J.ch); AV.PthJoin(g_jb_thr, 0); J.ev_on = 0; }
    jb_rtsc_close();
    if(J.opened){ int r = AV.Close(J.h); if((unsigned)r != AVD_OK){ lo("jukebox: AVD_Close "); lo_x((unsigned)r); lend(LV_WARN); } J.opened = 0; }
    LOG1(LV_INFO, "jukebox: decoder released");
}
/* ABB read pointer = AVD_GetRWPointer word 2 (word 3 = write pointer; both start at the ABB base 0x60000000 after
 * StartJukebox) [M 2026-11-30: word 2 advanced 192 kB/s, word 3 = bytes delivered]. Used once per generation to
 * anchor the play clock (the first pass through the ABB, before any wrap), then the wall clock runs on. */
static void jb_poll_rp(void){
    uint32_t rw[4] = { 0, 0, 0, 0 };
    if(!J.started || (unsigned)AV.GetRWPointer(J.h, rw) != AVD_OK) return;
    uint32_t rp = rw[J.rp_idx & 3];
    if(!J.rp_ok){ J.rp_base = rp; J.rp_ok = 1; }
    J.rp_last = rp;
    if(rp != J.rp_base) J.rp_moved = 1;
    uint32_t d = rp - J.rp_base, bps = (uint32_t)J.bps;
    if(!J.calibrated && !J.paused && J.rp_moved && d >= bps * 3 / 10 && d <= bps * 5){
        long long now = now_ms(), ms = (long long)d * 1000 / bps;
        /* hi-res rates move the read pointer up to 6x faster: a wrapped ABB would read short. The decoder cannot have
         * played more than the wall time since the first transfer, nor (without a wrap) much less. */
        if(J.t_first && (ms > now - J.t_first + 250 || ms < now - J.t_first - 1000)){ J.calibrated = 1;
            lo("jukebox: read pointer anchor skipped ("); lo_i(ms); lo(" ms vs "); lo_i(now - J.t_first); lo(" ms since the first transfer)"); lend(LV_INFO); return; }
        lo("jukebox: clock anchored to the ABB read pointer: "); lo_i(ms); lo(" ms played (wall clock said ");
        lo_i(J.play_t0 && J.play_t0 <= now ? now - J.play_t0 : 0); lo(")"); lend(LV_INFO);
        J.play_ms_acc = J.cal_ms; J.play_t0 = now - ms; J.calibrated = 1; J.clock_wait = 0;
    }
}
/* write staged input into the ring and issue transfers */
/* --framed: find format headers in the staged input. Bytes before J.scan are plain PCM. A header with the current
 * format is dropped (gapless); a different one becomes a pending switch at J.pend_at (the pump stops there). */
static int jb_hdr_parse(const uint8_t* h, int* r, int* b, int* c){
    char t[JB_HDR_LEN + 1]; memcpy(t, h, JB_HDR_LEN); t[JB_HDR_LEN] = 0;
    char* p = t + sizeof JB_MAGIC; char* e;
    *r = (int)strtol(p, &e, 10); if(e == p) return -1; p = e;
    *b = (int)strtol(p, &e, 10); if(e == p) return -1; p = e;
    *c = (int)strtol(p, &e, 10); if(e == p) return -1;
    return jb_fmt_ok(*r, *b, *c) ? 0 : -1;
}
static void jb_hdr_drop(int i){ memmove(J.stage + i, J.stage + i + JB_HDR_LEN, (size_t)(J.slen - i - JB_HDR_LEN)); J.slen -= JB_HDR_LEN; }
static void jb_hdr_scan(void){
    if(!J.framed || J.pend) return;
    for(;;){
        int i = -1;
        for(int k = J.scan; k + (int)sizeof JB_MAGIC <= J.slen; k++){
            uint8_t* q = memchr(J.stage + k, '#', (size_t)(J.slen - k)); if(!q) break;
            k = (int)(q - J.stage); if(k + (int)sizeof JB_MAGIC > J.slen) break;
            if(!memcmp(q, JB_MAGIC, sizeof JB_MAGIC)){ i = k; break; }
        }
        if(i < 0){ int t = J.slen - (int)sizeof JB_MAGIC + 1; J.scan = J.in_eof ? J.slen : (t > J.scan ? t : J.scan); return; }
        J.scan = i;
        if(i + JB_HDR_LEN > J.slen){ if(J.in_eof){ J.slen = i; J.scan = i; } return; }    /* wait for the rest (EOF: drop it) */
        int r, b, c;
        if(jb_hdr_parse(J.stage + i, &r, &b, &c) < 0){ LOG1(LV_WARN, "jukebox: bad format header dropped"); jb_hdr_drop(i); continue; }
        if(r == J.rate && b == J.bits && c == J.chn){ jb_hdr_drop(i); continue; }
        J.pend = 1; J.pend_at = i; J.nr = r; J.nb = b; J.nc = c;
        lo("jukebox: format change ahead: "); lo_i(r); lo(" Hz "); lo_i(b); lo(" bit "); lo_i(c); lo(" ch (now "); lo_i(J.rate); lo("/"); lo_i(J.bits);
        lo("/"); lo_i(J.chn); lo(")"); lend(LV_INFO);
        return;
    }
}
static void jb_pump(void){
    /* pacing: queued but unplayed = (generation ms at the write position) - (play clock) */
    long long pms = jb_clock_ms();
    for(;;){
        int lim = !J.framed ? J.slen : J.pend ? J.pend_at : J.scan;
        int flush = J.framed ? (J.pend || (J.in_eof && J.scan >= J.slen)) : J.in_eof;
        if(lim <= 0) break;
        if(lim < JB_UNIT){
            if(!flush) break;
            /* end of the input or of a format segment: pad with silence to a whole unit (before the next header) */
            int pad = JB_UNIT - lim;
            memmove(J.stage + lim + pad, J.stage + lim, (size_t)(J.slen - lim)); memset(J.stage + lim, 0, (size_t)pad);
            J.slen += pad; if(J.framed){ J.scan += pad; if(J.pend) J.pend_at += pad; }
            lim += pad;
        }
        if(jb_ms_at(J.written) - pms >= J.lead_ms) break;
        int n = lim / JB_UNIT * JB_UNIT; if(n > 64 * 1024) n = 64 * 1024;
        if(J.written - J.consumed + (unsigned)n > J.ring) break;
        uint32_t a[12]; memset(a, 0, sizeof a);
        unsigned long long pk = J.written / JB_UNIT;
        a[1] = (uint32_t)(uintptr_t)J.stage; a[5] = 2; a[7] = 1; a[8] = (uint32_t)pk; a[9] = (uint32_t)(pk >> 32); a[10] = (uint32_t)n; a[11] = 1;
        if(jb_ioc(J.buf, RTSC_BUF_WRITE, a, "buf write")){ J.reason = "buf-write"; J.rc = 22; return; }
        J.written += (unsigned)n;
        memmove(J.stage, J.stage + n, (size_t)(J.slen - n)); J.slen -= n;
        if(J.framed){ J.scan -= n; if(J.scan < 0) J.scan = 0; if(J.pend) J.pend_at -= n; }
    }
    while(J.inflight < 3 && J.written > J.submitted){
        uint32_t len = (uint32_t)(J.written - J.submitted); if(len > 128 * 1024) len = 128 * 1024;
        unsigned long long pk = J.submitted / JB_UNIT;
        uint32_t a[9] = { 2, J.bufid, 1, (uint32_t)pk, (uint32_t)(pk >> 32), len, (uint32_t)J.q, 2, len };
        if(jb_ioc(J.stout, RTSC_STOUT_FEED, a, "feed")){ J.reason = "feed"; J.rc = 22; return; }
        J.submitted += len; J.qlen[J.qt] = len; J.qt = (J.qt + 1) & 7; J.inflight++; J.xfers++;
    }
}
static void jb_completion(void){
    uint8_t m[4096]; memset(m, 0, 64);
    if(AV.EvMsg(J.q, m) != 0) return;
    uint32_t* w = (uint32_t*)(m + 0x10);
    uint32_t want = J.inflight > 0 ? J.qlen[J.qh] : 0;
    if(J.inflight > 0){ J.qh = (J.qh + 1) & 7; J.inflight--; }
    uint32_t len = (w[0] == 0 || w[0] == 10) && w[3] && w[3] <= want ? w[3] : want;
    if(w[0] != 0 && w[0] != 10){ lo("jukebox: PORT_WRITE status "); lo_x(w[0]); lo(" len "); lo_i(w[3]); lend(LV_WARN); }
    uint32_t a[7] = { 2, 0, 1, w[5], 0, w[3] ? w[3] : want, 3 };
    jb_ioc(J.buf, RTSC_BUF_CLEAR, a, "clear");
    J.consumed += len;
    J.last_progress = now_ms();
    if(!J.t_first){ J.t_first = now_ms(); lo("jukebox: first transfer done after "); lo_i(J.t_first - J.t_gen); lo(" ms, msg");
        for(int i = 0; i < 8; i++){ lo(" "); lo_x(((uint32_t*)m)[i]); } lo(" |"); for(int i = 0; i < 8; i++){ lo(" "); lo_x(w[i]); } lend(LV_INFO); }
}
/* MOC stream attributes for the PCM stream. Types: UB820_JB_RTYPES (default 0x1d,0x16). 0x1d is fmpsrv's type; with
 * the DIVX route mocserver reads the attribute table of type 0x16 (hd-route.md 1.2), so the report goes there too, or
 * the HDMI decision runs on whatever an earlier session left in it (flac-lossless.md: the LPCM silence).
 * --framed (hi-res) sends libmpc's FLAC/WAV set (mpc_AVO_GetMocAttrParam_audio [C]); the 48 kHz mode keeps its set. */
/* 2026-12-03 (findings/flac-hdmi-fs.md): on the DIVX use case (mocserver use case 0x15, also MP4/4KMP4) the report
 * handler (mocserver 0x1e5bc) holds back the update flags of a report while ChangePathFlag (attr 0x50) is 1 -- which
 * BindDecoder(0, 0x12) sets for (dec 0, type 0x16) [C 0x33c2c] -- or while earlier held-back flags are pending, and
 * only releases them for a report that carries MOC_VideoFormat (attr 0x10). Without that, the fs is stored in the
 * table but AVIOLIB never re-reads it (S0 F stays at the old 48). Knobs, all off by default:
 *   UB820_JB_VF10 (default 1; 0 = off) add {0x10, v} to the type-0x16 report; v = the value already stored for (0, 0x16)
 *                          (_MOC_GetDecoderStreamAttributes), else UB820_JB_VF10_VAL (default 3 = the launcher's
 *                          neutral preset), so the video format does not change
 *   UB820_JB_PRESET=1      also send _MOC_SetPlayAudioPreset(dec 0, type 0x16, PCM, fs) [mocserver 0x1c20c: writes
 *                          0x23/0x25/0x2c/0x2d/0x27/0x30/0x31/0x32 and pushes the input info, no hold-back]
 *   UB820_JB_MOCDIAG=1     log (0,0x16) attrs 0x10 0x23 0x2c 0x50 and monitor 0xa0 0x8a 0x21 0x10f 0xe8 (read-only) */
typedef int (*mocgds_t)(int, int, uint16_t*, int, const char*, const char*, int);
typedef int (*mocpre_t)(uint16_t*, int, int, int, uint8_t*, const char*, const char*, int);
static void jb_moc_diag(const char* when){
    if(!env_int("UB820_JB_MOCDIAG", 0)) return;
    mocgds_t GDS = (mocgds_t)dlsym(RTLD_DEFAULT, "_MOC_GetDecoderStreamAttributes");
    static const uint16_t sa[] = { 0x10, 0x23, 0x2c, 0x50 }, ma[] = { 0xa0, 0x8a, 0x21, 0x10f, 0xe8 };
    void* ctx = 0; RPC_start_(0, 0, &ctx);
    lo("jukebox: MOC diag ("); lo(when); lo(") dec0/0x16");
    for(unsigned i = 0; GDS && i < sizeof sa / sizeof sa[0]; i++){ uint16_t p[2] = { sa[i], 0xffff };
        int r = GDS(MOC_DEC0, 0x16, p, 1, "jbdiag", "ub820play", __LINE__); lo(" "); lo_x(sa[i]); lo("="); if(r) lo("?"); else lo_i((int16_t)p[1]); }
    lo(" mon");
    for(unsigned i = 0; MOC_GetMonitorAttributes && i < sizeof ma / sizeof ma[0]; i++){ uint16_t p[2] = { ma[i], 0xffff };
        int r = MOC_GetMonitorAttributes(p, 1, "jbdiag", "ub820play", __LINE__); lo(" "); lo_x(ma[i]); lo("="); if(r) lo("?"); else lo_i((int16_t)p[1]); }
    RPC_end_(ctx); lend(LV_INFO);
}
static int jb_vf10_value(void){
    int v = env_int("UB820_JB_VF10_VAL", -1); if(v >= 0) return v;
    mocgds_t GDS = (mocgds_t)dlsym(RTLD_DEFAULT, "_MOC_GetDecoderStreamAttributes");
    uint16_t p[2] = { 0x10, 0xffff }; int r = -1;
    if(GDS){ void* ctx = 0; RPC_start_(0, 0, &ctx); r = GDS(MOC_DEC0, 0x16, p, 1, "jb", "ub820play", __LINE__); RPC_end_(ctx); }
    v = (r == 0 && (int16_t)p[1] >= 0) ? (int)p[1] : 3;
    lo("jukebox: VideoFormat for the 0x16 report: "); lo_i(v); lo(r == 0 ? " (stored value)" : " (default 3)"); lend(LV_INFO);
    return v;
}
static void jb_moc_preset(int mfs){
    if(!env_int("UB820_JB_PRESET", 0)) return;
    mocpre_t PRE = (mocpre_t)dlsym(RTLD_DEFAULT, "_MOC_SetPlayAudioPreset");
    if(!PRE){ LOG1(LV_WARN, "jukebox: no _MOC_SetPlayAudioPreset"); return; }
    uint16_t mux = (uint16_t)(J.chn == 1 ? 1 : 0);
    /* {CodingType, fs, Multiplex, Core coding, Core fs, Core multiplex, fs DiscInfo (0x31), multiplex DiscInfo (0x30)} */
    uint16_t in[8] = { 2, (uint16_t)mfs, mux, 0, 0, 0, (uint16_t)mfs, mux }; uint8_t out[16]; memset(out, 0, sizeof out);
    void* ctx = 0; RPC_start_(0, 0, &ctx);
    int r = PRE(in, 0, MOC_DEC0, 0x16, out, "jb", "ub820play", __LINE__);
    RPC_end_(ctx);
    lo("jukebox: MOC SetPlayAudioPreset(0, 0x16, PCM, fs code "); lo_i(mfs); lo(") = "); lo_x((unsigned)r);
    lo(", out MAIN fs "); lo_i((int16_t)(out[8] | out[9] << 8)); lend(r == 0 ? LV_INFO : LV_WARN);
}
static void jb_moc_report(void){
    if(!J.moc_on || !MOC_ReportStreamAttributes) return;
    int mfs = jb_mocfs(J.rate);
    uint16_t at[10][2]; int n = 0;
    int vf10 = env_int("UB820_JB_VF10", 1) ? jb_vf10_value() : -1;   /* default on since 2026-12-03 (TV-verified: HDMI 96 kHz) */
    jb_moc_diag("before report");
    if(J.framed){
        at[n][0] = 0x27; at[n++][1] = (uint16_t)(J.chn == 1 ? 1 : 0);
        at[n][0] = 0x2d; at[n++][1] = (uint16_t)mfs;
        at[n][0] = 0x2c; at[n++][1] = (uint16_t)mfs;
        at[n][0] = 0x0b; at[n++][1] = 1;
        at[n][0] = 0x23; at[n++][1] = 2;
        at[n][0] = 0x04; at[n++][1] = 2;
        at[n][0] = 0x53; at[n++][1] = (uint16_t)env_int("UB820_JB_OUTOPT", 2);
    } else {
        static const uint16_t legacy[9][2] = { {0x27,0}, {0x2b,0}, {0x2c,0}, {0x0b,1}, {0x23,2}, {4,2}, {5,0}, {0x53,1}, {0x2d,0} };
        memcpy(at, legacy, sizeof legacy); at[2][1] = at[8][1] = (uint16_t)mfs; n = 9;
    }
    void* ctx = 0; RPC_start_(0, 0, &ctx);
    for(int t = 0; t < J.nrtypes; t++){
        int nn = n;
        if(vf10 >= 0 && J.rtypes[t] == 0x16){ at[n][0] = 0x10; at[n][1] = (uint16_t)vf10; nn = n + 1; }  /* releases the held flags */
        int r = MOC_ReportStreamAttributes(MOC_DEC0, J.rtypes[t], &at[0][0], nn, "jb", "ub820play", __LINE__);
        lo("jukebox: MOC ReportStreamAttributes(0, "); lo_x((unsigned)J.rtypes[t]); lo(", PCM fs code "); lo_i(mfs);
        if(nn > n){ lo(", VideoFormat "); lo_i(vf10); } lo(") = "); lo_x((unsigned)r); lend(r == 0 ? LV_INFO : LV_WARN);
        if(J.rtypes[t] == 0x16) J.rep16 = 1;
    }
    RPC_end_(ctx);
    jb_moc_preset(mfs);
    jb_moc_diag("after report");
}
/* after the session: put the DIVX table back to the Dolby attributes the AC-3 music path ran on (C:ddg, bitstream) */
static void jb_moc_unreport(void){
    if(!J.rep16 || !J.moc_on || !MOC_ReportStreamAttributes || !env_int("UB820_JB_RESTORE16", 1)) return;
    uint16_t at[4][2] = { {0x23,0}, {0x2c,2}, {0x2d,2}, {0x27,0} };
    void* ctx = 0; RPC_start_(0, 0, &ctx);
    int r = MOC_ReportStreamAttributes(MOC_DEC0, 0x16, &at[0][0], 4, "jb", "ub820play", __LINE__);
    RPC_end_(ctx); moclog("ReportStreamAttributes(0, 0x16, Dolby) restore", r); J.rep16 = 0;
}
/* --framed: the format changes at a track boundary. Everything before it has been played (drained + clock), so: stop,
 * InitFS (+ settle: libmpc sleeps 2 s after an fs change before it starts), report, start; the clock goes on. */
static void jb_switch(void){
    long long end_ms = jb_ms_at(J.written), t0 = now_ms();
    int ofs = J.fsenum;
    jb_hdr_drop(0); J.scan = 0; J.pend = 0; J.sw_finish = 0;
    jb_tdav_ps(2);
    jb_flush_transport();
    jb_stop_dec();
    jb_fmt_set(J.nr, J.nb, J.nc);
    if(J.fsenum != ofs){
        int r = AV.InitFS(J.h, J.fsenum);
        lo("jukebox: AVD_InitFS -> "); lo_i(J.fsenum); lo(" = "); lo_x((unsigned)r); lend((unsigned)r == AVD_OK ? LV_INFO : LV_ERR);
        if((unsigned)r != AVD_OK){ J.reason = "initfs"; J.rc = 21; return; }
        jb_status();
        sleep_ms(env_int("UB820_JB_FS_SETTLE_MS", 2000));
    }
    jb_moc_report();
    if(jb_start_dec() < 0){ J.reason = "switch-start"; J.rc = 21; return; }
    jb_tdav_ps(1);
    J.seg_base = J.written; J.seg_ms = end_ms; J.cal_ms = end_ms;
    J.play_ms_acc = end_ms; J.play_t0 = 0; J.t_first = 0; J.clock_wait = 1; J.finish_sent = 0;
    J.rp_ok = 0; J.rp_moved = 0; J.calibrated = 0; J.last_progress = J.t_gen = now_ms();
    lo("jukebox: format switch at "); lo_i(end_ms); lo(" ms to "); lo_i(J.rate); lo(" Hz "); lo_i(J.bits); lo(" bit "); lo_i(J.chn);
    lo(" ch in "); lo_i(now_ms() - t0); lo(" ms"); lend(LV_INFO);
    jb_status();
}
static void jb_ctl_command(char* c){
    while(*c == ' ' || *c == '\t') c++;
    char* e = c + strlen(c); while(e > c && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
    if(!*c) return;
    lo("control: "); lo(c); lend(LV_INFO);
    if(!strcmp(c, "stop") || !strcmp(c, "quit")){ J.reason = "stop-command"; g_sig = -1; }
    else if(!strcmp(c, "pause") || !strcmp(c, "resume") || !strcmp(c, "play")){
        int on = !strcmp(c, "pause");
        if(on == J.paused || !J.started) return;
        int r = AV.ControlJukebox(J.h, on, 100);
        lo("jukebox: AVD_ControlJukebox("); lo_i(on); lo(") = "); lo_x((unsigned)r); lend((unsigned)r == AVD_OK ? LV_INFO : LV_WARN);
        if((unsigned)r != AVD_OK) return;
        if(on){ if(J.play_t0){ J.play_ms_acc += now_ms() - J.play_t0; J.play_t0 = 0; } }
        else if(J.t_first){ J.play_t0 = now_ms(); J.clock_wait = 0; }
        J.paused = on;
    }
    else if(!strncmp(c, "reopen ", 7)){
        char* a = c + 7; while(*a == ' ') a++;
        char* e1 = a; while(*e1 && *e1 != ' ') e1++;
        char path[200]; size_t n = (size_t)(e1 - a);
        if(!n || n >= sizeof path){ LOG1(LV_WARN, "usage: reopen <path> <gen>"); return; }
        memcpy(path, a, n); path[n] = 0;
        int g = (int)strtol(e1, 0, 0);
        long long t0 = now_ms();
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        J.seek_gen = g;
        if(fd < 0){ lo("reopen refused: open "); lo(path); lend(LV_WARN); J.seek_res = "refused"; jb_status(); return; }
        if(J.in_fd > 0) close(J.in_fd);
        J.in_fd = fd; J.in_eof = 0; J.slen = 0; J.finish_sent = 0; J.scan = 0; J.pend = 0; J.sw_finish = 0;
        /* drop what is queued: transport flush + decoder restart (the ABB holds ~lead of the old audio) */
        jb_tdav_ps(2);
        jb_flush_transport();
        if(env_int("UB820_JB_REOPEN_RESTART", 1)){ jb_stop_dec(); if(jb_start_dec() < 0){ J.seek_res = "failed"; J.reason = "reopen-start"; J.rc = 21; g_sig = -1; jb_status(); return; } }
        else if(J.paused){ AV.ControlJukebox(J.h, 0, 100); }
        jb_tdav_ps(1);
        J.paused = 0; J.gen_base = J.written; J.play_ms_acc = 0; J.play_t0 = 0; J.t_first = 0; J.rp_ok = 0; J.rp_moved = 0; J.calibrated = 0;
        J.seg_base = J.gen_base; J.seg_ms = 0; J.cal_ms = 0; J.clock_wait = 1;   /* --framed: the new generation starts with a header */
        J.gen = g; J.seek_res = "ok"; J.last_progress = J.t_gen = now_ms();
        lo("reopen "); lo_i(g); lo(": "); lo(path); lo(" after "); lo_i(now_ms() - t0); lo(" ms"); lend(LV_INFO);
        jb_status();
    }
    else if(!strcmp(c, "status")) jb_status();
    else { lo("unknown control command '"); lo(c); lo("'"); lend(LV_WARN); }
}
static void jb_ctl_poll(void){
    if(g_ctl_fd < 0) return;
    char buf[256];
    for(;;){
        ssize_t r = read(g_ctl_fd, buf, sizeof buf);
        if(r <= 0) return;
        for(ssize_t i = 0; i < r; i++){
            if(buf[i] == '\n'){ g_ctl_line[g_ctl_len] = 0; if(!g_ctl_overflow) jb_ctl_command(g_ctl_line); g_ctl_len = 0; g_ctl_overflow = 0; }
            else if(g_ctl_len < (int)sizeof g_ctl_line - 1) g_ctl_line[g_ctl_len++] = buf[i];
            else g_ctl_overflow = 1;
        }
    }
}
static int jb_main(int argc, char** argv){
    const char* input = 0;
    O.ctl = "/tmp/ub820play.ctl"; O.status = "/tmp/ub820play.status";
    memset(&J, 0, sizeof J); J.rate = 48000; J.buf = J.ch_fd = J.stout = J.tdav = J.q = J.qfd = J.in_fd = -1;
    for(int i = 1; i < argc; i++){
        if(!strcmp(argv[i], "--ctl") && i + 1 < argc) O.ctl = argv[++i];
        else if(!strcmp(argv[i], "--status") && i + 1 < argc) O.status = argv[++i];
        else if(!strcmp(argv[i], "--rate") && i + 1 < argc) J.rate = atoi(argv[++i]);
        else if(!strcmp(argv[i], "--bits") && i + 1 < argc) J.bits = atoi(argv[++i]);
        else if(!strcmp(argv[i], "--channels") && i + 1 < argc) J.chn = atoi(argv[++i]);
        else if(!strcmp(argv[i], "--framed")) J.framed = 1;
        else if(!strcmp(argv[i], "-v")) g_loglevel = LV_DBG;
        else if(argv[i][0] == '-' && argv[i][1]){ lo("jukebox: unknown option "); lo(argv[i]); lend(LV_ERR); return RC_USAGE; }
        else input = argv[i];
    }
    if(!input){ LOG1(LV_ERR, "usage: ub820play --jukebox [--ctl P] [--status P] [--rate HZ] [--bits 16|24|32] [--channels 1|2] [--framed] <pcm (s16le/s24le/s32le) | ->"); return RC_USAGE; }
    /* default s16le stereo 48 kHz (the 2026-11-30 mode); rates 44.1/48/88.2/96/176.4/192 kHz (libavd's jukebox LPCM fs table) */
    if(!J.bits) J.bits = 16;
    if(!J.chn) J.chn = 2;
    if(!jb_fmt_ok(J.rate, J.bits, J.chn)){ lo("jukebox: unsupported format "); lo_i(J.rate); lo(" Hz "); lo_i(J.bits); lo(" bit "); lo_i(J.chn); lo(" ch, using 48000/16/2"); lend(LV_WARN);
        J.rate = 48000; J.bits = 16; J.chn = 2; }
    jb_fmt_set(J.rate, J.bits, J.chn);
    J.seg_base = 0; J.seg_ms = 0; J.cal_ms = 0; J.clock_wait = 1;
    {   const char* t = getenv("UB820_JB_RTYPES"); if(!t || !*t) t = "0x1d,0x16";
        while(*t && J.nrtypes < 4){ char* e; long v = strtol(t, &e, 0); if(e == t) break; if(v > 0 && v < 0x27) J.rtypes[J.nrtypes++] = (int)v; t = e; while(*t == ',' || *t == ' ') t++; } }
    J.lead_ms = env_int("UB820_JB_LEAD_MS", 1500); if(J.lead_ms < 300) J.lead_ms = 300;
    J.rp_idx = env_int("UB820_JB_RPIDX", 2);
    /* input first, before the signal setup: a FIFO open blocks until its writer is there (a plain TERM may end us
     * meanwhile, nothing is held yet); then non-blocking reads */
    J.in_fd = !strcmp(input, "-") ? 0 : open(input, O_RDONLY | O_CLOEXEC);
    if(J.in_fd < 0){ lo("open "); lo(input); lo(": "); lo(strerror(errno)); lend(LV_ERR); return 24; }
    fcntl(J.in_fd, F_SETFL, fcntl(J.in_fd, F_GETFL) | O_NONBLOCK);
    signals_setup();
    J.stage = malloc(256 * 1024 + JB_UNIT); if(!J.stage) return 24;
    if(J.framed){   /* the first header gives the starting format (InitFS before the start); up to 30 s for the first decoder */
        long long t0 = now_ms(); int got = 0;
        while(!g_sig && !J.in_eof && J.slen < JB_HDR_LEN && now_ms() - t0 < env_int("UB820_JB_HDR_WAIT_MS", 30000)){
            ssize_t n = read(J.in_fd, J.stage + J.slen, (size_t)(JB_HDR_LEN - J.slen));
            if(n > 0) J.slen += (int)n; else if(n == 0) J.in_eof = 1; else if(errno == EAGAIN || errno == EINTR) sleep_ms(20); else J.in_eof = 1;
        }
        if(g_sig) return RC_SIGNAL + (g_sig > 0 ? g_sig : 0);
        if(J.slen >= JB_HDR_LEN && !memcmp(J.stage, JB_MAGIC, sizeof JB_MAGIC)){
            int r0, b0, c0;
            if(jb_hdr_parse(J.stage, &r0, &b0, &c0) == 0){ jb_fmt_set(r0, b0, c0); got = 1; }
            jb_hdr_drop(0);
        }
        lo("jukebox: framed input, start format "); lo_i(J.rate); lo(" Hz "); lo_i(J.bits); lo(" bit "); lo_i(J.chn); lo(" ch");
        lo(got ? " (header)" : " (no header: command line)"); lend(got ? LV_INFO : LV_WARN);
        if(J.in_eof && J.slen == 0){ LOG1(LV_ERR, "jukebox: no input"); return 24; }
    }
    if(jb_load() < 0) return RC_LIB;
    J.t_start = J.t_gen = now_ms();
    int r = AV.Init();
    if((unsigned)r != AVD_OK){ lo("jukebox: AVD_Init "); lo_x((unsigned)r); lend(LV_WARN); }
    J.ch = 0;
    r = AV.Open(&J.h, J.ch, 0x20);
    lo("jukebox: AVD_Open(ch0, JUKEBOX) = "); lo_x((unsigned)r); lo(" handle "); lo_x((unsigned)J.h); lend((unsigned)r == AVD_OK ? LV_INFO : LV_ERR);
    if((unsigned)r != AVD_OK){ jb_status(); return 20; }
    J.opened = 1;
    int rc = 0, step = env_int("UB820_JB_STEP", 9);
    if(step <= 1){ LOG1(LV_INFO, "jukebox: step 1 (open/close) done"); goto out; }
    if(env_int("UB820_JB_EVENTS", 0)){
        int id = -1; r = AV.ResourceAlloc_p(J.ch, &id);
        if((unsigned)r == AVD_OK){ J.evid = id; if(AV.PthCreate(&g_jb_thr, 0, jb_ev_thread, 0) == 0) J.ev_on = 1; else AV.ResourceFree(J.ch); }
        else { lo("jukebox: AVD_Resource_Alloc "); lo_x((unsigned)r); lend(LV_WARN); }
    }
    { int fs = -1; AV.GetInitFS(J.h, &fs);
      if(fs != J.fsenum){ r = AV.InitFS(J.h, J.fsenum); lo("jukebox: AVD_InitFS "); lo_i(fs); lo(" -> "); lo_i(J.fsenum); lo(" = "); lo_x((unsigned)r); lend(LV_INFO);
                          if(J.framed) sleep_ms(env_int("UB820_JB_FS_SETTLE_MS", 2000)); } }   /* libmpc: 2 s after an fs change */
    { uint32_t sz = 0; if((unsigned)AV.GetABBSize(J.h, &sz) == AVD_OK) J.abb_size = sz; }
    if(jb_rtsc_open() < 0 || jb_tdav_open() < 0){ J.reason = "transport-setup"; rc = 22; goto out; }
    if(jb_start_dec() < 0){ J.reason = "jukebox-start"; rc = 21; goto out; }
    { uint32_t sz = 0; if((unsigned)AV.GetABBSize(J.h, &sz) == AVD_OK) J.abb_size = sz; lo("jukebox: ABB size "); lo_i(J.abb_size); lend(LV_INFO); }
    jb_tdav_ps(2); jb_tdav_ps(1);
    if(step <= 2){ sleep_ms(1000); LOG1(LV_INFO, "jukebox: step 2 (start/stop, no feed) done"); goto out; }
    /* MOC: UB820_JB_ROUTE = divx (default: the routing of the film / black-video path, play mode 7 + DIVX
     * widget + BindDecoder(0, DIVX), restored at the end like a film), audio (fmpsrv's MP3 player: only
     * BindDecoder(0, 0x17)) or none. divx and audio also report the PCM stream attributes (type 0x1d) as fmpsrv. */
    {   const char* rt = getenv("UB820_JB_ROUTE"); if(!rt || !*rt) rt = "divx";
        int route = !strcmp(rt, "none") ? 0 : !strcmp(rt, "audio") ? 1 : 2;
        if(route && moc_load() == 0){
            if(route == 2){ J.moc_routed = 1; if(moc_route(AVDEV_SW_DIVX, MOC_PLAYMODE_DIVX) < 0) LOG1(LV_WARN, "jukebox: MOC DIVX route failed (going on)"); }
            void* ctx = 0; RPC_start_(0, 0, &ctx);
            if(route == 1){ r = MOC_BindDecoder(MOC_DEC0, env_int("UB820_JB_AVDEV", 0x17), "jb", "ub820play", __LINE__); moclog("BindDecoder(0, 0x17)", r); }
            RPC_end_(ctx);
            J.moc_on = 1; jb_moc_report();
            lo("jukebox: MOC route "); lo(rt); lend(LV_INFO);
        }
    }
    ctl_open();
    J.last_progress = now_ms();
    J.seek_gen = 1;
    jb_status();
    {   long long last_rp = 0; int ev_seen = 0; unsigned long long last_cons = 0; long long stall_ms = env_int("UB820_JB_STALL_MS", 6000);
        int drained_check = 0;
        for(;;){
            long long now = now_ms();
            if(g_sig) break;
            if(J.rc){ rc = J.rc; break; }
            /* input */
            if(!J.in_eof && J.in_fd >= 0 && J.slen < 256 * 1024){
                ssize_t n = read(J.in_fd, J.stage + J.slen, (size_t)(256 * 1024 - J.slen));
                if(n > 0) J.slen += (int)n;
                else if(n == 0){ J.in_eof = 1; lo("jukebox: input end at "); lo_i((long long)(J.written - J.gen_base) + J.slen); lo(" bytes"); lend(LV_INFO); }
                else if(errno != EAGAIN && errno != EINTR){ J.in_eof = 1; }
            }
            jb_hdr_scan();
            jb_pump();
            /* clock: starts with the first completed transfer of the generation / format segment (the decoder has audio) */
            if(J.clock_wait && J.t_first && !J.play_t0 && !J.paused){ J.play_t0 = J.t_first + env_int("UB820_JB_LATENCY_MS", 150); J.clock_wait = 0; }
            /* --framed format change: once everything before it is delivered, SendFinish; once it has played, switch */
            if(J.pend && J.pend_at == 0 && J.inflight == 0 && J.written == J.consumed && !J.paused){
                long long end_ms = jb_ms_at(J.written);
                if(J.written == J.seg_base) jb_switch();                          /* nothing of the old format queued */
                else {
                    if(!J.sw_finish){ r = AV.SendFinish(J.h, 0); J.sw_finish = 1; J.sw_t = now;
                        lo("jukebox: format segment delivered ("); lo_i(end_ms); lo(" ms), AVD_SendFinish = "); lo_x((unsigned)r); lend(LV_INFO); }
                    if(jb_clock_ms() >= end_ms + env_int("UB820_JB_SWITCH_MARGIN_MS", 250) || now - J.sw_t > end_ms - jb_clock_ms() + 5000) jb_switch();
                }
                if(J.rc){ rc = J.rc; break; }
            }
            if(J.play_t0 > now) {}  /* in the latency window */
            /* end of stream: everything delivered -> SendFinish once, then wait for the played clock to pass it */
            if(J.in_eof && J.slen == 0 && !J.pend && J.inflight == 0 && J.written == J.consumed && !J.finish_sent && J.written > J.gen_base){
                r = AV.SendFinish(J.h, 0); J.finish_sent = 1; lo("jukebox: all input delivered ("); lo_i((long long)(J.written - J.gen_base)); lo(" bytes), AVD_SendFinish = "); lo_x((unsigned)r); lend(LV_INFO);
            }
            if(J.finish_sent && !J.paused){
                long long pms = jb_clock_ms();
                long long tot = jb_ms_at(J.written);
                if(pms >= tot + 300){ LOG1(LV_INFO, "jukebox: end of stream"); J.reason = "end"; break; }
            }
            if(J.in_eof && J.written == J.gen_base && J.slen == 0){ LOG1(LV_INFO, "jukebox: empty input"); J.reason = "empty"; break; }
            /* no-drain detection: data queued but nothing completes / the ABB read pointer stands still */
            if(J.written > J.consumed && !J.paused && now - J.last_progress > stall_ms){
                lo("jukebox: no transfer completed for "); lo_i(now - J.last_progress); lo(" ms (inflight "); lo_i(J.inflight); lo(")"); lend(LV_ERR);
                J.reason = "no-drain"; rc = 23; break;
            }
            if(now - last_rp >= 100){ last_rp = now; jb_poll_rp(); }
            if(!drained_check && J.t_first && now - J.t_first > 4000){
                drained_check = 1;
                lo("jukebox: 4 s after the first transfer: delivered "); lo_i((long long)(J.consumed - J.gen_base)); lo(" bytes, ABB read pointer +");
                lo_i((long long)(J.rp_last - J.rp_base)); lo(" (real time ~"); lo_i(4LL * J.bps); lo(")"); lend(LV_INFO);
                if(J.rp_ok && !J.rp_moved && !J.paused && env_int("UB820_JB_NODRAIN_FAIL", 1)){
                    LOG1(LV_ERR, "jukebox: the decoder does not read the audio buffer (no drain)"); J.reason = "no-drain"; rc = 23; break; }
            }
            if(J.ev_cnt != ev_seen){ ev_seen = J.ev_cnt; lo("jukebox: AVD event #"); lo_i(ev_seen); lo(" "); lo_x(J.ev_w[0]); lo(" "); lo_x(J.ev_w[1]); lo(" "); lo_x(J.ev_w[2]); lend(LV_INFO); }
            if(now - J.last_log >= (g_loglevel <= LV_DBG ? 1000 : 5000)){
                J.last_log = now; uint32_t rw[4] = { 0, 0, 0, 0 }; if(J.started) AV.GetRWPointer(J.h, rw);
                long long pms = J.play_ms_acc + ((J.play_t0 && !J.paused && J.play_t0 <= now) ? now - J.play_t0 : 0);
                lo("jukebox: gen "); lo_i(J.gen); lo(J.paused ? " paused" : ""); lo(" clock "); lo_t(pms * 45); lo(" s, written "); lo_i((long long)(J.written - J.gen_base));
                lo(", delivered "); lo_i((long long)(J.consumed - J.gen_base)); lo(" (+"); lo_i((long long)(J.consumed - last_cons)); lo("), inflight "); lo_i(J.inflight);
                lo(", transfers "); lo_i(J.xfers); lo(", ABB fill "); lo_i((long long)(uint32_t)(rw[3] - rw[2])); lo(" (rw "); lo_x(rw[2]); lo(" "); lo_x(rw[3]); lo(")"); lend(LV_INFO);
                last_cons = J.consumed;
            }
            if(now - J.last_status >= 500){ J.last_status = now; jb_status(); }
            /* wait: input, completions, ctl */
            fd_set rf; FD_ZERO(&rf); int mx = -1;
            if(J.qfd >= 0){ FD_SET(J.qfd, &rf); mx = J.qfd; }
            if(g_ctl_fd >= 0){ FD_SET(g_ctl_fd, &rf); if(g_ctl_fd > mx) mx = g_ctl_fd; }
            int want_in = !J.in_eof && J.in_fd >= 0 && J.slen < 256 * 1024;
            if(want_in){ FD_SET(J.in_fd, &rf); if(J.in_fd > mx) mx = J.in_fd; }
            struct timespec tv = { 0, 50 * 1000000 };
            int n = pselect(mx + 1, &rf, 0, 0, &tv, &g_waitmask);
            if(n > 0){
                if(J.qfd >= 0 && FD_ISSET(J.qfd, &rf)) jb_completion();
                if(g_ctl_fd >= 0 && FD_ISSET(g_ctl_fd, &rf)) jb_ctl_poll();
            }
        }
    }
    if(g_sig > 0){ lo("jukebox: signal "); lo_i(g_sig); lend(LV_INFO); if(!J.reason) J.reason = "signal"; rc = RC_SIGNAL + g_sig; }
out:
    jb_teardown();
    if(J.moc_routed) moc_restore();
    jb_moc_unreport();
    ctl_close();
    if(J.in_fd > 0) close(J.in_fd);
    J.rc = rc; J.done_ok = 1; jb_status();
    lo("jukebox: exit "); lo_i(rc); lo(" ("); lo(J.reason ? J.reason : "-"); lo(")"); lend(LV_INFO);
    return rc;
}
/* ---- JUKEBOX mode END ---- */
int main(int argc, char** argv){
    if(argc > 1 && !strcmp(argv[1], "--jukebox")) return jb_main(argc - 1, argv + 1);   /* audio-only (findings/jukebox.md) */
    if(parse_args(argc, argv) < 0) return RC_USAGE;
    signals_setup();
    memset(&P, 0, sizeof P); P.v = P.s = P.au = -1;
    if(O.watchdog == 0) LOG1(LV_INFO, "watchdog disabled");

    /* ---- input + prebuffer (before touching the device, so bad input never routes the monitor) ---- */
    if(!strcmp(O.input, "-")){ IN.fd = 0; IN.is_stdin = 1; }
    else { IN.fd = open(O.input, O_RDONLY | O_CLOEXEC);
           if(IN.fd < 0){ lo("open "); lo(O.input); lo(": "); lo(strerror(errno)); lend(LV_ERR); return RC_INPUT; } }
    if(getenv("UB820_RBUF")){ long mb = atol(getenv("UB820_RBUF")); if(mb >= 1 && mb <= 128) RBUF_CAP = mb * 1024 * 1024; else if(mb == 0) RBUF_CAP = 256 * 1024; }
    IN.r = malloc((size_t)RBUF_CAP); BLK.cap = O.block; BLK.b = malloc((size_t)BLOCK_MAX);
    if(!IN.r || !BLK.b){ LOG1(LV_ERR, "out of memory"); return RC_INPUT; }
    P.state = ST_PREBUF;
    TS.track = 0;
    while(!g_sig && BLK.len + TS_PKT <= PREBUF_MAX && !input_done()){
        wait_events(1, 200);
        if(packetize(PREBUF_MAX) < 0) return RC_INPUT;
    }
    if(g_sig){ lo("signal "); lo_i(g_sig); lo(" before playback: nothing to clean up"); lend(LV_INFO); return RC_SIGNAL + g_sig; }
    if(BLK.len == 0){ LOG1(LV_ERR, "no MPEG-TS packets in the input"); return RC_INPUT; }
    {   /* read ahead before PLAY (still before touching the device): right after PLAY the decoder drains the ring
         * faster than a just-started ffmpeg delivers, and the lead fell to ~0 (start-up stutter, 2026-11-28).
         * Default 8 MiB or 4 s, whichever first; UB820_PREREAD=MiB (0 = off). */
        long pre = 8L * 1024 * 1024; const char* e = getenv("UB820_PREREAD"); if(e) pre = atol(e) * 1024L * 1024;
        if(pre > RBUF_CAP - 1024 * 1024) pre = RBUF_CAP - 1024 * 1024;
        long long t0 = now_ms();
        while(!g_sig && pre > 0 && !IN.eof && IN.rlen < pre && now_ms() - t0 < 4000) wait_events(1, 100);
        lo("read-ahead before PLAY: "); lo_i(IN.rlen); lo(" bytes in "); lo_i(now_ms() - t0); lo(" ms"); lend(LV_INFO);
    }

    /* ---- PIDs and codec: CLI, else PMT, else defaults ---- */
    if(TS.pmt_seen){
        lo("PMT: video PID "); lo_x((unsigned)TS.pmt_vpid); lo(" type "); lo_x((unsigned)TS.pmt_vtype);
        lo(", PCR PID "); lo_x((unsigned)TS.pmt_pcrpid);
        for(int k = 0; k < TS.n_audio; k++){ lo(", audio PID "); lo_x((unsigned)TS.audio[k].pid); lo(" ");
            lo(stream_type_name(TS.audio[k].stype, TS.audio[k].desc)); if(TS.audio[k].acodec < 0) lo(" (not playable)"); }
        lend(LV_INFO);
    } else LOG1(LV_INFO, "no PAT/PMT in the first 2 MB");
    if(O.vpid < 0)   O.vpid   = (TS.pmt_seen && TS.pmt_vpid) ? TS.pmt_vpid : PID_DEFAULT;
    if(O.pcrpid < 0) O.pcrpid = (TS.pmt_seen && TS.pmt_pcrpid && TS.pmt_pcrpid != 0x1fff) ? TS.pmt_pcrpid : PID_DEFAULT;
    if(O.codec < 0){
        if(TS.pmt_seen && stream_type_codec(TS.pmt_vtype) >= 0) O.codec = stream_type_codec(TS.pmt_vtype);
        else { LOG1(LV_ERR, "cannot tell the video codec from the stream: pass --codec"); return RC_USAGE; }
    } else if(TS.pmt_seen && stream_type_codec(TS.pmt_vtype) >= 0 && stream_type_codec(TS.pmt_vtype) != O.codec){
        lo("--codec "); lo(codec_name(O.codec)); lo(" overrides the PMT ("); lo(codec_name(stream_type_codec(TS.pmt_vtype)));
        lo(")"); lend(LV_WARN);
    }
    /* audio: --apid none -> video-only; --apid PID -> that PID; default -> first playable PMT audio track */
    if(O.apid == -1){
        for(int k = 0; k < TS.n_audio && O.apid == -1; k++) if(TS.audio[k].acodec >= 0) O.apid = TS.audio[k].pid;
        if(O.apid == -1 && TS.n_audio){
            lo("no audio track vcavsrv can play (DTS/TrueHD/LPCM need a transcode, e.g. -c:a eac3 -b:a 640k): video only");
            lend(LV_WARN); }
    }
    if(O.apid > 0){
        if(O.acodec < 0) O.acodec = pmt_acodec(O.apid);
        if(O.acodec < 0){ lo("audio PID "); lo_x((unsigned)O.apid); lo(": codec unknown or unplayable; pass --acodec or --apid none");
                          lend(LV_ERR); return RC_USAGE; }
        P.av = 1; P.apid = O.apid; P.acodec = O.acodec;
    }
    TS.vpid = O.vpid; TS.pcrpid = O.pcrpid; TS.track = 1;
    for(long o = 0; o < BLK.len; o += TS_PKT) ts_packet(BLK.b + o);  /* rescan the prebuffer with the final PIDs */
    if(!TS.pcr_first_valid){
        lo("no PCR on PID "); lo_x((unsigned)O.pcrpid); lo(" in the prebuffer");
        if(TS.other_pcr_pid){ lo(" (PCR seen on PID "); lo_x((unsigned)TS.other_pcr_pid); lo(": pass --pcrpid?)"); }
        lo("; pacing falls back to decoder back-pressure until a PCR shows up"); lend(LV_WARN);
    }
    lo("input "); lo(IN.is_stdin ? "stdin" : O.input); lo(": codec "); lo(codec_name(O.codec)); lo(", video PID ");
    lo_x((unsigned)O.vpid); lo(", PCR PID "); lo_x((unsigned)O.pcrpid); lo(", route "); lo(O.route4k ? "4KOTT" : "DIVX");
    lo(", audio "); if(P.av){ lo_x((unsigned)P.apid); lo(" "); lo(acodec_name(P.acodec)); } else lo("none (video-only)");
    lo(", lead "); lo_t((long long)(O.lead * 45000)); lo(" s, block "); lo_i(O.block); lo(", max in flight ");
    lo_i(O.max_inflight); lo(", prebuffer "); lo_i(BLK.len);
    lend(LV_INFO);

    /* ---- watchdog, libraries, MOC route, vcavsrv session ---- */
    if(O.watchdog > 0) watchdog_start();
    ctl_open();
    if(WD) WD->ctl_created = g_ctl_created;
    status_write();
    if(vcav_load() < 0 || moc_load() < 0){ P.rc = RC_LIB; goto teardown; }

    hb(STG_CONNECT);
    if(WD) WD->armed = 1;
    if(env_int("VMOC", 1)){
        if(WD){ WD->pm = O.route4k ? MOC_PLAYMODE_VIERACAST : MOC_PLAYMODE_DIVX; WD->routed = 1; }
        P.routed = 1;
        P.ef_last = moc_hdmi_format(); P.ef_change_ms = 0;     /* sync hold: the mode before we touch anything */
        {   const char* e = getenv("UB820_SYNCHOLD"); if((!e || atol(e) > 0) && P.ef_last >= 0) efmon_start(P.ef_last); }
        int rr = moc_route(O.route4k ? AVDEV_SW_VIDEODL : AVDEV_SW_DIVX, O.route4k ? MOC_PLAYMODE_VIERACAST : MOC_PLAYMODE_DIVX);
        if(WD) WD->pm = moc_pm_set;
        if(rr < 0){ LOG1(LV_ERR, "MOC routing failed (nothing opened on vcavsrv)"); P.rc = RC_MOC; goto teardown; }
    } else LOG1(LV_WARN, "VMOC=0: MOC routing skipped (no picture will be visible)");

    hb(STG_CONNECT);
    {   int ctl = VcAvConnect(1);
        if(ctl < 0 && VcAvCreate){
            LOG1(LV_INFO, "spawning vcavsrv");
            sigset_t cur; sigprocmask(SIG_SETMASK, &g_origmask, &cur);   /* the server must not inherit our blocked mask */
            /* 2026-11-30: nor our stdin. vcavsrv inherited the input pipe and can outlive us, so the read-ahead buffer
             * (ub820buf) writing into that pipe never saw the reader go: ub820run waited on it and the home screen
             * stayed black after a HOME stop. The server gets /dev/null as stdin; ours is put back after the spawn. */
            int sv0 = -1, nul0 = IN.is_stdin ? open("/dev/null", O_RDONLY | O_CLOEXEC) : -1;
            if(nul0 >= 0){ sv0 = fcntl(0, F_DUPFD_CLOEXEC, 3); if(sv0 >= 0) dup2(nul0, 0); close(nul0); }
            VcAvCreate();
            if(sv0 >= 0){ dup2(sv0, 0); close(sv0); }
            sigprocmask(SIG_SETMASK, &cur, 0);
            hb(STG_CONNECT); ctl = VcAvConnect(10); }
        hb(STG_CONNECT);
        if(ctl < 0){ LOG1(LV_ERR, "vcavsrv not reachable"); P.rc = RC_CONNECT; goto teardown; }
        P.connected = 1; }

    hb(STG_OPEN);
    /* order matters: video, stream, THEN audio (vcav_av_open pairs the audio OPEN with the video handle) */
    if((P.v = open_video()) < 0 || (P.s = open_stream()) < 0 || (P.au = open_audio()) < 0){ P.rc = RC_OPEN; goto teardown; }
    hb(STG_OPEN);
    long long vf_t0 = 0; int vf_ok = 0; (void)vf_t0;   /* vf-preset: set after set_properties, below */
    /* warm-up start (2026-11-29 night, findings/seek-polish.md §7): the first session start runs SILENT (audio on an
     * unused PID): HDMI switches to the film's mode at its first picture while "Loading..." is up, then an in-session
     * restart at the start position with the real track. The film is seen and heard from its start on a TV that has
     * locked, and the decoder starts warm (no frames skipped). UB820_WARMUP=0 or UB820_SYNCHOLD=0 = off. */
    {   const char* w = getenv("UB820_WARMUP"); const char* h = getenv("UB820_SYNCHOLD");
        int wauto = w && !strcmp(w, "auto");                 /* vf-preset: auto = warm up only if the preset did not switch */
        if(P.av && (!w || wauto || atoi(w)) && (!h || atol(h) > 0) && EFM && access("/tmp/ub820run.seekcmd", R_OK) == 0){
            P.warm = 1; P.warm_apid = P.apid; P.warm_acodec = P.acodec; P.apid = 0x1107; P.acodec = AC_AC3;
            P.sync_on = 1; LOG1(LV_INFO, "warm-up start: silent first start, then a restart at the start position"); } }
    if(set_properties() < 0){ P.rc = RC_PROP; goto teardown; }
    /* health probe before any data: unmute needs an AVD channel this vcavsrv really opened. If it fails, an earlier
     * vcavsrv crash left SHMAVD/avccdd state behind and PLAY would SEGV vcavsrv: only a reboot clears it. */
    if(vctl(P.v, VCTL_UNMUTE) < 0){
        LOG1(LV_ERR, "unmute health probe failed: vcavsrv has no open AVD channel (stale state after an earlier "
                     "vcavsrv crash?). REBOOT the player before the next run. Not feeding, not sending PLAY.");
        P.rc = RC_NOAVD; goto teardown; }

    /* ---- vf-preset BEGIN (2026-11-30, findings/seek-polish.md §8): set the HDMI output mode BEFORE the decoder starts,
     * the way apl_bdv does for a disc (console: "VF_Pre:15 OutFormat:7 OutRate:3" seconds before AVD_Start). After
     * vcavsrv's open-time placeholder report (in set_properties), report the film's real MOC_VideoFormat (0x10) and
     * VideoFormat_Pre (0x98) for (dec 0, type 0x19), then wait for 0xef to settle. vcavsrv.v24 reports the same code at
     * the first picture, so the output should not change again. */
    if(O.vfpre > 0 && MOC_ReportStreamAttributes && RPC_start_){
        int ef0 = moc_hdmi_format(); vf_t0 = now_ms();
        uint16_t a[4] = { 0x98, (uint16_t)O.vfpre, 0x10, (uint16_t)O.vfpre };
        const char* ty = getenv("UB820_VFTYPE"); int type = ty ? (int)strtol(ty, 0, 0) : 0x19;
        void* ctx = 0; RPC_start_(0, 0, &ctx);
        int r = MOC_ReportStreamAttributes(0, type, a, 2, "vf_preset", "ub820play", __LINE__);
        RPC_end_(ctx);
        lo("vf preset: reported VideoFormat "); lo_x((unsigned)O.vfpre); lo(" (type "); lo_x((unsigned)type); lo(") rc ");
        lo_i(r); lo(", HDMI 0xef was "); lo_x((unsigned)ef0); lend(LV_INFO);
        /* wait for the switch (the RPC blocks while mocserver switches) and a stable value, max UB820_VFWAIT ms.
         * 2026-12-01: switches take 4.5-5.1 s; once (2nd film right after another) none came within 8 s, PLAY went
         * ahead on the old mode and the TV showed "no signal" for the whole clip. So: if nothing changed by
         * UB820_VFRETRY ms (7000), report the format once more, and wait up to 14 s in all. Already 4K24P: no wait. */
        long wmax = 14000; { const char* e = getenv("UB820_VFWAIT"); if(e) wmax = atol(e); }
        long wre = 7000; { const char* e = getenv("UB820_VFRETRY"); if(e) wre = atol(e); }
        int last = ef0, retried = 0; long long tchg = 0;
        if(ef0 == 0x44) wmax = 0;
        while(!r && now_ms() - vf_t0 < wmax){ hb(STG_OPEN);
            int ef = moc_hdmi_format(); if(ef >= 0 && ef != last){ last = ef; tchg = now_ms(); }
            if(tchg && now_ms() - tchg > 300) break;
            if(!tchg && !retried && wre > 0 && now_ms() - vf_t0 >= wre){ retried = 1;
                void* c2 = 0; RPC_start_(0, 0, &c2);
                int r2 = MOC_ReportStreamAttributes(0, type, a, 2, "vf_preset", "ub820play", __LINE__);
                RPC_end_(c2);
                lo("vf preset: no HDMI switch after "); lo_i(now_ms() - vf_t0); lo(" ms: VideoFormat reported again (rc ");
                lo_i(r2); lo(")"); lend(LV_WARN); }
            usleep(100000); }
        if(!r && last == ef0 && ef0 != 0x44){ lo("vf preset: HDMI never switched (0xef "); lo_x((unsigned)ef0);
            lo("): the TV may resync during play"); lend(LV_WARN); }
        /* 24p films go out as 4K24P (0x44) also when 1080p (AUTO resolution upscales): that is the target */
        vf_ok = !r && last == 0x44;
        lo("vf preset: HDMI 0xef "); lo_x((unsigned)ef0); lo(" -> "); lo_x((unsigned)last);
        lo(last != ef0 ? " after " : " (no change) after "); lo_i(now_ms() - vf_t0); lo(" ms"); lend(LV_INFO);
        if(last != ef0){ P.ef_last = last; P.ef_change_ms = tchg;
            /* let the TV lock to the new mode before the film starts (loading screen still up): UB820_VFSETTLE ms after
             * the switch (2500; the user saw ~2 s of black at a 24p switch) */
            long st = 2500; { const char* e = getenv("UB820_VFSETTLE"); if(e) st = atol(e); }
            while(now_ms() - tchg < st){ hb(STG_OPEN); usleep(100000); }
            lo("vf preset: PLAY "); lo_i(now_ms() - tchg); lo(" ms after the switch"); lend(LV_INFO); }
    }
    /* ---- vf-preset END ---- */
    /* warm-up "auto": the preset switched HDMI before PLAY, so the plain start is already on a locked mode: no warm-up */
    if(P.warm && vf_ok){ const char* w = getenv("UB820_WARMUP");
        if(w && !strcmp(w, "auto")){ P.warm = 0; P.sync_on = 0; P.apid = P.warm_apid; P.acodec = P.warm_acodec;
            set_audio_prop(P.apid, P.acodec); LOG1(LV_INFO, "vf preset: HDMI already switched: no warm-up restart"); } }
    /* ---- prebuffer write, then PLAY (tiny inputs: the whole input, i.e. PLAY after EOF) ---- */
    hb(STG_FEED);
    if(write_block() < 0){ P.rc = RC_WRITE; goto teardown; }
    if((P.rc = start_playback()) != 0) goto teardown;
    /* warm-up start: also blank the video layer (VIDEO mute) so the warm-up picture cannot show even when the OSD
     * plane is lost for a moment (gserver flips plane 7 while the admin view repaints). The restart unmutes.
     * UB820_WARMMUTE=0 = off. */
    if(P.warm){ const char* m = getenv("UB820_WARMMUTE");
        if(!m || atoi(m)){ int r = vctl(P.v, VCTL_MUTE); lo("warm-up start: video muted ("); lo_i(r); lo(")"); lend(LV_INFO); } }
    P.state = ST_PLAYING;
    BLK.cap = O.block;

    /* ---- main loop ---- */
    {   long long last_poll = 0, last_status = 0, last_log = 0, drain_t0 = 0;
        int warned_underrun = 0, limit_hit = 0;
        const long long halt_ms = 4000, start_ms = 10000 + (long long)(O.lead * 1000), eos_freeze_ms = 1500;
        for(;;){
            long long now = now_ms();
            hb(STG_FEED);
            if(g_sig){ lo("signal "); lo_i(g_sig); lo(": stopping"); lend(LV_INFO); P.rc = RC_SIGNAL + g_sig; P.reason = "signal"; break; }
            if(P.want_stop){ LOG1(LV_INFO, "stop requested"); break; }
            if(g_reopen && (P.state == ST_PLAYING || P.state == ST_DRAINING)){   /* seek-polish: in-session seek */
                g_reopen = 0; int rr = reopen_now();
                if(rr < 0){ P.seek_res = "failed"; P.rc = RC_REOPEN; P.reason = "reopen-failed"; break; }
                continue; }
            if(now - last_poll >= 50){ poll_clock(now); last_poll = now; }
            /* sync hold: watch 0xef (every 150 ms) from the start until the hold is over; resume UB820_SYNCHOLD ms
             * after the last change (max 15 s) */
            if(EFM && !EFM->stop && P.presenting && !P.sync_on) efmon_stop();     /* no hold (or it is over) */
            if(P.warm && P.presenting && !P.warm_fired && now >= P.warm_due) warmup_fire(now);
            /* the restart never took (helper missing / refused): give up the warm-up, switch to the real track live */
            if(P.warm && P.warm_fired && P.sync_on && now - P.warm_fired_t > 15000){
                LOG1(LV_WARN, "warm-up restart did not happen in 15 s: real audio track switched in live");
                P.sync_on = 0; P.warm = 0; efmon_stop(); P.want_status = 1; audio_switch(P.warm_apid, P.warm_acodec); }
            if(EFM && !EFM->stop && now - P.ef_poll_ms >= 50){
                P.ef_poll_ms = now; int ef = EFM->ef;
                if(ef != P.ef_last && EFM->change_ms){ lo("HDMI 0xef "); lo_x((unsigned)P.ef_last); lo(" -> "); lo_x((unsigned)ef);
                    lo(" ("); lo_i(now - EFM->change_ms); lo(" ms ago)"); lend(LV_INFO);
                    P.ef_last = ef; P.ef_change_ms = EFM->change_ms; }

            }

            if(P.state == ST_PLAYING){
                if(packetize(BLK.cap) < 0){ P.rc = RC_INPUT; break; }
                if(ready_to_write() && write_block() < 0){ P.rc = RC_WRITE; P.reason = "write-failed"; break; }
                if(input_done() && BLK.len == 0){
                    lo("end of input after "); lo_i(P.writes); lo(" writes, "); lo_i(P.bytes); lo(" bytes; draining"); lend(LV_INFO);
                    P.state = ST_DRAINING; drain_t0 = now;
                } else if(P.writes >= O.max_writes){
                    /* TODO(session renewal): a seamless restart needs a way to give the 300 kernel transfer entries
                     * back. Candidates (all UNTESTED, findings/vcav-ts-40mb.md 5d): carrying audio so TDAV retires
                     * them (5d.3), or STREAM 0x8004d61a TermFeed+ClearBuffer re-arm + STREAM_IOCPLAY at in-flight 0
                     * (5d.4, visible glitch). Until then: stop feeding, play out what was delivered, exit RC_LIMIT. */
                    lo("session transfer budget used ("); lo_i(P.writes); lo(" writes): input truncated; resume at input byte ");
                    lo_i(P.written_in_pos); lo(" (PCR "); lo_t(P.wpcr); lo(" s)"); lend(LV_WARN);
                    limit_hit = 1; P.state = ST_DRAINING; drain_t0 = now;
                }
                /* halt / underrun detection (not while paused; timers restart on pause transitions) */
                if(P.state == ST_PLAYING && !P.paused){
                    long long ld = lead45();
                    /* audio-fix: within the guard window after a track switch, a missing picture or a halt is the
                     * switch failing: go back to the previous track (picture again at the next IRAP) */
                    if(P.sw_guard_until && now < P.sw_guard_until &&
                       ((!P.presenting && now - P.t_play > start_ms) ||
                        (P.presenting && now - P.el_change_ms > halt_ms && (!P.wpcr_valid || ld > 45000 / 2)))){
                        const char* why = P.presenting ? "decoder halt" : "no picture";
                        if(audio_switch_revert(why) == 0){ P.sw_guard_until = now_ms() + 45000; continue; }
                        P.rc = RC_ASWFAIL; P.reason = "audio-switch-failed"; P.apid = P.sw_prev_pid ? P.sw_prev_pid : P.apid;
                        P.acodec = P.sw_prev_pid ? P.sw_prev_codec : P.acodec; break;
                    }
                    if(!P.presenting && now - P.t_play > start_ms){
                        lo("decoder never presented a picture ("); lo_i(now - P.t_play); lo(" ms after PLAY, "); lo_i(P.bytes);
                        lo(" bytes written): wrong --codec/--vpid, or no decodable picture");
                        if(P.av){ lo("; A/V mode: is there audio on PID "); lo_x((unsigned)P.apid); lo("? (else --apid none)"); }
                        lend(LV_ERR);
                        P.rc = RC_HALT; P.reason = "no-picture";
                        if(P.reopens){ P.rc = RC_REOPEN; P.reason = "reopen-no-picture"; }   /* seek-polish: classic restart */
                        break;
                    }
                    if(P.presenting && now - P.el_change_ms > halt_ms){
                        /* pending = data ahead of the clock, or a block ready to go that the gate keeps refusing */
                        int ready = BLK.len > 0 && (BLK.len + TS_PKT > BLK.cap || input_done());
                        if(!P.wpcr_valid || ld > 45000 / 2 || ready){
                            lo("DECODER HALT: elapsed frozen at "); lo_t(P.elapsed); lo(" s for "); lo_i(now - P.el_change_ms);
                            lo(" ms, lead "); lo_t(ld); lo(" s"); if(ready) lo(", a ready block refused by the in-flight gate");
                            lo(" (writes "); lo_i(P.writes); lo(", bytes ");
                            lo_i(P.bytes); lo(", inflight "); lo_i(P.inflight); lo("): stopping cleanly"); lend(LV_ERR);
                            P.rc = RC_HALT; P.reason = "halt";
                            /* seek-polish: a halt soon after a reopen = the reopen did not take: classic restart at
                             * the target, never home */
                            if(P.reopens && now - P.reopen_t < 30000){ P.rc = RC_REOPEN; P.reason = "reopen-halt"; }
                            break;
                        } else if(!warned_underrun){
                            warned_underrun = 1;
                            LOG1(LV_WARN, "UNDERRUN: the display clock caught up with the input (input slower than real time?)");
                        }
                    } else if(now - P.el_change_ms < 500) warned_underrun = 0;
                }
            } else if(P.state == ST_DRAINING && !P.paused){
                uint32_t target = TS.pts_max_valid ? TS.pts_max : TS.pcr_any;
                int have_target = TS.pts_max_valid || TS.pcr_any_valid;
                if(P.presenting && have_target && (int32_t)(P.elapsed - target) >= 0){ LOG1(LV_INFO, "reached the last picture"); break; }
                if(P.presenting && now - P.el_change_ms >= eos_freeze_ms){ LOG1(LV_INFO, "display clock stopped: end of stream"); break; }
                if(!P.presenting && now - P.t_play > start_ms && now - drain_t0 > 1000){
                    LOG1(LV_ERR, "end of input but the decoder never presented a picture"); P.rc = RC_HALT; P.reason = "no-picture"; break; }
            }
            slow_check(now);                            /* slow-input hint (once per film) */
            if(now - last_status >= 1000 || P.want_status){ status_write(); last_status = now; P.want_status = 0; }
            static long long logint = -1; if(logint < 0){ const char* li = getenv("UB820_LOGINT"); logint = li ? atoll(li) : 5000; if(logint < 200) logint = 200; }
            if(now - last_log >= logint){
                last_log = now;
                lo(g_state_name[P.state]); if(P.paused) lo("(paused)"); lo(": elapsed "); lo_t(P.elapsed); lo(" s, lead ");
                if(P.wpcr_valid) lo_t(lead45()); else lo("?"); lo(" s, writes "); lo_i(P.writes); lo(", bytes "); lo_i(P.bytes);
                lo(", inflight "); lo_i(P.inflight); lend(LV_INFO);
            }
            /* read more only while the read buffer has room and the block has not been fully assembled */
            int want_input = P.state == ST_PLAYING && !IN.eof && IN.rlen < RBUF_CAP;
            wait_events(want_input, 20);
            ctl_poll();                                 /* non-blocking; pselect above also wakes on commands */
        }
        if(limit_hit && P.rc == RC_OK) P.rc = RC_LIMIT;
    }

teardown:
    efmon_stop(); if(g_efm_pid > 0){ kill(g_efm_pid, SIGKILL); waitpid(g_efm_pid, 0, 0); g_efm_pid = -1; }   /* sync hold */
    /* balanced, mirrors the omplayer close path; MOC restore last, after vcavsrv released AVD */
    P.state = ST_STOPPING; status_write();
    hb(STG_TEARDOWN);
    if(P.av && P.au >= 0 && P.started) actl(ACTL_STOP);   /* A/V stop; the STREAM reset below repeats it harmlessly */
    if(P.v >= 0) vctl(P.v, VCTL_STOP);
    hb(STG_TEARDOWN);
    if(P.s >= 0){ VcAvIoctl_funcR(P.s, STREAM_IOCRESET, 0, "ub820play", __LINE__); VcAvClose(P.s); }
    if(P.v >= 0) VcAvClose(P.v);
    if(P.au >= 0) VcAvClose(P.au);
    hb(STG_TEARDOWN);
    if(P.connected){
        lo("VcAvCtrl(5 release) -> "); lo_i(VcAvCtrl(VCAV_CTRL_RELEASE)); lend(LV_DBG); hb(STG_TEARDOWN);
        lo("VcAvCtrl(1 resume) -> "); lo_i(VcAvCtrl(VCAV_CTRL_RESUME)); lend(LV_DBG); hb(STG_TEARDOWN);
        VcAvDelete();
    }
    hb(STG_TEARDOWN);
    /* vf-preset: hand mocserver the neutral placeholder back (what vcavsrv reports at open: 0x16 4K / 3 1080), so the
     * next start does not re-apply this film's 24p format while vcavsrv starts (the 66 -> 68 -> 66 "stale-mode flash"
     * seen after every 24p play) */
    if(O.vfpre > 0 && MOC_ReportStreamAttributes && RPC_start_){
        uint16_t nv = (O.vfpre == 0xf || O.vfpre == 0x10) ? 0x16 : 3; uint16_t a[4] = { 0x98, nv, 0x10, nv };
        void* ctx = 0; RPC_start_(0, 0, &ctx); hb(STG_TEARDOWN);
        int r = MOC_ReportStreamAttributes(0, 0x19, a, 2, "vf_preset", "ub820play", __LINE__); RPC_end_(ctx); hb(STG_TEARDOWN);
        lo("vf preset: neutral VideoFormat "); lo_x(nv); lo(" reported back (rc "); lo_i(r); lo(")"); lend(LV_INFO); }
    if(P.routed){ moc_restore(); P.routed = 0; }
    if(WD){ WD->routed = 0; WD->armed = 0; WD->done = 1; }
    ctl_close();
    P.state = ST_DONE; status_write();
    lo("done: rc "); lo_i(P.rc); lo(", "); lo_i(P.writes); lo(" writes, "); lo_i(P.bytes); lo(" bytes, last elapsed ");
    lo_t(P.elapsed); lo(" s"); lend(LV_INFO);
    return P.rc;
}
