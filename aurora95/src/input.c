#include "kernel.h"
static u16 queue[1024];
static volatile unsigned head,tail;
static int packet_len=3;
static int wait_empty(void){for(int i=0;i<100000;i++)if(!(inb(0x64)&2))return 1;return 0;}
static void cmd(u8 c){if(wait_empty())outb(0x64,c);}
static void data(u8 c){if(wait_empty())outb(0x60,c);}
static int read_data(void){for(int i=0;i<100000;i++)if(inb(0x64)&1)return inb(0x60);return -1;}
static int mouse_cmd(u8 c){cmd(0xd4);data(c);return read_data()==250;}
static int rate(int n){return mouse_cmd(243)&&mouse_cmd(n);}
void input_init(void){
 cmd(0xad);cmd(0xa7);
 for(int i=0;i<64&&(inb(0x64)&1);i++)inb(0x60);
 cmd(0x20);int v=read_data();
 if(v<0){trace("8042 unavailable");return;}
 cmd(0x60);data((v|0x43)&~0x30);cmd(0xa8);
 if(mouse_cmd(246)){
  if(rate(200)&&rate(100)&&rate(80)&&mouse_cmd(242)&&read_data()==3)packet_len=4;
  if(mouse_cmd(244))trace(packet_len==4?"PS/2 wheel":"PS/2 pointer");
 }
 cmd(0xae);data(244);read_data();
}
void input_irq(void){
 for(int i=0;i<16;i++){
  u8 s=inb(0x64);if(!(s&1))return;
  u8 v=inb(0x60);
  if((s&192)||((head+1)&1023)==tail)continue;
  queue[head]=v|((s&32)?256:0);
  __asm__ volatile("":::"memory");head=(head+1)&1023;
 }
}
static void keyboard(int code){
 static const char plain[]="\0\0331234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'\x60\0\\zxcvbnm,./\0*\0 ";
 static const char upper[]="\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
 static const int arrows[]={K_HOME,K_UP,K_PGUP,'-',K_LEFT,0,K_RIGHT,'+',K_END,K_DOWN,K_PGDN,K_INS,K_DEL};
 static int ext,held,caps,skip;
 if(skip){skip--;return;}
 if(code==225){skip=5;return;}
 if(code==224){ext=1;return;}
 int ex=ext;ext=0;
 int sc=code&127,down=code<128;
 int m=(sc==42||sc==54)?SHIFT:sc==29?CTRL:sc==56?ALT:0;
 if(m){
  if(m==SHIFT&&ex)return;
  if((m==SHIFT&&sc==54)||(m!=SHIFT&&ex))m<<=3;
  if(down)held|=m;else held&=~m;
  return;
 }
 int mods=(held|(held>>3))&7;
 if(!down)return;
 if(sc==58){caps^=1;return;}
 int k=0;
 if(sc==91||sc==92)k=K_F12;
 else if(sc>=59&&sc<=68)k=K_F1+sc-59;
 else if(sc==87||sc==88)k=K_F11+sc-87;
 else if(sc>=71&&sc<=83)k=arrows[sc-71];
 else if(sc<(int)sizeof plain){
  int letter=plain[sc]>='a'&&plain[sc]<='z';
  int shift=(mods&SHIFT)^(letter&&caps);
  k=(shift&&!(mods&CTRL)?upper:plain)[sc];
  if(ex&&sc==53)k='/';
 }
 if(k)input_key(k,mods);
}
void poll_input(void){
 static int n;static u8 buf[4];static u32 prev;
 for(int count=0;tail!=head&&count<1024;count++){
  int v=queue[tail];tail=(tail+1)&1023;
  if(v<256){keyboard(v);continue;}
  if(ticks-prev>10)n=0;
  prev=ticks;
  if(n==0&&!(v&8))continue;
  buf[n++]=v;
  if(n==packet_len){
   n=0;if(buf[0]&192)continue;
   int dx=buf[1]-((buf[0]&16)?256:0),dy=buf[2]-((buf[0]&32)?256:0);
   input_mouse(mx+dx,my-dy,buf[0]&7,packet_len==4?(i8)buf[3]:0);
  }
 }
}
