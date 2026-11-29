/* vcavoutmode.so — LD_PRELOAD shim for vcavsrv (inherited from ub820play's environment: libvcavif fork+execvp's
 * /usr/local/bin/vcavsrv). Makes libavd display 24p content one picture per vsync on a 24 Hz output.
 *
 * Why (findings/video-24p-fix.md): libavd keeps a per-channel "video out mode" (chan+0x884..0x890, one flag per
 * content family 24/25/30/..) and a select flag (chan+0x8f4). apl_bdv sets them (AVD_SetVideoOutMode /
 * AVD_SetVideoOutModeSelect); vcavsrv never does, so they stay 0 and libavd paces 23.976 pictures as two
 * vsyncs each on a 24 Hz output (12 pictures/s shown, every other picture dropped = the "slow motion" judder).
 *
 * Env (read in vcavsrv): UB820_OUTSEL   select value, default 1 (0 = shim does nothing)
 *                        UB820_OUTMODE  "a,b,c,d" for AVD_SetVideoOutMode, default unset (= only the select flag)
 * Log: /tmp/vcavoutmode.log (one line per call). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
typedef uint32_t u32;
typedef u32 (*play_t)(u32, u32, u32, u32, u32, u32, u32, u32);
typedef u32 (*start_t)(u32, u32, u32, u32, u32, u32, u32, u32, u32, u32);
typedef u32 (*sel_t)(u32, u32);
typedef u32 (*omode_t)(u32, u32, u32, u32, u32);
static void lg(const char* s){
    int fd = open("/tmp/vcavoutmode.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if(fd >= 0){ (void)!write(fd, s, strlen(s)); close(fd); }
}
static void apply(u32 h, const char* where){
    const char* e = getenv("UB820_OUTSEL"); u32 sel = e ? (u32)strtoul(e, 0, 0) : 1;
    if(!sel) return;
    char b[200]; int n;
    const char* m = getenv("UB820_OUTMODE");
    if(m && *m){
        u32 v[4] = {0, 0, 0, 0}; char* p = (char*)m;
        for(int i = 0; i < 4 && *p; i++){ v[i] = (u32)strtoul(p, &p, 0); if(*p == ',') p++; }
        omode_t f = (omode_t)dlsym(RTLD_NEXT, "AVD_SetVideoOutMode");
        u32 r = f ? f(h, v[0], v[1], v[2], v[3]) : 0xdead;
        n = snprintf(b, sizeof b, "%s h=%#x SetVideoOutMode(%u,%u,%u,%u) = %#x\n", where, h, v[0], v[1], v[2], v[3], r);
        if(n > 0) lg(b);
    }
    sel_t s = (sel_t)dlsym(RTLD_NEXT, "AVD_SetVideoOutModeSelect");
    u32 r = s ? s(h, sel) : 0xdead;
    n = snprintf(b, sizeof b, "%s h=%#x SetVideoOutModeSelect(%u) = %#x\n", where, h, sel, r);
    if(n > 0) lg(b);
}
u32 AVD_Start(u32 h, u32 a2, u32 a3, u32 a4, u32 a5, u32 a6, u32 a7, u32 a8, u32 a9, u32 a10){
    start_t real = (start_t)dlsym(RTLD_NEXT, "AVD_Start");
    u32 r = real(h, a2, a3, a4, a5, a6, a7, a8, a9, a10);
    apply(h, "start");
    return r;
}
u32 AVD_Play(u32 h, u32 a2, u32 a3, u32 a4, u32 a5, u32 a6, u32 a7, u32 a8){
    play_t real = (play_t)dlsym(RTLD_NEXT, "AVD_Play");
    apply(h, "play");
    u32 r = real(h, a2, a3, a4, a5, a6, a7, a8);
    apply(h, "play+");
    return r;
}
