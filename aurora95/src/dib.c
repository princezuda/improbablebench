/* Small device-independent bitmap codec for the Paint canvas.
   Byte loads keep untrusted disk offsets independent of C alignment. */
#include "os.h"

static u32 word(const u8 *p) {return p[0]+(p[1]<<8);}
static u32 dword(const u8 *p) {return word(p)+(word(p+2)<<16);}
static void putword(u8 *p,u32 n) {p[0]=n; p[1]=n>>8;}
static void putdword(u8 *p,u32 n) {putword(p,n);putword(p+2,n>>16);}
static int closest(const u32 *colors,u32 rgb) {
    int best=1000000,at=0;
    for (int i=0;i<16;i++) {
        int r=(int)((rgb>>16)&255)-(int)((colors[i]>>16)&255);
        int g=(int)((rgb>>8)&255)-(int)((colors[i]>>8)&255);
        int b=(int)(rgb&255)-(int)(colors[i]&255);
        int error=2*r*r+3*g*g+b*b;
        if (error<best) {best=error;at=i;}
    }
    return at;
}
typedef struct {
    int width,height,dx,dy,stride;
    u8 *pixels;
    const u32 *colors;
    int count;
    u8 map[256];
} Blit;
static void plot(const Blit *b,int x,int y,u8 index) {
    int target=(y*b->dy/b->height)*b->stride + x*b->dx/b->width;
    b->pixels[target]=index;
}
static int rle(Blit *b,const u8 *p,int n,int four) {
    int x=0,y=b->height-1;
    /* Every command consumes at least 2 bytes, even a zero displacement. */
    while (n>=2) {
        int run=p[0],v=p[1];
        n-=2;p+=2;
        if (!run) {
            if (v==1) return 1;
            if (v==0) { x=0; if (--y < -1) return 0; continue; }
            if (v==2) {
                if (n<2) return 0;
                x+=p[0];y-=p[1];p+=2;n-=2;
                if (x>b->width || y<0) return 0;
                continue;
            }
        }
        int length=run?run:v;
        int used=run?0:four?(length+1)/2:length;
        used+=used&1;
        if (used>n || y<0 || x+length>b->width) return 0;
        for(int j=0;j<length;j++) {
            int ix=run?v:p[four?j/2:j];
            if (four) ix=(j&1)?ix&15:ix>>4;
            if (ix>=b->count) return 0;
            plot(b,x++,y,b->map[ix]);
        }
        p+=used;n-=used;
    }
    return 0;
}

/* Decode into caller-owned scratch space. Fit without stretching; for
   reduction the last source pixel to reach each cell wins. */
