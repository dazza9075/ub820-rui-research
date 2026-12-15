/* libeslfix.so: work around a libtiwin start-up order bug that breaks BD external
 * subtitles (/mnt/usb/sub/sub.srt) on single-buffer models such as the DP-UB420.
 *
 * Bug: libtiwin picks the memory region behind a display id from one of two tables,
 * chosen by TiGetDblbufFlag(). That flag starts at -1 and is only set (from gserver)
 * after the first successful TiOpenDisplay() in a process. -1 selects the double-buffer
 * table. The subtitle code's first call is TiOpenDisplay(6); on a single-buffer player
 * plane 6's double-buffer region is not reserved, so the open fails ("TiOpenDisplay err")
 * and the real mode is never learned.
 *
 * Fix: interpose TiOpenDisplay. If the flag is still -1 and the id is not 0, open and
 * close display 0 once first (that sets the flag), then make the real call. On a
 * double-buffer player the flag becomes the same value it would have had, so nothing
 * changes there.
 *
 * Version 2: the subtitle code also needs memory region 0x333 (its 1498x408 ARGB text buffer).
 * Some models (DP-UB420) do not reserve it. If /tmp/eslfix/donor holds a region id (hex), calls
 * to UCDD_Map_Mem / UCDD_Get_MemInfo / UCDD_Unmap_Mem for 0x333 are sent to that id instead,
 * but only when 0x333 itself is not reserved. "force <id>" in the file swaps it even when 0x333
 * exists (for testing on a model that has it). With no file, those calls pass through unchanged.
 * Only id 0x333 is ever rewritten, and only apl_meda_bdplay's subtitle code uses it.
 *
 * Use: LD_PRELOAD=/path/libeslfix.so in the environment of apl_meda_bdplay.
 * Log: one line per call to /tmp/eslfix.log (and stderr).
 * Build: zig cc -target arm-linux-gnueabihf.2.20 -O1 -s -shared -fPIC eslfix.c -o libeslfix.so -ldl */
#define _GNU_SOURCE
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>

typedef void* (*open_t)(int);
typedef int   (*close_t)(void*);
typedef int   (*getdbl_t)(void);

static void lg(const char* s){
    int f=open("/tmp/eslfix.log",O_WRONLY|O_CREAT|O_APPEND,0644);
    if(f>=0){ write(f,s,strlen(s)); close(f); }
    write(2,s,strlen(s));
}
static void lgi(const char* a, long v, const char* b){
    char buf[160]; char num[24]; int i=23; num[i]=0;
    unsigned long u=v<0?-v:v; if(!u) num[--i]='0'; while(u){ num[--i]='0'+u%10; u/=10; } if(v<0) num[--i]='-';
    buf[0]=0; strncat(buf,a,60); strncat(buf,num+i,24); strncat(buf,b,60); lg(buf);
}

static void lgx(const char* a, unsigned long v, const char* b){
    char buf[160]; char num[16]; int i=15; num[i]=0;
    do{ num[--i]="0123456789abcdef"[v&15]; v>>=4; }while(v);
    buf[0]=0; strncat(buf,a,70); strncat(buf,"0x",3); strncat(buf,num+i,16); strncat(buf,b,70); lg(buf);
}

static void* sym(const char* n){
    void* p=dlsym(RTLD_NEXT,n);
    if(!p){ void* h=dlopen("libtiwin.so.0",RTLD_NOW|RTLD_GLOBAL); if(h) p=dlsym(h,n); }
    return p;
}

void* TiOpenDisplay(int id){
    static open_t real; static close_t rclose; static getdbl_t rget; static int done;
    if(!real){ real=(open_t)sym("TiOpenDisplay"); rclose=(close_t)sym("TiCloseDisplay"); rget=(getdbl_t)sym("TiGetDblbufFlag"); }
    if(!real){ lg("[eslfix] real TiOpenDisplay not found\n"); return 0; }
    if(!done && id!=0 && rget){
        done=1;
        int f=rget();
        lgi("[eslfix] first open of id ", id, "");
        lgi(", dblbuf flag=", f, "\n");
        if(f==-1){
            void* d0=real(0);
            lgi("[eslfix] pre-open display 0: ", d0?1:0, d0?" ok\n":" FAILED\n");
            if(d0 && rclose) rclose(d0);
            lgi("[eslfix] dblbuf flag now ", rget(), "\n");
        }
    }
    void* d=real(id);
    lgi("[eslfix] TiOpenDisplay(", id, d?") ok\n":") FAILED\n");
    return d;
}

