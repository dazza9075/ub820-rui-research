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
