/* ub820region - READ-ONLY: print the disc region the drive subsystem reports (the value both disc players read at
 * every disc start). Same call as libsdl SDL2_GetRegionInfo: ioctl(/dev/dtvrec/rtsc/oda, 0x4008d102, {3, &raw[2]}).
 * raw[0] = DVD region 1-8, raw[1] = BD 10/11/12 = A/B/C (findings/region-select.md). There is no write path here.
 * `ub820region -r` also prints every reply word in hex (to diff before/after a region change, e.g. to spot a counter).
 * Build: zig cc -target arm-linux-gnueabihf.2.20 -O2 -s ub820region.c -o ub820region */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
static void w(const char* s){ write(1, s, strlen(s)); }
static void wi(long v){ char b[24]; int i = 23; b[i] = 0; int n = v < 0; unsigned long u = n ? -v : v; do { b[--i] = '0' + u % 10; u /= 10; } while(u); if(n) b[--i] = '-'; w(b + i); }
static void wx(uint32_t v){ char b[11] = "0x"; for(int i = 0; i < 8; i++) b[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; b[10] = 0; w(b); }
int main(int argc, char** argv){
    int dump = argc > 1 && argv[1][0] == '-' && argv[1][1] == 'r';
    int fd = open("/dev/dtvrec/rtsc/oda", O_RDWR);
    if(fd < 0){ w("open failed errno "); wi(errno); w("\n"); return 2; }
    uint32_t raw[1024]; for(int i = 0; i < 1024; i++) raw[i] = 0xdeadbeef;   /* room: the reply may be longer than 2 words */
    struct { int32_t sub; uint32_t ptr; } q = { 3, (uint32_t)(uintptr_t)raw };
    int r = ioctl(fd, 0x4008d102, &q); int e = errno; close(fd);
    w("ioctl rc "); wi(r); if(r < 0){ w(" errno "); wi(e); } int used = 0; for(int i = 0; i < 1024; i++) if(raw[i] != 0xdeadbeef) used = i + 1;
    w("\nreply words "); wi(used); w("\n");
    if(r < 0) return 3;
    w("DVD region "); if(raw[0] >= 1 && raw[0] <= 8) wi(raw[0]); else w("invalid");
    w(", BD region "); if(raw[1] >= 10 && raw[1] <= 12){ char c[2] = { (char)('A' + raw[1] - 10), 0 }; w(c); } else w("invalid");
    w("\n");
    if(dump) for(int i = 0; i < used; i++){ wi(i); w(" "); wx(raw[i]); w("\n"); }
    return 0;
}