int dib_read(const u8 *data,int n,u8 *out,int w,int h,const u32 *colors) {
    if (!data || !out || !colors || n<12 || n>MAX_DATA ||
          w<1 || h<1 || w>4096 || h>4096) return 0;
    int base=0,off=0;
    if (data[0]=='B' && data[1]=='M') {
        if (n<26) return 0;
        u32 size=dword(data+2);
        if (size>(u32)n || (size && size<26)) return 0;
        if (size) n=size;
        if (dword(data+10)>(u32)n) return 0;
        base=14;off=dword(data+10);
    }
    const u8 *p=data+base;
    int head=dword(p),depth,planes,width,height,top=0,comp=0,count=0;
    if (head==12) {
        width=word(p+4); height=word(p+6);
        planes=word(p+8);depth=word(p+10);
    } else {
        if ((head!=40 && head!=52 && head!=56 && head!=108 && head!=124) ||
             n-base<head) return 0;
        width=(i32)dword(p+4); height=(i32)dword(p+8);
        if (height < -4096) return 0;
        if (height<0) {height=-height;top=1;}
        planes=word(p+12);depth=word(p+14);
        comp=dword(p+16);
        if (comp<0 || comp>3 || dword(p+32)>256) return 0;
        count=dword(p+32);
    }
    if (width<=0 || height<=0 || width>4096 || height>4096 || planes!=1 ||
        (depth!=1 && depth!=4 && depth!=8 && depth!=16 && depth!=24 && depth!=32)) return 0;
    if ((comp==1 && (top || depth!=8)) || (comp==2 && (top || depth!=4)) ||
        (comp==3 && depth!=16 && depth!=32)) return 0;
    Blit b={width,height,width,height,w,out,colors,0,{0}};
    if (width>w || height>h) {
        if (width*h>=height*w) {
            b.dx=w;
            b.dy=height*w/width;
            if (!b.dy) b.dy=1;
        } else {
            b.dy=h;
            b.dx=width*h/height;
            if (!b.dx) b.dx=1;
        }
    }
    int at=base+head;
    u32 mask[3]={0xff0000,0xff00,0xff},shift[3]={0},max[3]={0};
    if (comp==3) {
        if (n-base<52) return 0;
        for (int j=0;j<3;j++) mask[j]=dword(p+40+4*j);
        if (head==40) at+=12;
    } else if (depth==16) {
        mask[0]=0x7c00;mask[1]=0x3e0;mask[2]=0x1f;
    }
    if (depth==16 || depth==32) {
        u32 occupied=0;
        for (int i=0;i<3;i++) {
            if (!mask[i] || (mask[i]&occupied) || (depth==16 && mask[i]>65535)) return 0;
            occupied|=mask[i];
            u32 m=mask[i];
            while (!(m&1)) {m>>=1;shift[i]++;}
            if (m>65535 || (m&(m+1))) return 0;
            max[i]=m;
        }
    }
    if (depth<=8) {
        if (!count) count=1<<depth;
        if (count>1<<depth) return 0;
    }
    int entry=head==12?3:4;
    if (at+entry*count>n) return 0;
    for (int i=0;i<count;i++,at+=entry)
        b.map[i]=closest(colors,word(data+at)+(data[at+2]<<16));
    b.count=count;
    if (!base) off=at;
    if (off<at || off>=n) return 0;
    memset(out,closest(colors,WHITE),w*h);
    if (comp==1 || comp==2) {
        for (int i=0;i<b.dy;i++) memset(out+i*w,b.map[0],b.dx);
        return rle(&b,data+off,n-off,comp==2);
    }
    int stride=(width*depth+31)/32*4;
    if (stride*height>n-off) return 0;
    for (int y=0;y<height;y++) {
        const u8 *row=data+off+(top?y:height-1-y)*stride;
        for (int x=0;x<width;x++) {
            int ix;
            if (depth<=8) {
                int bit=x*depth;
                int value=(row[bit/8]>>(8-depth-(bit&7))) & ((1<<depth)-1);
                if (value>=count) return 0;
                ix=b.map[value];
            } else if (depth==24) {
                ix=closest(colors,word(row+x*3)+(row[x*3+2]<<16));
            } else {
                u32 value=depth==16?word(row+2*x):dword(row+4*x);
                u32 rgb=0;
                for (int j=0;j<3;j++)
                    rgb=(rgb<<8)+(((value&mask[j])>>shift[j])*255+max[j]/2)/max[j];
                ix=closest(colors,rgb);
            }
            plot(&b,x,y,ix);
        }
    }
    return 1;
}
int dib_write(u8 *dst,int cap,const u8 *pixels,int w,int h,const u32 *colors) {
    if (!dst || !pixels || !colors || w<=0 || h<=0 || w>4096 || h>4096) return 0;
    int stride=((w+7)/8)*4, size=118+h*stride;
    if (size>cap) return 0;
    memset(dst,0,size);
    dst[0]='B';dst[1]='M';putdword(dst+2,size);putdword(dst+10,118);
    putdword(dst+14,40);putdword(dst+18,w);putdword(dst+22,h);
    putword(dst+26,1); putword(dst+28,4);
    putdword(dst+34,stride*h);putdword(dst+46,16);
    for (int i=0;i<16;i++) putdword(dst+54+i*4,colors[i]&0xffffff);
    for (int y=0;y<h;y++) for(int x=0;x<w;x++) {
        u8 ink=pixels[y*w+x];
        if (ink>15) return 0;
        dst[118+(h-y-1)*stride+x/2]|=ink<<(x%2?0:4);
    }
    return size;
}
