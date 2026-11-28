#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <fcntl.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <stdarg.h>
static void P(const char*f,...){char b[256];va_list a;va_start(a,f);int n=vsnprintf(b,sizeof b,f,a);va_end(a);write(1,b,n);}
#define printf P
#define perror(x) P("%s: %s\n",x,strerror(errno))
#ifndef PTRACE_SEIZE
#define PTRACE_SEIZE 0x4206
#endif
#ifndef PTRACE_INTERRUPT
#define PTRACE_INTERRUPT 0x4207
#endif
#define GETHBP 29
#define SETHBP 30
static int tid;
static int sethbp(long num, uint32_t v){ return ptrace(SETHBP, tid, (void*)num, &v); }
int main(int c, char** v){
  tid = atoi(v[1]); uint32_t addr = strtoul(v[2],0,0), kaddr = strtoul(v[3],0,0); int hits = atoi(v[4]); int mode = atoi(v[5]);
  if(ptrace(PTRACE_SEIZE, tid, 0, 0)){ perror("seize"); return 1; }
  ptrace(PTRACE_INTERRUPT, tid, 0, 0); int st; waitpid(tid, &st, __WALL); printf("stopped %x\n", st);
  uint32_t info = 0; if(ptrace(GETHBP, tid, 0, &info)) perror("gethbp"); printf("dbg info %#x\n", info);
  if(sethbp(1, addr)) perror("set addr"); if(sethbp(2, 0x65)) perror("set ctrl");
  ptrace(PTRACE_CONT, tid, 0, 0);
  int n = 0; char mp[64]; sprintf(mp, "/proc/%d/mem", tid); int mf = open(mp, O_RDWR);
  while(n < hits){
    if(waitpid(tid, &st, __WALL) < 0){ perror("wait"); return 1; }
    if(!WIFSTOPPED(st)){ printf("tracee gone %x\n", st); return 1; }
    int sig = WSTOPSIG(st);
    if(sig == SIGTRAP){
      unsigned k = 0; pread(mf, &k, 4, kaddr); unsigned six = 6; if(k == 0xa) pwrite(mf, &six, 4, kaddr);
      n++;
      sethbp(2, 0x64); ptrace(PTRACE_SINGLESTEP, tid, 0, 0); waitpid(tid, &st, __WALL);
      if(!WIFSTOPPED(st) || WSTOPSIG(st) != SIGTRAP) printf("step stop %x\n", st);
      sethbp(2, 0x65);

      ptrace(PTRACE_CONT, tid, 0, 0);
    } else { printf("sig %d passthru\n", sig); ptrace(PTRACE_CONT, tid, 0, (void*)(long)(sig == SIGSTOP ? 0 : sig)); }
  }
  printf("%d hits handled\n", n);
  if(mode == 0){ ptrace(PTRACE_INTERRUPT, tid, 0, 0); waitpid(tid, &st, __WALL); sethbp(2, 0x64); sethbp(1, 0); ptrace(PTRACE_DETACH, tid, 0, 0); printf("clean detach\n"); }
  else printf("abrupt exit, bp left armed\n");
  return 0;
}
