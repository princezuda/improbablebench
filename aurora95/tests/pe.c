/* Native host validation uses only the two fixtures built by pe_demo.py. */
#include "os.h"

__asm__(".pushsection .data\n"
        "demo: .incbin \"build/demo.exe\"\n"
        "library_image: .incbin \"build/greeting.dll\"\n"
        ".popsection\n");
extern u8 demo[1536],library_image[2048];
File files[MAX_FILES]={
    [5]={1,0,1,sizeof demo,"demo.exe"},
    [6]={1,0,1,sizeof library_image,"greeting.dll"}
};
const u8 *fs_data(int f) { return f==5?demo:library_image; }
int fs_find(int dir,const char *s) {
    return files[6].used && dir==1 && !strcmp(s,"greeting.dll")?6:-1;
}
void copy(char *d,const char *s,int cap) {
    while (--cap>0 && *s) *d++=*s++;
    *d=0;
}
void trace(const char *s){ (void)s; }
#ifdef NATIVE_DEMO
void *memset(void *d,int c,usize n) {
    for (usize i=0;i<n;++i) ((u8*)d)[i]=(u8)c;
    return d;
}
void *memcpy(void *d,const void *s,usize n) {
    for (usize i=0;i<n;++i) ((u8*)d)[i]=((const u8*)s)[i];
    return d;
}
int strcmp(const char *a,const char *b) {
    while (*a && *a==*b) { ++a; ++b; }
    return (u8)*a-(u8)*b;
}
__asm__(".pushsection .testarena,\"aw\",@nobits\n"
        ".align 4096\n"
        "arena: .skip 0x600000\n"
        ".popsection\n");
extern u8 arena[0x600000];
static int shown;
static __attribute__((stdcall)) int message(u32 window,const char *content,const char *caption,u32 style) {
    shown=!window && !style && !strcmp(content,"Hello from greeting.dll!") &&
          !strcmp(caption,"Infinity 95");
    return 1;
}
static __attribute__((noreturn)) void quit(int result) {
    __asm__ volatile("int $0x80"::"a"(1),"b"(result):"memory");
    __builtin_unreachable();
}
static __attribute__((stdcall,noreturn)) void finish(int code) { quit(!shown||code); }
u32 pe_import(const char *lib,const char *name) {
    if (!strcmp(lib,"USER32.dll") && !strcmp(name,"MessageBoxA")) return (u32)message;
    if (!strcmp(lib,"KERNEL32.dll") && !strcmp(name,"ExitProcess")) return (u32)finish;
    return 0;
}
void _start(void) {
    if ((u32)arena!=0x400000) quit(2);
    u32 entry=pe_load(5,arena);
    if (entry!=0x401000) quit(3);
    /* Make the linked fixtures read-only and executable in this process. */
    int rc;
    __asm__ volatile("int $0x80":"=a"(rc):"a"(125),"b"(arena),"c"(sizeof arena),"d"(5):"memory");
    if (rc) quit(4);
    ((void(*)(void))entry)();
    quit(5);
}
#else
#include <stdio.h>
#include <assert.h>
static u8 area[0x600002];
static u8 *const arena=area+1;
u32 pe_import(const char *lib,const char *name) {
    if (!strcmp(lib,"USER32.dll") && !strcmp(name,"MessageBoxA")) return 0xaa00;
    if (!strcmp(lib,"KERNEL32.dll") && !strcmp(name,"ExitProcess")) return 0xbb00;
    return 0;
}
static u32 get(u32 i) {
    return arena[i]|((u32)arena[i+1]<<8)|((u32)arena[i+2]<<16)|((u32)arena[i+3]<<24);
}
static void reject(u8 *img,int pos,u8 v) {
    u8 tmp=img[pos];
    img[pos]=v;
    assert(pe_load(5,arena)==0);
    assert(!get(0x1000) && !get(0x11000));
    assert(*area==123 && area[sizeof area-1]==234);
    img[pos]=tmp;
}
int main(void) {
    *area=123;area[sizeof area-1]=234;
    assert(pe_load(5,arena)==0x401000);
    assert(get(0x2080)==0xbb00 && get(0x2090)==0x411000);
    assert(get(0x12080)==0xaa00 && get(0x11003)==0x411080);
    assert(get(0x11008)==0x4110a0 && get(0x11010)==0x412080);
    assert(!pe_load(-1,arena) && !pe_load(MAX_FILES,arena));
    files[6].used=0; assert(!pe_load(5,arena)); files[6].used=1;
    reject(demo,0,0); reject(demo,63,255); reject(demo,68,0);
    reject(demo,88+19,255); reject(demo,88+59,255);
    reject(demo,312+23,255); reject(demo,0x443,127);
    reject(demo,0x4e2,'L'); reject(demo,0x400+19,0xff);
    reject(library_image,0x500+31,255); reject(library_image,0x538,1);
    reject(library_image,0x60b,255); reject(library_image,0x604,1);
    for (int i=0;i<256;++i) {
        int pos=(i*37)%sizeof library_image;
        library_image[pos]^=0xff;
        u32 p=pe_load(5,arena);
        assert(!p || p==0x401000);
        assert(*area==123 && area[sizeof area-1]==234);
        library_image[pos]^=0xff;
    }
    puts("PE32 mapping, DLL binding, relocation and invalid image checks passed");
}
#endif
