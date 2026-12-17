/* noautoplay: stop Panasonic UniPhier BD players (DP-UB820/UB420/UB9000 family) from starting a disc by themselves.
 *
 * The media manager apl_medm asks the app manager to start a disc (request 53/5005) in two places:
 *   A  the disc-in event handler (event 4000): "cmp.w rN,#0xfa0; beq <autostart>" near the top of the function.
 *      Patch: point that beq at the function's own "movs r0,#0; pop {..,pc}" exit, the target of the beq just before.
 *   B  the "disc present at power-on" check: "movs rA,#0x35; movw rB,#0x138d" (request code 53, function 5005).
 *      Patch: movs rA,#0 -> the caller sees no request and sends nothing.
 * Starting a disc from the Home Menu is a different request (18000) and still works.
 *
 * Both places are found by byte pattern (each must match exactly once), not by address, so other firmware versions
 * work if the compiler emitted the same instruction shapes. Nothing is changed unless both are found and their
 * current bytes are exactly the original or the patched form.
 *
 *   noautoplay status          live apl_medm: on (stock autoplay) / off (blocked) / mixed / not found
 *   noautoplay off             block autoplay in the running apl_medm (RAM only, via /proc/<pid>/mem; reboot undoes)
 *   noautoplay on              restore stock autoplay in the running apl_medm
 *   noautoplay scan FILE       show both patch points in an apl_medm binary (file offsets, bytes)
 *   noautoplay patch IN OUT    write a copy of IN with autoplay blocked (for a firmware image)
 *
 * Exit: 0 ok, 2 usage, 3 apl_medm not running, 4 pattern not found / not unique / unexpected bytes, 5 I/O error.
 * Build: zig cc -target arm-linux-gnueabihf.2.20 -O1 -s noautoplay.c -o noautoplay
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

typedef struct { uint32_t va, off; uint8_t orig[2], patched[2]; } site_t;

static uint8_t *img; static size_t img_n;
static uint32_t seg_off, seg_va, seg_sz;          /* executable PT_LOAD */

static int load(const char *path) {
    int fd = open(path, O_RDONLY); struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0) { printf("noautoplay: cannot open %s\n", path); return -1; }
    img_n = st.st_size; img = malloc(img_n);
    if (!img || read(fd, img, img_n) != (ssize_t)img_n) { printf("noautoplay: cannot read %s\n", path); close(fd); return -1; }
    close(fd);
    if (img_n < 52 || memcmp(img, "\177ELF\001\001", 6)) { printf("noautoplay: %s is not a 32-bit LE ELF\n", path); return -1; }
    uint32_t phoff = *(uint32_t *)(img + 28); uint16_t phes = *(uint16_t *)(img + 42), phn = *(uint16_t *)(img + 44);
    for (int i = 0; i < phn; i++) {
        uint8_t *p = img + phoff + i * phes;
        if (phoff + (i + 1) * phes > img_n) break;
        uint32_t type = *(uint32_t *)p, off = *(uint32_t *)(p + 4), va = *(uint32_t *)(p + 8), fsz = *(uint32_t *)(p + 16), fl = *(uint32_t *)(p + 24);
        if (type == 1 && (fl & 1)) { seg_off = off; seg_va = va; seg_sz = fsz; }
    }
    if (!seg_sz || seg_off + seg_sz > img_n) { printf("noautoplay: no executable segment\n"); return -1; }
    return 0;
}
static uint16_t H(uint32_t off) { return img[off] | img[off + 1] << 8; }
static uint32_t VA(uint32_t off) { return off - seg_off + seg_va; }

/* A: cmp r0,#0 ; beq EXIT ; cmp.w rN,#0xfa0 ; beq X  -> beq EXIT (EXIT must be "movs r0,#0 ; pop {..,pc}") */
static int find_a(site_t *s) {
    int n = 0;
    for (uint32_t o = seg_off + 4; o + 10 <= seg_off + seg_sz; o += 2) {
        if ((H(o) & 0xfff0) != 0xf5b0 || H(o + 2) != 0x6f7a || (H(o + 4) & 0xff00) != 0xd000) continue;
        if (H(o - 4) != 0x2800 || (H(o - 2) & 0xff00) != 0xd000) continue;
        int32_t d1 = (int8_t)(H(o - 2) & 0xff) * 2;
        uint32_t exit_va = VA(o - 2) + 4 + d1, exit_off = exit_va - seg_va + seg_off;
        if (exit_off + 4 > seg_off + seg_sz || H(exit_off) != 0x2000 || (H(exit_off + 2) & 0xff00) != 0xbd00) continue;
        int32_t d2 = (int32_t)exit_va - (int32_t)(VA(o + 4) + 4);
        if (d2 < -256 || d2 > 254) continue;
        uint8_t pimm = (uint8_t)(d2 / 2);
        s->va = VA(o + 4); s->off = o + 4;
        s->patched[0] = pimm; s->patched[1] = 0xd0;
        s->orig[0] = img[o + 4]; s->orig[1] = img[o + 5];
        if (s->orig[0] == pimm) s->orig[0] = 0;   /* file already patched: original unknown */
        n++;
    }
    return n;
}
/* B: movs rA,#0x35 ; movw rB,#0x138d  (or the patched movs rA,#0) */
static int find_b(site_t *s) {
    int n = 0;
    for (uint32_t o = seg_off; o + 6 <= seg_off + seg_sz; o += 2) {
        uint16_t h = H(o);
        if (((h & 0xf8ff) != 0x2035 && (h & 0xf8ff) != 0x2000) || H(o + 2) != 0xf241 || (H(o + 4) & 0xf0ff) != 0x308d) continue;
        s->va = VA(o); s->off = o;
        s->orig[0] = 0x35; s->orig[1] = img[o + 1];
        s->patched[0] = 0x00; s->patched[1] = img[o + 1];
        n++;
    }
    return n;
}
static int find_both(site_t *a, site_t *b) {
    int na = find_a(a), nb = find_b(b);
    if (na != 1 || nb != 1) {
        printf("noautoplay: patch points not found uniquely (disc-in: %d match(es), power-on: %d match(es)); nothing changed\n", na, nb);
        return -1;
    }
    return 0;
}
static const char *state(const uint8_t *cur, const site_t *s) {
    if (cur[0] == s->patched[0] && cur[1] == s->patched[1]) return "blocked";
    if (cur[0] == s->orig[0] && cur[1] == s->orig[1]) return "stock";
    return "UNKNOWN";
}

