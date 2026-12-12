/* bdauto - automatic Blu-ray region (2026-12-12; findings/region-select.md 5e/5f).
 *
 * Built two ways from this one file:
 *   bdauto.so   interposer for apl_bdv's SDL_GetRegionInfo(dev, out[2]) (out[0] = DVD 1-8, out[1] = BD 10/11/12 =
 *               A/B/C). Loaded because bdregion.sh's AUTO copy of apl_bdv has its DT_NEEDED "libsdl.so" changed to
 *               "/tmp/s.so" (-> bdauto.so), and bdauto.so itself needs libsdl.so, so every other libsdl call passes
 *               through; dlsym(RTLD_NEXT) reaches the real one. (An exec launcher bind-mounted over apl_bdv with
 *               LD_PRELOAD was tried first: the eject never ended the disc session, so it was dropped.)
 *               When /conf/ub820.bdregion holds "U" (AUTO), it reads the disc's HDMV program from /mnt/odd/BDMV
 *               (index.bdmv: the First Play object; MovieObject.bdmv: the navigation commands), runs it once each
 *               with PSR20 = 1 (A), 2 (B), 4 (C), and reports the region whose run gets past the check.
 *               Undecided (BD-J First Play, no PSR20 test, files unreadable) -> the drive's own answer, unchanged.
 *               One line per call goes to /tmp/bdauto.log. TV-tested 2026-12-12 (drive A): A disc -> A, B disc -> B.
 *   bdautotest  host/armhf test tool: bdautotest <BDMV dir>  prints the three outcomes and the decision.
 *
 * Evaluation: start at the First Play object with all GPRs 0, PSRs 0 except PSR20. Follow compare (skip the next command
 * when false), set ops, GoTo, JumpObject/CallObject, for at most 4000 steps. Stop at the first PlayPL* / JumpTitle /
 * CallTitle (outcome = that target), Break / Terminate / end of object (outcome = halt). Decision: if exactly one of
 * the three outcomes differs from the other two and is not a halt, that region wins (single-region disc). If the odd
 * one out is a halt or a warning, the other two are allowed: keep the drive's value if it is one of them, else the
 * first of them. All three equal: no region check -> undecided.
 * Build: stub: echo 'void bdauto_stub(void){}' > s.c; zig cc -target arm-linux-gnueabihf.2.20 -shared -fPIC
 *          -Wl,-soname,libsdl.so s.c -o stub/libsdl.so   (only so that bdauto.so gets DT_NEEDED libsdl.so)
 *        zig cc -target arm-linux-gnueabihf.2.20 -O2 -s -shared -fPIC -DSHIM bdauto.c -o bdauto.so -Lstub
 *          -Wl,--no-as-needed -lsdl -ldl
 *        zig cc -target arm-linux-gnueabihf.2.20 -O2 -s bdauto.c -o bdautotest     (or plain cc for the host) */
