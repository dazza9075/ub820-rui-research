/* netlctl - turn off the Netflix background preload ("suspend", Netflix instant-on) on the DP-UB820.
 *
 * Why: about 2 minutes after boot (once HDMI shows an active, HDCP-ready TV) netlauncher starts apl_netflix hidden
 * ("APL_EV_DATA_FUNC_EXEC_START_STEALTH"), so the NETFLIX button opens fast. It holds 55-74 MB of RAM all the time,
 * which starves Prime Video / YouTube and our player. Without it, the NETFLIX button just cold-starts Netflix.
 *
 * How (netlauncher static RE, findings/netflix-preload.md):
 *   netlauncher -a VC creates its queue 0x90c49200 (module 0xc492) and hands messages from sender 0xc351 (apl_mgr)
 *   to its superior-message handler (0x17cec). kind 1 + func 0x2214 (APL_EV_FUNC_NETFLIX_SUSPEND_DISABLE):
 *     - clears the suspend-enable flag (0x480c4), which the boot preload thread needs and which a hidden Netflix
 *       checks when it settles ("Do delayed disable suspend");
 *     - queues its own internal command 7, netl_stop_netflix_suspend: it stops the hidden Netflix.
 *   Nothing is written to settings or EEPROM on this path. The other path (which forwards the disable to APL_SET)
 *   runs only for one excluded country code. A reboot re-enables the preload: AM sends the enable at boot.
 *
 * Wire format: libev EV_send_message(qid, len, data, sender) -> ioctl(/dev/dtvrec/evk, 0x8909); data u32[9] =
 *   { tg, ty, fs, kind, c, func, r, s, payload0 } (same layout as homerestore's AM messages).
 *
 * Safety gate (unless --force): apl_netflix must be running AND hidden, i.e. /tmp/netl_nf_hidden (made when it goes
 * into suspend) exists and is newer than /tmp/netl_nf_running (made when it comes to the foreground). So a Netflix
 * you are watching is never touched.
 *
 * Build: zig cc -target arm-linux-gnueabihf.2.20 -O2 -s netlctl.c -o netlctl -ldl
 * Run:   LD_LIBRARY_PATH=/usr/dtvrec/lib:/usr/lib:/lib /tmp/netlctl [--status] [--dry-run] [--force]
 * Exit:  0 sent (or status: hidden), 1 usage, 2 gate refused / nothing to do, 3 send error.
 */
#include <dirent.h>
#include <dlfcn.h>
#include <stdint.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define QID_NETL   0x90c49200u   /* netlauncher -a VC: module 0xc492 */
#define MID_AM     50001u        /* 0xc351: apl_mgr, the only "superior" sender netlauncher accepts here */
#define F_SUSPEND_DISABLE 0x2214u
/* no stdio: glibc stdio crashes in zig-built binaries on this box (the other tools write(2) too) */
static void w(const char* s){ write(1, s, strlen(s)); }
static void wx(uint32_t v){ char b[11] = "0x"; for(int i = 0; i < 8; i++) b[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; b[10] = 0; w(b); }
static void wi(int v){ char b[12]; int i = 11; b[i] = 0; int n = v < 0; unsigned u = n ? -v : v; do { b[--i] = '0' + u % 10; u /= 10; } while(u); if(n) b[--i] = '-'; w(b + i); }
typedef int (*ev_send_t)(uint32_t qid, uint32_t len, const void* data, uint32_t sender);

static int proc_running(const char* name){
    DIR* d = opendir("/proc"); struct dirent* e; char p[64], buf[256]; int found = 0;
    if(!d) return -1;
    while(!found && (e = readdir(d))){
        if(e->d_name[0] < '0' || e->d_name[0] > '9' || strlen(e->d_name) > 40) continue;
        strcpy(p, "/proc/"); strcat(p, e->d_name); strcat(p, "/cmdline");
        int fd = open(p, O_RDONLY); if(fd < 0) continue;
        ssize_t n = read(fd, buf, sizeof buf - 1); close(fd); buf[n > 0 ? n : 0] = 0;
        const char* b = strrchr(buf, '/'); b = b ? b + 1 : buf;
        if(!strcmp(b, name)) found = 1;
    }
    closedir(d); return found;
}

int main(int argc, char** argv){
    int dry = 0, force = 0, status = 0;
    for(int i = 1; i < argc; i++){
        if(!strcmp(argv[i], "--dry-run")) dry = 1;
        else if(!strcmp(argv[i], "--force")) force = 1;
        else if(!strcmp(argv[i], "--status")) status = 1;
        else { w("usage: netlctl [--status] [--dry-run] [--force]\n"); return 1; }
    }
    struct stat sh, sr; int hid = stat("/tmp/netl_nf_hidden", &sh) == 0, run = stat("/tmp/netl_nf_running", &sr) == 0;
    int nf = proc_running("apl_netflix");
    int hidden = nf == 1 && hid && (!run || sh.st_mtime >= sr.st_mtime);
    w("apl_netflix "); w(nf == 1 ? "running" : "not running"); w(", hidden marker "); w(hid ? "yes" : "no");
    w(", foreground marker "); w(run ? "yes" : "no"); w(" -> ");
    w(hidden ? "HIDDEN (preloaded)\n" : nf == 1 ? "IN USE\n" : "none\n");
    if(status) return hidden ? 0 : 2;
    if(!force && !hidden){ w("nothing sent: Netflix is not running hidden\n"); return 2; }
    uint32_t data[9] = { 0, 1, 0, 1, 59, F_SUSPEND_DISABLE, 0, 0, 0 };
    w("msg -> qid "); wx(QID_NETL); w(" sender "); wi(MID_AM); w(" kind 1 func "); wx(F_SUSPEND_DISABLE);
    w(" (NETFLIX_SUSPEND_DISABLE)\n");
    if(dry){ w("dry-run: not sent\n"); return 0; }
    void* h = dlopen("libev.so", RTLD_NOW); if(!h) h = dlopen("/usr/dtvrec/lib/libev.so", RTLD_NOW);
    if(!h){ w("dlopen libev.so failed: "); w(dlerror()); w("\n"); return 3; }
    ev_send_t f = (ev_send_t)dlsym(h, "EV_send_message");
    if(!f){ w("dlsym EV_send_message failed\n"); return 3; }
    int r = f(QID_NETL, sizeof data, data, MID_AM);
    w("EV_send_message = "); wi(r); w(r ? " (2 = no such queue)\n" : "\n");
    if(r) return 3;
    w("expect on the console: [NETL]...:APL_EV_FUNC_NETFLIX_SUSPEND_DISABLE / DISABLE<-..., then apl_netflix exits\n");
    return 0;
}
