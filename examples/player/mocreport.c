// mocreport: report MOC stream attributes for (dec, type) the way vcavsrv / apl_bdv do.
// Usage: mocreport <dec> <type> <id>=<val> [<id>=<val> ...]   (numbers accept 0x)
// Stream attributes only (per-play); never touches monitor settings / ASET.
// zig cc -target arm-linux-gnueabihf.2.20 -O2 -s mocreport.c -o mocreport -ldl
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <dlfcn.h>
typedef int (*rp_t)(int, int, uint16_t*, int, const char*, const char*, int);
typedef int (*rs_t)(int, int, void**); typedef void (*re_t)(void*);
static void say(const char *s){ write(1, s, strlen(s)); }
int main(int argc, char **argv){
  char b[256];
  if(argc < 4){ say("usage: mocreport dec type id=val...\n"); return 2; }
  void *m = dlopen("/usr/dtvrec/lib/libmoc.so", RTLD_NOW|RTLD_GLOBAL); if(!m){ say(dlerror()); say("\n"); return 1; }
  rp_t RP = (rp_t)dlsym(m, "_MOC_ReportStreamAttributes");
  rs_t RS = (rs_t)dlsym(RTLD_DEFAULT, "RPC_start"); re_t RE = (re_t)dlsym(RTLD_DEFAULT, "RPC_end");
  if(!RP || !RS || !RE){ say("sym\n"); return 1; }
  int dec = (int)strtol(argv[1], 0, 0), type = (int)strtol(argv[2], 0, 0), n = 0;
  uint16_t a[64];
  for(int i = 3; i < argc && n < 32; i++){
    char *e = strchr(argv[i], '='); if(!e) continue;
    a[2*n] = (uint16_t)strtol(argv[i], 0, 0); a[2*n+1] = (uint16_t)(int16_t)strtol(e+1, 0, 0); n++;
  }
  void *c = 0; RS(0, 0, &c);
  int r = RP(dec, type, a, n, "mocreport", "mocreport.c", __LINE__);
  RE(c);
  snprintf(b, sizeof b, "report dec=%d type=%#x n=%d rc=%#x\n", dec, type, n, r); say(b);
  return r ? 1 : 0;
}
