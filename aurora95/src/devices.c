/* Infinity 95 | legacy PC hardware. BIOS tables are read-only. */
#include "os.h"

typedef unsigned char Byte;
typedef unsigned short Word;
typedef unsigned int Dword;
static Dword rd32(const Byte *p) {
    return p[0] | (Dword)p[1]<<8 | (Dword)p[2]<<16 | (Dword)p[3]<<24;
}
static Word rd16(const Byte *p) { return p[0] | (Word)p[1]<<8; }
static int same(const Byte *p,const char *s) {
    while(*s) if(*p++!=(Byte)*s++) return 0;
    return 1;
}
static int checksum(const Byte *p,int n) {
    Byte sum=0;
    while(n-->0) sum+=*p++;
    return sum==0;
}
static Byte *phys(Dword a) { return (Byte*)(unsigned long)a; }
static int address_ok(Dword a,Dword len) {
    /* Avoid wraparound, video RAM and VGA apertures. */
    return a>=0x500 && len && len<=0x100000 && a<=0xffffffffu-len
        && (a+len<=0xa0000 || a>=0xc0000);
}

#define NROWS 256
#define NCOLS 88
static char rows[NROWS][NCOLS];
static int row_count;
static char *row(const char *s) {
    static char scratch[NCOLS];
    char *r=row_count<NROWS?rows[row_count++]:scratch;
    int i=0;
    while(*s && i<NCOLS-1) r[i++]=*s++;
    r[i]=0; return r;
}
static void append(char *r,const char *s) {
    int i=0;
    while(r[i]) i++;
    while(*s && i<NCOLS-1) r[i++]=*s++;
    r[i]=0;
}
static void number(char *r,Dword n,int width) {
    char tmp[12]; int i=11; tmp[i]=0;
    if(width) {
        while(width-->0) { tmp[--i]="0123456789ABCDEF"[n&15]; n>>=4; }
    } else do { tmp[--i]=(char)('0'+n%10); n/=10; } while(n);
    append(r,tmp+i);
}

/* DMI string numbers start at one. 'last' is the first byte of the
   double-NUL that terminates the unformatted section. */
static void field(char *r,const Byte *rec,const Byte *last,int pos) {
    if(pos>=rec[1] || !rec[pos]) return;
    const Byte *p=rec+rec[1]; int idx=rec[pos];
    while(p<last && idx>1) if(!*p++) idx--;
    if(p>=last) return;
    append(r," ");
    int i=0;
    while(r[i]) i++;
    while(p<last && *p && i<NCOLS-1) {
        r[i++]=*p>=32 && *p<127 ? *p : '?'; ++p;
    }
    while(i && r[i-1]==' ') i--;
    r[i]=0;
}
static int dmi_walk(const Byte *p,Dword length,Dword count) {
    const Byte *end=p+length;
    int n=0;
    while(n<4096 && (Dword)n<count && end-p>=6 && p[1]>=4 && p[1]<=end-p-2) {
        const Byte *q=p+p[1];
        while(end-q>=2 && (q[0] || q[1])) ++q;
        if(end-q<2) break;
        n++;
        char *r;
        switch(p[0]) {
            case 0: r=row("Firmware"); field(r,p,q,4); field(r,p,q,5); field(r,p,q,8); break;
            case 1: r=row("System"); field(r,p,q,4); field(r,p,q,5); field(r,p,q,6); break;
            case 2: r=row("Board"); field(r,p,q,4); field(r,p,q,5); break;
            case 4: r=row("CPU"); field(r,p,q,16);
                if(p[1]>=24 && rd16(p+22)) {
                    append(r,"  "); number(r,rd16(p+22),0); append(r," MHz");
                }
                break;
            case 17:
                if(p[1]>=14 && rd16(p+12)!=0) {
                    Dword amount=rd16(p+12);
                    r=row("Memory"); field(r,p,q,16); append(r,"  ");
                    if(amount==0xffff) append(r,"unknown size");
                    else if(amount==0x7fff) {
                        if(p[1]>=32) { number(r,rd32(p+28)&0x7fffffff,0); append(r," MB"); }
                    } else {
                        number(r,amount&0x7fff,0); append(r,amount&0x8000?" KB":" MB");
                    }
                }
                break;
            case 127: return n;
        }
        p=q+2;
    }
    return n;
}
static void dmi_scan(void) {
    for(Dword a=0xf0000;a<=0xffff0;a+=16) {
        const Byte *s=phys(a);
        Dword ptr,len,count=4096;
        if(same(s,"_SM3_") && s[6]>=24 && s[6]<=32 && a+s[6]<=0x100000 &&
           checksum(s,s[6]) && !rd32(s+20)) {
            ptr=rd32(s+16); len=rd32(s+12);
        } else if(same(s,"_SM_") && s[5]>=30 && s[5]<=32 && a+31<=0x100000 &&
                  checksum(s,s[5]) && same(s+16,"_DMI_") && checksum(s+16,15)) {
            ptr=rd32(s+24); len=rd16(s+22); count=rd16(s+28);
        } else if(same(s,"_DMI_") && checksum(s,15)) {
            ptr=rd32(s+8); len=rd16(s+6); count=rd16(s+12);
        } else continue;
        if(!address_ok(ptr,len)) continue;
        int n=dmi_walk(phys(ptr),len,count);
        if(n) { char *r=row("DMI records  "); number(r,n,0); return; }
    }
    row("No readable BIOS DMI table");
}

