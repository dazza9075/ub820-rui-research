// mocpoll: poll mocserver monitor attributes, print a line whenever any value changes (read-only).
//   mocpoll PERIOD_MS SECS attr...   e.g. mocpoll 50 30 0xef 0x9e 0xa1
// Output: "<ms since start> <unix ms%100000> 0xef=68 0x9e=0 ..." on the first poll and on every change; "end" at exit.
// Also exits when /tmp/mocpoll.stop exists (checked every poll). Same calls as mocmon (one RPC session for the run).
// zig cc -target arm-linux-gnueabihf.2.20 -O2 -s mocpoll.c -o mocpoll -ldl
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <time.h>
#include <dlfcn.h>
typedef int (*gm_t)(uint16_t*, int, const char*, const char*, int);
typedef int (*rs_t)(int, int, void**); typedef void (*re_t)(void*);
static long long ms(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
static long long wall(void){ struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
int main(int argc, char **argv){
  if(argc < 4) return 1;
  int per = atoi(argv[1]), secs = atoi(argv[2]), n = argc - 3; if(n > 32) n = 32;
  void *m = dlopen("/usr/dtvrec/lib/libmoc.so", RTLD_NOW|RTLD_GLOBAL); if(!m) return 1;
  gm_t GM = (gm_t)dlsym(m, "_MOC_GetMonitorAttributes");
  rs_t RS = (rs_t)dlsym(RTLD_DEFAULT, "RPC_start"); re_t RE = (re_t)dlsym(RTLD_DEFAULT, "RPC_end");
  if(!GM || !RS || !RE) return 1;
  void *c = 0; RS(0, 0, &c);
  int prev[32]; for(int i = 0; i < n; i++) prev[i] = 0x7fffffff;
  long long t0 = ms(); char b[1024];
  while(ms() - t0 < secs * 1000LL){
    int cur[32], ch = 0;
    for(int i = 0; i < n; i++){ uint16_t p[2] = { (uint16_t)strtol(argv[3 + i], 0, 0), 0xffff };
      int r = GM(p, 1, "mocpoll", "mocpoll.c", __LINE__); cur[i] = r ? -99999 : (int16_t)p[1]; if(cur[i] != prev[i]) ch = 1; }
    if(ch){ int k = snprintf(b, sizeof b, "%lld %lld", ms() - t0, wall() % 100000000LL);
      for(int i = 0; i < n; i++){ k += snprintf(b + k, sizeof b - k, " %s=%d", argv[3 + i], cur[i]); prev[i] = cur[i]; }
      b[k++] = '\n'; write(1, b, k); }
    if(access("/tmp/mocpoll.stop", F_OK) == 0) break;
    usleep(per * 1000);
  }
  write(1, "end\n", 4); RE(c); return 0; }
