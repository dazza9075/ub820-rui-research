// mocset: get/set mocserver MONITOR attributes (RAM, runtime).  mocset get 0x1b   |   mocset 0x1b=2
// Used ONLY for the TV-system family (0x1b MOC_NaviDisplayContents: 0 NTSC, 1 PAL, 2 follow content), the way
// Panasonic's own USB player does per play (findings/divx-hw-and-encode.md §3). Never for Setup/ASET values.
// zig cc -target arm-linux-gnueabihf.2.20 -O2 -s mocset.c -o mocset -ldl
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <dlfcn.h>
typedef int (*gm_t)(uint16_t*, int, const char*, const char*, int);
typedef int (*rs_t)(int, int, void**); typedef void (*re_t)(void*);
int main(int argc, char **argv){
  char b[96]; if(argc < 2){ write(1, "usage: mocset get ID | mocset ID=VAL\n", 37); return 2; }
  void *m = dlopen("/usr/dtvrec/lib/libmoc.so", RTLD_NOW|RTLD_GLOBAL); if(!m) return 1;
  gm_t GM = (gm_t)dlsym(m, "_MOC_GetMonitorAttributes"), SM = (gm_t)dlsym(m, "_MOC_SetMonitorAttributes");
  rs_t RS = (rs_t)dlsym(RTLD_DEFAULT, "RPC_start"); re_t RE = (re_t)dlsym(RTLD_DEFAULT, "RPC_end");
  if(!GM || !SM || !RS || !RE){ write(1, "sym\n", 4); return 1; }
  int get = !strcmp(argv[1], "get"); const char *a = get ? (argc > 2 ? argv[2] : "") : argv[1];
  uint16_t id = (uint16_t)strtol(a, 0, 0); const char *e = strchr(a, '=');
  if(id != 0x1b){ write(1, "refused: only 0x1b (TV system family)\n", 38); return 3; }
  if(!get && (!e || strtol(e + 1, 0, 0) < 0 || strtol(e + 1, 0, 0) > 2)){ write(1, "value must be 0, 1 or 2\n", 24); return 3; }
  void *c = 0; RS(0, 0, &c); int r; uint16_t p[2] = { id, 0xffff };
  if(get) r = GM(p, 1, "mocset", "mocset.c", __LINE__);
  else { p[1] = (uint16_t)strtol(e + 1, 0, 0); r = SM(p, 1, "mocset", "mocset.c", __LINE__); }
  RE(c);
  int n = snprintf(b, sizeof b, "%s %#x=%d rc=%#x\n", get ? "get" : "set", id, (int16_t)p[1], r); write(1, b, n);
  return r ? 1 : 0; }
