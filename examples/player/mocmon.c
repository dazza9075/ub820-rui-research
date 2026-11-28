// mocmon: read mocserver monitor attributes by number.  mocmon 0x9a 0x9b ...   (read-only)
// zig cc -target arm-linux-gnueabihf.2.20 -O2 -s mocmon.c -o mocmon -ldl
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <dlfcn.h>
typedef int (*gm_t)(uint16_t*, int, const char*, const char*, int);
typedef int (*rs_t)(int, int, void**); typedef void (*re_t)(void*);
int main(int argc, char **argv){
  char b[96]; void *m = dlopen("/usr/dtvrec/lib/libmoc.so", RTLD_NOW|RTLD_GLOBAL); if(!m) return 1;
  gm_t GM = (gm_t)dlsym(m, "_MOC_GetMonitorAttributes");
  rs_t RS = (rs_t)dlsym(RTLD_DEFAULT, "RPC_start"); re_t RE = (re_t)dlsym(RTLD_DEFAULT, "RPC_end");
  if(!GM || !RS || !RE) return 1;
  void *c = 0; RS(0, 0, &c);
  for(int i = 1; i < argc; i++){ uint16_t p[2] = { (uint16_t)strtol(argv[i], 0, 0), 0xffff };
    int r = GM(p, 1, "mocmon", "mocmon.c", __LINE__);
    int n = snprintf(b, sizeof b, "%#x=%d%s ", p[0], (int16_t)p[1], r ? "(err)" : ""); write(1, b, n); }
  write(1, "\n", 1); RE(c); return 0; }
