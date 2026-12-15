// Optional Infinity session volume. No partition scans or format operation.
// Only an explicitly provisioned primary ATA master is eligible.
#include "os.h"
int fs_stream(int loading,int (*transfer)(void*,u32));
enum { END_MARK=32767, STRIDE=12288, MASTER=0x1f0, CONTROL=0x3f6 };
#ifdef HOST
int volume_ident(u16 *words);
int volume_io(u32 lba,void *p,int writing);
int volume_flush(void);
#else
static int wait_status(int drq){
    // An absent bus often floats high. Bound both by ticks and iterations
    // so early boot and shutdown with interrupts masked are also finite.
    u32 start=ticks;
    for(int i=0;i<3000000;i++){
        u8 s=inb(MASTER+7);
        if(!s || s==255 || ticks-start>250) return 0;
        if(s&0x80) continue;
        if((s&0x21)!=0) return 0;
        if(!!(s&8)==drq) return 1;
    }
    return 0;
}
static void settle(void){
    for(int i=0;i<6;i++) (void)inb(CONTROL);
}
static int select_master(void) {
    // Wait for an earlier command to release the channel before selecting.
    // A nonexistent slave can read as zero even if the master is present.
    u8 s=inb(MASTER+7);
    if(s==255 || (s&0x88)) return 0;
    outb(CONTROL,2); // polling, nIEN
    outb(MASTER+6,0xe0);
    settle();
    s=inb(MASTER+7);
    return s && s!=255 && !(s&0x88);
}
static void fetch_words(u16 *p){
    for(int i=0;i<256;i++) p[i]=inw(MASTER);
}
static int volume_ident(u16 *p){
    if(!select_master()) return 0;
    for(int i=2;i<=5;i++) outb(MASTER+i,0);
    outb(MASTER+7,0xec);
    settle();
    if(!wait_status(1)) return 0;
    fetch_words(p);
    settle();
    return wait_status(0);
}
static int volume_io(u32 lba,void *p,int writing){
    if(lba>END_MARK || (writing && (lba==0 || lba>=END_MARK))) return 0;
    if(!select_master() || !wait_status(0)) return 0;
    outb(MASTER+2,1);
    outb(MASTER+3,lba);
    outb(MASTER+4,lba>>8);
    outb(MASTER+5,0);
    outb(MASTER+7,writing?0x30:0x20);
    settle();
    if(!wait_status(1)) return 0;
    if(writing) {
        u16 *src=p;
        for(int i=0;i<256;i++) outw(MASTER,src[i]);
    } else fetch_words(p);
    settle();
    return wait_status(0);
}
static int volume_flush(void){
    if(!select_master() || !wait_status(0)) return 0;
    outb(MASTER+7,0xe7);
    settle();
    return wait_status(0);
}
#endif