static Dword pci_dword(Dword selector,int offset) {
    outl(0xcf8,0x80000000|selector|offset);
    return inl(0xcfc);
}
static void pci_scan(void) {
    static const char *const kind[]={"Legacy","Storage","Network","Display",
        "Media","Memory","Bridge","Serial","System","Input","Dock","CPU",
        "Bus","Wireless","I/O","Satellite","Crypto","Data"};
    Dword prev=inl(0xcf8);
    outl(0xcf8,0x80000000);
    if(inl(0xcf8)!=0x80000000) { outl(0xcf8,prev); row("PCI configuration unavailable"); return; }
    int found=0;
    for(int bus=0;bus<256;bus++) for(int dev=0;dev<32;dev++) {
        int nf=1;
        for(int fn=0;fn<nf;fn++) {
            Dword loc=(bus<<16)|(dev<<11)|(fn<<8);
            Dword id=pci_dword(loc,0);
            if((id&0xffff)==0xffff || (id&0xffff)==0) continue;
            if(!fn && (pci_dword(loc,12)&0x00800000)) nf=8;
            found++;
            Dword cls=pci_dword(loc,8)>>24;
            char *r=row("PCI  "); number(r,bus,2); append(r,":"); number(r,dev,2);
            append(r,"."); number(r,fn,1); append(r,"  "); number(r,id,4);
            append(r,":"); number(r,id>>16,4); append(r,"  ");
            append(r,cls<sizeof(kind)/sizeof(*kind)?kind[cls]:"Other");
        }
    }
    outl(0xcf8,prev);
    if(!found) row("No PCI functions found");
}

/* Legacy ISA. Port 0x80 reads provide I/O delays without writing POST codes. */
static void io_delay(int n) { while(n-->0) (void)inb(0x80); }
static void sleep_ticks(Dword duration) {
    Dword t=ticks;
    for(Dword limit=duration*100000+100000;ticks-t<duration && limit;limit--) io_delay(1);
}
static int expired(Dword deadline) { return (int)(ticks-deadline)>=0; }
static void dma8(int ch,Dword buf,int count,int from_device) {
    static const Byte page[]={0x87,0x83,0x81,0x82};
    --count;
    outb(0x0a,4|ch);
    outb(0x0c,0);
    outb(0x0b,(from_device?0x44:0x48)|ch);
    outb(2*ch,buf); outb(2*ch,buf>>8);
    outb(page[ch],buf>>16);
    outb(2*ch+1,count); outb(2*ch+1,count>>8);
    outb(0x0a,ch);
}

static Dword speaker_end,opl_end,pcm_end,motor_end;
static int speaking,has_opl,opl_playing,have_dma;
static Word dsp_base;
static int dsp_chan=1,dsp_irq;
static volatile int dsp_busy;
static volatile Dword completions,fdc_irq;

