/* Infinity 95. Read-only, on-demand import from a legacy secondary IDE slave.
 * The only ATA commands emitted are IDENTIFY DEVICE and READ SECTORS.
 * No controller reset, volume changes or writes to storage are performed. */
#include "os.h"

#define FAT_LIMIT 0x10000000u
#define FAT_BUDGET 1024
static struct {
    u32 capacity,started,reads;
    u32 fat,data,root_sector,root_count,root_cluster,clusters,spc;
    int wide;
} volume;
static char summary[128];
static u8 sector[512],payload[MAX_DATA];
static u32 visited[FAT_BUDGET];
static const char *error;
static int fail(const char *why){
    if(!error)error=why;
    return 0;
}
static u16 load16(const u8 *s){return s[0]|((u16)s[1]<<8);}
static u32 load32(const u8 *s){return load16(s)|((u32)load16(s+2)<<16);}

#if defined(HOST)
#ifdef FAT_TEST
static int identify(void);
static int read_pio(u32 lba);
#else
static int identify(void){return 0;}
static int read_pio(u32 lba){(void)lba;return 0;}
#endif
#else
#define IDE 0x170
#define CONTROL (IDE+0x206)
static void delay_ata(void){
    for(int i=0;i<5;++i)(void)inb(CONTROL);
}
static int wait_ata(void){
    u32 start=ticks;
    for(int limit=0;limit<1000000&&ticks-start<100&&ticks-volume.started<300;++limit){
        int s=inb(IDE+7);
        if(!(s&128)||s==255)return s;
    }
    return -1;
}
static int ata_in(int command,u32 lba){
    int st=wait_ata();
    if(st<0||(st!=255&&(st&8)))return 0;
    outb(IDE+6,0xf0|((lba>>24)&15));
    delay_ata();
    st=wait_ata();
    if(st<=0||st==255||(st&8))return 0;
    outb(CONTROL,2); /* poll, suppress disk interrupt */
    outb(IDE+2,command==0x20?1:0);
    outb(IDE+3,lba);outb(IDE+4,lba>>8);outb(IDE+5,lba>>16);
    outb(IDE+7,command);
    delay_ata();
    st=wait_ata();
    if(st<0||(st&0x29)!=8)return 0;
    for(int i=0;i<256;++i){
        u16 word=inw(IDE);
        sector[2*i]=word;sector[2*i+1]=word>>8;
    }
    delay_ata();
    st=wait_ata();
    return st>0&&!(st&0x29);
}
static int identify(void){
    if(!ata_in(0xec,0)||!(load16(sector+98)&512))return 0;
    u16 info=load16(sector+212);
    if((info&0xd000)==0x5000&&load32(sector+234)!=256)
        return fail("Only 512-byte logical sectors supported");
    volume.capacity=load32(sector+120);
    if(volume.capacity>FAT_LIMIT)volume.capacity=FAT_LIMIT;
    return volume.capacity!=0;
}
static int read_pio(u32 lba){return ata_in(0x20,lba);}
#endif
static int fetch(u32 lba){
    if(lba>=volume.capacity||lba>=FAT_LIMIT)return fail("Sector outside disk");
    if(++volume.reads>FAT_BUDGET||ticks-volume.started>=300)
        return fail("Import read budget exceeded");
    return read_pio(lba)||fail("IDE sector read failed");
}
/* A valid layout partitions the selected range into reserved area, FATs,
 * optional FAT16 root and clusters. Products are bounded before evaluation. */
