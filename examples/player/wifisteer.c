/* wifisteer: prefer the best 5 GHz access point of the current SSID on the UB820 (2026-11-29).
 *
 * Why: the MT7668 driver is configured with DisRoaming 1 (Panasonic's read-only /lib/firmware/mt7618/wifi.cfg),
 * and wpa_supplicant 2.5 picks and roams by signal level only. On a mesh that shares one SSID over 2.4 and 5 GHz the
 * player can stay on a far node's 2.4 GHz radio forever (~5 MB/s instead of ~30).
 *
 * How: only wpa_supplicant's control socket, RAM only (no Panasonic setting, no conf file is touched):
 *   SCAN / SCAN_RESULTS -> pick a candidate -> BSSID <id> <bssid> + REASSOCIATE -> wait for COMPLETED on it
 *   -> BSSID <id> 00:00:00:00:00:00 (unpin, so a lost AP never strands the player).
 *   On failure: unpin, REASSOCIATE (any AP), blacklist that BSSID in this daemon for 30 min.
 * Policy (same SSID, WPA2-PSK entries only, 5 GHz = freq >= 4900):
 *   on 2.4 GHz -> move to the strongest 5 GHz candidate if it is >= MIN5 dBm (default -78)
 *   on 5 GHz   -> move only if current < WEAK dBm (default -72) and a 5 GHz candidate is >= HYST dB better (default 10)
 * Never scans or moves while ub820play / ffmpeg runs (a scan goes off-channel and stalls the stream).
 *
 * Usage: wifisteer status            current link (no secrets)
 *        wifisteer scan              scan and list candidates of the current SSID with the decision (dry run)
 *        wifisteer once              scan, decide, move if the policy says so
 *        wifisteer move BSSID        move to that BSSID (same SSID), with the safety revert (NOTE: the MT7668 ignores
 *                                    the pin and joins its own choice, tested 2026-11-29; kept for diagnosis)
 *        wifisteer country XX        regulatory hint (wpa_supplicant SET country -> nl80211 REQ_SET_REG)
 *        wifisteer kick 5|2|any      SETBAND 1|2|0 + REASSOCIATE, wait, SETBAND 0 (the driver picks the node)
 *        wifisteer daemon [SECS]     'once' every SECS (default 120) while idle; first pass 20 s after start
 * Env: WS_MIN5, WS_WEAK, WS_HYST (dBm / dB), WS_CTRL (default /tmp/wpa_supplicant_mtk/eth1),
 *      WS_COUNTRY=XX: keep the driver region at XX (checked every pass while idle, before steering). The MT7668 table
 *      only has US NZ DE BL JP 00; US is the one with 5735-5835 MHz (ch 149-165) and stays within UK power limits
 *      (findings/wifi-steering.md). Set from /conf/ub820.wifi_country by ub820boot.sh. Log: stdout.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <dirent.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>

static const char *CTRL = "/tmp/wpa_supplicant_mtk/eth1";
static const char *IFN = "eth1";
static int MIN5 = -78, WEAK = -72, HYST = 10;

static void lg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#include <stdarg.h>
static void lg(const char *fmt, ...){
    char t[32]; time_t now = time(0); strftime(t, sizeof t, "%F %T", localtime(&now));
    va_list a; va_start(a, fmt); printf("%s wifisteer: ", t); vprintf(fmt, a); va_end(a); putchar('\n'); fflush(stdout);
}

/* one request/reply on the control socket; returns reply length or -1 */
static int ctrl(const char *cmd, char *out, int outsz){
    int s = socket(AF_UNIX, SOCK_DGRAM, 0); if(s < 0) return -1;
    struct sockaddr_un me = {.sun_family = AF_UNIX}, to = {.sun_family = AF_UNIX};
    snprintf(me.sun_path, sizeof me.sun_path, "/tmp/wifisteer_%d", getpid()); unlink(me.sun_path);
    if(bind(s, (void *)&me, sizeof me)){ close(s); return -1; }
    snprintf(to.sun_path, sizeof to.sun_path, "%s", CTRL);
    struct timeval tv = {5, 0}; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    int n = -1;
    if(sendto(s, cmd, strlen(cmd), 0, (void *)&to, sizeof to) >= 0){
        for(;;){                                     /* skip unsolicited "<N>..." events, should any arrive */
            n = recv(s, out, outsz - 1, 0);
            if(n > 0 && out[0] == '<') continue;
            break;
        }
    }
    close(s); unlink(me.sun_path);
    if(n < 0) return -1;
    out[n] = 0; return n;
}

