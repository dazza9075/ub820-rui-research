// nfsls.c: list an NFS server's exports (what `showmount -e` prints), for the UB820 NAS setup (2026-11-30).
//   nfsls [-t SECS] HOST     one export per line: "<path><TAB><client groups, comma separated>"
// Portmapper GETPORT (100000 v2, TCP 111) for MOUNT v3/TCP (100005), then MOUNTPROC3_EXPORT (proc 5), both ONC RPC
// over TCP with record marking and AUTH_NULL. Read-only: it never mounts anything. Exit 0 = listed (maybe 0 lines),
// 1 = error ("nfsls: <reason>" on stderr). Server strings are untrusted: control bytes and tabs print as '?',
// lengths are capped, the reply is bounds-checked and limited to 1 MiB.
// Build: zig cc -target arm-linux-musleabihf -mcpu=cortex_a53 -O2 -static -s -o nfsls nfsls.c
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int TMO = 8;   // seconds per connect and per read wait
static const char *ERR = "failed";

static long long now_ms(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }

// TCP connect with a deadline; binds a reserved source port first when we are root (some mountds want one)
static int tcp_connect(struct in_addr a, int port){
    int s = socket(AF_INET, SOCK_STREAM, 0); if(s < 0){ ERR = "socket"; return -1; }
    struct sockaddr_in me = {0}; me.sin_family = AF_INET;
    for(int p = 1023; p >= 600; p--){ me.sin_port = htons(p); if(!bind(s, (struct sockaddr *)&me, sizeof me)) break;
        if(errno == EACCES || errno == EPERM) break; }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    struct sockaddr_in sa = {0}; sa.sin_family = AF_INET; sa.sin_port = htons(port); sa.sin_addr = a;
    if(connect(s, (struct sockaddr *)&sa, sizeof sa) < 0){
        if(errno != EINPROGRESS){ ERR = errno == ECONNREFUSED ? "connection refused" : "cannot connect"; close(s); return -1; }
        struct pollfd pf = { s, POLLOUT, 0 };
        if(poll(&pf, 1, TMO * 1000) <= 0){ ERR = "no answer (timeout)"; close(s); return -1; }
        int e = 0; socklen_t l = sizeof e; getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &l);
        if(e){ ERR = e == ECONNREFUSED ? "connection refused" : e == EHOSTUNREACH ? "host unreachable" : "cannot connect"; close(s); return -1; } }
    return s; }

static int wr_all(int s, const uint8_t *b, size_t n){
    long long dl = now_ms() + TMO * 1000LL;
    while(n){ ssize_t w = send(s, b, n, MSG_NOSIGNAL);
        if(w > 0){ b += w; n -= w; continue; }
        if(w < 0 && errno != EAGAIN && errno != EINTR) return -1;
        struct pollfd pf = { s, POLLOUT, 0 }; int left = (int)(dl - now_ms()); if(left <= 0 || poll(&pf, 1, left) <= 0) return -1; }
    return 0; }

static int rd_all(int s, uint8_t *b, size_t n, long long dl){
    while(n){ ssize_t r = recv(s, b, n, 0);
        if(r > 0){ b += r; n -= r; continue; }
        if(r == 0) return -1;
        if(errno != EAGAIN && errno != EINTR) return -1;
        struct pollfd pf = { s, POLLIN, 0 }; int left = (int)(dl - now_ms()); if(left <= 0 || poll(&pf, 1, left) <= 0) return -1; }
    return 0; }