void device_irq(int irq) {
    if(irq==6) fdc_irq++;
    if(dsp_base && dsp_busy && (irq==5 || irq==7) && (!dsp_irq || irq==dsp_irq)) {
        if(dsp_irq) {
            /* The 16-series mixer reports which interface raised the line. */
            outb(dsp_base+4,0x82);
            if(!(inb(dsp_base+5)&1)) return;
        }
        (void)inb(dsp_base+0x0e);
        dsp_busy=0;
        completions++;
    }
}
static Dword deadline_ms(int ms) {
    if(ms>600000) ms=600000;
    return ticks+(ms+9)/10;
}
void beep(int hz,int ms) {
    if(ms<=0 || hz<=0) {
        outb(0x61,inb(0x61)&~3); speaking=0; return;
    }
    if(hz<19) hz=19;
    if(hz>20000) hz=20000;
    Word period=1193182/hz;
    outb(0x43,0xb6); outb(0x42,period); outb(0x42,period>>8);
    outb(0x61,inb(0x61)|3);
    speaking=1; speaker_end=deadline_ms(ms);
}
static void opl_set(Byte reg,Byte value) {
    outb(0x388,reg);
    for(int i=0;i<6;i++) (void)inb(0x388);
    outb(0x389,value);
    for(int i=0;i<35;i++) (void)inb(0x388);
}
static int opl_probe(void) {
    opl_set(4,0x60); opl_set(4,0x80);
    Byte a=inb(0x388);
    opl_set(2,0xff); opl_set(4,0x21);
    for(int i=0;i<160;i++) (void)inb(0x388);
    Byte b=inb(0x388);
    opl_set(4,0x60); opl_set(4,0x80);
    return !(a&0xe0) && (b&0xe0)==0xc0;
}
void adlib(int hz,int ms) {
    if(!has_opl) return;
    opl_set(0xb0,0); opl_playing=0;
    if(hz<=0 || ms<=0) return;
    if(hz>6200) hz=6200;
    /* fnum = Hz * 2^(20-block) / 49716. */
    Dword f=((Dword)hz*262144+6214)/12429,block=0;
    while(f>1023 && block<7) { f>>=1; block++; }
    opl_set(0x20,1); opl_set(0x23,1); opl_set(0x40,0x22); opl_set(0x43,8);
    opl_set(0x60,0xf4); opl_set(0x63,0xf3); opl_set(0x80,0x47); opl_set(0x83,0x48);
    opl_set(0xe0,0); opl_set(0xe3,0); opl_set(0xc0,0x30);
    opl_set(0xa0,f); opl_set(0xb0,0x20|(block<<2)|(f>>8));
    opl_playing=1; opl_end=deadline_ms(ms);
}
static int dsp_write(Byte v) {
    for(int i=0;i<10000;i++) if(!(inb(dsp_base+12)&128)) {
        outb(dsp_base+12,v); return 1;
    }
    return 0;
}
static int dsp_read(void) {
    for(int i=0;i<10000;i++) if(inb(dsp_base+14)&128) return inb(dsp_base+10);
    return -1;
}
static int dsp_reset(void) {
    outb(dsp_base+6,1); io_delay(10); outb(dsp_base+6,0);
    return dsp_read()==0xaa;
}
static void dsp_scan(void) {
    for(dsp_base=0x220;dsp_base<=0x240;dsp_base+=0x20) {
        if(!dsp_reset() || !dsp_write(0xe1)) continue;
        int major=dsp_read(),minor=dsp_read();
        if(major<1 || major>4 || minor<0) continue;
        char *r=row("ISA DSP "); number(r,major,0); append(r,"."); number(r,minor,0);
        append(r,"  port "); number(r,dsp_base,3);
        if(major==4) {
            outb(dsp_base+4,0x81); Byte ch=inb(dsp_base+5)&11;
            outb(dsp_base+4,0x80); Byte irq=inb(dsp_base+5)&15;
            dsp_chan=ch==1?0:ch==2?1:ch==8?3:-1;
            dsp_irq=irq==2?5:irq==4?7:-1;
            if(dsp_chan<0 || dsp_irq<0) {
                append(r,"  unsupported DMA/IRQ"); dsp_base=0; return;
            }
        }
        append(r,"  DMA "); number(r,dsp_chan,0); append(r,"  IRQ ");
        if(dsp_irq) number(r,dsp_irq,0); else append(r,"5/7 assumed");
        return;
    }
    dsp_base=0;
    row("ISA DSP  no response at 220h / 240h");
}
int pcm(const u8 *data,int len,int rate) {
    if(!have_dma || !dsp_base || !data || len<=0 || len>32768 || rate<4000 || rate>22050 || dsp_busy) return 0;
    memcpy(phys(0x88000),data,len);
    dma8(dsp_chan,0x88000,len,0);
    pcm_end=ticks+50+len*100/rate;
    dsp_busy=1;
    if(dsp_write(0xd1) && dsp_write(0x40) && dsp_write(256-(1000000+rate/2)/rate) &&
       dsp_write(0x14) && dsp_write(len-1) && dsp_write((len-1)>>8)) return 1;
    outb(0x0a,4|dsp_chan); dsp_busy=0; dsp_reset(); trace("ISA DSP write timeout");
    return 0;
}