typedef union {u8 b[512];u16 w[256];u32 d[128];} Sector;
static Sector saved_id,stamp,header[2],block;
static int allow,active;
static u32 sequence;
static const Sector zero={.b={0}};
static u32 start_lba(int slot){return 1+slot*STRIDE;}
static int marked(int initial){
    Sector identity,first,last,now[2];
    if(!volume_ident(identity.w)) return 0;
    u16 *w=identity.w;
    // ATA hard disk, LBA, valid flush capability, 512-byte logical sectors.
    if((w[0]&0x8000) || !(w[49]&(1<<9)) || (w[83]&0xd000)!=0x5000 ||
        (w[106]&0xd000)==0x5000 || (w[60]|(u32)w[61]<<16)<=END_MARK) return 0;
    if(!volume_io(0,&first,0) || memcmp(first.b,"Infinity95 dedicated ATA data v1",32) ||
       !memcmp(first.b+32,zero.b,16) || memcmp(first.b+48,zero.b,464) ||
       !volume_io(END_MARK,&last,0) || memcmp(first.b,last.b,512)) return 0;
    for(int i=0;i<2;i++) if(!volume_io(start_lba(i),now+i,0)) return 0;
    if(initial){
        saved_id=identity;
        stamp=first;
        memcpy(header,now,sizeof header);
        return 1;
    }
    return !memcmp(saved_id.w+10,w+10,20) && !memcmp(saved_id.w+27,w+27,40) &&
           !memcmp(first.b,stamp.b,512) && !memcmp(header,now,sizeof header);
}
static u32 crc_table[256];
static void init_crc(void){
    for(u32 n=0;n<256;n++){
        u32 v=n;
        for(int i=0;i<8;i++) v=(v>>1)^((v&1)?0xedb88320u:0);
        crc_table[n]=v;
    }
}
static u32 update(u32 crc,const u8 *p,u32 n){
    while(n--) crc=(crc>>8)^crc_table[(crc^*p++)&255];
    return crc;
}
static int plausible(int slot){
    Sector *s=header+slot;
    return !memcmp(s->b,"I95SAVE1",8) && s->d[2] && s->d[3] && s->d[3]<=(STRIDE-1)*512 &&
           !memcmp(s->b+20,stamp.b+32,16) && s->d[127]==~update(~0u,s->b,508);
}
static struct {u32 pos,limit,base,crc,start; int load,io_failed;} stream;
static int transfer(void *ptr,u32 n){
    u8 *p=ptr;
    if(n>stream.limit-stream.pos) return 0;
    while(n){
        if(ticks-stream.start>=9000){stream.io_failed=1;return 0;}
        u32 offset=stream.pos%512;
        u32 lba=stream.base+stream.pos/512;
        u32 chunk=512-offset;
        if(chunk>n)chunk=n;
        if(stream.load) {
            if(!offset && !volume_io(lba,&block,0)){stream.io_failed=1;return 0;}
            memcpy(p,block.b+offset,chunk);
        } else {
            if(!offset) block=zero;
            memcpy(block.b+offset,p,chunk);
            if(offset+chunk==512 && !volume_io(lba,&block,1)) return 0;
        }
        stream.crc=update(stream.crc,p,chunk);
        stream.pos+=chunk;
        p+=chunk;
        n-=chunk;
    }
    return 1;
}
static int payload(int slot,int loading){
    stream.start=ticks;
    stream.pos=0;
    stream.base=start_lba(slot)+1;
    stream.limit=loading ? header[slot].d[3] : (STRIDE-1)*512;
    stream.crc=~0u;
    stream.load=loading;
    if(!fs_stream(loading,transfer)) return 0;
    if(loading) return stream.pos==stream.limit && ~stream.crc==header[slot].d[4];
    if(stream.pos%512 && !volume_io(stream.base+stream.pos/512,&block,1)) return 0;
    return volume_flush();
}
int persist_load(void) {
    allow=0;
    sequence=0;
    active=-1;
    if(!marked(1)){
        trace("Volume: RAM only, no dedicated ATA media verified");
        return 0;
    }
    init_crc();
    if(!memcmp(header,&zero,512) && !memcmp(header+1,&zero,512)){
        allow=1;
        trace("Volume: initialized blank Infinity disk detected");
        return 0;
    }
    stream.io_failed=0;
    int first=plausible(1) && (!plausible(0) || header[1].d[2]>header[0].d[2]);
    for(int i=0;i<2;i++){
        int slot=i^first;
        if(!plausible(slot)) continue;
        if(payload(slot,1)){
            active=slot;
            sequence=header[slot].d[2];
            allow=!stream.io_failed;
            trace(allow ? "Volume: verified and loaded snapshot" :
                  "Volume: fallback after I/O error, writes disabled");
            return 1;
        }
        fs_init();
        trace("Volume: snapshot rejected");
    }
    trace("Volume: no valid snapshot, writes disabled");
    return 0;
}
int persist_save(void){
    if(!allow) return 0;
    allow=0;
    if(sequence==~0u || !marked(0)){
        trace("Volume: changed media or identity check failed, save disabled");
        return 0;
    }
    // Invalidate only the inactive header. Flush data before exposing a new
    // committed generation. The previous snapshot remains recoverable.
    int next=active==0?1:0;
    Sector h=zero;
    u32 lba=start_lba(next);
    if(!volume_io(lba,&h,1) || !volume_flush() || !payload(next,0)) goto failed;
    memcpy(h.b,"I95SAVE1",8);
    h.d[2]=sequence+1;
    h.d[3]=stream.pos;
    h.d[4]=~stream.crc;
    memcpy(h.b+20,stamp.b+32,16);
    h.d[127]=~update(~0u,h.b,508);
    if(!volume_io(lba,&h,1) || !volume_flush()) goto failed;
    header[next]=h;
    sequence++;
    active=next;
    allow=1;
    trace("Volume: snapshot saved");
    return 1;
failed:
    trace("Volume: save incomplete, further writes disabled");
    return 0;
}