static void put32(uint8_t *p, uint32_t v){ p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static uint32_t get32(const uint8_t *p){ return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// one RPC call over TCP; returns a malloc'd reply body positioned after accept_stat (results), length in *rl
#define MAXREPLY (1 << 20)
static uint8_t *rpc(struct in_addr a, int port, uint32_t prog, uint32_t vers, uint32_t proc, const uint8_t *args, size_t al, size_t *rl){
    int s = tcp_connect(a, port); if(s < 0) return 0;
    uint8_t m[4 + 40 + 64]; uint32_t xid = (uint32_t)(now_ms() ^ getpid() << 16);
    uint32_t h[10] = { xid, 0, 2, prog, vers, proc, 0, 0, 0, 0 };   // CALL, rpcvers 2, AUTH_NULL cred + verf
    if(al > 64){ close(s); ERR = "bad args"; return 0; }
    put32(m, 0x80000000u | (uint32_t)(40 + al)); for(int i = 0; i < 10; i++) put32(m + 4 + 4 * i, h[i]);
    if(al) memcpy(m + 44, args, al);
    if(wr_all(s, m, 44 + al) < 0){ close(s); ERR = "send failed"; return 0; }
    uint8_t *buf = 0; size_t n = 0; long long dl = now_ms() + TMO * 2000LL; int last = 0;
    while(!last){ uint8_t mk[4];
        if(rd_all(s, mk, 4, dl) < 0){ ERR = "no reply (timeout or closed)"; goto bad; }
        uint32_t fl = get32(mk); last = fl >> 31; fl &= 0x7fffffff;
        if(n + fl > MAXREPLY){ ERR = "reply too large"; goto bad; }
        uint8_t *nb = realloc(buf, n + fl + 1); if(!nb){ ERR = "out of memory"; goto bad; } buf = nb;
        if(fl && rd_all(s, buf + n, fl, dl) < 0){ ERR = "short reply"; goto bad; }
        n += fl; }
    close(s); s = -1;
    // xid, REPLY(1), MSG_ACCEPTED(0), verf flavor + opaque, accept_stat
    if(n < 24 || get32(buf) != xid || get32(buf + 4) != 1){ ERR = "bad reply"; goto bad; }
    if(get32(buf + 8) != 0){ ERR = "call rejected (auth)"; goto bad; }
    uint32_t vl = get32(buf + 16); if(vl > 400 || 20 + ((vl + 3) & ~3u) + 4 > n){ ERR = "bad reply"; goto bad; }
    size_t o = 20 + ((vl + 3) & ~3u); uint32_t st = get32(buf + o); o += 4;
    if(st != 0){ ERR = st == 1 ? "program not available" : st == 2 ? "version not supported" : st == 3 ? "procedure not supported" : "call failed"; goto bad; }
    memmove(buf, buf + o, n - o); *rl = n - o; return buf;
bad: if(s >= 0) close(s); free(buf); return 0; }

// XDR reader over the results
typedef struct { const uint8_t *p; size_t n, o; int bad; } X;
static uint32_t xu(X *x){ if(x->o + 4 > x->n){ x->bad = 1; return 0; } uint32_t v = get32(x->p + x->o); x->o += 4; return v; }
static void xs(X *x, char *out, size_t cap){   // string, capped, sanitised
    uint32_t l = xu(x); if(x->bad) return;
    size_t pl = ((size_t)l + 3) & ~(size_t)3; if(l > 4096 || x->o + pl > x->n){ x->bad = 1; return; }
    size_t k = 0; for(uint32_t i = 0; i < l && k + 1 < cap; i++){ uint8_t c = x->p[x->o + i]; out[k++] = (c < 0x20 || c == 0x7f || c == '\t') ? '?' : (char)c; }
    out[k] = 0; x->o += pl; }

int main(int argc, char **argv){
    int ai = 1;
    if(ai + 1 < argc && !strcmp(argv[ai], "-t")){ TMO = atoi(argv[ai + 1]); if(TMO < 1 || TMO > 60) TMO = 8; ai += 2; }
    if(ai >= argc || argv[ai][0] == '-'){ fprintf(stderr, "usage: nfsls [-t SECS] HOST\n"); return 2; }
    struct in_addr a;
    if(!inet_aton(argv[ai], &a)){
        struct addrinfo hi = {0}, *r = 0; hi.ai_family = AF_INET; hi.ai_socktype = SOCK_STREAM;
        if(getaddrinfo(argv[ai], 0, &hi, &r) || !r){ fprintf(stderr, "nfsls: unknown host\n"); return 1; }
        a = ((struct sockaddr_in *)r->ai_addr)->sin_addr; freeaddrinfo(r); }
    uint8_t ga[16]; put32(ga, 100005); put32(ga + 4, 3); put32(ga + 8, 6); put32(ga + 12, 0);
    size_t rl; uint8_t *r = rpc(a, 111, 100000, 2, 3, ga, 16, &rl);
    if(!r){ fprintf(stderr, "nfsls: portmapper (port 111): %s\n", ERR); return 1; }
    uint32_t port = rl >= 4 ? get32(r) : 0; free(r);
    if(!port || port > 65535){ fprintf(stderr, "nfsls: no NFS mount service (v3/TCP) registered on the server\n"); return 1; }
    r = rpc(a, (int)port, 100005, 3, 5, 0, 0, &rl);
    if(!r){ fprintf(stderr, "nfsls: mount service (port %u): %s\n", port, ERR); return 1; }
    X x = { r, rl, 0, 0 }; char dir[1100], g[300]; int ne = 0;
    while(!x.bad && xu(&x) == 1 && !x.bad){
        xs(&x, dir, sizeof dir); if(x.bad) break;
        printf("%s\t", dir); int ng = 0;
        while(!x.bad && xu(&x) == 1 && !x.bad){ xs(&x, g, sizeof g); if(x.bad) break; printf("%s%s", ng++ ? "," : "", g); }
        printf("\n"); if(++ne > 4096) break; }
    free(r);
    if(x.bad){ fprintf(stderr, "nfsls: malformed export list\n"); return 1; }
    return 0; }
