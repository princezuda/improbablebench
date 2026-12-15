#define HOST 1
#include <assert.h>
#include <stdio.h>
#include <stdarg.h>
#include "../src/basic.c"
volatile u32 ticks;
File files[MAX_FILES];
static u8 disk[16][MAX_DATA+1];
void trace(const char *s){(void)s;}
void dirty(void){}
void beep(int hz,int ms){assert(hz>=37&&hz<=20000&&ms>0&&ms<=5500);}
void copy(char *dst,const char *s,int cap){while(--cap>0&&*s)*dst++=*s++;*dst=0;}
int ieq(const char *a,const char *b){while(*a&&upper(*a)==upper(*b))a++,b++;return !*a&&!*b;}
int fs_find(int dir,const char *name){for(int i=5;i<16;i++)if(files[i].parent==dir&&ieq(files[i].name,name))return i;return -1;}
int fs_create(int dir,const char *name,int folder){
    assert(!folder);assert(fs_find(dir,name)<0);
    for(int i=5;i<16;i++)if(!files[i].used){
        files[i].used=1;files[i].parent=dir;
        copy(files[i].name,name,MAX_NAME);return i;
    }
    return -1;
}
int fs_write(int f,const void *p,int len){assert(f>=5&&f<16&&len>=0&&len<=MAX_DATA);files[f].size=len;memcpy(disk[f],p,len);disk[f][len]=0;return 1;}
const u8 *fs_data(int f){assert(f>=5&&f<16);return disk[f];}
void fmt(char *s,int cap,const char *f,...){va_list ap;va_start(ap,f);vsnprintf(s,cap,f,ap);va_end(ap);}
void glyph(int x,int y,u8 ch,u32 rgb){(void)x;(void)y;(void)ch;(void)rgb;}
void rect(int x,int y,int w,int h,u32 rgb){(void)x;(void)y;(void)w;(void)h;(void)rgb;}
void text(int x,int y,const char *s,u32 rgb){(void)x;(void)y;(void)s;(void)rgb;}
void bevel(int x,int y,int w,int h,int down){(void)x;(void)y;(void)w;(void)h;(void)down;}
void button(int x,int y,int w,int h,const char *name,int down){(void)name;(void)x;(void)y;(void)w;(void)h;(void)down;}

