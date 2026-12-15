#include "kernel.h"

volatile u32 ticks,switches,heartbeats,demand;
volatile int user_state;
static u32 dir[1024] __attribute__((aligned(4096)));
static u32 pt[1024*1024] __attribute__((aligned(4096)));
static u32 idt[256][2];
static u32 tss[26];
extern u32 gdt[],vectors[];

static u8 stacks[3][32768] __attribute__((aligned(16)));
#include "schedule.h"
static int serial;
typedef struct {u32 n;char msg[512][128];} Ring;
static Ring first[3],*logs=first;
static inline u32 lock(void){u32 v;__asm__ volatile("pushfl;popl %0;cli":"=r"(v)::"memory");return v;}
static inline void unlock(u32 v){if(v&512)__asm__ volatile("sti":::"memory");}
static void send(u8 value){
 if(!serial)return;
 for(int i=0;i<12000;i++)if(inb(0x3fd)&32){outb(0x3f8,value);return;}
 serial=0;
}
static void record(int k,const char*s){
 char buf[128];fmt(buf,sizeof buf,"%08u %s",ticks,s);
 u32 prev=lock();Ring*r=logs+k;copy(r->msg[(r->n++)&511],buf,128);unlock(prev);
 for(char*p=buf;*p;p++)send(*p);
 send(13);send(10);
}
void trace(const char*s){record(0,s);}
void dos_log(const char*s){record(1,s);}
void fault_log(const char*s){record(2,s);}
int log_count(int k){return k<0||k>2?0:logs[k].n<512?(int)logs[k].n:512;}
const char*log_line(int k,int i){
 int n=log_count(k);return i<0||i>=n?"":logs[k].msg[(logs[k].n-n+i)&511];
}
static void paging(void){
 for(u32 i=0;i<1024;i++)dir[i]=(u32)&pt[i*1024]|7;
 for(u32 i=0;i<1024*1024;i++)pt[i]=(i<<12)|3;
 // Remove write access to the page-aligned kernel code and constants.
 extern u8 text_start[],text_end[];
 for(u32 i=(u32)text_start>>12;i<((u32)text_end>>12);i++)pt[i]&=~2u;
 for(int i=1024;i<3072;i++)pt[i]|=4;
 // Demand-backed log ring at 12 MiB, backed by reserved physical RAM at 1 MiB.
 for(int i=3072;i<3136;i++)pt[i]=0;
 __asm__ volatile("mov %0,%%cr3;mov %%cr0,%%eax;or $0x80010000,%%eax;mov %%eax,%%cr0"::"r"(dir):"eax","memory");
 Ring *r=(Ring*)0xc00000;memset(r,0,sizeof first);logs=r;
 trace("Paging active / demand-backed log rings");
}
static void tables(void){
 for(int i=0;i<256;i++){
  idt[i][0]=(vectors[i]&65535)|0x80000;
  idt[i][1]=(vectors[i]&0xffff0000)|(i==128?0xee00:0x8e00);
 }
 struct PACKED{u16 length;u32 base;} desc={sizeof idt-1,(u32)idt};
 __asm__ volatile("lidt %0"::"m"(desc):"memory");
 u32 base=(u32)tss;
 tss[1]=(u32)&stacks[2][32768];tss[2]=16;tss[25]=104<<16;
 gdt[10]=(base<<16)|103;gdt[11]=(base&0xff000000)|0x8900|((base>>16)&255);
 __asm__ volatile("ltr %%ax"::"a"(40):"memory");
}
static void pic(u16 p,u8 v){outb(p,v);outb(0x80,0);}
static void irqs(void){
 pic(0x20,17);pic(0xa0,17);pic(0x21,32);pic(0xa1,40);
 pic(0x21,4);pic(0xa1,2);pic(0x21,1);pic(0xa1,1);
 pic(0x21,0x18);pic(0xa1,0xef);
 outb(0x43,0x36);outb(0x40,11932&255);outb(0x40,11932>>8);
}
static void idle(void){for(;;)__asm__ volatile("hlt");}
static void monitor(void){
 u32 hash=0,prior=0;
 for(;;){
  // Recheck a read-only page of executable code under scheduler load.
  const volatile u8*p=(const volatile u8*)((u32)monitor&~4095u);
  for(int i=0;i<4096;i++)hash=(hash*33)^p[i];
  if(heartbeats&&prior!=hash)fault_log("Kernel code checksum changed");
  prior=hash;hash=0;heartbeats++;
  if(!(heartbeats%6000))trace("Watchdog heartbeat");
  work_at=ticks+4;
  __asm__ volatile("int $0x81":::"memory");
 }
}
static void thread(int n,u32 ip){
 Frame*f=(Frame*)&stacks[n-1][32768]-1;
 memset(f,0,sizeof *f);
 f->ds=f->es=f->fs=f->gs=n==3?35:16;
 f->cs=n==3?27:8;f->ip=ip;f->flags=0x202;
 f->user_sp=0xbfffc0;f->ss=35;saved[n]=f;
}
int user_start(u32 ip){
 if(user_state==1||ip<0x400000||ip>=0xa00000)return 0;
 u32 v=lock();thread(3,ip);user_state=1;unlock(v);return 1;
}
int ne_start(u16 cs,u16 ip,u16 ds,u16 ss,u16 sp){
 if(user_state==1)return 0;
 u32 v=lock();thread(3,ip);
 Frame*f=saved[3];f->cs=cs;f->ss=ss;f->user_sp=sp;
 f->ds=f->es=ds;f->fs=f->gs=0;
 user_state=1;unlock(v);return 1;
}
int com_start_task(u16 cs,u16 ip,u16 ss,u16 sp){
 if(user_state==1)return 0;
 u32 v=lock();
 // A VM86 IRET consumes four additional segment selectors after SS.
 Frame *f=(Frame*)(&stacks[2][32768]-16-sizeof(Frame));
 memset(f,0,sizeof *f);
 f->ip=ip;f->cs=cs;f->ss=ss;f->flags=0x20202;f->user_sp=sp;
 u32*segs=(u32*)(f+1);
 for(int i=0;i<4;i++)segs[i]=0x9000;
 saved[3]=f;user_state=1;unlock(v);return 1;
}
void user_stop(int reason){user_state=reason;}
static void crash(Frame*f,u32 cr2){
 char b[128];int user=(f->cs&3)==3||(f->flags&0x20000);
 fmt(b,128,"%s trap %u err %08x ip %08x addr %08x",user?"Program":"Kernel",f->num,f->err,f->ip,cr2);fault_log(b);
 if(!user){origin(0,0,sw,sh);rect(0,0,sw,sh,NAVY);text(12,10,"Infinity 95 / halted / serial COM1 115200",WHITE);text(12,38,b,WHITE);}
 fmt(b,128,"AX %08x BX %08x CX %08x DX %08x FLAGS %08x",f->eax,f->ebx,f->ecx,f->edx,f->flags);fault_log(b);
 if(!user)text(12,58,b,WHITE);
 fmt(b,128,"SI %08x DI %08x SP %08x BP %08x CS %04x",f->esi,f->edi,user?f->user_sp:f->esp,f->ebp,f->cs);fault_log(b);
 if(!user)text(12,78,b,WHITE);
 u32 p=f->ebp;
 for(int i=0;i<128;i++){
  if((p&3)||p<(user?0x400000u:0x1000000u)||p>(user?0xbffff8u:0x3fffff8u))break;
  u32*q=(u32*)p;fmt(b,128,"#%03d   %08x    return %08x",i,p,q[1]);fault_log(b);
  if(!user)text(12,104+i*16,b,WHITE);
  if(*q<=p)break;
  p=*q;
 }
 if(user){user_stop(-1);return;}
 present();for(;;)__asm__ volatile("cli;hlt");
}
Frame*interrupt(Frame*f){
 u32 n=f->num;
 if(n<32){
  u32 addr;__asm__ volatile("mov %%cr2,%0":"=r"(addr));
  if(n==14&&!(f->err&5)&&addr>=0xc00000&&addr<0xc40000){
   pt[addr>>12]=((addr&~4095u)-0xb00000)|3;
   __asm__ volatile("invlpg (%0)"::"r"(addr):"memory");demand++;return f;
  }
  if(n==13&&(f->flags&0x20000)&&current==3&&dos_interrupt(f))return user_state==1?f:schedule(f);
  crash(f,addr);return schedule(f);
 }
 if(n==128&&current==3){native_syscall(f);return user_state==1?f:schedule(f);}
 if(n==129)return schedule(f);
 if(n>=32&&n<48){
  int irq=n-32;
  if(irq==0)ticks++;
  if(irq==1||irq==12)input_irq();
  if(irq==5||irq==6||irq==7)device_irq(irq);
  if(irq>=8)outb(0xa0,0x20);
  outb(0x20,0x20);
  if(!irq)return schedule(f);
 }
 return f;
}
void kernel(void){
 outb(0x3f9,0);outb(0x3fb,0x80);outb(0x3f8,1);outb(0x3f9,0);outb(0x3fb,3);outb(0x3fa,7);outb(0x3fc,3);
 serial=inb(0x3fd)!=255;
 video();tables();paging();trace("Infinity 95 / protected mode");
 thread(1,(u32)monitor);thread(2,(u32)idle);
 input_init();irqs();__asm__ volatile("sti");
 devices_init();net_init();
 // Reserve a contiguous 64K segment for native VM86 COM code, preserving
 // the physical memory below 1M used by firmware.
 for(int i=0;i<16;i++)pt[144+i]=(0x200000+i*4096)|7;
 __asm__ volatile("mov %0,%%cr3"::"r"(dir):"memory");
 ui_init();
 u32 last=ticks-1;
 for(;;){
  poll_input();
  if(last!=ticks){last=ticks;devices_tick();net_tick();ui_tick();}
  if(refresh){refresh=0;render();present();}
  __asm__ volatile("cli":::"memory");gui_at=ticks+1;
  __asm__ volatile("sti;int $0x81":::"memory");
 }
}