static int find_pid(void) {
    DIR *d = opendir("/proc"); struct dirent *e; int pid = 0;
    if (!d) return 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        char p[64], c[32] = {0}; snprintf(p, sizeof p, "/proc/%s/comm", e->d_name);
        int fd = open(p, O_RDONLY); if (fd < 0) continue;
        int r = read(fd, c, sizeof c - 1); close(fd);
        if (r > 0 && !strncmp(c, "apl_medm\n", 9)) { pid = atoi(e->d_name); break; }
    }
    closedir(d); return pid;
}

static int live(const char *cmd) {
    int pid = find_pid();
    if (!pid) { printf("noautoplay: apl_medm is not running\n"); return 3; }
    char p[64]; snprintf(p, sizeof p, "/proc/%d/exe", pid);
    if (load(p)) return 5;
    site_t a, b; if (find_both(&a, &b)) return 4;
    snprintf(p, sizeof p, "/proc/%d/mem", pid);
    int fd = open(p, strcmp(cmd, "status") ? O_RDWR : O_RDONLY);
    if (fd < 0) { printf("noautoplay: cannot open %s (root needed)\n", p); return 5; }
    uint8_t ca[2], cb[2];
    if (pread(fd, ca, 2, a.va) != 2 || pread(fd, cb, 2, b.va) != 2) { printf("noautoplay: cannot read apl_medm memory\n"); close(fd); return 5; }
    const char *sa = state(ca, &a), *sb = state(cb, &b);
    if (!strcmp(cmd, "status")) {
        int on = !strcmp(sa, "stock") && !strcmp(sb, "stock"), off = !strcmp(sa, "blocked") && !strcmp(sb, "blocked");
        printf("autoplay=%s disc-in=%s@0x%x power-on=%s@0x%x pid=%d\n", on ? "on" : off ? "off" : "mixed", sa, a.va, sb, b.va, pid);
        close(fd); return 0;
    }
    if (!strcmp(sa, "UNKNOWN") || !strcmp(sb, "UNKNOWN")) {
        printf("noautoplay: unexpected bytes in memory (%02x %02x / %02x %02x); nothing changed\n", ca[0], ca[1], cb[0], cb[1]);
        close(fd); return 4;
    }
    int block = !strcmp(cmd, "off");
    if (!block && a.orig[0] == 0) { printf("noautoplay: original disc-in byte unknown (patched file); reboot with a stock file instead\n"); close(fd); return 4; }
    const uint8_t *wa = block ? a.patched : a.orig, *wb = block ? b.patched : b.orig;
    if (pwrite(fd, wa, 1, a.va) != 1 || pwrite(fd, wb, 1, b.va) != 1) { printf("noautoplay: write failed\n"); close(fd); return 5; }
    pread(fd, ca, 2, a.va); pread(fd, cb, 2, b.va); close(fd);
    printf("autoplay=%s disc-in=%s power-on=%s (RAM only, pid %d)\n", block ? "off" : "on", state(ca, &a), state(cb, &b), pid);
    return (!strcmp(state(ca, &a), block ? "blocked" : "stock") && !strcmp(state(cb, &b), block ? "blocked" : "stock")) ? 0 : 5;
}

int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "status";
    if (!strcmp(c, "status") || !strcmp(c, "on") || !strcmp(c, "off")) return live(c);
    if (!strcmp(c, "scan") && argc == 3) {
        if (load(argv[2])) return 5;
        site_t a, b; if (find_both(&a, &b)) return 4;
        char st[8]; if (a.orig[0]) snprintf(st, sizeof st, "%02x %02x", a.orig[0], a.orig[1]); else strcpy(st, "?? d0");
        printf("disc-in:  file offset 0x%x (va 0x%x)  now %02x %02x  stock %s  blocked %02x %02x\n",
               a.off, a.va, img[a.off], img[a.off + 1], st, a.patched[0], a.patched[1]);
        printf("power-on: file offset 0x%x (va 0x%x)  now %02x %02x  stock %02x %02x  blocked %02x %02x\n",
               b.off, b.va, img[b.off], img[b.off + 1], b.orig[0], b.orig[1], b.patched[0], b.patched[1]);
        return 0;
    }
    if (!strcmp(c, "patch") && argc == 4) {
        if (load(argv[2])) return 5;
        site_t a, b; if (find_both(&a, &b)) return 4;
        img[a.off] = a.patched[0]; img[a.off + 1] = a.patched[1]; img[b.off] = b.patched[0];
        int fd = open(argv[3], O_WRONLY | O_CREAT | O_TRUNC, 0755);
        if (fd < 0 || write(fd, img, img_n) != (ssize_t)img_n) { printf("noautoplay: cannot write %s\n", argv[3]); return 5; }
        close(fd); printf("noautoplay: wrote %s (disc-in 0x%x, power-on 0x%x blocked)\n", argv[3], a.off, b.off);
        return 0;
    }
    printf("usage: noautoplay status|on|off   (live apl_medm)\n       noautoplay scan FILE | patch IN OUT\n");
    return 2;
}