/* NEC 765 compatible floppy controller, first drive, high-density media. */
static int motor,calibrated;
static int fifo_ready(int read) {
    Dword t=ticks;
    for(int i=0;i<100000 && ticks-t<10;i++)
        if((inb(0x3f4)&0xc0)==(read?0xc0:0x80)) return 1;
    return 0;
}
static int fcmd(const Byte *bytes,int n) {
    while(n-->0) {
        if(!fifo_ready(0)) return 0;
        outb(0x3f5,*bytes++);
    }
    return 1;
}
static int fres(Byte *buf,int n) {
    while(n-->0) {
        if(!fifo_ready(1)) return 0;
        *buf++=inb(0x3f5);
    }
    return 1;
}
static int sense(Byte *out) { return fcmd((Byte[]){8},1) && fres(out,2); }
static int wait6(Dword n) {
    Dword t=ticks;
    for(int i=0;i<3000000 && ticks-t<200;i++) {
        if(fdc_irq!=n) return 1;
        io_delay(1);
    }
    return 0;
}
static int fdc_setup(void) {
    outb(0x3f2,0); io_delay(32);
    Dword seq=fdc_irq;
    outb(0x3f2,0x0c);
    if(!wait6(seq)) return 0;
    Byte out[2];
    for(int i=0;i<4;i++) if(!sense(out)) return 0;
    outb(0x3f7,0);
    if(!fcmd((Byte[]){3,0xdf,2},3)) return 0;
    outb(0x3f2,0x1c); motor=1;
    sleep_ticks(55);
    seq=fdc_irq;
    if(!fcmd((Byte[]){7,0},2) || !wait6(seq) || !sense(out) ||
       (out[0]&0xe0)!=0x20 || out[1]!=0) return 0;
    calibrated=1; return 1;
}
static int fdc_sector(Dword lba) {
    Byte cyl=lba/36,head=lba/18%2,sector=lba%18+1,st[7];
    if(!calibrated && !fdc_setup()) return 0;
    Dword seq=fdc_irq;
    if(!fcmd((Byte[]){15,head<<2,cyl},3) || !wait6(seq) || !sense(st) ||
       (st[0]&0xe0)!=0x20 || st[1]!=cyl) return 0;
    sleep_ticks(2);
    dma8(2,0x80000,512,1);
    seq=fdc_irq;
    int ok=fcmd((Byte[]){0x46,head<<2,cyl,head,sector,2,18,0x1b,0xff},9)
           && wait6(seq) && fres(st,7);
    outb(0x0a,6);
    return ok && !(st[0]&0xc0) && !st[1] && !st[2];
}
int floppy_read(u32 lba,void *dst) {
    if(!have_dma || !dst || lba>=2880 || inb(0x3f4)==0xff) return 0;
    for(int i=0;i<2;i++) {
        int ok=fdc_sector(lba);
        motor_end=ticks+200;
        if(ok) { memcpy(dst,phys(0x80000),512); return 1; }
        calibrated=0;
    }
    trace("Floppy A read failed");
    return 0;
}
void devices_tick(void) {
    if(speaking && expired(speaker_end)) beep(0,0);
    if(opl_playing && expired(opl_end)) adlib(0,0);
    if(motor && expired(motor_end)) { outb(0x3f2,0x0c); motor=0; calibrated=0; }
    if(dsp_busy && expired(pcm_end)) {
        outb(0x0a,4|dsp_chan); dsp_busy=0; dsp_reset(); trace("ISA DMA timeout");
    }
}

