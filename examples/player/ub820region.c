/* ub820region - the disc region the drive subsystem reports (the value both disc players read at every disc start).
 *
 * ub820region          read: same call as libsdl SDL2_GetRegionInfo, ioctl(/dev/dtvrec/rtsc/oda, 0x4008d102, {3, raw}).
 *                      raw[0] = DVD region 1-8, raw[1] = BD 10/11/12 = A/B/C (findings/region-select.md). The reply is
 *                      36 words; the rest is the drive's identity text. Fails while the player is in standby.
 * ub820region -r       read, plus every reply word in hex (to diff before/after a change).
 * ub820region set <dvd 1-8> <A|B|C> [--yes]
 *                      WRITE (2026-12-12, user-approved). Exactly what the region-free preset's remote combo
 *                      (OPTION x3, DVD digit, BD digit) sends from apl_mgr's R_lib commit (FUN_00014bd8):
 *                        open oda; ioctl(0x4008d131, {19, &{dvd, 9+bd}}); close   (stops here if rc < 0, as stock)
 *                        open oda; ioctl(0x4008d131, {20, &{2, dvd}});    close   (2 = "SERV" mode)
 *                      then sync() and a read-back. TV-tested by combo: BD B -> A, the player restarts, an RA disc plays.
 *                      Refuses: values out of range; a disc player or ub820play running; the drive not answering
 *                      (standby); no change needed. Without --yes it prints what it would send and writes nothing.
 *                      The caller restarts the player afterwards (the stock path powers off/restarts too).
 * Exit: 0 ok (read ok / set done and read back / no change), 2 open, 3 read failed, 4 bad args, 5 busy, 6 write
 * failed, 7 read-back mismatch.
 * Build: zig cc -target arm-linux-gnueabihf.2.20 -O2 -s ub820region.c -o ub820region */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#define ODA "/dev/dtvrec/rtsc/oda"
static void w(const char* s){ write(1, s, strlen(s)); }
static void wi(long v){ char b[24]; int i = 23; b[i] = 0; int n = v < 0; unsigned long u = n ? -v : v; do { b[--i] = '0' + u % 10; u /= 10; } while(u); if(n) b[--i] = '-'; w(b + i); }
static void wx(uint32_t v){ char b[11] = "0x"; for(int i = 0; i < 8; i++) b[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; b[10] = 0; w(b); }
static void wbd(uint32_t v){ if(v >= 10 && v <= 12){ char c[2] = { (char)('A' + v - 10), 0 }; w(c); } else w("invalid"); }

static uint32_t raw[1024];
/* read: returns the number of reply words (0 on failure); raw[0]/raw[1] = DVD/BD */
static int rd(int verbose){
    int fd = open(ODA, O_RDWR);
    if(fd < 0){ w("open failed errno "); wi(errno); w("\n"); return -2; }
    for(int i = 0; i < 1024; i++) raw[i] = 0xdeadbeef;   /* room: the reply is 36 words */
    struct { int32_t sub; uint32_t ptr; } q = { 3, (uint32_t)(uintptr_t)raw };
    int r = ioctl(fd, 0x4008d102, &q); int e = errno; close(fd);
    int used = 0; for(int i = 0; i < 1024; i++) if(raw[i] != 0xdeadbeef) used = i + 1;
    if(verbose || r < 0){ w("ioctl rc "); wi(r); if(r < 0){ w(" errno "); wi(e); } w("\nreply words "); wi(used); w("\n"); }
    if(r < 0) return 0;
    w("DVD region "); if(raw[0] >= 1 && raw[0] <= 8) wi(raw[0]); else w("invalid");
    w(", BD region "); wbd(raw[1]); w("\n");
    return used;
}
/* one R_lib-style call: fresh open, ioctl, close (as apl_mgr does) */
static int wr(int32_t sub, uint32_t a, uint32_t b){
    uint32_t pay[2] = { a, b };
    struct { int32_t sub; uint32_t ptr; } q = { sub, (uint32_t)(uintptr_t)pay };
    int fd = open(ODA, O_RDWR); if(fd < 0){ w("open failed errno "); wi(errno); w("\n"); return -1000; }
    int r = ioctl(fd, 0x4008d131, &q); int e = errno; close(fd);
    w("sub "); wi(sub); w(" {"); wi(a); w(","); wi(b); w("} rc "); wi(r); if(r < 0){ w(" errno "); wi(e); } w("\n");
    return r;
}
/* a disc player or our player has the drive / AV path: never write then */
static const char* busy(void){
    static const char* names[] = { "apl_bdv", "apl_meda_dvdv", "apl_meda_bdplay", "ub820play", 0 };
    static char hit[32]; DIR* d = opendir("/proc"); struct dirent* de; if(!d) return 0;
    while((de = readdir(d))){
        if(de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char p[64] = "/proc/"; strncat(p, de->d_name, 20); strcat(p, "/comm");
        int fd = open(p, O_RDONLY); if(fd < 0) continue;
        char c[32]; int n = read(fd, c, sizeof c - 1); close(fd); if(n <= 0) continue;
        c[n] = 0; if(c[n - 1] == '\n') c[n - 1] = 0;
        for(int i = 0; names[i]; i++) if(!strncmp(c, names[i], 15)){ strncpy(hit, c, 31); closedir(d); return hit; }
    }
    closedir(d); return 0;
}
int main(int argc, char** argv){
    if(argc > 1 && !strcmp(argv[1], "set")){
        if(argc < 4 || strlen(argv[2]) != 1 || argv[2][0] < '1' || argv[2][0] > '8' || strlen(argv[3]) != 1
           || ((argv[3][0] | 0x20) < 'a' || (argv[3][0] | 0x20) > 'c')){
            w("usage: ub820region set <dvd 1-8> <A|B|C> [--yes]\n"); return 4; }
        uint32_t dvd = argv[2][0] - '0', bd = 10 + ((argv[3][0] | 0x20) - 'a');
        int yes = argc > 4 && !strcmp(argv[4], "--yes");
        const char* b = busy(); if(b){ w("busy: "); w(b); w(" is running, not writing\n"); return 5; }
        w("before: "); if(rd(0) <= 0){ w("drive did not answer (standby?), not writing\n"); return 3; }
        if(raw[0] == dvd && raw[1] == bd){ w("no change: already DVD "); wi(dvd); w(" BD "); wbd(bd); w("\n"); return 0; }
        if(!yes){ w("dry run: would send sub 19 {"); wi(dvd); w(","); wi(bd); w("} then sub 20 {2,"); wi(dvd); w("}\n"); return 0; }
        if(wr(19, dvd, bd) < 0){ w("write failed, sub 20 not sent\n"); return 6; }
        wr(20, 2, dvd);                       /* stock ignores this one's result too */
        sync();
        w("after: "); if(rd(0) <= 0) return 7;
        if(raw[0] != dvd || raw[1] != bd){ w("read-back mismatch\n"); return 7; }
        w("set ok\n"); return 0;
    }
    int dump = argc > 1 && argv[1][0] == '-' && argv[1][1] == 'r';
    int used = rd(1);
    if(used == -2) return 2;
    if(used <= 0) return 3;
    if(dump) for(int i = 0; i < used; i++){ wi(i); w(" "); wx(raw[i]); w("\n"); }
    return 0;
}
