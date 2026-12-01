/* ub820buf: a big RAM read-ahead buffer between the streaming ffmpeg and ub820play (2026-11-30).
 *   ub820buf MB cmd [args...]
 * Runs cmd with its stdout on a pipe, keeps up to MB of its output in a ring, and writes the ring to our stdout as
 * fast as the reader (ub820play) takes it. ffmpeg so reads ahead of playback by up to MB (about 10-20 s of a remux),
 * which rides out Wi-Fi dips and the subtitle-extraction burst at a film start. Nothing is held back: data goes out
 * as soon as it arrives, so the start and seeks are not delayed.
 *   - Memory: the ring is an mmap; every 1 MiB block the reader has consumed is handed back (MADV_DONTNEED), so
 *     only the buffered data is resident. Every second the fill limit is checked against MemAvailable: below 128 MB
 *     the limit shrinks (min 8 MB) and ffmpeg is simply not read until there is room. A second buffer that starts
 *     while an old one still exists (a seek) so waits for that memory instead of being sized small for good.
 *   - The reader gone (EPIPE/POLLERR) -> the child gets SIGTERM, we exit. SIGTERM/INT/HUP to us -> passed to the child.
 *   - Child EOF -> the rest of the ring is written out, then we exit with the child's status.
 *   - /tmp/ub820buf.status (every 2 s): fill, low-water mark since the first full ring, refills, bytes in/out.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#define BLK (1u << 20)
#define FLOOR_MB 128

static pid_t child;
static void fwd(int s){ if(child > 0) kill(child, s); _exit(128 + s); }

static long memavail_mb(void){
    FILE *f = fopen("/proc/meminfo", "r"); char l[128]; long v = -1;
    if(!f) return -1;
    while(fgets(l, sizeof l, f)) if(!strncmp(l, "MemAvailable:", 13)){ v = atol(l + 13) / 1024; break; }
    fclose(f); return v;
}
static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(int argc, char **argv){
    if(argc < 3){ fprintf(stderr, "usage: ub820buf MB cmd [args...]\n"); return 2; }
    long mb = atol(argv[1]), av = memavail_mb();
    if(mb < 9) mb = 9;
    size_t cap = (size_t)mb << 20, lim = cap - BLK;          /* fill <= cap - BLK: see the release below */
    char *ring = mmap(0, cap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    int p[2];
    if(ring == MAP_FAILED || pipe(p) < 0){ perror("ub820buf"); execvp(argv[2], argv + 2); return 127; }   /* no buffer: run plain */
    signal(SIGPIPE, SIG_IGN);
    child = fork();
    if(child < 0){ perror("fork"); return 127; }
    if(child == 0){ dup2(p[1], 1); close(p[0]); close(p[1]); signal(SIGPIPE, SIG_DFL); execvp(argv[2], argv + 2); _exit(127); }
    close(p[1]);
    signal(SIGTERM, fwd); signal(SIGINT, fwd); signal(SIGHUP, fwd);
    fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);
    fcntl(1, F_SETFL, fcntl(1, F_GETFL) | O_NONBLOCK);
    fprintf(stderr, "ub820buf: %ld MB ring (MemAvailable %ld MB)\n", mb, av);

    size_t head = 0, tail = 0, fill = 0, low = (size_t)-1, peak = 0, rel = 0;
    unsigned long long tin = 0, tout = 0; int eof = 0, full_once = 0, empties = 0, was_empty = 0;
    double tst = 0, tmem = 0;
    for(;;){
        /* the reader end is always polled (events 0 still reports POLLERR when ub820play closes it); fd -1 = skipped */
        double t0 = now();
        if(t0 - tmem >= 1){ tmem = t0; long a = memavail_mb();   /* memory guard: shrink the limit below the floor */
            if(a >= 0 && a < FLOOR_MB){ size_t want = fill > ((size_t)(FLOOR_MB - a) << 20) ? fill - ((size_t)(FLOOR_MB - a) << 20) : 0;
                lim = want < (8u << 20) ? (8u << 20) : want; }
            else if(a >= 0){ size_t up = lim + ((size_t)(a - FLOOR_MB) << 20); lim = up > cap - BLK ? cap - BLK : up; } }
        struct pollfd f[2] = { { (!eof && fill < lim) ? p[0] : -1, POLLIN, 0 }, { 1, fill ? POLLOUT : 0, 0 } };
        int n = poll(f, 2, 2000);
        if(n < 0 && errno != EINTR) break;
        if(f[1].revents & (POLLERR | POLLHUP | POLLNVAL)){ kill(child, SIGTERM); break; }   /* reader gone */
        if(!eof && (f[0].revents & (POLLIN | POLLHUP | POLLERR))){
            for(;;){
                size_t room = fill < lim ? lim - fill : 0, chunk = cap - head; if(chunk > room) chunk = room;
                if(!chunk) break;
                ssize_t r = read(p[0], ring + head, chunk);
                if(r > 0){ head = (head + r) % cap; fill += r; tin += r; if(fill > peak) peak = fill; continue; }
                if(r == 0){ eof = 1; break; }
                if(errno == EINTR) continue;
                break;                                 /* EAGAIN */
            }
        }
        if(fill){
            for(;;){
                size_t chunk = cap - tail; if(chunk > fill) chunk = fill; if(chunk > 1 << 20) chunk = 1 << 20;
                if(!chunk) break;
                ssize_t w = write(1, ring + tail, chunk);
                if(w > 0){ tail = (tail + w) % cap; fill -= w; tout += w;
                    /* hand back fully consumed blocks. head stays >= BLK behind tail (fill <= cap - BLK), so it
                       never writes into the block holding rel before that block is released */
                    while((tail + cap - rel) % cap >= BLK){ madvise(ring + rel, BLK, MADV_DONTNEED); rel = (rel + BLK) % cap; }
                    continue; }
                if(w < 0 && errno == EINTR) continue;
                if(w < 0 && errno != EAGAIN){ kill(child, SIGTERM); goto out; }   /* EPIPE: reader gone */
                break;
            }
        }
        if(fill + BLK >= lim) full_once = 1;
        if(full_once && !eof && fill < low) low = fill;
        if(full_once && !eof && fill == 0 && !was_empty){ empties++; was_empty = 1; } else if(fill) was_empty = 0;
        if(eof && !fill) break;
        double t = now();
        if(t - tst >= 2){ tst = t;
            FILE *s = fopen("/tmp/ub820buf.status.k", "w");
            if(s){ fprintf(s, "cap=%ld lim=%zu fill=%zu low=%ld peak=%zu empties=%d in=%llu out=%llu eof=%d\n", mb, lim >> 20, fill >> 20,
                           low == (size_t)-1 ? -1L : (long)(low >> 20), peak >> 20, empties, tin >> 20, tout >> 20, eof);
                   fclose(s); rename("/tmp/ub820buf.status.k", "/tmp/ub820buf.status"); } }
    }
out:;
    int st = 0; waitpid(child, &st, 0);
    fprintf(stderr, "ub820buf: done in %llu MB out %llu MB, low-water %ld MB, empties %d\n", tin >> 20, tout >> 20,
            low == (size_t)-1 ? -1L : (long)(low >> 20), empties);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
