#include "kernel.h"
int sw=800,sh=600,mx=400,my=300,buttons,refresh;
u32 screen[600][800],accent=NAVY;
static int ox,oy,cw,ch,l,t,r,b;
static u8 font[256][16];
#ifndef HOST
static u32 old[600][800];
static u8 *fb;
static int pitch,depth;
static u32 channels[3][256];
static u32 pack(u32 c){return channels[0][(c>>16)&255]|channels[1][(c>>8)&255]|channels[2][c&255];}
void present(void){
 for(int y=0;y<sh;y++){
  u8*d=fb+y*pitch;
  for(int x=0;x<sw;x++){
   u32 c=screen[y][x];
   if(old[y][x]==c)continue;
   old[y][x]=c;
   if(depth==32)((volatile u32*)d)[x]=pack(c);
   else ((volatile u16*)d)[x]=pack(c);
  }
 }
}
void video(void){
 u8*m=(u8*)0x5400;
 depth=m[25];sw=*(u16*)(m+18);sh=*(u16*)(m+20);
 int lin=*(u16*)0x5204>=0x300&&*(u16*)(m+50)!=0;
 pitch=*(u16*)(m+(lin?50:16));fb=(u8*)*(u32*)(m+40);
 for(int i=0;i<3;i++){
  int j=(lin?54:31)+i*2,size=m[j],pos=m[j+1];
  if(size<1||size>8||pos+size>depth){size=depth==32?8:i==1?6:5;pos=depth==32?16-i*8:i==0?11:i==1?5:0;}
  for(int v=0;v<256;v++)channels[i][v]=(u32)(v>>(8-size))<<pos;
 }
 memset(old,255,sizeof old);
 fallback_font(font);
 mx=sw/2;my=sh/2;
}
#else
void video(void){fallback_font(font);}
void present(void){}
#endif
void dirty(void){refresh=1;}
static int min(int a,int b){return a<b?a:b;}
static int max(int a,int b){return a>b?a:b;}
void clip(int x,int y,int w,int h){
 l=max(0,ox+max(0,x));t=max(0,oy+max(0,y));r=min(sw,ox+min(cw,x+w));b=min(sh,oy+min(ch,y+h));
}
void origin(int x,int y,int w,int h){ox=x;oy=y;cw=w;ch=h;clip(0,0,w,h);}
void rect(int x,int y,int w,int h,u32 color){
 x+=ox;y+=oy;int right=min(r,x+w),bottom=min(b,y+h);x=max(l,x);y=max(t,y);
 for(int j=y;j<bottom;j++)for(int i=x;i<right;i++)screen[j][i]=color;
}
void pixel(int x,int y,u32 c){
 x+=ox;y+=oy;if(x>=l&&x<r&&y>=t&&y<b)screen[y][x]=c;
}
void line(int x,int y,int x2,int y2,u32 c){
 if(x==x2){rect(x,min(y,y2),1,max(y,y2)-min(y,y2)+1,c);return;}
 if(y==y2){rect(min(x,x2),y,max(x,x2)-min(x,x2)+1,1,c);return;}
 int sx=x<x2?1:-1,sy=y<y2?1:-1,dx=(x2-x)*sx,dy=(y-y2)*sy,e=dx+dy;
 if(dx>65536||dy< -65536||dx<0||dy>0)return;
 for(;;){
  pixel(x,y,c);if(x==x2&&y==y2)break;
  int e2=2*e;if(e2>=dy){e+=dy;x+=sx;}if(e2<=dx){e+=dx;y+=sy;}
 }
}
void glyph(int x,int y,u8 ch,u32 c){
 x+=ox;y+=oy;
 if(x>=r||y>=b||x+8<=l||y+16<=t)return;
 for(int j=max(y,t);j<min(y+16,b);j++){
  u8 v=font[ch][j-y];for(int i=max(x,l);i<min(x+8,r);i++)if(v&(128>>(i-x)))screen[j][i]=c;
 }
}
void text(int x,int y,const char*s,u32 c){
 for(;*s&&x+ox<r;s++,x+=8)glyph(x,y,(u8)*s,c);
}
static void edge(int x,int y,int w,int h,u32 hi,u32 low){
 rect(x,y,w,1,hi);rect(x,y,1,h,hi);rect(x+w-1,y,1,h,low);rect(x,y+h-1,w,1,low);
}
void bevel(int x,int y,int w,int h,int down){
 rect(x+2,y+2,w-4,h-4,FACE);
 edge(x,y,w,h,down?0x707070:WHITE,down?WHITE:BLACK);
 edge(x+1,y+1,w-2,h-2,down?BLACK:0xdfdfdf,down?0xdfdfdf:0x777777);
}
void button(int x,int y,int w,int h,const char*s,int d){
 bevel(x,y,w,h,d);int n=strlen(s);if(n>(w-3)/8)n=(w-3)/8;
 for(int i=0;i<n;i++)glyph(x+(w-n*8)/2+i*8+!!d,y+(h-16)/2+!!d,s[i],BLACK);
}
