/* subdump: subtitle extractor for the DP-UB820 native player (ub820run.sh -> ub820sub.sh -> subdump -> subovl).
 *
 * Reads ONE subtitle stream of a media file with the static FFmpeg libraries (install/lib/ *.a: demuxers + the
 * pgssub / dvdsub / subrip / ass / movtext / webvtt decoders), decodes it and appends the cues to a file that
 * subovl tails:
 *   text codecs   -> SRT  (UTF-8; ASS override tags kept, subovl strips them and honours \an7-9)
 *   bitmap codecs -> BSUB (our own append-only cache: one record per display event, palette + RLE indices)
 * Timestamps are film time = packet time - container start_time (the same clock as ub820run.base + pos).
 *
 * Pacing (keeps the NAS/Wi-Fi and the CPU free for the film): starts at --from (seek), reads at most --burst x
 * real time, and never more than --lead seconds ahead of the playhead (ub820play.status pos + ub820run.base).
 * While the player is paused it stops reading once it is --lead ahead.
 * A side file OUT.meta ("from=S upto=E done=0|1 kind=text|bitmap codec=NAME w=W h=H") is rewritten about once a
 * second: every cue starting before `upto` is in OUT. ub820sub.sh uses it to reuse / resume a cache.
 *
 * Usage: subdump --in FILE --track N --out PATH [--from SEC] [--append] [--lead SEC] [--burst X] [--owner PID]
 *                [--status PATH] [--base-file PATH] [--maxmb MB] [--probe] [-v]
 *   --track N   Nth subtitle stream of the file (ffmpeg's 0:s:N)
 *   --append    resume an existing OUT (skip cues before --from); default truncates
 *   --probe     print "kind codec w h" of the track and exit
 * Exit: 0 done (EOF) or stopped (SIGTERM / owner gone), 1 usage, 2 open/stream error, 3 output error, 4 size cap.
 * Logging: write(2) only.
 * Build: ub820-media/ffmpeg-arm/bin/arm-zcc -O2 -s -DNO_GZIP -I install/include subdump.c zlib/{adler32,inffast,inflate,
 *        inftrees,zutil}.c -o subdump install/lib/{libavformat,libavcodec,libswresample,libavutil}.a -lm   (static musl)
 * zlib: the device FFmpeg is built without zlib, so its Matroska demuxer passes zlib-compressed tracks (ContentEncoding,
 * e.g. the DVD subtitle tracks of many MKV rips) through compressed ("Unsupported encoding type"). Packets and codec
 * private data that start with a valid zlib header and inflate cleanly are inflated here.
 * Size cap: a BSUB grows ~12 KB per Blu-ray cue; above --capmb (16) it is compacted to the cues from 60 s before the
 * playhead on (new file renamed over OUT: subovl re-indexes on the inode change) and meta "from" moves up.
 *
 * BSUB format (little endian):
 *   file header 16 bytes: "UBBSUB1\0", u32 version (1), u32 reserved
 *   event (32-byte header): u32 magic 0x56455355 ("USEV"), u32 len (whole event incl. this header, multiple of 4),
 *          f64 t0, f64 t1 (< 0 = until the next event), u16 canvas_w, u16 canvas_h, u16 nrects, u16 flags,
 *          nrects x { u16 x, y, w, h, npal, 0; u32 rlelen; u32 pal[npal] (0xAARRGGBB, straight alpha); u8 rle[rlelen];
 *                     pad to 4 }
 *   rle, row by row: byte c; c < 128 -> c+1 literal indices follow; c >= 128 -> next byte repeated c-126 times.
 *   An event with nrects 0 clears the screen (PGS "end of cue" display set).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include "zlib/zlib.h"         /* inflate only (zlib 1.3.1 sources, built in): MKV zlib ContentEncoding */

