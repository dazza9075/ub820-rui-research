/* ucddscan - read-only list of the player's reserved memory regions.
 *
 * Panasonic UniPhier PXs3 Blu-ray players (tested on a DP-UB820) reserve fixed blocks of
 * memory for video, OSD and graphics buffers. Each block has a region id. The player's
 * libraries look them up with UCDD_Get_MemInfo() from libucdd.so. This tool calls that
 * same function for each id and prints the answer:
 *   type 0/1 = reserved (size and physical address shown), type 2 = other kind,
 *   type 3 with size 0 = not reserved on this model.
 * It maps nothing, writes nothing and changes nothing.
 *
 * usage: ucddscan [first last]    region ids in hex, default 0 3ff.
 * The scan stops after 8 invalid ids in a row (libucdd prints one "invalid" line for each).
 *
 * build (zig 0.17.1, byte-identical output):
 *   zig cc -target arm-linux-gnueabihf.2.20 -O1 -s ucddscan.c -o ucddscan -ldl
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*meminfo_t)(int, void *);

int main(int argc, char **argv)
{
    unsigned first = 0, last = 0x3ff, i;
    int bad = 0;
    if (argc > 2) { first = strtoul(argv[1], 0, 16); last = strtoul(argv[2], 0, 16); }
    void *u = dlopen("libucdd.so", RTLD_NOW | RTLD_GLOBAL);
    meminfo_t gm = u ? (meminfo_t)dlsym(u, "UCDD_Get_MemInfo") : 0;
    if (!gm) {
        printf("UCDD_Get_MemInfo not found: %s\n", u ? "no symbol" : dlerror());
        printf("set LD_LIBRARY_PATH to the media manager's value (see README)\n");
        return 1;
    }
    printf("ucddscan 0x%03x-0x%03x\n", first, last);
    for (i = first; i <= last; i++) {
        unsigned int x[22];
        memset(x, 0, sizeof x);
        int r = gm((int)i, x);
        if (r == 0) {
            printf("0x%03x type=%u size=0x%x addr=0x%x\n", i, x[1], x[4], x[6]);
            bad = 0;
        } else {
            printf("0x%03x rc=%d\n", i, r);
            if (++bad >= 8) { printf("stopped: 8 invalid ids in a row\n"); break; }
        }
    }
    return 0;
}
