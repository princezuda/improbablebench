#include "../src/ne.c"
#include <stdio.h>
#include <assert.h>
__asm__(".pushsection .userarea,\"awR\",@nobits\n.skip 0x800000\n.popsection\n");
extern u8 ne_demo[],ne_end[];
volatile u32 ticks;
u32 gdt[39*2];
static int starts,done,pieces;
void beep(int a,int b){}
void trace(const char*s){}
void native_output(const char*s){if(contains(s,"Greetings")||contains(s,"Infinity"))pieces++;}
void user_stop(int code){done=code;}
int ne_start(u16 cs,u16 ip,u16 ds,u16 ss,u16 sp){
 assert(cs==51&&ip==0&&ds==59&&ss==59&&sp==65532);
 starts++;return 1;
}
int main(void){
 u32 n=ne_end-ne_demo;
 ne_clear();assert(ne_load(ne_demo,n)&&starts==1);
 u8*code=(u8*)BASE;int seen=0;
 for(int j=0;j<20;j++)if(code[j]==0x9a){
  assert(word(code+j+3)==GATE*8+3&&word(code+j+1)==(seen?8:32));seen++;
 }
 assert(seen==2);
 Frame f={.cs=GATE*8+3,.ss=sel(2),.user_sp=0xff00,.eax=4};
 u16 args[]={0,0,0,0,59,18,59,0};
 memcpy((void*)0x41ff00,args,sizeof args);
 assert(ne_call(&f)&&pieces==2&&f.eax==1);
 f.eax=1;assert(ne_call(&f)&&done==2);
 ne_clear();assert(!ne_call(&f)&&!gdt[12]);
 u8 buf[512];memcpy(buf,ne_demo,n);
 buf[64+22]=33;assert(!ne_load(buf,n));
 for(u32 j=0;j<n;j++)assert(!ne_load(ne_demo,j));
 puts("NE16 fixed segment layout, imports, far pointers, dispatch and truncated image checks passed");
}