static int layout_ok(u32 base,u32 span){
    const u8 *b=sector;
    if(load16(b+510)!=0xaa55||load16(b+11)!=512)return 0;
    u32 per=b[13],reserved=load16(b+14),copies=b[16],entries=load16(b+17);
    u32 total=load16(b+19),fat16=load16(b+22),length=fat16;
    if(!total)total=load32(b+32);
    if(!length)length=load32(b+36);
    if(!per||per>128||(per&(per-1))||!reserved||!copies||copies>2||
       !length||length>total||!total||total>span)return 0;
    u32 root_sectors=(entries+15)/16;
    u32 first=reserved+length*copies+root_sectors;
    if(first>=total)return 0;
    u32 clusters=(total-first)/per;
    if(clusters<4085||clusters>=0x0ffffff5)return 0;
    int wide=clusters>=65525;
    u32 step=wide?128:256;
    if(length<(clusters+2+step-1)/step)return 0;
    u32 active=0,root=0;
    if(wide){
        if(entries||fat16||load16(b+42)!=0)return 0;
        u16 flags=load16(b+40);
        if(flags&128)active=flags&15;
        if(active>=copies)return 0;
        root=load32(b+44);
        if(root<2||root>=clusters+2)return 0;
    }else if(!entries||!fat16)return 0;
    volume.fat=base+reserved+active*length;
    volume.data=base+first;
    volume.spc=per;
    volume.clusters=clusters;
    volume.wide=wide;
    volume.root_sector=volume.data-root_sectors;
    volume.root_count=entries;
    volume.root_cluster=root;
    return 1;
}
static int mount_fat(void){
    if(!identify())return fail("No LBA disk on secondary IDE slave");
    if(!fetch(0))return 0;
    if(layout_ok(0,volume.capacity))return 1;
    if(load16(sector+510)!=0xaa55)return fail("Missing boot signature");
    u8 table[64];memcpy(table,sector+446,64);
    for(int i=0;i<4;i++){
        const u8 *e=table+16*i;
        int type=e[4];
        if(type!=4&&type!=6&&type!=14&&type!=11&&type!=12)continue;
        u32 base=load32(e+8),count=load32(e+12);
        if(!base||base>=volume.capacity||!count||count>volume.capacity-base)continue;
        if(!fetch(base))return 0;
        if(layout_ok(base,count))return 1;
    }
    return fail("No supported FAT16 or FAT32 volume");
}
static int cluster_ok(u32 c){
    return c>=2&&c<volume.clusters+2&&c<(volume.wide?0x0ffffff0u:0xfff0u);
}
static int visit(u32 c,unsigned *count){
    if(!cluster_ok(c))return fail("Bad cluster number");
    if(*count>=FAT_BUDGET)return fail("Chain too long");
    for(unsigned i=0;i<*count;i++)if(visited[i]==c)return fail("Cluster cycle");
    visited[(*count)++]=c;
    return 1;
}
static u32 first_lba(u32 c){return volume.data+(c-2)*volume.spc;}
static int advance(u32 *c){
    u32 step=volume.wide?128:256;
    if(!fetch(volume.fat+*c/step))return 0;
    u32 i=*c%step;
    u32 v=volume.wide?load32(sector+4*i)&0x0fffffff:load16(sector+2*i);
    if(v>=(volume.wide?0x0ffffff8u:0xfff8u))v=0;
    else if(!cluster_ok(v))return fail("Broken FAT chain");
    *c=v;
    return 1;
}

/* VFAT emits 13 UTF-16 units per slot in descending order. A long name
 * belongs only to the immediately following checksum-matched short alias. */