/* ATAPI PIO in IDE compatibility mode. ATA writes are never issued. */
static Word at_base;
static Byte at_dev;
static Dword at_deadline;
static void at_delay(void) {
    for(int i=0;i<5;i++) (void)inb(at_base+0x206);
}
static int at_idle(void) {
    Dword t=ticks;
    for(int i=0;i<4000000 && ticks-t<400 && !expired(at_deadline);i++) {
        Byte s=inb(at_base+7);
        if(s==0xff) return -1;
        if(!(s&128)) return s;
    }
    return -1;
}
static int at_select(void) {
    int s=at_idle();
    /* Selecting an empty channel may return FF until a new drive is selected. */
    if((s<0 && inb(at_base+7)!=0xff) || (s>=0 && (s&8))) return 0;
    outb(at_base+6,at_dev); at_delay();
    s=at_idle();
    return s>=0 && !(s&8);
}
static int cd_detect(void) {
    static const Word bases[]={0x170,0x1f0};
    for(int i=0;i<4;i++) {
        at_base=bases[i/2]; at_dev=0xa0|((i&1)<<4);
        if(!at_select()) continue;
        outb(at_base+0x206,2); /* nIEN */
        outb(at_base+7,0xa1); /* IDENTIFY PACKET DEVICE */
        at_delay();
        int s=at_idle();
        if(s<0 || (s&9)!=8) continue;
        Word config=inw(at_base);
        for(int j=1;j<256;j++) (void)inw(at_base);
        at_delay();
        if((config&0xdf03)==0x8500 && at_idle()>=0) {
            trace("ATAPI CD drive identified");
            return 1;
        }
    }
    at_base=0; return 0;
}
static int cd_packet(const Byte *cmd,Byte *out,int total) {
    if(!at_select()) return 0;
    outb(at_base+0x206,2);
    outb(at_base+1,0);
    outb(at_base+4,total); outb(at_base+5,total>>8);
    outb(at_base+7,0xa0); /* PACKET */
    at_delay();
    int s=at_idle();
    if(s<0 || (s&9)!=8 || (inb(at_base+2)&3)!=1) return 0;
    for(int i=0;i<12;i+=2) outw(at_base,rd16(cmd+i));
    int n=0;
    for(int phase=0;phase<64;phase++) {
        at_delay(); s=at_idle();
        if(s<0 || (s&1)) return 0;
        if(!(s&8)) return n==total;
        if((inb(at_base+2)&3)!=2) return 0;
        Word len=inb(at_base+4); len|=inb(at_base+5)<<8;
        if(!len) return 0;
        for(int i=0;i<len;i+=2) {
            Word v=inw(at_base);
            if(n<total) out[n]=v;
            n++;
            if(i+1<len) {
                if(n<total) out[n]=v>>8;
                n++;
            }
        }
        if(n>total) return 0;
    }
    return 0;
}
int cd_read(u32 lba,void *dst) {
    if(!dst) return 0;
    at_deadline=ticks+600;
    if(!at_base && !cd_detect()) { trace("No ATAPI drive found"); return 0; }
    const Byte read12[12]={0xa8,0,lba>>24,lba>>16,lba>>8,lba,0,0,0,1,0,0};
    for(int i=0;i<3;i++) {
        if(cd_packet(read12,dst,2048)) return 1;
        Byte sense_data[18]={0};
        if(!cd_packet((Byte[12]){3,0,0,0,18},sense_data,18)) break;
        Byte key=sense_data[2]&15;
        if(key==2 && sense_data[12]==4) sleep_ticks(50);
        else if(key!=6) break;
    }
    trace("ATAPI sector read failed");
    return 0;
}

