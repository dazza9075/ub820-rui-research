/* tiwin6probe: call TiOpenDisplay(id) exactly as the BD external-subtitle code does
 * (esl_tst_PreDisplay -> TiOpenDisplay(6)) and log every open/ioctl/mmap/connect
 * libtiwin makes, with return value and errno. Draws nothing. Closes the display at the end.
 *
 * Why: on a UB420, BD .srt subtitles fail with "[ESL] TiOpenDisplay err" and libtiwin's
 * open/ioctl failure paths are silent. This shows which step fails.
 *
 * v2: also turns on libtiwin's own debug output (TiSetDebugPrint), prints TiGetDblbufFlag(),
 * and dumps UCDD_Get_MemInfo() for the memory regions libtiwin maps display ids to
 * (plane 6 = region 0x127 single-buffer, 0x12e double-buffer). All read-only queries.
 *
 * Usage:  ./tiwin6probe [environ-file] [id ...]
 *   environ-file: NUL-separated env to apply before loading libtiwin,
 *                 e.g. /proc/$(pidof apl_medm)/environ   ("-" = keep current env)
 *   id: display ids to try (default 6)
 * Build: zig cc -target arm-linux-gnueabihf.2.20 -O1 -s -Wl,--export-dynamic tiwin6probe.c -o tiwin6probe -ldl
 * write(2) logging only (stdio globals crash at load on this device's loader). */
#define _GNU_SOURCE
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <stdarg.h>
#include <errno.h>
#include <dlfcn.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#define MAP_FAILED ((void*)-1)

static void w(const char*s){ write(2,s,strlen(s)); }
static const char HX[]="0123456789abcdef";
static void wh(unsigned long v){ char b[8]; for(int i=0;i<8;i++){ b[7-i]=HX[v&15]; v>>=4; } w("0x"); write(2,b,8); }
static void wi(long v){ char b[24]; int i=23; b[i]=0; if(v==0){ w("0"); return; }
    int neg=v<0; unsigned long u=neg?-v:v; while(u){ b[--i]='0'+u%10; u/=10; } if(neg) b[--i]='-'; w(b+i); }
static void werr(long r){ if(r<0||r==-1){ int e=errno; w(" errno="); wi(e); w(" ("); w(strerror(e)); w(")"); } }

static int armed;  /* only log once we start the probe */

int open(const char* p, int fl, ...){
    static int (*r)(const char*,int,...); if(!r) r=dlsym(RTLD_NEXT,"open");
    va_list a; va_start(a,fl); int m=va_arg(a,int); va_end(a);
    int ret=r(p,fl,m); int e=errno;
    if(armed){ w("  open(\""); w(p); w("\", "); wh(fl); w(") = "); wi(ret); errno=e; werr(ret); w("\n"); }
    errno=e; return ret;
}
int open64(const char* p, int fl, ...){
    static int (*r)(const char*,int,...); if(!r) r=dlsym(RTLD_NEXT,"open64");
    va_list a; va_start(a,fl); int m=va_arg(a,int); va_end(a);
    int ret=r(p,fl,m); int e=errno;
    if(armed){ w("  open64(\""); w(p); w("\", "); wh(fl); w(") = "); wi(ret); errno=e; werr(ret); w("\n"); }
    errno=e; return ret;
}
int ioctl(int fd, unsigned long req, ...){
    static int (*r)(int,unsigned long,...); if(!r) r=dlsym(RTLD_NEXT,"ioctl");
    va_list a; va_start(a,req); void* arg=va_arg(a,void*); va_end(a);
    int ret=r(fd,req,arg); int e=errno;
    if(armed){ w("  ioctl(fd="); wi(fd); w(", "); wh(req); w(") = "); wi(ret); errno=e; werr(ret); w("\n"); }
    errno=e; return ret;
}
void* mmap(void* ad, size_t len, int pr, int fl, int fd, off_t off){
    static void* (*r)(void*,size_t,int,int,int,off_t); if(!r) r=dlsym(RTLD_NEXT,"mmap");
    void* ret=r(ad,len,pr,fl,fd,off); int e=errno;
    if(armed){ w("  mmap(len="); wh(len); w(", prot="); wi(pr); w(", flags="); wh(fl); w(", fd="); wi(fd);
        w(", off="); wh((unsigned long)off); w(") = "); wh((unsigned long)ret);
        if(ret==MAP_FAILED){ errno=e; werr(-1); } w("\n"); }
    errno=e; return ret;
}
void* mmap64(void* ad, size_t len, int pr, int fl, int fd, off64_t off){
    static void* (*r)(void*,size_t,int,int,int,off64_t); if(!r) r=dlsym(RTLD_NEXT,"mmap64");
    void* ret=r(ad,len,pr,fl,fd,off); int e=errno;
    if(armed){ w("  mmap64(len="); wh(len); w(", prot="); wi(pr); w(", flags="); wh(fl); w(", fd="); wi(fd);
        w(", off="); wh((unsigned long)off); w(") = "); wh((unsigned long)ret);
        if(ret==MAP_FAILED){ errno=e; werr(-1); } w("\n"); }
    errno=e; return ret;
}
int connect(int fd, const struct sockaddr* sa, socklen_t l){
    static int (*r)(int,const struct sockaddr*,socklen_t); if(!r) r=dlsym(RTLD_NEXT,"connect");
    int ret=r(fd,sa,l); int e=errno;
    if(armed){ w("  connect(fd="); wi(fd); if(sa&&sa->sa_family==AF_UNIX){ w(", \""); w(((const struct sockaddr_un*)sa)->sun_path); w("\""); }
        w(") = "); wi(ret); errno=e; werr(ret); w("\n"); }
    errno=e; return ret;
}

