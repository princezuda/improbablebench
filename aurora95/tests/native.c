#include <assert.h>
#include <stdio.h>
#include "../src/native.c"
__asm__(".pushsection .userarea,\"awR\",@nobits\n.skip 0x800000\n.popsection\n"
        ".pushsection .dosarea,\"awR\",@nobits\n.skip 65536\n.popsection\n");
volatile u32 ticks;
volatile int user_state;
int ne_call(Frame*f){(void)f;return 0;}
void user_stop(int v){user_state=v;}
int com_start_task(u16 cs,u16 ip,u16 ss,u16 sp){
 return cs==0x9010&&ip==0&&ss==0x9010&&sp==0xf000;
}
static u32 call(u32 i,u32 a,u32 b,u32 c){
 u32 args[]={0,a,b,c,0,0};
 Frame f={.eax=i,.user_sp=0xbf0000};
 memcpy((void*)0xbf0000,args,sizeof args);native_syscall(&f);return f.eax;
}
int main(void){
 reset_heap();
 assert(pe_import("OLE32.DLL","CoGetMalloc")==STUBS+256);
 assert(*(u8*)(STUBS+256+8)==8);
 assert(call(14,0,0,0)==0&&call(14,0,0,0)==1);
 assert(call(16,1,0x501000,0)==0&&*(u32*)0x501000==OBJ);
 assert(*(u32*)OBJ==VT&&*(u32*)VT==STUBS+320);
 u32 iid[]={2,0,0xc0,0x46000000};memcpy((void*)0x501100,iid,16);
 assert(!call(20,OBJ,0x501100,0x501010)&&*(u32*)0x501010==OBJ);
 assert(call(20,OBJ,0xfffffffb,0x501010)==0x80004003);
 u32 p=call(23,OBJ,51,0);assert(p&&call(26,OBJ,p,0)==51);
 *(u8*)(usize)p=76;u32 q=call(24,OBJ,p,400);
 assert(q&&*(u8*)(usize)q==76&&!call(27,OBJ,p,0));
 assert(call(27,OBJ,q,0)&&!call(25,OBJ,q,0)&&nb==0);
 assert(!call(17,~0u,0,0));
 assert(call(22,OBJ,0,0)==1&&call(22,OBJ,0,0)==0);
 Frame invalid={.user_sp=0xbfffff,.eax=1};native_syscall(&invalid);assert(user_state==-1);
 struct {Frame r;u32 segs[4];} f={.r={.ip=256,.cs=0x9000,.eax=0x900,.edx=300},.segs={0,0x9000}};
 memcpy((void*)0x90100,"\xcd\x21\xcd\x21\xcd\x20",6);
 memcpy((void*)0x9012c,"test$",5);
 assert(dos_interrupt(&f.r)&&!strcmp(lines[0],"test"));
 f.r.eax=0x800;assert(dos_interrupt(&f.r)&&user_state==3&&f.r.ip==258);
 key='a';assert(dos_interrupt(&f.r)&&(u8)f.r.eax=='a');
 assert(dos_interrupt(&f.r)&&user_state==2);
 u16 m[20]={0x5a4d,40,1,1,2,0,0,0,0xf000,0,0,0,28,0,1,0};
 assert(mz((u8*)m,40,(void*)PSP)&&word16((void*)0x90101)==0x9010);
 m[14]=7;assert(!mz((u8*)m,40,(void*)PSP));
 puts("Native program services passed pointer bounds, COM allocator, VM86 interrupts, MZ fixups and malformed input");
}
