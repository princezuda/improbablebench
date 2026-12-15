/* Native tests link the real renderer, RAM file store and app event handlers.
   Audio hooks count and validate requests. No device output is assumed. */
#include <assert.h>
#include <stdio.h>
#include "../src/kernel.h"
#include "../src/apps.c"
#include "../src/dib.c"

volatile u32 ticks;
static int speaker_calls,fm_calls,pcm_calls,pcm_ok;
static char last_status[MAX_PATH];
void status(const char *s){copy(last_status,s,MAX_PATH);}
void beep(int f,int ms) {
    if (!f) return;
    assert(f>=260 && f<=524 && ms>0 && ms<=230);
    speaker_calls++;
}
void adlib(int f,int ms) {
    if (!f) return;
    assert(f>=130 && f<=262 && ms>0 && ms<=230);
    fm_calls++;
}
int pcm(const u8 *p,int n,int rate) {
    assert(rate==8000 && p && n>32 && n<2048);
    int varies=0;
    for (int i=0;i<n;i++) varies|=p[i]!=128;
    assert(varies);
    ++pcm_calls;
    return pcm_ok;
}

#define EVT(id,e,a,b,c) apps_event(id,e,a,b,c,512,336)
#define KEY(id,k,m) EVT(id,EV_KEY,k,m,0)
#define CLICK(id,x,y) EVT(id,EV_DOWN,x,y,1)
#define OPEN(id,f) EVT(id,EV_OPEN,f,1,0)
#define DRAW(id) EVT(id,EV_DRAW,0,0,0)
static void test_notes(void) {
    OPEN(NOTES,-1);
    for(int i=0;i<72;i++) KEY(NOTES,'a',0);
    assert(notes.left>0 && notes.now.len==72);
    KEY(NOTES,'a',CTRL);
    KEY(NOTES,'x',CTRL);
    assert(notes.copied==72 && !notes.now.len);
    KEY(NOTES,'v',CTRL);
    KEY(NOTES,8,0);
    assert(notes.now.len==71);
    KEY(NOTES,'z',CTRL);
    assert(notes.now.len==72);
    for(int i=0;i<42;i++) KEY(NOTES,13,0);
    DRAW(NOTES);
    assert(notes.top>0 && notes.lines==43);
    EVT(NOTES,EV_WHEEL,-100,0,0);
    assert(!notes.top);
    CLICK(NOTES,501,265);
    assert(notes.top>0);
    KEY(NOTES,K_HOME,CTRL);
    KEY(NOTES,K_RIGHT,SHIFT);
    assert(notes.now.caret==1 && !notes.now.mark);
    KEY(NOTES,'b',0);
    KEY(NOTES,'s',CTRL);
    int f=notes.doc.id;
    assert(f>=5 && files[f].size==114 && fs_data(f)[0]=='b');
    assert(fs_write(f,"update",6));
    KEY(NOTES,'c',0);
    KEY(NOTES,'s',CTRL);
    assert(notes.doc.id!=f && files[f].size==6);
    assert(fs_write(f,"a\r\nb\r\n",6));
    OPEN(NOTES,f);
    assert(notes.now.len==4 && notes.lines==3);
    KEY(NOTES,'s',CTRL);
    assert(!memcmp(fs_data(f),"a\r\nb\r\n",6));
    static u8 lots[MAX_DATA];
    memset(lots,10,sizeof lots);
    assert(fs_write(f,lots,sizeof lots));
    OPEN(NOTES,f);
    KEY(NOTES,K_END,CTRL);
    KEY(NOTES,'x',0);
    assert(notes.lines==MAX_DATA+1 && notes.now.len==MAX_DATA);
    DRAW(NOTES);
    KEY(NOTES,8,0);
    assert(notes.lines==MAX_DATA);
    assert(fs_write(f,"\0",1));
    OPEN(NOTES,f);
    assert(notes.lines==MAX_DATA);
}
static void test_paint(void) {
    OPEN(PAINT,-1);
    CLICK(PAINT,5,30);
    EVT(PAINT,EV_MOVE,205,230,1);
    EVT(PAINT,EV_MOVE,655,550,1);
    EVT(PAINT,EV_UP,100,140,0);
    for(int i=0;i<=100;i++) assert(!paint.pixels[i*PW+i]);
    KEY(PAINT,'z',CTRL);
    for(int i=0;i<AREA;i++) assert(paint.pixels[i]==8);
    CLICK(PAINT,280,10);
    CLICK(PAINT,5,30);
    for(int i=0;i<AREA;i++) assert(!paint.pixels[i]);
    EVT(PAINT,EV_WHEEL,30,0,0);
    assert(paint.top>0);
    KEY(PAINT,K_RIGHT,0);
    DRAW(PAINT);
    assert(paint.left==5);
    CLICK(PAINT,340,10);
    assert(paint.zoom==3);
    for(int i=0;i<AREA;i++) paint.pixels[i]=(i/17)%16;
    KEY(PAINT,'s',CTRL);
    int f=paint.doc.id;
    assert(f>=5 && files[f].size==INKSIZE);
    CLICK(PAINT,395,10);
    int bmp=fs_find(DOCS,"Art1.bmp");
    assert(bmp>=5 && files[bmp].size==31862);
    KEY(PAINT,'n',CTRL);
    OPEN(PAINT,bmp);
    for(int i=0;i<AREA;i++) assert(paint.pixels[i]==(i/17)%16);
    assert(paint.doc.id==-1);
    KEY(PAINT,'n',CTRL);
    OPEN(PAINT,f);
    for(int i=0;i<AREA;i++) assert(paint.pixels[i]==(i/17)%16);
    assert(paint.doc.id==f);
}
static void test_codec(void) {
    u8 src[512]={0},dst[128],tiny[4];
    for(int i=0;i<63;i++) dst[i]=i%16;
    assert(!dib_write(src,100,dst,7,9,inks));
    int n=dib_write(src,sizeof src,dst,7,9,inks);
    for(int i=0;i<n;i++) assert(!dib_read(src,i,dst,7,9,inks));
    assert(dib_read(src,n,dst,7,9,inks));
    assert(dib_read(src+14,n-14,dst,7,9,inks));
    for(int i=0;i<63;i++) assert(dst[i]==i%16);
    assert(dib_read(src,n,tiny,2,2,inks));
    memset(src,0,sizeof src);
    putdword(src,40);putdword(src+4,2);putdword(src+8,(u32)-1);
    putword(src+12,1);putword(src+14,24);
    putdword(src+40,inks[11]);putdword(src+43,inks[5]);
    assert(dib_read(src,48,tiny,2,1,inks) && tiny[0]==11 && tiny[1]==5);
    putword(src+14,32);
    putdword(src+40,inks[1]);putdword(src+44,inks[8]);
    assert(dib_read(src,48,tiny,2,1,inks) && tiny[0]==1 && tiny[1]==8);
    putword(src+14,16);putdword(src+16,3);
    putdword(src+40,0xf800);putdword(src+44,0x7e0);putdword(src+48,31);
    putdword(src+52,0x0000ffff);
    assert(dib_read(src,56,tiny,2,1,inks) && tiny[0]==8 && tiny[1]==0);
    putdword(src+44,0xa00);
    assert(!dib_read(src,56,tiny,2,1,inks));
    putdword(src+8,1);putword(src+14,1);putdword(src+16,0);
    putdword(src+40,inks[0]);putdword(src+44,inks[8]);src[48]=0x40;
    assert(dib_read(src,52,tiny,2,1,inks) && tiny[0]==0 && tiny[1]==8);
    putdword(src+4,4);putdword(src+32,2);
    putword(src+14,8);putdword(src+16,1);
    const u8 packed8[]={0,4,1,1,0,1,0,0,0,1};
    memcpy(src+48,packed8,sizeof packed8);
    assert(dib_read(src,58,tiny,4,1,inks));
    assert(tiny[0]==8 && tiny[1]==8 && !tiny[2] && tiny[3]==8);
    putword(src+14,4);putdword(src+16,2);
    const u8 packed4[]={4,0x01,0,1};
    memcpy(src+48,packed4,sizeof packed4);
    assert(dib_read(src,52,tiny,4,1,inks) && !tiny[0] && tiny[1]==8);
    src[48]=5;
    assert(!dib_read(src,52,tiny,4,1,inks));
    src[48]=4;src[49]=0x12;
    assert(!dib_read(src,52,tiny,4,1,inks));
    u32 state=1234;
    for(int j=0;j<16000;j++) {
        state=state*1664525u+1013904223u;
        u8 pos=state>>24,byte=src[pos];
        src[pos]^=state>>12;
        dib_read(src,state%512,tiny,2,2,inks);
        src[pos]=byte;
    }
}
static void test_pulse(void) {
    ticks=0xfffffff0;
    OPEN(PULSE,-1);
    KEY(PULSE,' ',0);
    assert(speaker_calls && fm_calls && pcm_calls && pulse.pcm_warn);
    pcm_ok=1;
    for(int i=0;i<1500;i++) {ticks++;EVT(PULSE,EV_TICK,0,0,0);}
    assert(pulse.step==8 && !pulse.phase && !pulse.pcm_warn);
    KEY(PULSE,' ',0);
    assert(!pulse.playing);
    KEY(PULSE,'n',CTRL);
    CLICK(PULSE,40,76);
    assert(pulse.seq.note[0][0]==13);
    KEY(PULSE,'s',CTRL);
    int f=pulse.doc.id;
    assert(f>=5);
    KEY(PULSE,'n',CTRL);
    OPEN(PULSE,f);
    assert(pulse.seq.note[0][0]==13);
    Sequence invalid=song;
    invalid.bpm=0;
    fs_write(f,&invalid,sizeof invalid);
    OPEN(PULSE,f);
    assert(pulse.seq.bpm==104 && pulse.seq.note[0][0]==13);
    DRAW(PULSE);
}
static void test_relay(void) {
    OPEN(RELAY,-1);
    for(int stage=1;stage<=150;stage++) {
        assert(relay.level==stage && relay.powered<relay.n);
        for (int j=0;j<CELLS && relay.powered<relay.n;j++) KEY(RELAY,'h',0);
        assert(relay.powered==relay.n);
        DRAW(RELAY);
        KEY(RELAY,' ',0);
    }
}
static void test_clipping(void) {
    OPEN(AURORA,-1);
    for(int id=NOTES;id<=AURORA;id++) {
        memset(screen,0xfa,sizeof screen);
        origin(7,93,512,336);
        DRAW(id);
        if (id==AURORA) {
            int x0=999,y0=999,x1=0,y1=0;
            for (int frame=0;frame<256;frame++) {
                ticks+=4;
                EVT(id,EV_TICK,0,0,0);
                if(frame==128) KEY(id,'w',0);
                DRAW(id);
                for(int j=0;j<POINTS;j++) {
                    Vertex p=aurora.point[j];
                    if (p.x<x0) x0=p.x;
                    if (p.y<y0) y0=p.y;
                    if (p.x>x1) x1=p.x;
                    if (p.y>y1) y1=p.y;
                }
            }
            assert(x0>=0 && x1<512 && y0>=24 && y1<312);
        }
        for(int y=0;y<600;y++) for(int x=0;x<800;x++) {
            if (!hit(x,y,7,93,512,336)) assert(screen[y][x]==0xfafafafa);
        }
        assert(screen[124][232]!=0xfafafafa);
        origin(-302,-163,512,336);
        DRAW(id);
        origin(750,571,512,336);
        DRAW(id);
    }
}
int main(void) {
    fs_init();video();origin(0,0,512,336);
#ifdef APPS_CAPTURE
    for (int id=NOTES;id<=AURORA;id++) {
        OPEN(id,-1);
        DRAW(id);
        char path[80];
        fmt(path,sizeof path,"build/app%d.ppm",id);
        FILE *fp=fopen(path,"wb");
        assert(fp);
        fprintf(fp,"P6\n512 336\n255\n");
        for(int y=0;y<336;y++) for(int x=0;x<512;x++) {
            u32 col=screen[y][x];
            fputc((col>>16)&255,fp);fputc((col>>8)&255,fp);fputc(col&255,fp);
        }
        fclose(fp);
    }
#endif
    test_notes();test_paint();test_codec();test_pulse();test_relay();test_clipping();
    puts("Apps: Notes, Paint/BMP, Pulse scheduling, 150 Relay stages, Aurora and client clipping passed");
    return 0;
}