/* MT7668 driver command (Android-style SIOCDEVPRIVATE+1, inline 512-byte buffer): SETBAND 0 auto, 1 5 GHz, 2 2.4 GHz */
#include <sys/ioctl.h>
#include <linux/if.h>
#include <linux/sockios.h>
static char *drvcmd(const char *c){                  /* returns the reply text (static) or 0 */
    static struct { char buf[512]; int used_len; int total_len; char pad[3584]; } p; memset(&p, 0, sizeof p);
    snprintf(p.buf, sizeof p.buf, "%s", c); p.used_len = strlen(p.buf); p.total_len = sizeof p.buf;
    struct ifreq r; memset(&r, 0, sizeof r); snprintf(r.ifr_name, IFNAMSIZ, "%s", IFN); r.ifr_data = (void *)&p;
    int s = socket(AF_INET, SOCK_DGRAM, 0); int rc = s < 0 ? -1 : ioctl(s, SIOCDEVPRIVATE + 1, &r); if(s >= 0) close(s);
    if(rc < 0) return 0;
    p.buf[sizeof p.buf - 1] = 0; return p.buf;
}
static int get_country(char cc[3]){               /* driver reply: Country Code: "DE" (0x4544) */
    char *r = drvcmd("GET_COUNTRY"); char *q = r ? strchr(r, '"') : 0;
    if(!q || !q[1] || !q[2]) return -1;
    cc[0] = q[1]; cc[1] = q[2]; cc[2] = 0; return 0;
}
static const char *WANT_CC;                         /* WS_COUNTRY: region to keep (driver table: US NZ DE BL JP 00) */
static void enforce_country(void){
    char cc[3], cmd[32], r[256];
    if(!WANT_CC || get_country(cc)) return;
    if(!strcmp(cc, WANT_CC)) return;
    snprintf(cmd, sizeof cmd, "SET country %s", WANT_CC);
    ctrl(cmd, r, sizeof r); sleep(3);
    char now[3] = "??"; get_country(now);
    lg("region %s -> %s: %s", cc, WANT_CC, strcmp(now, WANT_CC) ? "NOT applied (driver kept it)" : "applied");
}
static int setband(int b){
    /* static and oversized on purpose: for SETBAND 1/2 the driver copies back more than the 520-byte Android layout,
       which gave EFAULT from a stack buffer (tested); the extra bytes land in pad[] */
    static struct { char buf[512]; int used_len; int total_len; char pad[3584]; } p; memset(&p, 0, sizeof p);
    snprintf(p.buf, sizeof p.buf, "SETBAND %d", b); p.used_len = strlen(p.buf); p.total_len = sizeof p.buf;
    struct ifreq r; memset(&r, 0, sizeof r); snprintf(r.ifr_name, IFNAMSIZ, "%s", IFN); r.ifr_data = (void *)&p;
    int s = socket(AF_INET, SOCK_DGRAM, 0); int rc = s < 0 ? -1 : ioctl(s, SIOCDEVPRIVATE + 1, &r); if(s >= 0) close(s);
    if(rc < 0) lg("SETBAND %d failed: %s", b, strerror(errno));
    return rc;
}

typedef struct { char bssid[18], ssid[64], state[24]; int freq, id, level; } link_t;
static int get_status(link_t *L){
    static char b[4096]; memset(L, 0, sizeof *L); L->id = -1;
    if(ctrl("STATUS", b, sizeof b) <= 0) return -1;
    for(char *l = strtok(b, "\n"); l; l = strtok(0, "\n")){
        if(!strncmp(l, "bssid=", 6)) snprintf(L->bssid, sizeof L->bssid, "%s", l + 6);
        else if(!strncmp(l, "ssid=", 5)) snprintf(L->ssid, sizeof L->ssid, "%s", l + 5);
        else if(!strncmp(l, "freq=", 5) && !L->freq) L->freq = atoi(l + 5);
        else if(!strncmp(l, "id=", 3)) L->id = atoi(l + 3);
        else if(!strncmp(l, "wpa_state=", 10)) snprintf(L->state, sizeof L->state, "%s", l + 10);
    }
    if(ctrl("SIGNAL_POLL", b, sizeof b) > 0){ char *p = strstr(b, "RSSI="); if(p) L->level = atoi(p + 5); }
    return 0;
}

