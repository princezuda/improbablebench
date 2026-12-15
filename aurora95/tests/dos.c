#include <stdio.h>
#include <stdarg.h>
#include <assert.h>
#include <string.h>
#include "../src/dos.c"

volatile u32 ticks;
static int logged;
static char recent[256];
void dirty(void) {}
void dos_log(const char *s){ ++logged;copy(recent,s,sizeof recent); }
int log_count(int mode){return 1;}
const char *log_line(int m,int i){return recent;}
void beep(int h,int m){}
void rect(int x,int y,int w,int h,u32 c){}
void text(int x,int y,const char*s,u32 c){}
void glyph(int x,int y,u8 ch,u32 c){ assert(x>=0 && y>=0); }
void launch(int id,int file){}
void close_app(int id){}
int fat_import(const char *s,int f){return -1;}
const char *fat_status(void){return "No disk";}
int run(const char *s){return 0;}
int app_open(int id){return id==DOS;}
const char *app_name(int id){return "DOS";}
int open_file(int id){return 1;}
int net_dns(const char *s){return 1;}
int net_ping(const char *s){return 1;}
const char *net_status(void){return "Disconnected.";}
const char *net_config(void){return "No address.";}
int ieq(const char *a,const char *b){return equal(a,b);}
void copy(char *to,const char *from,int cap){copystr(to,cap,from);}
void fmt(char *buf,int cap,const char *f,...){
    va_list ap;va_start(ap,f);vsnprintf(buf,cap,f,ap);va_end(ap);
}
static int command(const char *s){
    while (*s) key(*s++,0);
    key(13,0);
    draw(512,336);
    return last_status;
}
int main(void) {
    fs_init();
    dos_event(DOS,EV_OPEN,-1,1,0,512,336);
    assert(command("cd Documents")==0 && cwd==DOCS);
    assert(command("md \"a b\"")==0 && command("cd \"a b\"")==0);
    assert(command("cd ../")==0 && cwd==DOCS);
    assert(!command("echo alpha > a.txt") && !command("echo beta >>a.txt"));
    int id=fs_find(DOCS,"a.txt"); assert(id>=0);
    assert(!strcmp((char*)fs_data(id),"alpha\r\nbeta\r\n"));
    assert(!command("copy a.txt \"a b/f.txt\""));
    assert(!command("ren \"a b/f.txt\" g.txt"));
    assert(!command("move \"a b/g.txt\" ."));
    assert(!command("del g.txt") && fs_find(DOCS,"g.txt")==-1);
    assert(!command("restore g.txt") && fs_find(DOCS,"g.txt")>=0);
    assert(!command("dir *.txt /b") && !command("type g.txt"));
    assert(!command("find ALPHA g.txt") && command("find nowhere g.txt"));
    assert(!command("tree /f") && command("import d:/item.txt"));
    assert(!command("cd..") && cwd==ROOT);
    assert(command("not_a_real_program"));
    assert(command("reg set foo \"a b\"")==0 && !strcmp(reg_get("foo"),"a b"));
    const char scr[]="@echo off\r\nIF NOT EXIST documents/a.txt GOTO missing\nset var=%1\necho %var% > hi.txt\ngoto EOF\n:missing\nset var=oops";
    id=fs_create(APPS,"test.bat",0); assert(fs_write(id,scr,sizeof scr-1));
    assert(!command("test \"hello world\""));
    for (int i=0;i<30;++i) tick_batch();
    assert(!job.running && !strcmp((char*)fs_data(fs_find(ROOT,"hi.txt")),"hello world\r\n"));
    assert(fs_write(id,":l\ngoto l",9) && !command("test"));
    for (int i=0;i<5000;++i) tick_batch();
    assert(last_status && !job.running && logged>4000);
    assert(!command("CHARMAP"));
    key(K_UP,0);assert(!strcmp(entry,"CHARMAP"));
    key(K_DOWN,0);assert(!*entry);
    for(int i=0;i<500;++i) key('a',0);
    for(int i=0;i<500;++i) key(K_LEFT,0);
    key(K_DEL,0);key('z',0);
    assert(length(entry)==INPUT-1 && entry[0]=='z');
    draw(64,48);key(K_PGUP,0); draw(512,336);draw(1200,900);
    key('c',CTRL);assert(!*entry);
    puts("DOS passed filesystem, command editor, registry, batch, logging and redraw tests");
}
