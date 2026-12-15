/* ucddwatch - read-only activity check of reserved memory regions.
 *
 * For each region id given, maps it the same way the player's libraries do (UCDD_Map_Mem from
 * libucdd.so) and, every INTERVAL seconds, prints a checksum of its contents and how many 32-bit
 * words are non-zero. A region whose checksum never changes while the player is busy is idle.
 * It only reads. At the end it prints, per region, how often it changed and its most common
 * 32-bit value with its share. Memory nobody has written since power-on reads as mostly
 * ffffffff with scattered single-bit dropouts on these players, so "ffffffff 99%" plus
 * "no change seen" is the strongest sign a region is unused.
 *
 * usage: ucddwatch INTERVAL COUNT ID [ID...]     ids in hex, e.g. ucddwatch 5 24 330 331 25d
 * build (zig 0.17.1): zig cc -target arm-linux-gnueabihf.2.20 -O1 -s ucddwatch.c -o ucddwatch -ldl
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef int (*mi_t)(int, void *);
typedef int (*map_t)(int);
#define MAXR 8

int main(int argc, char **argv)
{
    if (argc < 4) { printf("usage: ucddwatch INTERVAL COUNT ID [ID...]\n"); return 2; }
    int iv = atoi(argv[1]), cnt = atoi(argv[2]), n = 0, i, k;
    if (iv < 1) iv = 1;
    void *u = dlopen("libucdd.so", RTLD_NOW | RTLD_GLOBAL);
    mi_t gi = u ? (mi_t)dlsym(u, "UCDD_Get_MemInfo") : 0;
    map_t mp = u ? (map_t)dlsym(u, "UCDD_Map_Mem") : 0;
    map_t ump = u ? (map_t)dlsym(u, "UCDD_Unmap_Mem") : 0;
    if (!gi || !mp || !ump) { printf("libucdd.so not usable: %s (set LD_LIBRARY_PATH)\n", u ? "missing symbol" : dlerror()); return 1; }
    int id[MAXR]; const unsigned *base[MAXR]; unsigned size[MAXR], last[MAXR], changes[MAXR], mapped[MAXR];
    for (i = 3; i < argc && n < MAXR; i++) {
        unsigned w[22]; memset(w, 0, sizeof w);
        int r = (int)strtoul(argv[i], 0, 16);
        int rc = gi(r, w);
        if (rc != 0 || !(w[1] == 0 || w[1] == 1) || !w[4] || !w[2]) {
            printf("0x%03x: not a reserved region (rc %d, type %u, size 0x%x), skipped\n", r, rc, w[1], w[4]); continue;
        }
        rc = mp(r);
        if (rc != 0) { printf("0x%03x: UCDD_Map_Mem = %d, skipped\n", r, rc); continue; }
        id[n] = r; base[n] = (const unsigned *)(unsigned long)w[2]; size[n] = w[4]; changes[n] = 0; mapped[n] = 1;
        printf("0x%03x: mapped, size 0x%x at 0x%x\n", r, w[4], w[2]);
        n++;
    }
    if (!n) return 1;
    for (k = 0; k < cnt; k++) {
        printf("t=%-4d", k * iv);
        for (i = 0; i < n; i++) {
            unsigned h = 2166136261u, nz = 0, j, words = size[i] / 4;
            for (j = 0; j < words; j++) { unsigned v = base[i][j]; h = (h ^ v) * 16777619u; nz += v != 0; }
            if (k && h != last[i]) changes[i]++;
            last[i] = h;
            printf("  0x%03x sum %08x nonzero %7u", id[i], h, nz);
        }
        printf("\n"); fflush(0);
        if (k + 1 < cnt) sleep(iv);
    }
    for (i = 0; i < n; i++) {
        unsigned words = size[i] / 4, j, top = base[i][0], c = 0, ff = 0, cand = 0, run = 0;
        for (j = 0; j < words; j++) {           /* majority vote for the most common value */
            unsigned v = base[i][j];
            if (!run) { cand = v; run = 1; } else if (v == cand) run++; else run--;
            ff += v == 0xffffffffu;
        }
        top = cand; for (j = 0; j < words; j++) c += base[i][j] == top;
        if (mapped[i]) ump(id[i]);
        printf("0x%03x: changed in %u of %d intervals%s, most common %08x (%u%%), ffffffff %u%%\n", id[i], changes[i], cnt - 1,
               changes[i] ? " (IN USE)" : " (no change seen)", top, (unsigned)((unsigned long long)c * 100 / words),
               (unsigned)((unsigned long long)ff * 100 / words));
    }
    return 0;
}