/* ACPI fixed hardware. Accept only static, literal S5 packages. No AML VM. */
static Word pm1a,pm1b,smi_port;
static Byte s5a,s5b,acpi_enable;
static int aml_num(const Byte **ptr,const Byte *end) {
    const Byte *p=*ptr;
    if(p>=end) return -1;
    int lead=*p++;
    if(lead<=1) { *ptr=p; return lead; }
    int n=lead==10?1:lead==11?2:lead==12?4:0;
    if(!n || end-p<n) return -1;
    *ptr=p+n;
    for(int i=1;i<n;i++) if(p[i]) return -1;
    return p[0];
}
static int aml_s5(const Byte *body,Dword len) {
    const Byte *end=body+len;
    for(const Byte *p=body;end-p>=10;p++) {
        if(*p!=8) continue; /* NameOp */
        const Byte *q=p+1;
        if(*q==0x5c) q++;
        if(!same(q,"_S5_") || q[4]!=0x12) continue;
        q+=5;
        int bytes=*q>>6;
        if(end-q<=bytes+1) continue;
        Dword size=*q & (bytes?15:63);
        for(int i=0;i<bytes;i++) size|=(Dword)q[1+i]<<(4+8*i);
        if(size>(Dword)(end-q) || size<(Dword)bytes+4 || q[1+bytes]<2) continue;
        const Byte *limit=q+size;
        q+=bytes+2;
        int a=aml_num(&q,limit),b=aml_num(&q,limit);
        if(a<0 || a>7 || b<0 || b>7) continue;
        s5a=a; s5b=b;
        return 1;
    }
    return 0;
}
static const Byte *sdt(Dword a,const char *tag) {
    if(!address_ok(a,36)) return NULL;
    const Byte *p=phys(a);
    if(!same(p,tag)) return NULL;
    Dword n=rd32(p+4);
    return n>=36 && address_ok(a,n) && checksum(p,n)?p:NULL;
}
static const Byte *rsdp(Dword a,Dword end) {
    for(;a+20<=end;a+=16) {
        const Byte *p=phys(a);
        if(same(p,"RSD PTR ") && checksum(p,20)) return p;
    }
    return NULL;
}
static int acpi_scan(void) {
    Word segment;
    __asm__ volatile("movw 0x40e,%0":"=r"(segment));
    Dword ebda=(Dword)segment<<4;
    const Byte *rs=ebda>=0x80000 && ebda<=0x9fc00?rsdp(ebda,ebda+1024):NULL;
    if(!rs) rs=rsdp(0xe0000,0x100000);
    if(!rs) return 0;
    const Byte *root=sdt(rd32(rs+16),"RSDT");
    int stride=4;
    if(!root && rs[15]>=2 && rd32(rs+20)==36 && checksum(rs,36) && rd32(rs+28)==0) {
        root=sdt(rd32(rs+24),"XSDT"); stride=8;
    }
    if(!root) return 0;
    for(Dword i=36;i+stride<=rd32(root+4) && i<4096;i+=stride) {
        if(stride==8 && rd32(root+i+4)) continue;
        const Byte *f=sdt(rd32(root+i),"FACP");
        if(!f || rd32(f+4)<90 || f[89]!=2) continue;
        Dword a=rd32(f+64),b=rd32(f+68);
        if(a<0x100 || a>0xfffe || (b && b<0x100) || b>0xfffe) continue;
        const Byte *ds=sdt(rd32(f+40),"DSDT");
        if(!ds || !aml_s5(ds+36,rd32(ds+4)-36)) continue;
        pm1a=a; pm1b=b;
        if(rd32(f+48)<=65535 && f[52]) {
            smi_port=rd32(f+48); acpi_enable=f[52];
        }
        return 1;
    }
    return 0;
}
static void request_s5(void) {
    if(!pm1a) return;
    if(!(inw(pm1a)&1)) {
        if(!smi_port) return;
        outb(smi_port,acpi_enable);
        for(int i=0;i<300 && !(inw(pm1a)&1);i++) sleep_ticks(1);
        if(!(inw(pm1a)&1)) return;
    }
    Word v=(inw(pm1a)&~0x3c00)|(s5a<<10);
    Word w=pm1b?((inw(pm1b)&~0x3c00)|(s5b<<10)):0;
    outw(pm1a,v); if(pm1b) outw(pm1b,w);
    outw(pm1a,v|0x2000); if(pm1b) outw(pm1b,w|0x2000);
}
void power(int restart) {
    beep(0,0); adlib(0,0);
    if(dsp_busy) { outb(0x0a,4|dsp_chan); dsp_reset(); dsp_busy=0; }
    if(motor) outb(0x3f2,0x0c);
    if(!restart) {
        trace("Shutdown requested");
        request_s5();
        return;
    }
    trace("Reboot requested");
    __asm__ volatile("cli");
    for(int i=0;i<100000 && (inb(0x64)&2);i++) {}
    outb(0x64,0xfe);
    io_delay(100000);
    /* An empty IDT forces a reset if the keyboard controller is absent. */
    struct { Word limit; Dword base; } PACKED empty={0,0};
    __asm__ volatile("lidt %0; int $3"::"m"(empty):"memory");
    for(;;) __asm__ volatile("hlt");
}

