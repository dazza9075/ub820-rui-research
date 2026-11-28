#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <stdio.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#define PTRACE_SEIZE 0x4206
#define PTRACE_INTERRUPT 0x4207
int main(int c, char** v){ int tid = atoi(v[1]); char b[128]; int st;
  if(ptrace(PTRACE_SEIZE, tid, 0, 0)){ int n = snprintf(b, sizeof b, "seize: %s\n", strerror(errno)); write(1, b, n); return 1; }
  ptrace(PTRACE_INTERRUPT, tid, 0, 0); waitpid(tid, &st, __WALL);
  uint32_t a = 0, ct = 0, z = 0; ptrace(29, tid, (void*)1, &a); ptrace(29, tid, (void*)2, &ct);
  ptrace(30, tid, (void*)2, &z); ptrace(30, tid, (void*)1, &z);
  int sig = (WIFSTOPPED(st) && (st >> 16) == 0 && WSTOPSIG(st) != SIGTRAP) ? WSTOPSIG(st) : 0;
  ptrace(PTRACE_DETACH, tid, 0, (void*)(long)sig);
  int n = snprintf(b, sizeof b, "had addr %#x ctrl %#x, cleared (stop %#x)\n", a, ct, st); write(1, b, n); return 0; }