typedef void* (*open_t)(int);
typedef int   (*close_t)(void*);
typedef int   (*setdbg_t)(int,int,int,int);
typedef int   (*getdbl_t)(void);
typedef int   (*meminfo_t)(int,void*);

static void dump_regions(void){
    void* u=dlopen("libucdd.so",RTLD_NOW|RTLD_GLOBAL);
    meminfo_t gm=u?(meminfo_t)dlsym(u,"UCDD_Get_MemInfo"):0;
    if(!gm){ w("[t6] UCDD_Get_MemInfo not found\n"); return; }
    /* region codes from libtiwin's id->region tables (both variants) */
    static const int reg[]={0xbd,0xdb,0x13e,0x163,0x176,0x126,0x127,0x12e,0x108,0x13f,0xbf};
    for(unsigned i=0;i<sizeof reg/sizeof reg[0];i++){
        unsigned int b[22]; memset(b,0,sizeof b);
        int r=gm(reg[i],b);
        w("[t6] meminfo region "); wh(reg[i]); w(" rc="); wi(r);
        w(" type="); wi((int)b[1]); w(" size="); wh(b[4]); w(" addr="); wh(b[6]); w(" raw:");
        for(int k=0;k<22;k++){ w(" "); wh(b[k]); }
        w("\n");
    }
}

int main(int argc, char** argv){
    w("[t6] tiwin6probe\n");
    if(argc>1 && strcmp(argv[1],"-")){
        int f=open(argv[1],O_RDONLY);
        if(f<0){ w("[t6] cannot read env file "); w(argv[1]); w("\n"); return 1; }
        static char eb[262144]; int n=0, k;
        while(n<(int)sizeof eb-1 && (k=read(f,eb+n,sizeof eb-1-n))>0) n+=k;
        close(f); eb[n]=0;
        int applied=0; char* p=eb;
        while(p<eb+n){ size_t L=strlen(p); char* eq=strchr(p,'=');
            if(eq&&eq>p){ *eq=0; setenv(p,eq+1,1); applied++; } p+=L+1; }
        w("[t6] env vars applied: "); wi(applied); w("\n");
    }
    void* h=dlopen("libtiwin.so.0",RTLD_NOW|RTLD_GLOBAL);
    if(!h){ w("[t6] dlopen libtiwin.so.0 failed: "); w(dlerror()); w("\n"); return 1; }
    open_t TiOpenDisplay=(open_t)dlsym(h,"TiOpenDisplay");
    close_t TiCloseDisplay=(close_t)dlsym(h,"TiCloseDisplay");
    if(!TiOpenDisplay){ w("[t6] no TiOpenDisplay\n"); return 1; }
    setdbg_t TiSetDebugPrint=(setdbg_t)dlsym(h,"TiSetDebugPrint");
    getdbl_t TiGetDblbufFlag=(getdbl_t)dlsym(h,"TiGetDblbufFlag");
    if(TiGetDblbufFlag){ w("[t6] TiGetDblbufFlag() = "); wi(TiGetDblbufFlag()); w("\n"); }
    dump_regions();
    if(TiSetDebugPrint){ TiSetDebugPrint(0xff,0xff,0xff,0xff); w("[t6] libtiwin debug output on\n"); }

    int ids[16], nid=0;
    for(int i=2;i<argc&&nid<16;i++) ids[nid++]=atoi(argv[i]);
    if(!nid) ids[nid++]=6;
    for(int i=0;i<nid;i++){
        w("[t6] TiOpenDisplay("); wi(ids[i]); w(") ...\n");
        armed=1; errno=0;
        void* d=TiOpenDisplay(ids[i]);
        int e=errno; armed=0;
        w("[t6] TiOpenDisplay("); wi(ids[i]); w(") = "); wh((unsigned long)d);
        if(!d){ w("  FAILED, last errno="); wi(e); w(" ("); w(strerror(e)); w(")"); }
        else w("  OK");
        w("\n");
        if(d && TiCloseDisplay){ TiCloseDisplay(d); w("[t6] closed\n"); }
    }
    return 0;
}
