/* Segmented 16-bit New Executable loader. Each segment has its own user
   descriptor and 64 KiB backing. Only fixed segments and ordinal imports
   with supported calling conventions can enter the program. */
#include "kernel.h"
enum { FIRST=6,NS=32,GATE=FIRST+NS,BASE=0x400000,THUNK=BASE+NS*65536 };
extern u32 gdt[];
static int active;
static u32 seglen[NS];
static u16 word(const u8*p){return p[0]+256*p[1];}
static void setword(u8*p,u16 n){p[0]=n;p[1]=n>>8;}
static u16 sel(u32 i){return (FIRST+i-1)*8+3;}
static void descriptor(u32 i,u32 addr,int data){
 gdt[i*2]=65535|(addr<<16);
 gdt[i*2+1]=(addr&0xff000000)|(data?0xf300:0xfb00)|((addr>>16)&255);
}
static int service(const u8*file,u32 len,u32 mods,u32 names,u32 nmods,u32 module,u32 ordinal){
 if(!module||module>nmods)return 0;
 u32 pos=names+word(file+mods+2*(module-1));
 if(pos>=len||file[pos]>12||pos+1+file[pos]>len)return 0;
 char lib[13];memcpy(lib,file+pos+1,file[pos]);lib[file[pos]]=0;
 if(ieq(lib,"KERNEL")){
  if(ordinal==1)return 1; // FatalExit
  if(ordinal==3)return 2; // GetVersion
  if(ordinal==37)return 3; // GetCurrentTask
 }
 if(ieq(lib,"USER")){
  if(ordinal==1)return 4; // MessageBox
  if(ordinal==104)return 5; // MessageBeep
  if(ordinal==13)return 6; // GetTickCount
 }
 return 0;
}
static int patch(u8*seg,u32 len,const u8*rec,u16 selector,u16 offset){
 unsigned type=rec[0],at=word(rec+2),size=type==3?4:2;
 if(type!=2&&type!=3&&type!=5)return 0;
 int add=rec[1]&4;
 for(int n=0;n<1024;n++){
  if(at+size>len)return 0;
  u16 next=word(seg+at);
  if(type==2)setword(seg+at,selector);
  else{
   setword(seg+at,offset+(add?next:0));
   if(type==3)setword(seg+at+2,selector);
  }
  if(add||next==65535)return 1;
  at=next;
 }
 return 0;
}
void ne_clear(void){
 active=0;memset(gdt+FIRST*2,0,(NS+1)*8);memset(seglen,0,sizeof seglen);
}
int ne_load(const u8*f,u32 n){
 if(n<128||word(f)!=0x5a4d)return 0;
 u32 p;memcpy(&p,f+60,4);if(p>n-64||word(f+p)!=0x454e)return 0;
 const u8*h=f+p;
 if(h[54]!=2||(word(h+12)&0x8000))return 0;
 u32 count=word(h+28),nm=word(h+30),table=p+word(h+34),mods=p+word(h+40),names=p+word(h+42);
 u32 shift=word(h+50),cs=word(h+22),ss=word(h+26),ds=word(h+14),ip=word(h+20),sp=word(h+24);
 if(!count||count>NS||nm>128||table+8*count>n||mods+nm*2>n||shift>15)return 0;
 if(!cs||cs>count||!ds||ds>count||ss>count)return 0;
 if(!ss)ss=ds;
 if(!sp)sp=65534;
 if(sp<16||(f[table+8*(cs-1)+4]&1)||!(f[table+8*(ss-1)+4]&1)||!(f[table+8*(ds-1)+4]&1))return 0;
 descriptor(GATE,THUNK,0);
 static const u8 cleanup[]={0,2,0,0,12,2,0};
 for(int i=1;i<=6;i++){
  // mov ax, service ; int 80h ; retf argument_bytes
  u8 code[]={0xb8,i,0,0xcd,128,0xca,cleanup[i],0};
  memcpy((void*)(usize)(THUNK+i*8),code,8);
 }
 for(u32 j=0;j<count;j++){
  const u8*r=f+table+8*j;u32 at=(u32)word(r)<<shift,len=word(r+2),flags=word(r+4);
  if(flags&0x18)return 0;
  if(!at)len=0;else if(!len)len=65536;
  if(at>n||len>n-at||(j+1==cs&&ip>=len))return 0;
  u32 addr=BASE+j*65536;u8*dest=(u8*)(usize)addr;
  memset(dest,0,65536);memcpy(dest,f+at,len);seglen[j]=65536;
  descriptor(FIRST+j,addr,flags&1);
  if(!(flags&0x100))continue;
  at+=len;if(at+2>n)return 0;
  u32 nr=word(f+at);at+=2;
  if(nr>512||at+nr*8>n)return 0;
  for(u32 k=0;k<nr;k++,at+=8){
   const u8*rec=f+at;u32 target=word(rec+4),off=word(rec+6);
   u16 selector;
   if((rec[1]&3)==0){
    target&=255;if(!target||target>count)return 0;
    selector=sel(target);
   }else if((rec[1]&3)==1){
    int id=service(f,n,mods,names,nm,target,off);
    if(!id)return 0;
    selector=GATE*8+3;off=id*8;
   }else return 0;
   if(!patch(dest,len,rec,selector,off))return 0;
  }
 }
 active=1;trace("NE / fixed segments linked");
 return ne_start(sel(cs),ip,sel(ds),sel(ss),sp);
}
static u8*address(u16 selector,u16 offset,u32 bytes){
 u32 i=(selector>>3)-FIRST;
 if(i>=NS||(selector&7)!=3||offset+bytes>seglen[i])return NULL;
 return (u8*)(usize)(BASE+i*65536+offset);
}
static void far_text(u8*ptr){
 u8*s=address(word(ptr+2),word(ptr),1);
 if(!s)return;
 char buf[128];int k=0;
 while(k<127&&k+word(ptr)<65536&&s[k]){buf[k]=s[k];k++;}
 buf[k]=0;native_output(buf);native_output("\n");
}
int ne_call(Frame*f){
 if(!active||f->cs!=GATE*8+3)return 0;
 u16 id=f->eax;u32 ret=0;
 if(id==1)user_stop(2);
 else if(id==2)ret=0x00000a03;
 else if(id==3)ret=1;
 else if(id==4){
  u8*stack=address(f->ss,f->user_sp,16);
  if(!stack){user_stop(-1);return 1;}
  far_text(stack+6);far_text(stack+10);ret=1;
 }else if(id==5)beep(620,100);
 else if(id==6)ret=ticks*10;
 else user_stop(-1);
 f->eax=ret&65535;f->edx=ret>>16;return 1;
}