typedef struct {char name[261];u8 checksum,expect;int length;} LongName;
typedef struct {char name[MAX_NAME];u32 cluster,size;int folder;} Record;
static int oem(u16 u){
    static const u16 cp437[128]={
        0xc7,0xfc,0xe9,0xe2,0xe4,0xe0,0xe5,0xe7,0xea,0xeb,0xe8,0xef,0xee,0xec,0xc4,0xc5,
        0xc9,0xe6,0xc6,0xf4,0xf6,0xf2,0xfb,0xf9,0xff,0xd6,0xdc,0xa2,0xa3,0xa5,0x20a7,0x192,
        0xe1,0xed,0xf3,0xfa,0xf1,0xd1,0xaa,0xba,0xbf,0x2310,0xac,0xbd,0xbc,0xa1,0xab,0xbb,
        0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255d,0x255c,0x255b,0x2510,
        0x2514,0x2534,0x252c,0x251c,0x2500,0x253c,0x255e,0x255f,0x255a,0x2554,0x2569,0x2566,0x2560,0x2550,0x256c,0x2567,
        0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256b,0x256a,0x2518,0x250c,0x2588,0x2584,0x258c,0x2590,0x2580,
        0x3b1,0xdf,0x393,0x3c0,0x3a3,0x3c3,0xb5,0x3c4,0x3a6,0x398,0x3a9,0x3b4,0x221e,0x3c6,0x3b5,0x2229,
        0x2261,0xb1,0x2265,0x2264,0x2320,0x2321,0xf7,0x2248,0xb0,0x2219,0xb7,0x221a,0x207f,0xb2,0x25a0,0xa0};
    if(u>=32&&u<127)return u;
    for(int i=0;i<128;++i)if(cp437[i]==u)return i+128;
    return -1;
}
static void collect(LongName *l,const u8 *e){
    static const u8 pos[]={1,3,5,7,9,14,16,18,20,22,24,28,30};
    int ord=e[0]&31;
    if(e[0]&64){
        l->length=ord*13;l->expect=ord;l->checksum=e[13];
    }
    if(!ord||ord>20||(e[0]&0xa0)||e[12]||load16(e+26)||
       ord!=l->expect||e[13]!=l->checksum){l->length=0;return;}
    int end=0;
    for(int j=0;j<13;j++){
        int i=(ord-1)*13+j;u16 u=load16(e+pos[j]);
        if(end){if(u!=65535)goto bad;continue;}
        if(!u){
            if(!(e[0]&64)||!j)goto bad;
            l->length=i;end=1;continue;
        }
        int ch=oem(u);
        if(ch<0||ch=='/'||ch=='\\')goto bad;
        l->name[i]=(char)ch;
    }
    if(l->length>255)goto bad;
    l->name[l->length]=0;l->expect--;return;
bad:
    l->length=0;
}
static int match(const u8 *e,LongName *l,const char *part,Record *out){
    char alias[13];
    u8 check=0;
    int n=0;
    for(int i=0;i<11;i++){
        check=((check>>1)|((check&1)<<7))+e[i];
        u8 c=e[i];
        if(c==' ')continue;
        if(!i&&c==5)c=0xe5;
        if(c<32||c=='/'||c=='\\')return 0;
        if(i==8)alias[n++]='.';
        if((e[12]&(i<8?8:16))&&c>='A'&&c<='Z')c+=32;
        alias[n++]=c;
    }
    alias[n]=0;
    int long_ok=l->length&&!l->expect&&l->checksum==check;
    if(!ieq(alias,part)&&!(long_ok&&ieq(l->name,part)))return 0;
    copy(out->name,long_ok&&l->length<MAX_NAME?l->name:alias,MAX_NAME);
    out->folder=!!(e[11]&16);
    out->cluster=load16(e+26);
    if(volume.wide)out->cluster|=(u32)(load16(e+20)&4095)<<16;
    out->size=load32(e+28);
    return 1;
}
static int lookup(u32 dir,const char *part,Record *out){
    LongName l={0};unsigned count=0;
    int fixed=!volume.wide&&!dir;
    do{
        if(!fixed&&!visit(dir,&count))return 0;
        u32 start=fixed?volume.root_sector:first_lba(dir);
        u32 entries=fixed?volume.root_count:volume.spc*16;
        for(u32 index=0;index<entries;index++){
            if(index%16==0&&!fetch(start+index/16))return 0;
            const u8 *e=sector+32*(index%16);
            if(!*e)return fail("File not found");
            if(*e!=0xe5&&e[11]==15){collect(&l,e);continue;}
            if(*e!=0xe5&&*e!='.'&&!(e[11]&0xc8)&&match(e,&l,part,out))return 1;
            l.length=0;l.expect=0;
        }
        if(fixed)break;
        if(!advance(&dir))return 0;
    }while(dir);
    return fail("File not found");
}
static int gather(const Record *entry){
    u32 n=entry->size,c=entry->cluster;
    if(n>MAX_DATA)return fail("File exceeds session size limit");
    unsigned count=0,done=0;
    while(done<n){
        if(!visit(c,&count))return 0;
        u32 start=first_lba(c);
        for(u32 j=0;j<volume.spc&&done<n;j++){
            if(!fetch(start+j))return 0;
            unsigned len=n-done<512?n-done:512;
            memcpy(payload+done,sector,len);done+=len;
        }
        if(!advance(&c))return 0;
    }
    return !c||fail("File size disagrees with chain");
}
static int pull(const char *p,int dest){
    if(!p||!*p||strlen(p)>=MAX_PATH)return fail("Invalid path"),-1;
    if((*p=='D'||*p=='d')&&p[1]==':')p+=2;
    if(!mount_fat())return -1;
    u32 dir=volume.root_cluster;
    for(;;){
        while(*p=='/'||*p=='\\')p++;
        char part[MAX_PATH];
        unsigned n=0;
        while(*p&&*p!='/'&&*p!='\\')part[n++]=*p++;
        part[n]=0;
        if(!n||ieq(part,".")||ieq(part,".."))return fail("Specify a rooted file path"),-1;
        Record record;
        if(!lookup(dir,part,&record))return -1;
        if(*p){
            if(!record.folder||!cluster_ok(record.cluster))return fail("Invalid folder"),-1;
            dir=record.cluster;continue;
        }
        if(record.folder)return fail("Specify a file inside the folder"),-1;
        if(fs_find(dest,record.name)>=0)return fail("Destination already exists"),-1;
        if(!gather(&record))return -1;
        int f=fs_create(dest,record.name,0);
        if(f<0)return fail("Cannot create destination file"),-1;
        if(!fs_write(f,payload,record.size)){
            if(fs_delete(f))fs_delete(f);
            return fail("Session write failed"),-1;
        }
        fmt(summary,sizeof summary,"FAT%d imported %s (%u bytes)",volume.wide?32:16,record.name,record.size);
        return f;
    }
}
int fat_import(const char *path,int destFolder){
    memset(&volume,0,sizeof volume);
    volume.started=ticks;
    error=NULL;
    int f=pull(path,destFolder);
    if(f<0)fmt(summary,sizeof summary,"Import failed. %s",error?error:"Read error");
    trace(summary);
    return f;
}
const char *fat_status(void){return summary;}