static volatile sig_atomic_t g_stop;
static void onsig(int s){ (void)s; g_stop = 1; }
static int g_verbose;
static void lg(const char* fmt, ...){
    char b[1024]; int n = snprintf(b, sizeof b, "[subdump] ");
    va_list ap; va_start(ap, fmt); vsnprintf(b + n, sizeof b - (size_t)n - 2, fmt, ap); va_end(ap);
    size_t l = strlen(b); if(l && b[l-1] != '\n'){ b[l++] = '\n'; b[l] = 0; } (void)!write(2, b, l);
}
static double mono(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static double realnow(void){ struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void nap(double s){ struct timespec t; t.tv_sec = (time_t)s; t.tv_nsec = (long)((s - (double)t.tv_sec) * 1e9); nanosleep(&t, 0); }

static struct { const char *in, *out, *status, *base; int track, append, probe, owner; double from, lead, burst; long maxmb, capmb; } O;

/* ---------------------------------------------------------------------------------------------------- output */
static int g_out = -1; static long long g_outsz; static char g_meta[600], g_metatmp[620];
static double g_upto = -1, g_mfrom; static int g_done, g_bitmap; static const char* g_codec = "?"; static int g_cw, g_ch;
static int wall(int fd, const void* p, size_t n){ const char* c = p; while(n){ ssize_t r = write(fd, c, n); if(r < 0 && errno == EINTR) continue; if(r <= 0) return -1; c += r; n -= (size_t)r; } return 0; }
static void meta_write(void){
    char b[256]; int n = snprintf(b, sizeof b, "from=%.3f upto=%.3f done=%d kind=%s codec=%s w=%d h=%d\n",
                                  g_mfrom, g_upto < O.from ? O.from : g_upto, g_done, g_bitmap ? "bitmap" : "text", g_codec, g_cw, g_ch);
    int fd = open(g_metatmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if(fd < 0) return;
    wall(fd, b, (size_t)n); close(fd); rename(g_metatmp, g_meta);
}
static int out_write(const void* p, size_t n){
    if(O.maxmb > 0 && g_outsz + (long long)n > O.maxmb * 1024LL * 1024){ lg("output reached %ld MB: stopping", O.maxmb); return -2; }
    if(wall(g_out, p, n) < 0){ lg("write %s: %s", O.out, strerror(errno)); return -1; }
    g_outsz += (long long)n; return 0;
}

/* ---------------------------------------------------------------------------------------------------- zlib */
/* inflate buf if it is a complete zlib stream; returns a malloc'd buffer (+64 zero bytes of padding) or 0 */
static uint8_t* zinflate(const uint8_t* in, int n, int* outn){
    if(n < 6 || (in[0] & 0x0f) != 8 || (in[0] >> 4) > 7 || ((in[0] << 8) | in[1]) % 31) return 0;
    size_t cap = (size_t)n * 4 + 1024; uint8_t* o = 0;
    for(int tries = 0; tries < 6; tries++, cap *= 4){
        free(o); o = malloc(cap + 64); if(!o) return 0;
        z_stream z; memset(&z, 0, sizeof z); if(inflateInit(&z) != Z_OK){ free(o); return 0; }
        z.next_in = (Bytef*)in; z.avail_in = (uInt)n; z.next_out = o; z.avail_out = (uInt)cap;
        int r = inflate(&z, Z_FINISH); size_t got = z.total_out; inflateEnd(&z);
        if(r == Z_STREAM_END){ memset(o + got, 0, 64); *outn = (int)got; return o; }
        if(r != Z_BUF_ERROR && !(r == Z_OK && z.avail_out == 0)){ free(o); return 0; }  /* not zlib after all */
    }
    free(o); return 0;
}
static int g_zpk;              /* packets inflated */

/* ---------------------------------------------------------------------------------------------------- text */
static int g_srt_n;
static void srt_ts(char* o, double t){ if(t < 0) t = 0; long ms = (long)(t * 1000 + 0.5);
    sprintf(o, "%02ld:%02ld:%02ld,%03ld", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000); }
/* append s (len n) to o as UTF-8; invalid sequences are taken as Latin-1 (old SRT/ASS files) */
static size_t put_utf8(char* o, const unsigned char* s, size_t n){
    size_t k = 0;
    for(size_t i = 0; i < n; ){
        unsigned c = s[i]; int l = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        int ok = l > 0 && i + (size_t)l <= n; for(int j = 1; ok && j < l; j++) if((s[i + j] & 0xC0) != 0x80) ok = 0;
        if(ok){ memcpy(o + k, s + i, (size_t)l); k += (size_t)l; i += (size_t)l; }
        else { o[k++] = (char)(0xC0 | (c >> 6)); o[k++] = (char)(0x80 | (c & 63)); i++; }
    }
    return k;
}
static int text_event(const AVSubtitle* s, double t0, double t1){
    char* body = malloc(65536); size_t k = 0; if(!body) return 0;
    for(unsigned r = 0; r < s->num_rects && k < 60000; r++){
        const AVSubtitleRect* R = s->rects[r]; const char* t = 0;
        if(R->type == SUBTITLE_ASS && R->ass){            /* "ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text" */
            t = R->ass; for(int f = 0; f < 8 && t; f++){ t = strchr(t, ','); if(t) t++; } if(!t) t = R->ass; }
        else if(R->type == SUBTITLE_TEXT && R->text) t = R->text;
        if(!t) continue;
        size_t n = strlen(t); if(n > 16000) n = 16000;
        if(k) body[k++] = '\n';
        k += put_utf8(body + k, (const unsigned char*)t, n);
    }
    /* drop CR, blank lines would end the SRT block: turn real newlines into \N */
    size_t m = 0; for(size_t i = 0; i < k; i++){ if(body[i] == '\r') continue; if(body[i] == '\n'){ body[m++] = '\\'; body[m++] = 'N'; continue; } body[m++] = body[i]; }
    while(m >= 2 && body[m-2] == '\\' && body[m-1] == 'N') m -= 2;
    body[m] = 0;
    int rc = 0;
    if(m){ char a[16], b[16]; srt_ts(a, t0); srt_ts(b, t1);
        char* blk = malloc(m + 96); if(blk){ int n = snprintf(blk, m + 96, "%d\n%s --> %s\n%s\n\n", ++g_srt_n, a, b, body);
            rc = out_write(blk, (size_t)n); free(blk); } }
    free(body); return rc;
}

/* ---------------------------------------------------------------------------------------------------- bitmap */
static uint8_t* g_ev; static size_t g_evcap, g_evn;
static int ev_need(size_t n){ if(g_evn + n <= g_evcap) return 0; size_t c = g_evcap ? g_evcap : 65536; while(c < g_evn + n) c *= 2;
    uint8_t* p = realloc(g_ev, c); if(!p) return -1; g_ev = p; g_evcap = c; return 0; }
static void ev_put(const void* p, size_t n){ memcpy(g_ev + g_evn, p, n); g_evn += n; }
static void ev_u16(unsigned v){ uint16_t x = (uint16_t)v; ev_put(&x, 2); }
static void ev_u32(uint32_t v){ ev_put(&v, 4); }
static void ev_f64(double v){ ev_put(&v, 8); }
static size_t rle_row(uint8_t* o, const uint8_t* s, int w){
    size_t k = 0; int i = 0;
    while(i < w){
        int r = 1; while(i + r < w && r < 129 && s[i + r] == s[i]) r++;
        if(r >= 3){ o[k++] = (uint8_t)(126 + r); o[k++] = s[i]; i += r; continue; }
        int l = 0; while(i + l < w && l < 128){ if(i + l + 2 < w && s[i+l] == s[i+l+1] && s[i+l] == s[i+l+2]) break; l++; }
        if(!l) l = 1;
        o[k++] = (uint8_t)(l - 1); memcpy(o + k, s + i, (size_t)l); k += (size_t)l; i += l;
    }
    return k;
}
/* written bitmap events (for compaction) */
typedef struct { double t0, t1; long long off; uint32_t len; } wev;
static wev* g_w; static int g_nw, g_capw;
static void w_add(double t0, double t1, long long off, uint32_t len){
    if(g_nw == g_capw){ int c = g_capw ? g_capw * 2 : 1024; wev* n = realloc(g_w, sizeof(wev) * (size_t)c); if(!n) return; g_w = n; g_capw = c; }
    g_w[g_nw].t0 = t0; g_w[g_nw].t1 = t1; g_w[g_nw].off = off; g_w[g_nw].len = len; g_nw++;
}
static int bitmap_event(const AVSubtitle* s, double t0, double t1){
    g_evn = 0; int nr = 0;
    for(unsigned r = 0; r < s->num_rects; r++){ const AVSubtitleRect* R = s->rects[r];
        if(R->type == SUBTITLE_BITMAP && R->w > 0 && R->h > 0 && R->data[0] && R->data[1]) nr++; }
    if(ev_need(40)) return -1;
    ev_u32(0x56455355u); ev_u32(0); ev_f64(t0); ev_f64(t1); ev_u16((unsigned)g_cw); ev_u16((unsigned)g_ch); ev_u16((unsigned)nr); ev_u16(0);
    for(unsigned r = 0; r < s->num_rects; r++){
        const AVSubtitleRect* R = s->rects[r];
        if(!(R->type == SUBTITLE_BITMAP && R->w > 0 && R->h > 0 && R->data[0] && R->data[1])) continue;
        int np = R->nb_colors > 0 && R->nb_colors <= 256 ? R->nb_colors : 256;
        size_t worst = (size_t)R->h * ((size_t)R->w + (size_t)R->w / 128 + 2);
        if(ev_need(16 + 4 * (size_t)np + worst + 4)) return -1;
        ev_u16((unsigned)(R->x < 0 ? 0 : R->x)); ev_u16((unsigned)(R->y < 0 ? 0 : R->y)); ev_u16((unsigned)R->w); ev_u16((unsigned)R->h);
        ev_u16((unsigned)np); ev_u16(0);
        size_t lenpos = g_evn; ev_u32(0);
        ev_put(R->data[1], 4 * (size_t)np);                /* AV palette: uint32 0xAARRGGBB */
        size_t rs = g_evn;
        for(int y = 0; y < R->h; y++) g_evn += rle_row(g_ev + g_evn, R->data[0] + (size_t)y * (size_t)R->linesize[0], R->w);
        uint32_t rl = (uint32_t)(g_evn - rs); memcpy(g_ev + lenpos, &rl, 4);
        while(g_evn & 3) g_ev[g_evn++] = 0;
    }
    uint32_t len = (uint32_t)g_evn; memcpy(g_ev + 4, &len, 4);
    long long off = g_outsz; int r = out_write(g_ev, g_evn);
    if(r == 0) w_add(t0, t1, off, len);
    return r;
}

/* keep only the events from keep_t on (the one on screen at keep_t included): copy them to OUT.new, rename over OUT */
static void compact(double keep_t){
    int i0 = 0;
    for(int i = 0; i < g_nw; i++){ double e = g_w[i].t1 >= 0 ? g_w[i].t1 : 1e18; if(i + 1 < g_nw && g_w[i+1].t0 < e) e = g_w[i+1].t0;
        if(e >= keep_t){ i0 = i; break; } i0 = i + 1; }
    if(i0 <= 0 || i0 >= g_nw) return;
    char tmp[620]; snprintf(tmp, sizeof tmp, "%s.new", O.out);
    int in = open(O.out, O_RDONLY | O_CLOEXEC), fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if(in < 0 || fd < 0){ if(in >= 0) close(in); if(fd >= 0) close(fd); return; }
    uint8_t h[16] = "UBBSUB1"; uint32_t ver = 1; memcpy(h + 8, &ver, 4); int ok = wall(fd, h, 16) == 0;
    long long pos = 16, from = g_w[i0].off; size_t n = (size_t)(g_outsz - from); uint8_t* b = ok ? malloc(n) : 0;
    if(b && pread(in, b, n, (off_t)from) == (ssize_t)n && wall(fd, b, n) == 0){
        for(int i = i0; i < g_nw; i++){ g_w[i - i0] = g_w[i]; g_w[i - i0].off = g_w[i].off - from + pos; }
        g_nw -= i0; close(g_out); g_out = fd; fd = -1;           /* keep appending to the new file */
        if(rename(tmp, O.out) == 0){ long long old = g_outsz; g_outsz = pos + (long long)n; if(g_w[0].t0 > g_mfrom) g_mfrom = g_w[0].t0;
            lg("compacted %s: %lld -> %lld bytes, cues from %.1f s", O.out, old, g_outsz, g_mfrom); }
    }
    free(b); close(in); if(fd >= 0){ close(fd); unlink(tmp); }
}

/* ---------------------------------------------------------------------------------------------------- pacing */
static double g_status_t0;
static int playhead(double* ph, int* paused){    /* film position from the player, 0 = unknown */
    char b[600]; int fd = open(O.status, O_RDONLY | O_CLOEXEC); if(fd < 0) return 0;
    struct stat st; int n = fstat(fd, &st) == 0 ? (int)read(fd, b, sizeof b - 1) : 0; close(fd); if(n <= 0) return 0; b[n] = 0;
    if(st.st_mtim.tv_sec + st.st_mtim.tv_nsec * 1e-9 < g_status_t0 - 5) return 0;          /* older than us: stale */
    if(!strstr(b, "state=playing") && !strstr(b, "state=draining")) return 0;
    const char* p = strstr(b, " pos="); if(!p) return 0;
    double pos = strtod(p + 5, 0), base = 0;
    char c[64]; fd = open(O.base, O_RDONLY | O_CLOEXEC); if(fd >= 0){ int m = (int)read(fd, c, sizeof c - 1); close(fd); if(m > 0){ c[m] = 0; base = strtod(c, 0); } }
    *ph = base + pos; *paused = strstr(b, "-paused") != 0; return 1;
}
static int owner_gone(void){ return O.owner > 0 && kill(O.owner, 0) != 0 && errno == ESRCH; }

/* ---------------------------------------------------------------------------------------------------- main */
static void usage(void){ lg("usage: subdump --in FILE --track N --out PATH [--from SEC] [--append] [--lead SEC] [--burst X] [--owner PID] "
                            "[--status PATH] [--base-file PATH] [--capmb MB] [--maxmb MB] [--probe] [-v]"); }
int main(int argc, char** argv){
    O.status = "/tmp/ub820play.status"; O.base = "/tmp/ub820run.base"; O.track = -1; O.lead = 90; O.burst = 3; O.maxmb = 64; O.capmb = 16;
    for(int i = 1; i < argc; i++){
        const char* a = argv[i]; const char* v = i + 1 < argc ? argv[i + 1] : 0;
#define ARG(n) (!strcmp(a, n) && v && (i++, 1))
        if(ARG("--in")) O.in = v; else if(ARG("--out")) O.out = v; else if(ARG("--track")) O.track = atoi(v);
        else if(ARG("--from")) O.from = strtod(v, 0); else if(ARG("--lead")) O.lead = strtod(v, 0); else if(ARG("--burst")) O.burst = strtod(v, 0);
        else if(ARG("--owner")) O.owner = atoi(v); else if(ARG("--status")) O.status = v; else if(ARG("--base-file")) O.base = v;
        else if(ARG("--maxmb")) O.maxmb = atol(v); else if(ARG("--capmb")) O.capmb = atol(v);
        else if(!strcmp(a, "--append")) O.append = 1; else if(!strcmp(a, "--probe")) O.probe = 1;
        else if(!strcmp(a, "-v")) g_verbose = 1;
        else { usage(); return 1; }
#undef ARG
    }
    if(!O.in || O.track < 0 || (!O.out && !O.probe)){ usage(); return 1; }
    if(O.from < 0) O.from = 0; if(O.burst < 0.5) O.burst = 0.5; if(O.lead < 10) O.lead = 10;
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = onsig;
    sigaction(SIGTERM, &sa, 0); sigaction(SIGINT, &sa, 0); sigaction(SIGHUP, &sa, 0); signal(SIGPIPE, SIG_IGN);
    av_log_set_level(g_verbose ? AV_LOG_WARNING : AV_LOG_ERROR);

    AVFormatContext* fc = 0; int r = avformat_open_input(&fc, O.in, 0, 0);
    if(r < 0){ lg("open %s: %s", O.in, av_err2str(r)); return 2; }
    /* the header is enough for MKV/MP4 (codec private data = dvdsub palette / size); TS/PS need a short probe */
    fc->max_analyze_duration = 2 * AV_TIME_BASE; fc->probesize = 8 << 20;
    if(strcmp(fc->iformat->name, "matroska,webm") && strncmp(fc->iformat->name, "mov", 3)) avformat_find_stream_info(fc, 0);
    int si = -1, k = 0;
    for(unsigned i = 0; i < fc->nb_streams; i++) if(fc->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE){ if(k == O.track){ si = (int)i; break; } k++; }
    if(si < 0){ lg("%s: no subtitle stream %d", O.in, O.track); return 2; }
    AVStream* st = fc->streams[si];
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    const AVCodecDescriptor* desc = avcodec_descriptor_get(st->codecpar->codec_id);
    if(!dec || !desc){ lg("subtitle stream %d: no decoder for %s", O.track, avcodec_get_name(st->codecpar->codec_id)); return 2; }
    g_bitmap = (desc->props & AV_CODEC_PROP_BITMAP_SUB) != 0; g_codec = desc->name;
    AVCodecContext* cc = avcodec_alloc_context3(dec);
    avcodec_parameters_to_context(cc, st->codecpar); cc->pkt_timebase = st->time_base;
    if(cc->extradata_size > 0){ int zn; uint8_t* z = zinflate(cc->extradata, cc->extradata_size, &zn);
        if(z){ uint8_t* e = av_mallocz((size_t)zn + AV_INPUT_BUFFER_PADDING_SIZE);
            if(e){ memcpy(e, z, (size_t)zn); av_free(cc->extradata); cc->extradata = e; cc->extradata_size = zn; lg("codec private data was zlib-compressed: inflated (%d bytes)", zn); }
            free(z); } }
    if((r = avcodec_open2(cc, dec, 0)) < 0){ lg("open decoder %s: %s", desc->name, av_err2str(r)); return 2; }
    cc->sub_charenc_mode = FF_SUB_CHARENC_MODE_IGNORE;    /* we repair invalid UTF-8 ourselves (Latin-1 fallback) */
    g_cw = cc->width; g_ch = cc->height;
    if(O.probe){ char b[128]; int n = snprintf(b, sizeof b, "%s %s %d %d\n", g_bitmap ? "bitmap" : "text", desc->name, g_cw, g_ch); (void)!write(1, b, (size_t)n); return 0; }
    double start = fc->start_time != AV_NOPTS_VALUE ? fc->start_time / (double)AV_TIME_BASE : 0;

    snprintf(g_meta, sizeof g_meta, "%s.meta", O.out); snprintf(g_metatmp, sizeof g_metatmp, "%s.meta.tmp", O.out);
    g_out = open(O.out, O_WRONLY | O_CREAT | O_CLOEXEC | (O.append ? O_APPEND : O_TRUNC), 0644);
    if(g_out < 0){ lg("open %s: %s", O.out, strerror(errno)); return 3; }
    struct stat ost; if(fstat(g_out, &ost) == 0) g_outsz = ost.st_size;
    int fresh = !O.append;
    if(!g_bitmap && O.append){ /* continue numbering roughly; subovl ignores the numbers anyway */ g_srt_n = 100000; }
    if(g_bitmap && O.append && g_outsz > 16){            /* index what is there (compaction needs every event's offset) */
        int fd = open(O.out, O_RDONLY | O_CLOEXEC); long long p = 16; uint8_t h[32];
        while(fd >= 0 && p + 32 <= g_outsz && pread(fd, h, 32, (off_t)p) == 32){ uint32_t mg, ln; double a, b; memcpy(&mg, h, 4); memcpy(&ln, h + 4, 4);
            memcpy(&a, h + 8, 8); memcpy(&b, h + 16, 8); if(mg != 0x56455355u || ln < 32 || p + ln > g_outsz) break; w_add(a, b, p, ln); p += ln; }
        if(fd >= 0) close(fd);
        if(p != g_outsz){ lg("%s: damaged at %lld: starting it over", O.out, p); if(ftruncate(g_out, 0) == 0){} g_outsz = 0; g_nw = 0; fresh = 1; }
    }
    if(g_bitmap && g_outsz == 0){ uint8_t h[16] = "UBBSUB1"; uint32_t ver = 1; memcpy(h + 8, &ver, 4); if(out_write(h, 16)) return 3; }
    g_mfrom = O.from;
    if(!fresh){     /* keep the cache's original start: it still holds every cue from there */
        char mb[256]; int mf = open(g_meta, O_RDONLY | O_CLOEXEC);
        if(mf >= 0){ int n = (int)read(mf, mb, sizeof mb - 1); close(mf); if(n > 0){ mb[n] = 0; const char* q = strstr(mb, "from=");
            if(q){ double f = strtod(q + 5, 0); if(f < g_mfrom) g_mfrom = f; } } }
    }
    g_upto = O.from; meta_write();

    /* only MP4 benefits from discarding the other streams (its index lets the demuxer skip their samples); for MKV / TS
       every byte is read anyway, and their packets give us the demux clock for pacing */
    int discard = !strncmp(fc->iformat->name, "mov", 3);
    for(unsigned i = 0; i < fc->nb_streams; i++) if((int)i != si) fc->streams[i]->discard = discard ? AVDISCARD_ALL : AVDISCARD_DEFAULT;
    if(O.from > 0.5){
        int64_t ts = (int64_t)((O.from + start) * AV_TIME_BASE);
        r = avformat_seek_file(fc, -1, INT64_MIN, ts, ts, AVSEEK_FLAG_BACKWARD);
        if(r < 0) r = av_seek_frame(fc, -1, ts, AVSEEK_FLAG_BACKWARD);
        if(r < 0) lg("seek to %.1f s failed (%s): reading from the start", O.from, av_err2str(r));
    }
    lg("track %d (stream #%d, %s %s, canvas %dx%d) of %s -> %s, from %.1f s%s, lead %.0f s, burst %.1fx",
       O.track, si, g_bitmap ? "bitmap" : "text", desc->name, g_cw, g_ch, O.in, O.out, O.from, O.append ? " (append)" : "", O.lead, O.burst);

    g_status_t0 = realnow();
    double w0 = mono(), next_meta = w0 + 1, next_check = w0 + 0.5, dmax = O.from; long nev = 0, npk = 0; int rc = 0;
    AVPacket* pk = av_packet_alloc();
    while(!g_stop){
        double now = mono();
        if(now >= next_check){
            next_check = now + 0.5;
            if(owner_gone()){ lg("owner %d gone: stopping", O.owner); break; }
            if(g_bitmap && O.capmb > 0 && g_outsz > O.capmb * 1024LL * 1024){ double ph; int pz; if(playhead(&ph, &pz)) compact(ph - 60); }
            /* pace: <= burst x real time since we started, and <= lead s ahead of the playhead */
            for(;;){
                double ph; int pz; int have = playhead(&ph, &pz); now = mono();
                double cap_burst = O.from + 20 + O.burst * (now - w0);
                double cap = have ? ph + O.lead : cap_burst; if(cap > cap_burst) cap = cap_burst;
                if(dmax <= cap || g_stop) break;
                if(now >= next_meta){ meta_write(); next_meta = now + 1; }
                if(owner_gone()){ lg("owner %d gone: stopping", O.owner); g_stop = 1; break; }
                nap(0.25);
            }
            if(g_stop) break;
        }
        r = av_read_frame(fc, pk);
        if(r == AVERROR(EAGAIN)){ nap(0.05); continue; }
        if(r < 0){ if(r != AVERROR_EOF) lg("read: %s (treated as the end)", av_err2str(r)); g_done = 1; break; }
        npk++;
        AVStream* ps = fc->streams[pk->stream_index];
        int64_t pt = pk->dts != AV_NOPTS_VALUE ? pk->dts : pk->pts;
        if(pt != AV_NOPTS_VALUE){ double t = pt * av_q2d(ps->time_base) - start; if(t > dmax && t < dmax + 600) dmax = t; }
        if(pk->stream_index == si){
            AVSubtitle s; int got = 0; memset(&s, 0, sizeof s);
            { int zn; uint8_t* z = zinflate(pk->data, pk->size, &zn);           /* zlib ContentEncoding (see top) */
              if(z){ AVBufferRef* b = av_buffer_alloc((size_t)zn + AV_INPUT_BUFFER_PADDING_SIZE);
                  if(b){ memcpy(b->data, z, (size_t)zn); memset(b->data + zn, 0, AV_INPUT_BUFFER_PADDING_SIZE);
                      av_buffer_unref(&pk->buf); pk->buf = b; pk->data = b->data; pk->size = zn; if(!g_zpk++) lg("subtitle packets are zlib-compressed: inflating"); }
                  free(z); } }
            int dr = avcodec_decode_subtitle2(cc, &s, &got, pk);
            if(dr >= 0 && got){
                double base_t = s.pts != AV_NOPTS_VALUE ? s.pts / (double)AV_TIME_BASE : (pk->pts != AV_NOPTS_VALUE ? pk->pts * av_q2d(st->time_base) : -1);
                if(base_t >= 0){
                    base_t -= start;
                    double t0 = base_t + s.start_display_time / 1000.0, t1 = -1;
                    if(s.end_display_time && s.end_display_time != UINT32_MAX && s.end_display_time > s.start_display_time) t1 = base_t + s.end_display_time / 1000.0;
                    else if(pk->duration > 0) t1 = t0 + pk->duration * av_q2d(st->time_base);
                    if(cc->width > 0 && cc->height > 0){ g_cw = cc->width; g_ch = cc->height; }
                    if(t0 >= O.from - (O.append ? 0 : 30)){
                        int wr;
                        if(g_bitmap) wr = bitmap_event(&s, t0, t1);
                        else wr = s.num_rects ? text_event(&s, t0, t1 > t0 ? t1 : t0 + 4) : 0;
                        if(wr == -2){ rc = 4; g_stop = 1; } else if(wr < 0){ rc = 3; g_stop = 1; }
                        else { nev++; if(g_verbose) lg("event %.3f..%.3f (%u rects)", t0, t1, s.num_rects); }
                    }
                    if(t0 > dmax) dmax = t0;
                }
            }
            avsubtitle_free(&s);
        }
        av_packet_unref(pk);
        g_upto = dmax - 2;               /* interleave slack: cues before this are written */
        now = mono(); if(now >= next_meta){ meta_write(); next_meta = now + 1; }
    }
    if(g_done) g_upto = 1e9;
    meta_write();
    lg("%s: %ld events, %ld packets read, demux reached %.1f s, %.1f s wall, %lld bytes written",
       g_done ? "end of file" : "stopped", nev, npk, dmax, mono() - w0, g_outsz);
    av_packet_free(&pk); avcodec_free_context(&cc); avformat_close_input(&fc); close(g_out);
    return rc;
}
