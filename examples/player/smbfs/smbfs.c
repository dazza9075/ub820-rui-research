// smbfs: read-only SMB2/3 share as a FUSE mount, for the UB820 (kernel CIFS is SMB1-only).
// Speaks the /dev/fuse protocol directly (no libfuse); SMB via libsmb2 (sync API, single thread).
//   smbfs [-c CONF] [-n IDX] [-H HOST] SHARE MOUNTPOINT
//   smbfs [-c CONF] [-n IDX] --list-shares        (2026-11-29: print the disk shares the account can see, one per line)
// CONF (default /conf/ub820media.conf): shell-style lines. Server 1 = NAS_HOST= NAS_USER= NAS_PASS= (the original
// single-server keys); server N >= 2 = NASN_HOST= NASN_USER= NASN_PASS= (-n N). The password is never logged or
// taken from the command line. Everything that would write returns EROFS.
// Build: see build.sh (zig cc -target arm-linux-gnueabihf.2.20, static libsmb2).
#define _GNU_SOURCE
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <linux/fuse.h>
#include <ucontext.h>
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

static int g_log = 2;
static void lg(const char *fmt, ...){
    char b[512]; va_list ap; va_start(ap, fmt);
    time_t t = time(0); struct tm tm; localtime_r(&t, &tm);
    int n = snprintf(b, sizeof b, "%02d:%02d:%02d ", tm.tm_hour, tm.tm_min, tm.tm_sec);
    n += vsnprintf(b + n, sizeof b - n - 1, fmt, ap); va_end(ap);
    if(n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n'; (void)!write(g_log, b, n);
}

/* ---- config ---- */
static char C_host[128], C_user[128], C_pass[256];
static void conf_val(char *dst, size_t cap, const char *v){
    size_t n = strlen(v); while(n && (v[n-1] == '\n' || v[n-1] == '\r' || v[n-1] == ' ')) n--;
    if(n >= 2 && (v[0] == '"' || v[0] == '\'') && v[n-1] == v[0]){ v++; n -= 2; }
    if(n >= cap) n = cap - 1; memcpy(dst, v, n); dst[n] = 0;
}
static int conf_load(const char *path, int idx){
    char pfx[16]; if(idx <= 1) snprintf(pfx, sizeof pfx, "NAS_"); else snprintf(pfx, sizeof pfx, "NAS%d_", idx);
    size_t pl = strlen(pfx);
    int fd = open(path, O_RDONLY | O_CLOEXEC); if(fd < 0) return -1;      /* no stdio (see build notes) */
    static char all[8192]; ssize_t n = read(fd, all, sizeof all - 1); close(fd);
    if(n < 0) return -1; all[n] = 0;
    for(char *line = strtok(all, "\n"); line; line = strtok(0, "\n")){
        char *p = line; while(*p == ' ' || *p == '\t') p++;
        if(*p == '#') continue;
        if(strncmp(p, pfx, pl)) continue;
        p += pl;
        if(!strncmp(p, "HOST=", 5)) conf_val(C_host, sizeof C_host, p + 5);
        else if(!strncmp(p, "USER=", 5)) conf_val(C_user, sizeof C_user, p + 5);
        else if(!strncmp(p, "PASS=", 5)) conf_val(C_pass, sizeof C_pass, p + 5);
    }
    return 0;
}

/* ---- SMB connection (reconnects on failure) ---- */
static struct smb2_context *S; static unsigned S_gen; static const char *g_share;
static void smb_drop(void){ if(S){ smb2_destroy_context(S); S = 0; } }
static int smb_up(void){
    if(S) return 0;
    S = smb2_init_context(); if(!S) return -ENOMEM;
    smb2_set_security_mode(S, SMB2_NEGOTIATE_SIGNING_ENABLED);
    smb2_set_version(S, SMB2_VERSION_ANY);
    smb2_set_user(S, C_user); smb2_set_password(S, C_pass);
    smb2_set_timeout(S, 15);
    if(smb2_connect_share(S, C_host, g_share, C_user) < 0){
        lg("connect %s/%s failed: %s", C_host, g_share, smb2_get_error(S)); smb_drop(); return -EIO; }
    S_gen++; lg("connected to %s/%s (session %u, max read %u)", C_host, g_share, S_gen, smb2_get_max_read_size(S));
    return 0;
}
/* errors that mean "the file isn't there", not "the connection is broken" */
static int benign(int e){ return e == -ENOENT || e == -ENOTDIR || e == -EACCES || e == -EPERM || e == -EISDIR || e == -EINVAL; }

/* ---- nodes: nodeid <-> path, with cached attributes ---- */
typedef struct { char *path; uint32_t hnext; int have; struct smb2_stat_64 st; time_t t; } node;
static node *N; static uint32_t NN, NCAP; static uint32_t H[65536];
static uint32_t hpath(const char *s){ uint32_t h = 2166136261u; while(*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h & 65535; }
static uint32_t node_find(const char *p){ for(uint32_t i = H[hpath(p)]; i; i = N[i].hnext) if(!strcmp(N[i].path, p)) return i; return 0; }
static uint32_t node_get(const char *p){
    uint32_t i = node_find(p); if(i) return i;
    if(NN + 1 >= NCAP){ NCAP = NCAP ? NCAP * 2 : 1024; N = realloc(N, NCAP * sizeof *N); }
    i = ++NN; memset(&N[i], 0, sizeof N[i]); N[i].path = strdup(p);
    uint32_t h = hpath(p); N[i].hnext = H[h]; H[h] = i; return i;
}
static void child_path(char *out, size_t cap, uint32_t parent, const char *name){
    const char *pp = N[parent].path;
    if(*pp) snprintf(out, cap, "%s/%s", pp, name); else snprintf(out, cap, "%s", name);
}
#define ATTR_TTL 60
static int node_stat(uint32_t id){
    if(N[id].have && time(0) - N[id].t < ATTR_TTL) return 0;
    for(int tries = 0; tries < 2; tries++){
        int r = smb_up(); if(r) return r;
        r = smb2_stat(S, N[id].path, &N[id].st);
        if(r == 0){ N[id].have = 1; N[id].t = time(0); return 0; }
        if(benign(r)) return r;
        lg("stat '%s': %s; reconnecting", N[id].path, smb2_get_error(S)); smb_drop();
    }
    return -EIO;
}
static void fill_attr(struct fuse_attr *a, uint32_t id){
    const struct smb2_stat_64 *st = &N[id].st; memset(a, 0, sizeof *a);
    int dir = st->smb2_type == SMB2_TYPE_DIRECTORY;
    a->ino = id; a->size = dir ? 0 : st->smb2_size; a->blocks = (a->size + 511) / 512;
    a->atime = st->smb2_atime; a->mtime = st->smb2_mtime; a->ctime = st->smb2_ctime;
    a->mode = dir ? (S_IFDIR | 0555) : (S_IFREG | 0444); a->nlink = dir ? 2 : 1; a->blksize = 131072;
}

/* ---- open files with a read-ahead window ---- */
#define WIN_SEQ  (4u << 20)          /* sequential miss: fetch 4 MiB */
#define WIN_RAND (256u << 10)        /* random miss (index/cues reads): 256 KiB */
typedef struct { char *path; struct smb2fh *fh; unsigned gen; uint64_t size;
                 uint8_t *buf; uint64_t boff; uint32_t blen; uint64_t last_end; } ofile;
static int of_reopen(ofile *f){
    int r = smb_up(); if(r) return r;
    if(f->fh && f->gen == S_gen) return 0;
    f->fh = smb2_open(S, f->path, O_RDONLY);
    if(!f->fh){ lg("open '%s': %s", f->path, smb2_get_error(S)); return -EIO; }
    f->gen = S_gen; return 0;
}
static int of_fill(ofile *f, uint64_t off, uint32_t want){
    if(off >= f->size){ f->boff = off; f->blen = 0; return 0; }
    if(off + want > f->size) want = (uint32_t)(f->size - off);
    uint32_t got = 0;
    for(int tries = 0; tries < 2 && got < want; ){
        int r = of_reopen(f); if(r){ tries++; smb_drop(); continue; }
        uint32_t mr = smb2_get_max_read_size(S); if(mr < 65536) mr = 65536; if(mr > (1u << 20)) mr = 1u << 20;
        uint32_t n = want - got; if(n > mr) n = mr;
        r = smb2_pread(S, f->fh, f->buf + got, n, off + got);
        if(r > 0){ got += r; continue; }
        if(r == 0) break;                                  /* EOF */
        lg("read '%s' @%llu: %s; reconnecting", f->path, (unsigned long long)(off + got), smb2_get_error(S));
        smb_drop(); f->fh = 0; tries++;
    }
    f->boff = off; f->blen = got;
    return got || want == 0 ? 0 : -EIO;
}

/* ---- FUSE plumbing ---- */
static int F = -1;
static void reply(uint64_t unique, int err, const void *p, size_t n){
    struct fuse_out_header h = { .len = sizeof h + (err ? 0 : n), .error = err, .unique = unique };
    struct iovec v[2] = { { &h, sizeof h }, { (void *)p, err ? 0 : n } };
    if(writev(F, v, err || !n ? 1 : 2) < 0 && errno != ENOENT) lg("reply write: %d", errno);
}
static void reply_entry(uint64_t u, uint32_t id){
    struct fuse_entry_out e; memset(&e, 0, sizeof e);
    e.nodeid = id; e.entry_valid = ATTR_TTL; e.attr_valid = ATTR_TTL; fill_attr(&e.attr, id);
    reply(u, 0, &e, sizeof e);
}
typedef struct { char **names; uint32_t *ids; uint8_t *isdir; uint32_t n; } dirlist;

static void handle(const uint8_t *req, size_t len){
    const struct fuse_in_header *ih = (const void *)req; const uint8_t *arg = req + sizeof *ih;
    uint64_t u = ih->unique; uint32_t nid = (uint32_t)ih->nodeid;
    if(ih->opcode != FUSE_INIT && ih->opcode != FUSE_FORGET && ih->opcode != FUSE_BATCH_FORGET &&
       ih->opcode != FUSE_INTERRUPT && ih->opcode != FUSE_DESTROY && (nid == 0 || nid > NN)){ reply(u, -ESTALE, 0, 0); return; }
    switch(ih->opcode){
    case FUSE_INIT: {
        const struct fuse_init_in *in = (const void *)arg;
        struct fuse_init_out o; memset(&o, 0, sizeof o);
        o.major = FUSE_KERNEL_VERSION; o.minor = in->minor < 23 ? in->minor : 23;
        o.max_readahead = in->max_readahead; o.flags = in->flags & FUSE_ASYNC_READ;
        o.max_background = 16; o.congestion_threshold = 12; o.max_write = 4096; o.time_gran = 1;
        lg("fuse init: kernel %u.%u, readahead %u", in->major, in->minor, in->max_readahead);
        reply(u, 0, &o, sizeof o); return; }
    case FUSE_DESTROY: reply(u, 0, 0, 0); exit(0);
    case FUSE_FORGET: case FUSE_BATCH_FORGET: case FUSE_INTERRUPT: return;   /* no reply */
    case FUSE_LOOKUP: {
        char p[4096]; child_path(p, sizeof p, nid, (const char *)arg);
        uint32_t id = node_find(p); int r;
        if(!id){ struct smb2_stat_64 st; r = smb_up(); if(!r) r = smb2_stat(S, p, &st);
                 if(r && !benign(r)){ smb_drop(); r = smb_up(); if(!r) r = smb2_stat(S, p, &st); }
                 if(r){ reply(u, benign(r) ? -ENOENT : -EIO, 0, 0); return; }
                 id = node_get(p); N[id].st = st; N[id].have = 1; N[id].t = time(0); }
        else if((r = node_stat(id))){ reply(u, benign(r) ? -ENOENT : r, 0, 0); return; }
        reply_entry(u, id); return; }
    case FUSE_GETATTR: {
        int r = node_stat(nid); if(r){ reply(u, benign(r) ? -ENOENT : r, 0, 0); return; }
        struct fuse_attr_out o; memset(&o, 0, sizeof o); o.attr_valid = ATTR_TTL; fill_attr(&o.attr, nid);
        reply(u, 0, &o, sizeof o); return; }
    case FUSE_OPENDIR: {
        dirlist *d = calloc(1, sizeof *d); struct smb2dir *dh = 0;
        for(int t = 0; t < 2 && !dh; t++){ if(smb_up()) break; dh = smb2_opendir(S, N[nid].path); if(!dh) smb_drop(); }
        if(!dh){ free(d); reply(u, -EIO, 0, 0); return; }
        uint32_t cap = 0; struct smb2dirent *de;
        while((de = smb2_readdir(S, dh))){
            if(!strcmp(de->name, ".") || !strcmp(de->name, "..")) continue;
            if(d->n == cap){ cap = cap ? cap * 2 : 64; d->names = realloc(d->names, cap * sizeof *d->names);
                             d->ids = realloc(d->ids, cap * sizeof *d->ids); d->isdir = realloc(d->isdir, cap); }
            char p[4096]; child_path(p, sizeof p, nid, de->name);
            uint32_t id = node_get(p); N[id].st = de->st; N[id].have = 1; N[id].t = time(0);
            d->names[d->n] = strdup(de->name); d->ids[d->n] = id; d->isdir[d->n] = de->st.smb2_type == SMB2_TYPE_DIRECTORY; d->n++;
        }
        smb2_closedir(S, dh);
        struct fuse_open_out o; memset(&o, 0, sizeof o); o.fh = (uint64_t)(uintptr_t)d;
        reply(u, 0, &o, sizeof o); return; }
    case FUSE_READDIR: {
        const struct fuse_read_in *in = (const void *)arg; dirlist *d = (dirlist *)(uintptr_t)in->fh;
        static uint8_t out[131072]; size_t n = 0, cap = in->size < sizeof out ? in->size : sizeof out;
        for(uint64_t i = in->offset; i < d->n; i++){
            size_t nl = strlen(d->names[i]), rec = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + nl);
            if(n + rec > cap) break;
            struct fuse_dirent *e = (void *)(out + n); memset(e, 0, rec);
            e->ino = d->ids[i]; e->off = i + 1; e->namelen = nl; e->type = d->isdir[i] ? 4 : 8; memcpy(e->name, d->names[i], nl);
            n += rec;
        }
        reply(u, 0, out, n); return; }
    case FUSE_RELEASEDIR: {
        const struct fuse_release_in *in = (const void *)arg; dirlist *d = (dirlist *)(uintptr_t)in->fh;
        for(uint32_t i = 0; i < d->n; i++) free(d->names[i]);
        free(d->names); free(d->ids); free(d->isdir); free(d); reply(u, 0, 0, 0); return; }
    case FUSE_OPEN: {
        const struct fuse_open_in *in = (const void *)arg;
        if((in->flags & O_ACCMODE) != O_RDONLY || (in->flags & O_TRUNC)){ reply(u, -EROFS, 0, 0); return; }
        int r = node_stat(nid); if(r){ reply(u, benign(r) ? -ENOENT : r, 0, 0); return; }
        ofile *f = calloc(1, sizeof *f); f->path = strdup(N[nid].path); f->size = N[nid].st.smb2_size;
        f->buf = malloc(WIN_SEQ); f->last_end = (uint64_t)-1;
        if(!f->buf || (r = of_reopen(f))){ free(f->buf); free(f->path); free(f); reply(u, r ? r : -ENOMEM, 0, 0); return; }
        struct fuse_open_out o; memset(&o, 0, sizeof o); o.fh = (uint64_t)(uintptr_t)f; o.open_flags = FOPEN_KEEP_CACHE;
        reply(u, 0, &o, sizeof o); return; }
    case FUSE_READ: {
        const struct fuse_read_in *in = (const void *)arg; ofile *f = (ofile *)(uintptr_t)in->fh;
        uint64_t off = in->offset; uint32_t sz = in->size;
        if(off >= f->size){ reply(u, 0, 0, 0); return; }
        if(off + sz > f->size) sz = (uint32_t)(f->size - off);
        if(off < f->boff || off + sz > f->boff + f->blen){
            uint32_t win = (f->blen && off >= f->boff && off <= f->boff + f->blen + WIN_SEQ) || off == f->last_end ? WIN_SEQ : WIN_RAND;
            if(win < sz) win = sz;
            int r = of_fill(f, off, win); if(r){ reply(u, r, 0, 0); return; }
            if(sz > f->blen) sz = f->blen;
        }
        f->last_end = off + sz;
        reply(u, 0, f->buf + (off - f->boff), sz); return; }
    case FUSE_RELEASE: {
        const struct fuse_release_in *in = (const void *)arg; ofile *f = (ofile *)(uintptr_t)in->fh;
        if(S && f->fh && f->gen == S_gen) smb2_close(S, f->fh);
        free(f->buf); free(f->path); free(f); reply(u, 0, 0, 0); return; }
    case FUSE_FLUSH: reply(u, 0, 0, 0); return;
    case FUSE_ACCESS: { const struct fuse_access_in *in = (const void *)arg;
        reply(u, (in->mask & W_OK) ? -EROFS : 0, 0, 0); return; }
    case FUSE_STATFS: { struct fuse_statfs_out o; memset(&o, 0, sizeof o);
        o.st.bsize = o.st.frsize = 131072; o.st.namelen = 255; reply(u, 0, &o, sizeof o); return; }
    case FUSE_SETATTR: case FUSE_MKNOD: case FUSE_MKDIR: case FUSE_UNLINK: case FUSE_RMDIR: case FUSE_RENAME:
    case FUSE_LINK: case FUSE_SYMLINK: case FUSE_WRITE: case FUSE_CREATE: case FUSE_SETXATTR: case FUSE_REMOVEXATTR:
    case FUSE_FALLOCATE: case FUSE_RENAME2:
        reply(u, -EROFS, 0, 0); return;
    default: reply(u, -ENOSYS, 0, 0); return;
    }
    (void)len;
}

/* ---- --list-shares: IPC$ + srvsvc NetShareEnumAll (level 1); disk shares only, hidden/$ shares skipped ---- */
#include <smb2/libsmb2-share-enum.h>
#include <smb2/libsmb2-raw.h>
static int list_shares(void){
    struct smb2_context *c = smb2_init_context(); if(!c){ lg("no memory"); return 1; }
    smb2_set_security_mode(c, SMB2_NEGOTIATE_SIGNING_ENABLED); smb2_set_version(c, SMB2_VERSION_ANY);
    smb2_set_user(c, C_user); smb2_set_password(c, C_pass); smb2_set_timeout(c, 15);
    if(smb2_connect_share(c, C_host, "IPC$", C_user) < 0){
        lg("connect %s/IPC$ failed: %s", C_host, smb2_get_error(c)); smb2_destroy_context(c); return 1; }
    struct smb2_share_enum_reply *rep = smb2_share_enum_sync(c, SMB2_SHARE_INFO_1);
    if(!rep){ lg("share list from %s failed: %s", C_host, smb2_get_error(c)); smb2_destroy_context(c); return 1; }
    for(uint32_t i = 0; i < rep->entries_read; i++){
        const struct smb2_share_info_1 *e = &rep->share_info.info_1[i];
        if(!e->netname || (e->type & 3) != SMB2_SHARE_TYPE_DISKTREE || (e->type & SMB2_SHARE_TYPE_HIDDEN)) continue;
        size_t n = strlen(e->netname); if(!n || e->netname[n-1] == '$') continue;
        char b[300]; int m = snprintf(b, sizeof b, "%s\n", e->netname); if(m > 0 && m < (int)sizeof b) (void)!write(1, b, m);
    }
    smb2_free_data(c, rep); smb2_disconnect_share(c); smb2_destroy_context(c); return 0;
}

static void on_segv(int sig, siginfo_t *si, void *uc){
    char b[128]; ucontext_t *c = uc;
    int n = snprintf(b, sizeof b, "smbfs: signal %d at pc=%#lx lr=%#lx addr=%p\n", sig,
                     (unsigned long)c->uc_mcontext.arm_pc, (unsigned long)c->uc_mcontext.arm_lr, si->si_addr);
    (void)!write(2, b, n); _exit(128 + sig);
}
int main(int argc, char **argv){
    { struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_segv; sa.sa_flags = SA_SIGINFO;
      sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0); sigaction(SIGILL, &sa, 0); }
    const char *conf = "/conf/ub820media.conf", *host = 0; int ai = 1, idx = 1, lsmode = 0;
    while(ai < argc && argv[ai][0] == '-'){
        if(!strcmp(argv[ai], "-c") && ai + 1 < argc){ conf = argv[ai + 1]; ai += 2; }
        else if(!strcmp(argv[ai], "-n") && ai + 1 < argc){ idx = atoi(argv[ai + 1]); ai += 2; if(idx < 1 || idx > 9){ lg("-n: 1..9"); return 2; } }
        else if(!strcmp(argv[ai], "--list-shares")){ lsmode = 1; ai++; }
        else if(!strcmp(argv[ai], "-H") && ai + 1 < argc){ host = argv[ai + 1]; ai += 2; }
        else break;
    }
    if(argc - ai != (lsmode ? 0 : 2)){ lg("usage: smbfs [-c CONF] [-n IDX] [-H HOST] SHARE MOUNTPOINT | --list-shares"); return 2; }
    if(conf_load(conf, idx) < 0){ lg("cannot read %s", conf); return 1; }
    if(host) snprintf(C_host, sizeof C_host, "%s", host);
    if(!*C_host || !*C_user){ lg("%s: server %d host/user missing", conf, idx); return 1; }
    signal(SIGPIPE, SIG_IGN);
    if(lsmode) return list_shares();
    (void)!write(2, "smbfs: start\n", 13);
    g_share = argv[ai]; const char *mnt = argv[ai + 1];
    if(smb_up() < 0) return 1;                           /* fail fast, before mounting */
    node_get("");                                        /* nodeid 1 = share root */
    if(node_stat(1)){ lg("cannot stat share root"); return 1; }
    F = open("/dev/fuse", O_RDWR | O_CLOEXEC); if(F < 0){ lg("/dev/fuse: %d", errno); return 1; }
    char opts[256], src[200];
    snprintf(opts, sizeof opts, "fd=%d,rootmode=40000,user_id=0,group_id=0,allow_other,default_permissions,max_read=131072", F);
    snprintf(src, sizeof src, "smbfs#%s/%s", C_host, g_share);
    if(mount(src, mnt, "fuse", MS_RDONLY | MS_NOSUID | MS_NODEV, opts) < 0){ lg("mount %s: %d", mnt, errno); return 1; }
    lg("mounted %s on %s (read-only)", src, mnt);
    pid_t p = fork(); if(p < 0) return 1; if(p > 0) _exit(0);
    setsid(); int dn = open("/dev/null", O_RDWR); if(dn >= 0){ dup2(dn, 0); dup2(dn, 1); }
    static uint8_t buf[(1 << 17) + 8192];
    for(;;){
        ssize_t n = read(F, buf, sizeof buf);
        if(n < 0){ if(errno == EINTR || errno == EAGAIN || errno == ENOENT) continue;
                   if(errno == ENODEV){ lg("unmounted, exiting"); return 0; } lg("fuse read: %d", errno); return 1; }
        if((size_t)n < sizeof(struct fuse_in_header)) continue;
        handle(buf, (size_t)n);
    }
}