/* Device Manager. Probing removable media is always explicit. */
static int first_pci,first_dmi,net_row,media_row,top_row,side_col;
static char report[64]="Select a sound or read test. Arrows scroll the list.";
static Dword shown_irq;
static int pending_sound;
void devices_init(void) {
    row_count=0;
    row("Core     PIT 100 Hz / PIC / PIT channel 2");
    Word conventional;
    __asm__ volatile("movw 0x413,%0":"=r"(conventional));
    have_dma=conventional>=576;
    row(have_dma?"ISA DMA  80000h floppy / 88000h unsigned PCM":
        "ISA DMA  disabled (low conventional memory)");
    /* After a floppy boot the BIOS motor timer is no longer running. */
    Byte bios_motors;
    __asm__ volatile("movb 0x43f,%0":"=r"(bios_motors));
    if((bios_motors&15) && inb(0x3f4)!=0xff) outb(0x3f2,0x0c);
    row("Media    A: 1.44 MB   CD: ATAPI   Probe on demand");
    media_row=row_count;
    row("No media probe requested");
    has_opl=opl_probe();
    row(has_opl?"FM       OPL timer responded at 388h":"FM       No OPL timer at 388h");
    dsp_scan();
    net_row=row_count;
    row("Network");
    row(acpi_scan()?"Power    ACPI S5 package found":"Power    Manual switch after halt");
    first_dmi=row_count;
    dmi_scan();
    first_pci=row_count;
    pci_scan();
    if(row_count==NROWS) copy(rows[NROWS-1],"Display limit reached",NCOLS);
    for(int i=0;i<row_count;i++) if(i!=net_row) trace(rows[i]);
}
static void set_report(const char *msg) {
    copy(report,msg,sizeof(report)); trace(report);
}
static void test_device(int n) {
    Byte buf[2048];
    pending_sound=0;
    switch(n) {
        case 0: beep(659,350); set_report("Speaker requested at 659 Hz. Listen for a tone."); break;
        case 1:
            if(!has_opl) { set_report("No FM timer detected at 388h."); break; }
            adlib(440,650); set_report("FM requested at 440 Hz. Listen for a tone."); break;
        case 2: {
            static Byte wave[4096];
            for(int i=0;i<4096;i++) {
                int level=i&31;
                wave[i]=64+8*(level>15?31-level:level);
            }
            shown_irq=completions;
            pending_sound=pcm(wave,sizeof(wave),11025);
            set_report(pending_sound?"Playing unsigned PCM. Waiting for DMA interrupt.":
                    "PCM unavailable or busy. Check ISA DSP settings.");
            break;
        }
        case 3:
            set_report(floppy_read(0,buf)?"A: sector 0 read, 512 bytes.":"A: cannot read sector 0.");
            copy(rows[media_row],report,NCOLS); break;
        case 4:
            if(!cd_read(16,buf)) set_report("CD: cannot read sector 16.");
            else if(same(buf+1,"CD001")) set_report("CD: ISO descriptor found in sector 16.");
            else set_report("CD: read 2048 bytes, no ISO descriptor here.");
            copy(rows[media_row],report,NCOLS); break;
    }
}
void devices_event(EVENT_ARGS) {
    (void)id; (void)c;
    static const char *const labels[]={"Speaker","FM","PCM","Read A:","Read CD"};
    if(ev==EV_TICK) {
        if(pending_sound && !dsp_busy) {
            pending_sound=0;
            set_report(completions!=shown_irq?"DMA interrupt received. Confirm audio by ear.":
                       "No DSP interrupt received. Check IRQ and DMA.");
            dirty();
        }
        return;
    }
    int visible=(h-102)/18;
    if(visible<1) visible=1;
    int maxrow=row_count>visible?row_count-visible:0;
    int width=(w-16)/5;
    if(width<1) width=1;
    int maxside=0;
    if(ev==EV_OPEN || ev==EV_DRAW) fmt(rows[net_row],NCOLS,"Network  %s",net_status());
    for(int i=0;i<row_count;i++) {
        int off=(int)strlen(rows[i])-(w-42)/8;
        if(off>maxside) maxside=off;
    }
    if(ev==EV_OPEN) top_row=side_col=0;
    if(ev==EV_WHEEL) top_row+=a;
    if(ev==EV_KEY) {
        if(a==K_UP) top_row--;
        if(a==K_DOWN) top_row++;
        if(a==K_LEFT) side_col-=4;
        if(a==K_RIGHT) side_col+=4;
        if(a==K_PGUP) top_row-=visible;
        if(a==K_PGDN) top_row+=visible;
        if(a==K_HOME) top_row=side_col=0;
        if(a==K_END) top_row=maxrow;
        if(a>='1' && a<='5') test_device(a-'1');
    }
    if(ev==EV_DOWN) {
        if(b>=h-60 && b<h-34 && a>=8 && a<8+width*5) test_device((a-8)/width);
        if(a>=w-26 && b>=32 && b<h-70) {
            if(b<50) top_row--;
            else if(b>=h-88) top_row++;
            else if(h>140) top_row=(b-50)*maxrow/(h-138);
        }
    }
    if(top_row<0) top_row=0;
    if(top_row>maxrow) top_row=maxrow;
    if(side_col<0) side_col=0;
    if(side_col>maxside) side_col=maxside;
    if(ev!=EV_DRAW) return;
    char counter[40]; fmt(counter,sizeof(counter),"%d-%d / %d",top_row+1,
        top_row+visible>row_count?row_count:top_row+visible,row_count);
    text(10,8,"Hardware inventory",NAVY); text(w-134,8,counter,BLACK);
    bevel(8,30,w-34,h-98,1);
    rect(10,32,w-38,h-102,WHITE);
    clip(10,32,w-38,h-102);
    for(int k=0;k<visible && k+top_row<row_count;k++) {
        int i=k+top_row,y=32+18*k;
        if(k&1) rect(10,y,w-38,18,0xeff1f5);
        text(14-side_col*8,y+1,rows[i],i>=first_pci?NAVY:i>=first_dmi?0x006161:BLACK);
    }
    clip(0,0,w,h);
    int track=h-138;
    rect(w-26,50,18,track,0xdddddd);
    button(w-26,32,18,18,"^",0); button(w-26,h-88,18,18,"v",0);
    if(track>12) {
        int thumb=visible>=row_count?track:track*visible/row_count;
        if(thumb<12) thumb=12;
        bevel(w-26,50+(maxrow?(track-thumb)*top_row/maxrow:0),18,thumb,0);
    }
    for(int i=0;i<5;i++) button(8+i*width,h-60,width-2,26,labels[i],0);
    bevel(8,h-28,w-16,22,1); text(14,h-25,report,BLACK);
}