/* candidate list from SCAN_RESULTS (this MTK build has an extra "phy protocol" column: split on tabs, keep empties) */
typedef struct { char bssid[18]; int freq, level; } cand_t;
static cand_t C[64]; static int NC;
static struct { char bssid[18]; time_t until; } BL[16]; static int NBL;
static int blacklisted(const char *b){ time_t now = time(0); for(int i = 0; i < NBL; i++) if(BL[i].until > now && !strcmp(BL[i].bssid, b)) return 1; return 0; }
static void blacklist(const char *b){ int i = NBL < 16 ? NBL++ : 0; snprintf(BL[i].bssid, sizeof BL[i].bssid, "%s", b); BL[i].until = time(0) + 1800; }

static int scan(const char *ssid, int fresh){
    static char b[32768]; NC = 0;
    if(fresh){
        if(ctrl("SCAN", b, sizeof b) <= 0) return -1;
        sleep(7);                                    /* full 2.4 + 5 GHz pass incl. DFS passive channels */
    }
    if(ctrl("SCAN_RESULTS", b, sizeof b) <= 0) return -1;
    char *save = 0;
    for(char *l = strtok_r(b, "\n", &save); l; l = strtok_r(0, "\n", &save)){
        char *f[8]; int nf = 0; char *p = l;
        while(nf < 8){ f[nf++] = p; char *t = strchr(p, '\t'); if(!t) break; *t = 0; p = t + 1; }
        if(nf < 5 || strlen(f[0]) != 17) continue;   /* header or junk */
        const char *fssid = f[nf - 1], *flags = f[nf - 2];
        if(strcmp(fssid, ssid) || !strstr(flags, "WPA2-PSK")) continue;
        if(NC < 64){ snprintf(C[NC].bssid, 18, "%s", f[0]); C[NC].freq = atoi(f[1]); C[NC].level = atoi(f[2]); NC++; }
    }
    return NC;
}

