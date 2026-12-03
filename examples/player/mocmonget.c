// mocmonget: read MOC monitor attributes by id (read-only). Usage: mocmonget 0xb0 0xb1 ...
// zig cc -target arm-linux-gnueabihf.2.20 -O2 mocmonget.c -o mocmonget -ldl
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <dlfcn.h>
typedef int (*gm_t)(uint16_t*, int, const char*, const char*, int);
typedef int (*rs_t)(int, int, void**); typedef void (*re_t)(void*);
int main(int argc, char** argv){
  void *m = dlopen("/usr/dtvrec/lib/libmoc.so", RTLD_NOW|RTLD_GLOBAL); if(!m){puts(dlerror());return 1;}
  gm_t GM = (gm_t)dlsym(m,"_MOC_GetMonitorAttributes");
  rs_t RS = (rs_t)dlsym(RTLD_DEFAULT,"RPC_start"); re_t RE = (re_t)dlsym(RTLD_DEFAULT,"RPC_end");
  if(!GM||!RS||!RE){puts("sym");return 1;}
  void *c = 0; RS(0,0,&c);
  for(int i=1;i<argc;i++){ uint16_t p[2]={(uint16_t)strtol(argv[i],0,0),0xffff}; int r=GM(p,1,"probe","mocmonget",1);
    printf("mon %#x = %d (%#x) rc %#x\n", p[0], (int16_t)p[1], p[1], r); }
  RE(c); return 0; }