/* ---- v2: region 0x333 redirect ---- */
#define ESL_REGION 0x333
typedef int (*ucdd4_t)(int, void*, void*, void*);
typedef int (*meminfo_t)(int, void*);

static void* usym(const char* n){
    void* p=dlsym(RTLD_NEXT,n);
    if(!p){ void* h=dlopen("libucdd.so",RTLD_NOW|RTLD_GLOBAL); if(h) p=dlsym(h,n); }
    return p;
}
static meminfo_t real_info(void){ static meminfo_t r; if(!r) r=(meminfo_t)usym("UCDD_Get_MemInfo"); return r; }

/* Returns the id to use for a call that asked for `id`. Decided once per process. */
static int map_id(int id){
    static int decided, target;
    if(id!=ESL_REGION) return id;
    if(!decided){
        decided=1; target=ESL_REGION;
        char b[64]; int n=0, f=open("/tmp/eslfix/donor",O_RDONLY);
        if(f>=0){ n=read(f,b,sizeof b-1); close(f); }
        if(n<=0){ lg("[eslfix] no /tmp/eslfix/donor, region 0x333 passes through\n"); return target; }
        b[n]=0;
        char* p=b; int force=0;
        if(!strncmp(p,"force",5)){ force=1; p+=5; }
        while(*p==' '||*p=='\t') p++;
        unsigned long d=0; if(p[0]=='0'&&(p[1]=='x'||p[1]=='X')) p+=2;
        while((*p>='0'&&*p<='9')||(*p>='a'&&*p<='f')||(*p>='A'&&*p<='F')){
            d=d*16+(*p<='9'?*p-'0':(*p|32)-'a'+10); p++; }
        if(!d || d>0x334){ lg("[eslfix] /tmp/eslfix/donor unreadable, region 0x333 passes through\n"); return target; }
        unsigned int w[22]; memset(w,0,sizeof w);
        meminfo_t mi=real_info();
        int rc=mi?mi(ESL_REGION,w):-1;
        int have=(rc==0 && (w[1]==0||w[1]==1) && w[4]!=0);
        lgx("[eslfix] region 0x333: rc ", (unsigned)rc, ""); lgx(", type ", w[1], ""); lgx(", size ", w[4], "\n");
        if(have && !force){ lg("[eslfix] 0x333 is reserved here, donor not needed\n"); return target; }
        memset(w,0,sizeof w); rc=mi?mi((int)d,w):-1;
        if(rc!=0 || !(w[1]==0||w[1]==1) || w[4]<0x253940){
            lgx("[eslfix] donor ", d, " is not a usable region (rc "); lgx("", (unsigned)rc, ""); lgx(", type ", w[1], ""); lgx(", size ", w[4], "), not used\n");
            return target;
        }
        target=(int)d;
        lgx("[eslfix] region 0x333 -> donor ", d, force?" (forced)":""); lgx(", size ", w[4], ""); lgx(", addr ", w[2], "\n");
    }
    return target;
}

int UCDD_Get_MemInfo(int id, void* info){
    meminfo_t r=real_info(); if(!r) return -1;
    int m=map_id(id); int rc=r(m,info);
    if(id==ESL_REGION){ lgx("[eslfix] UCDD_Get_MemInfo(", id, ""); lgx(" as ", m, ""); lgx(") = ", (unsigned)rc, ""); lgx(", type ", info?((unsigned*)info)[1]:0, "\n"); }
    return rc;
}
int UCDD_Map_Mem(int id, void* a, void* b, void* c){
    static ucdd4_t r; if(!r) r=(ucdd4_t)usym("UCDD_Map_Mem"); if(!r) return -1;
    int m=map_id(id); int rc=r(m,a,b,c);
    if(id==ESL_REGION){ lgx("[eslfix] UCDD_Map_Mem(", id, ""); lgx(" as ", m, ""); lgx(") = ", (unsigned)rc, "\n"); }
    return rc;
}
int UCDD_Unmap_Mem(int id, void* a, void* b, void* c){
    static ucdd4_t r; if(!r) r=(ucdd4_t)usym("UCDD_Unmap_Mem"); if(!r) return -1;
    int m=map_id(id); int rc=r(m,a,b,c);
    if(id==ESL_REGION){ lgx("[eslfix] UCDD_Unmap_Mem(", id, ""); lgx(" as ", m, ""); lgx(") = ", (unsigned)rc, "\n"); }
    return rc;
}