static void run_code(const char *s,int limit){
    unsigned n=compile(s);
    if(!n)fprintf(stderr,"compile error %d %s\n%s\n",errline,err,s);
    assert(n&&valid(n));
    startvm();
    for(int i=0;i<limit&&vm.active;i++){step();ticks+=100;}
}
static void expect(const char *s,const char *out){
    run_code(s,2000);
    if(*err||vm.active)fprintf(stderr,"run error %d %s\n%s\n",errline,err,s);
    assert(!*err&&!vm.active);
    for(int i=0;out[i];i++){
        if(vm.console[0][i].ch!=(u8)out[i])fprintf(stderr,"mismatch at %d (got %d want %d)\n%s\n",i,vm.console[0][i].ch,out[i],s);
        assert(vm.console[0][i].ch==(u8)out[i]);
    }
}
#define EVENT(e,a,b) basic_event(BASIC,e,a,b,1,512,336)
static void ui(void){
    basic_init();
    int app=fs_find(APPS,"Rain.ibc");assert(app>=0);
    EVENT(EV_OPEN,app,1);EVENT(EV_TICK,0,0);EVENT(EV_DRAW,0,0);
    assert(ed.mode==OUTPUT&&vm.active&&!err[0]);
    EVENT(EV_KEY,'q',0);ticks+=20;EVENT(EV_TICK,0,0);
    assert(!vm.active&&!err[0]);
    EVENT(EV_KEY,27,0);EVENT(EV_KEY,'n',CTRL);
    const char *s="PRINT 2+3";
    while(*s){EVENT(EV_KEY,*s,0);s++;}
    EVENT(EV_DRAW,0,0);EVENT(EV_KEY,K_F2,SHIFT);
    EVENT(EV_KEY,'X',0);EVENT(EV_KEY,13,0);
    assert(fs_find(DOCS,"X.bas")>=0);
    EVENT(EV_KEY,K_F8,0);assert(vm.active&&vm.paused);
    EVENT(EV_TICK,0,0);assert(vm.pc==0);
    EVENT(EV_KEY,K_F8,0);assert(vm.pc>0);
    EVENT(EV_KEY,27,0);
    EVENT(EV_KEY,K_F6,0);
    int x=fs_find(APPS,"X.ibc");assert(x>=0);
    EVENT(EV_OPEN,x,1);EVENT(EV_TICK,0,0);
    assert(vm.console[0][0].ch=='5'&&!vm.active);
    disk[x][0]^=1;EVENT(EV_OPEN,x,1);assert(!vm.active);
}
static unsigned rnd(void){static unsigned r=42;r=r*1664525u+1013904223u;return r>>8;}
static void robustness(void){
    static const char *const pieces[]={
        "PRINT ","IF ","WHILE ","THEN ","ELSE ","ENDIF ","SOUND ","A$ ","( ",") ","1 ",", ","- ","+ ",
        "GOTO ","LOOP ","GOSUB ","DIM ","FOR ","NEXT ","RND ","EXIT ","INPUT ","DO ","END ","\n",": ","="
    };
    for(int pass=0;pass<10000;pass++){
        char buf[512]={0};
        int words=rnd()%50;
        for(int i=0;i<words;i++){
            int n=slen(buf);
            copy(buf+n,pieces[rnd()%(sizeof pieces/sizeof *pieces)],(int)sizeof buf-n);
        }
        unsigned size=compile(buf);
        if(size){assert(valid(size));startvm();step();}
    }
    // malformed programs including random bytecode with stack underflows
    for(int pass=0;pass<5000;pass++){
        char buf[512];int n=rnd()%500;
        for(int i=0;i<n;i++)buf[i]=(rnd()%127)+1;
        buf[n]=0;
        unsigned size=compile(buf);
        if(size)assert(valid(size));
        prog.count=rnd()%100+1;prog.magic=SIGNATURE;
        for(unsigned p=0;p<prog.count;p++)prog.code[p]=(Ins){rnd()%(HALT+1),0,1,rnd()%2};
        if(valid(HEADER+sizeof(Ins)*prog.count)){startvm();*err=0;step();}
    }
}
int main(void){
    assert(!compile("INPUT"));
    expect("DO:FOR I=1 TO 10: IF I=3 THEN EXIT FOR\nNEXT I:IF I=3 THEN EXIT DO\nLOOP:PRINT I","3");
    expect("PRINT LEN(Q$);STRING$(3,\"*\");SPACE$(2);SQR(9^2)","0***  9");
    expect("PRINT INT(RND * 1)","0");
    expect("10 PRINT 2+3*4;:GOSUB 90:END\n90 PRINT 18/3:RETURN","146");
    expect("FOR i=5 TO 1 STEP -2: PRINT i;: NEXT i","531");
    expect("DIM a(5)\na(4)=44:PRINT a(4) MOD 10","4");
    expect("DO: i=i+1: LOOP UNTIL i=5\nWHILE i>1: i=i-1:WEND\nPRINT i","1");
    expect("IF 1 THEN\nPRINT 1\nELSE\nPRINT 2\nEND IF","1");
    expect("IF 0 THEN PRINT 1 ELSE PRINT 2","2");
    expect("a$=\"M\"+\"oon\"\nPRINT MID$(UCASE$(a$),2,2);CHR$(65);LEN(a$);RIGHT$(a$,1)","OOA4n");
    expect("SCREEN 13:LINE (0,0)-(500,400),13,BF\nPSET (320,200),5\nPRINT POINT(319,199)","13");
    expect("PRINT -2147483648 / -1","-2147483648");
    expect("a=1\nagain: a=a+1:IF a<3 THEN GOTO again\nPRINT a","3");
    run_code("DIM a(2): a(3)=1",2);assert(*err);
    run_code("PRINT 1/0",2);assert(*err&&errline==1);
    run_code("recur: GOSUB recur",2);assert(*err);
    run_code("DO:LOOP",2);assert(!*err&&vm.active);
    assert(!compile("IF 1 THEN\n"));
    assert(!compile("GOTO missing"));
    assert(!compile("PRINT (((((((((((((((((((((((((((1"));
    run_code("INPUT A$\nPRINT A$",2);assert(vm.prompt>=0);
    vmkey('Q');vmkey(13);step();assert(vm.console[1][0].ch=='Q');
    run_code(guess,10);assert(vm.prompt>=0&&!*err);
    run_code(rain,600);assert(!vm.active&&!*err);
    ui();robustness();
    puts("BASIC compiler, programs, IDE, loader and malformed-input tests passed");
    return 0;
}