static int busy(void){                               /* playback running? */
    DIR *d = opendir("/proc"); if(!d) return 0;
    struct dirent *e; char p[64], c[64]; int hit = 0;
    while(!hit && (e = readdir(d))){
        if(e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        snprintf(p, sizeof p, "/proc/%s/comm", e->d_name);
        FILE *f = fopen(p, "r"); if(!f) continue;
        if(fgets(c, sizeof c, f)){ c[strcspn(c, "\n")] = 0; if(!strcmp(c, "ub820play") || !strcmp(c, "ffmpeg")) hit = 1; }
        fclose(f);
    }
    closedir(d); return hit;
}

static int VERBOSE;
static int wait_completed(const char *want, int secs, link_t *L){
    char last[64] = "";
    for(int i = 0; i < secs * 2; i++){
        usleep(500000);
        if(get_status(L)) continue;
        if(VERBOSE){ char now[64]; snprintf(now, sizeof now, "%s %s", L->state, L->bssid);
            if(strcmp(now, last)){ lg("  t+%.1fs %s %d MHz", (i + 1) / 2.0, now, L->freq); snprintf(last, sizeof last, "%s", now); } }
        if(!strcmp(L->state, "COMPLETED") && (!want || !strcasecmp(L->bssid, want))) return 0;
    }
    return -1;
}

static int move_to(const link_t *cur, const char *bssid){
    char cmd[96], r[256]; link_t L;
    if(cur->id < 0){ lg("no network id, not moving"); return -1; }
    lg("moving %s (%d MHz, %d dBm) -> %s", cur->bssid, cur->freq, cur->level, bssid);
    snprintf(cmd, sizeof cmd, "BSSID %d %s", cur->id, bssid);
    if(ctrl(cmd, r, sizeof r) <= 0 || strncmp(r, "OK", 2)){ lg("BSSID pin refused"); return -1; }
    ctrl("REASSOCIATE", r, sizeof r);
    int ok = wait_completed(bssid, 20, &L) == 0;
    snprintf(cmd, sizeof cmd, "BSSID %d 00:00:00:00:00:00", cur->id);
    ctrl(cmd, r, sizeof r);                          /* always unpin */
    if(ok){ lg("moved: now %s %d MHz %d dBm", L.bssid, L.freq, L.level); return 0; }
    lg("move to %s FAILED; unpinned, reconnecting to any AP; blacklisted 30 min", bssid);
    blacklist(bssid);
    ctrl("REASSOCIATE", r, sizeof r);
    if(wait_completed(0, 40, &L) == 0) lg("reconnected: %s %d MHz %d dBm", L.bssid, L.freq, L.level);
    else lg("still not connected after 40 s (wpa_supplicant keeps trying on its own)");
    return -1;
}

/* kick: limit the driver to a band (1 = 5 GHz, 2 = 2.4 GHz), reassociate and let the driver pick the best node there,
   then ALWAYS restore SETBAND 0 so a later reconnect can still fall back to any band. */
static int kick(int band){
    link_t L; char r[256];
    int want5 = band == 1;
    lg("kick: SETBAND %d + REASSOCIATE", band);
    if(setband(band) < 0) return -1;
    ctrl("REASSOCIATE", r, sizeof r);
    int ok = 0;
    for(int i = 0; i < 50; i++){                     /* up to 25 s */
        usleep(500000);
        if(get_status(&L) || strcmp(L.state, "COMPLETED")) continue;
        if(band == 0 || (want5 ? L.freq >= 4900 : L.freq < 4900)){ ok = 1; break; }
    }
    setband(0);
    if(ok){ lg("kick: now %s %d MHz %d dBm (band back to auto)", L.bssid, L.freq, L.level); return 0; }
    lg("kick: no %s link within 25 s; band back to auto, reconnecting to any AP", want5 ? "5 GHz" : "2.4 GHz");
    ctrl("REASSOCIATE", r, sizeof r);
    if(wait_completed(0, 40, &L) == 0) lg("reconnected: %s %d MHz %d dBm", L.bssid, L.freq, L.level);
    else lg("still not connected after 40 s (wpa_supplicant keeps trying on its own)");
    return -1;
}

/* decide; returns index into C or -1. why gets a one-line reason. */
static int decide(const link_t *L, char *why, int whysz){
    int best = -1;
    for(int i = 0; i < NC; i++){
        if(C[i].freq < 4900 || blacklisted(C[i].bssid) || !strcasecmp(C[i].bssid, L->bssid)) continue;
        if(best < 0 || C[i].level > C[best].level) best = i;
    }
    if(L->freq >= 4900){
        if(L->level >= WEAK){ snprintf(why, whysz, "on 5 GHz at %d dBm (>= %d): stay", L->level, WEAK); return -1; }
        if(best >= 0 && C[best].level >= L->level + HYST){ snprintf(why, whysz, "5 GHz %d dBm is weak, %s is %d dB better", L->level, C[best].bssid, C[best].level - L->level); return best; }
        snprintf(why, whysz, "on 5 GHz at %d dBm, no 5 GHz node >= %d dB better: stay", L->level, HYST); return -1;
    }
    if(best >= 0 && C[best].level >= MIN5){ snprintf(why, whysz, "on 2.4 GHz; 5 GHz %s at %d dBm (>= %d)", C[best].bssid, C[best].level, MIN5); return best; }
    snprintf(why, whysz, "on 2.4 GHz; no usable 5 GHz node (best %d dBm, need >= %d): stay", best >= 0 ? C[best].level : -999, MIN5); return -1;
}

static int once(int dry){
    link_t L; char why[160];
    if(get_status(&L) || strcmp(L.state, "COMPLETED")){ lg("not connected (state %s), leaving it to wpa_supplicant", L.state); return 1; }
    if(!dry && busy()){ lg("playback running, skipped"); return 0; }
    if(!dry) enforce_country();                      /* wld sets DE at boot; re-apply ours while idle */
    if(!dry && L.freq >= 4900 && L.level >= WEAK) return 0;   /* healthy 5 GHz: no scan, no log (daemon stays quiet) */
    if(scan(L.ssid, 1) < 0){ lg("scan failed"); return 1; }
    if(get_status(&L)) return 1;
    int i = decide(&L, why, sizeof why);
    if(dry){
        printf("current %s %d MHz %d dBm (%s)\n", L.bssid, L.freq, L.level, L.state);
        for(int k = 0; k < NC; k++) printf("  %s %5d MHz %4d dBm%s%s\n", C[k].bssid, C[k].freq, C[k].level,
            !strcasecmp(C[k].bssid, L.bssid) ? "  <- current" : "", blacklisted(C[k].bssid) ? "  (blacklisted)" : "");
        printf("decision: %s%s\n", why, i >= 0 ? " -> would move" : "");
        return 0;
    }
    if(i < 0){ lg("%s", why); return 0; }
    if(busy()){ lg("playback started meanwhile, not moving"); return 0; }
    lg("%s", why);
    return kick(1) ? 1 : 0;                          /* the MT7668 ignores BSSID pins (tested), so steer by band */
}

int main(int argc, char **argv){
    if(getenv("WS_CTRL")) CTRL = getenv("WS_CTRL");
    if(getenv("WS_MIN5")) MIN5 = atoi(getenv("WS_MIN5"));
    if(getenv("WS_WEAK")) WEAK = atoi(getenv("WS_WEAK"));
    if(getenv("WS_HYST")) HYST = atoi(getenv("WS_HYST"));
    if(getenv("WS_COUNTRY") && strlen(getenv("WS_COUNTRY")) == 2) WANT_CC = getenv("WS_COUNTRY");
    VERBOSE = getenv("WS_VERBOSE") != 0;
    const char *m = argc > 1 ? argv[1] : "status";
    if(!strcmp(m, "status")){
        link_t L; if(get_status(&L)){ puts("no reply from wpa_supplicant"); return 1; }
        printf("state %s bssid %s freq %d MHz (%s) signal %d dBm\n", L.state, L.bssid, L.freq, L.freq >= 4900 ? "5 GHz" : "2.4 GHz", L.level);
        return 0;
    }
    if(!strcmp(m, "scan")) return once(1);
    if(!strcmp(m, "once")) return once(0);
    if(!strcmp(m, "move") && argc > 2){
        link_t L; if(get_status(&L)) return 1;
        if(busy()){ lg("playback running, refusing"); return 1; }
        if(scan(L.ssid, 0) < 0) return 1;
        int ok = 0; for(int i = 0; i < NC; i++) if(!strcasecmp(C[i].bssid, argv[2])) ok = 1;
        if(!ok){ lg("%s is not a WPA2 BSS of '%s' in the last scan", argv[2], L.ssid); return 1; }
        return move_to(&L, argv[2]) ? 1 : 0;
    }
    if(!strcmp(m, "band") && argc > 2) return setband(atoi(argv[2])) < 0;
    if(!strcmp(m, "country") && argc > 2){           /* regulatory hint via wpa_supplicant (nl80211 REQ_SET_REG), RAM only */
        const char *c = argv[2];
        if(strlen(c) != 2 || c[0] < 'A' || c[0] > 'Z' || c[1] < 'A' || c[1] > 'Z'){ fprintf(stderr, "country: two capital letters\n"); return 2; }
        char cmd[32], r[256]; snprintf(cmd, sizeof cmd, "SET country %s", c);
        int n = ctrl(cmd, r, sizeof r); lg("SET country %s -> %s", c, n > 0 ? r : "(no reply)");
        return n > 0 && !strncmp(r, "OK", 2) ? 0 : 1;
    }
    if(!strcmp(m, "kick") && argc > 2){
        if(busy()){ lg("playback running, refusing"); return 1; }
        int b = !strcmp(argv[2], "5") ? 1 : !strcmp(argv[2], "2") ? 2 : 0; return kick(b) ? 1 : 0;
    }
    if(!strcmp(m, "daemon")){
        int every = argc > 2 ? atoi(argv[2]) : 120; if(every < 30) every = 30;
        lg("daemon: every %d s, MIN5 %d, WEAK %d, HYST %d, region %s", every, MIN5, WEAK, HYST, WANT_CC ? WANT_CC : "(not managed)");
        sleep(20);
        for(;;){ once(0); sleep(every); }
    }
    fprintf(stderr, "usage: wifisteer status|scan|once|move BSSID|kick 5|2|any|daemon [SECS]\n"); return 2;
}