#ifdef SHIM
#define _GNU_SOURCE
#endif
#include <fcntl.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MAXF 65536
static unsigned char mo[MAXF]; static int mol;
static int nobj; static int objoff[1024], objn[1024];
static uint32_t be32(const unsigned char* p){ return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static int rdfile(const char* path, unsigned char* b, int max){ int fd = open(path, O_RDONLY); if(fd < 0) return -1;
    int n = 0, r; while(n < max && (r = read(fd, b + n, max - n)) > 0) n += r; close(fd); return n; }

/* First Play: object type (1 HDMV, 2 BD-J) and HDMV object id. Returns the id, -1 on error, -2 for BD-J. */
static int firstplay(const char* dir){
    unsigned char ix[4096]; char p[256]; snprintf(p, sizeof p, "%s/index.bdmv", dir);
    int n = rdfile(p, ix, sizeof ix); if(n < 40 || memcmp(ix, "INDX", 4)) return -1;
    uint32_t s = be32(ix + 8); if(s + 16 > (uint32_t)n) return -1;
    const unsigned char* fp = ix + s + 4; int type = fp[0] >> 6;
    if(type == 2) return -2; if(type != 1) return -1;
    return fp[6] << 8 | fp[7];
}
static int loadmobj(const char* dir){
    char p[256]; snprintf(p, sizeof p, "%s/MovieObject.bdmv", dir);
    mol = rdfile(p, mo, MAXF); if(mol < 50 || memcmp(mo, "MOBJ", 4)) return -1;
    int q = 48; nobj = mo[q] << 8 | mo[q + 1]; q += 2; if(nobj > 1024) return -1;
    for(int i = 0; i < nobj; i++){ if(q + 4 > mol) return -1;
        objn[i] = mo[q + 2] << 8 | mo[q + 3]; q += 4; objoff[i] = q; q += 12 * objn[i]; if(q > mol) return -1; }
    return 0;
}
/* outcome encoding: 0 = halt, 0x10000|n = PlayPL n, 0x20000|n = title n, 0x30000 = step limit / unknown */
static uint32_t gpr[4096], psr[128];
static uint32_t val(uint32_t v, int imm){ if(imm) return v; return (v & 0x80000000) ? psr[v & 0x7f] : gpr[v & 0xfff]; }
static int run(int start, uint32_t region){
    memset(gpr, 0, sizeof gpr); memset(psr, 0, sizeof psr); psr[20] = region;
    int o = start, pc = 0;
    for(int steps = 0; steps < 4000; steps++){
        if(o < 0 || o >= nobj) return 0x30000;
        if(pc >= objn[o]) return 0;                                      /* end of object: halts */
        const unsigned char* c = mo + objoff[o] + 12 * pc;
        uint32_t op = be32(c), dst = be32(c + 4), src = be32(c + 8);
        int grp = (op >> 27) & 3, sub = (op >> 24) & 7, i1 = (op >> 23) & 1, i2 = (op >> 22) & 1;
        int br = (op >> 16) & 15, cmp = (op >> 8) & 15, set = op & 31; pc++;
        if(grp == 1){ uint32_t a = val(dst, i1), b = val(src, i2); int t;
            switch(cmp){ case 1: t = (a & b) != 0; break; case 2: t = a == b; break; case 3: t = a != b; break;
                case 4: t = a >= b; break; case 5: t = a > b; break; case 6: t = a <= b; break; case 7: t = a < b; break;
                default: t = 1; }
            if(!t) pc++; continue; }
        if(grp == 2 && sub == 0){ if(i1 || (dst & 0x80000000)) continue;   /* only GPR destinations */
            uint32_t* d = &gpr[dst & 0xfff], b = val(src, i2);
            switch(set){ case 1: *d = b; break; case 2: if(!i2 && !(src & 0x80000000)){ uint32_t t = *d; *d = gpr[src & 0xfff]; gpr[src & 0xfff] = t; } break;
                case 3: *d += b; break; case 4: *d -= b; break; case 5: *d *= b; break; case 6: if(b) *d /= b; break;
                case 7: if(b) *d %= b; break; case 8: *d = b ? 1 : 0; break; case 9: *d &= b; break; case 10: *d |= b; break;
                case 11: *d ^= b; break; case 12: *d |= 1u << (b & 31); break; case 13: *d &= ~(1u << (b & 31)); break;
                case 14: *d <<= (b & 31); break; case 15: *d >>= (b & 31); break; }
            continue; }
        if(grp == 2) continue;                                           /* set-system (streams etc.): ignore */
        if(grp == 0){ uint32_t a = val(dst, i1);
            if(sub == 0){ if(br == 1){ pc = (int)a; continue; } if(br == 2) return 0; continue; }   /* GoTo / Break */
            if(sub == 1){ if(br == 0 || br == 2){ o = (int)a; pc = 0; continue; }                 /* Jump/CallObject */
                if(br == 1 || br == 3) return 0x20000 | (a & 0xffff); if(br == 4) return 0; continue; }
            if(sub == 2){ if(br == 3) return 0; return 0x10000 | (a & 0xffff); }                  /* Play* / Terminate */
        }
    }
    return 0x30000;
}
static const char* oname(int r, char* b){ if(r == 0) return "halt"; if((r >> 16) == 1) sprintf(b, "PlayPL %d", r & 0xffff);
    else if((r >> 16) == 2) sprintf(b, "Title %d", r & 0xffff); else strcpy(b, "unknown"); return b; }
/* returns BD raw 10/11/12, or 0 = undecided; why gets a short reason; out3 the three outcomes */
static int decide(const char* dir, uint32_t drive_bd, char* why, int out3[3]){
    static const uint32_t R[3] = { 1, 2, 4 };
    int fp = firstplay(dir);
    if(fp == -2){ strcpy(why, "BD-J first play"); return 0; }
    if(fp < 0){ strcpy(why, "no index.bdmv"); return 0; }
    if(loadmobj(dir)){ strcpy(why, "no MovieObject.bdmv"); return 0; }
    for(int i = 0; i < 3; i++) out3[i] = run(fp, R[i]);
    int a = out3[0], b = out3[1], c = out3[2];
    if(a == b && b == c){ strcpy(why, "no region check"); return 0; }
    int odd = -1; if(b == c && a != b) odd = 0; else if(a == c && b != a) odd = 1; else if(a == b && c != a) odd = 2;
    if(odd < 0){ strcpy(why, "three different outcomes"); return 0; }
    int oo = out3[odd], other = out3[(odd + 1) % 3];
    if(oo != 0 && other != 0 && (oo >> 16) == 1 && (other >> 16) != 1){ strcpy(why, "one region plays"); return 10 + odd; }
    if(oo != 0 && other == 0){ strcpy(why, "one region passes, others halt"); return 10 + odd; }
    if(oo != 0 && (other >> 16) == 2 && (oo >> 16) != 2){ strcpy(why, "one region passes, others jump to a title"); return 10 + odd; }
    if(oo == 0 || (oo >> 16) == 2){ /* the odd one is blocked: the other two are allowed */
        int x = (odd + 1) % 3, y = (odd + 2) % 3;
        if(drive_bd == (uint32_t)(10 + x) || drive_bd == (uint32_t)(10 + y)){ strcpy(why, "two regions allowed, drive's is one"); return (int)drive_bd; }
        strcpy(why, "two regions allowed"); return 10 + x; }
    /* single odd one that is itself a title jump, others play: treat the odd one as the warning */
    strcpy(why, "ambiguous"); return 0;
}

#ifdef SHIM
#include <dlfcn.h>
typedef int (*grf)(const char*, uint32_t*);
int SDL_GetRegionInfo(const char* dev, uint32_t* out){
    static grf real; if(!real) real = (grf)dlsym(RTLD_NEXT, "SDL_GetRegionInfo");
    if(!real) return -0x2775;
    int r = real(dev, out);
    char mode = 0; int fd = open("/conf/ub820.bdregion", O_RDONLY); if(fd >= 0){ if(read(fd, &mode, 1) != 1) mode = 0; close(fd); }
    if(r != 0 || !out || mode != 'U' || !dev || strstr(dev, "oda") == 0) return r;
    char why[64] = "", b0[24], b1[24], b2[24]; int o3[3] = { -1, -1, -1 };
    int d = decide("/mnt/odd/BDMV", out[1], why, o3);
    char line[256]; int n = snprintf(line, sizeof line, "bdauto: drive BD %u -> %s (%s) [A:%s B:%s C:%s]\n", out[1],
        d ? (d == 10 ? "A" : d == 11 ? "B" : "C") : "unchanged", why,
        o3[0] < 0 ? "-" : oname(o3[0], b0), o3[1] < 0 ? "-" : oname(o3[1], b1), o3[2] < 0 ? "-" : oname(o3[2], b2));
    int lf = open("/tmp/bdauto.log", O_WRONLY | O_CREAT | O_APPEND, 0644); if(lf >= 0){ write(lf, line, n); close(lf); }
    if(d) out[1] = (uint32_t)d;
    return r;
}
#else
int main(int argc, char** argv){
    if(argc < 2){ const char* u = "usage: bdautotest <BDMV dir> [drive BD 10|11|12]\n"; write(2, u, strlen(u)); return 4; }   /* no stderr: zig's glibc 2.20 stub crashes on it */
    char why[64] = "", b[3][24]; int o3[3] = { -1, -1, -1 }; uint32_t drv = argc > 2 ? (uint32_t)atoi(argv[2]) : 0;
    int d = decide(argv[1], drv, why, o3);
    printf("A: %s\nB: %s\nC: %s\ndecision: %s (%s)\n", o3[0] < 0 ? "-" : oname(o3[0], b[0]), o3[1] < 0 ? "-" : oname(o3[1], b[1]),
        o3[2] < 0 ? "-" : oname(o3[2], b[2]), d ? (d == 10 ? "A" : d == 11 ? "B" : "C") : "undecided", why);
    return d ? 0 : 1;
}
#endif
