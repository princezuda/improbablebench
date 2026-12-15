/* Native read-only tests use a sparse, in-memory synthetic block fixture. */
#include <assert.h>
#include <stdio.h>
#include "../src/fat.c"
volatile u32 ticks;
void trace(const char *s){assert(*s);}
static u8 blocks[32][512];
static u32 lbas[32],nblocks,disk_size,fail_lba,delay;
static int identify(void){volume.capacity=disk_size;return disk_size!=0;}
static int read_pio(u32 lba){
    assert(lba<disk_size);
    ticks+=delay;
    if(lba==fail_lba)return 0;
    for(u32 i=0;i<nblocks;i++)if(lbas[i]==lba){
        memcpy(sector,blocks[i],512);return 1;
    }
    return 0;
}
static u8 *block(u32 lba){
    for(u32 i=0;i<nblocks;i++)if(lbas[i]==lba)return blocks[i];
    assert(nblocks<32);
    lbas[nblocks]=lba;
    return blocks[nblocks++];
}
static void start(u32 capacity){
    fs_init();memset(blocks,0,sizeof blocks);
    disk_size=capacity;nblocks=delay=0;fail_lba=~0u;
}
static void wr16(u8 *p,u16 v){p[0]=v;p[1]=v>>8;}
static void wr32(u8 *p,u32 v){wr16(p,v);wr16(p+2,v>>16);}
static void signature(u8 *p){p[510]=85;p[511]=170;}
static void entry(u8 *p,const char *short_name,int flags,u32 first,u32 size){
    memset(p,0,32);memcpy(p,short_name,11);p[11]=flags;
    wr16(p+20,first>>16);wr16(p+26,first);wr32(p+28,size);
}
static void lfn(u8 *p,int ord,const char *s,const char *alias){
    static const int at[]={1,3,5,7,9,14,16,18,20,22,24,28,30};
    int n=strlen(s);
    u8 sum=0;
    for(int j=0;j<11;j++)sum=(sum%2)*128+sum/2+alias[j];
    memset(p,0,32);
    p[0]=ord+(13*ord>=n?64:0);p[11]=15;p[13]=sum;
    for(int j=0;j<13;j++){
        int index=(ord-1)*13+j;
        wr16(p+at[j],index==n?0:index>n?65535:(u8)s[index]);
    }
}
static void fixture16(void){
    start(8192);
    u8 *b=block(0);signature(b);
    wr16(b+11,512);b[13]=1;wr16(b+14,1);b[16]=2;
    wr16(b+17,32);wr16(b+19,8192);wr16(b+22,32);
    u8 *fat=block(1);
    wr16(fat+6,4);wr16(fat+8,65535);wr16(fat+10,7);wr16(fat+14,65535);
    entry(block(65),"INBOX      ",16,3,0);
    entry(block(65)+32,"EMPTY   TXT",32,0,0);
    const char *s="Summer notes 1995.txt",*alias="SUMMER~1TXT";
    u8 *dir=block(68);
    memset(dir,0xe5,512);
    lfn(dir+480,2,s,alias);
    lfn(block(69),1,s,alias);
    entry(block(69)+32,alias,32,5,517);
    memset(block(70),0xcc,512);memcpy(block(72),"abc\0d",5);
}
static void check16(void){
    fixture16();
    int f=fat_import("/inbox/Summer Notes 1995.txt",DOCS);
    assert(f>=5&&fs_find(DOCS,"Summer notes 1995.txt")==f);
    assert(files[f].size==517&&fs_data(f)[511]==0xcc&&!memcmp(fs_data(f)+512,"abc\0d",5));
    assert(contains(fat_status(),"FAT16"));
    assert(fat_import("/Inbox/SUMMER~1.TXT",DOCS)==-1);
    assert(contains(fat_status(),"already exists"));
    assert(fat_import("D:\\INBOX\\summer~1.txt",ROOT)>=5);
    assert(fat_import("/empty.txt",DOCS)>=5);
    assert(fat_import("/nobody",DOCS)<0);
    assert(fat_import("inbox/../empty.txt",DOCS)<0);
    assert(fat_import("/inbox",DOCS)<0);
    fixture16();
    block(68)[480+13]^=1;
    assert(fat_import("/inbox/Summer notes 1995.txt",DOCS)<0);
    assert(fat_import("/inbox/Summer~1.txt",DOCS)>=5);
    assert(fs_find(DOCS,"SUMMER~1.TXT")>=5);
}
static void fixture32(void){
    start(80000);
    u8 *m=block(0);signature(m);
    u8 *e=m+446;e[4]=12;wr32(e+8,2048);wr32(e+12,70000);
    u8 *b=block(2048);signature(b);
    wr16(b+11,512);b[13]=1;wr16(b+14,32);b[16]=2;
    wr32(b+32,70000);wr32(b+36,600);wr16(b+40,129);wr32(b+44,2);
    u8 *dir=block(3280);
    lfn(dir,1,"M\xe9mo.txt","MEMO~1  TXT");
    entry(dir+32,"MEMO~1  TXT",32,65536,2);
    wr32(block(2048+32+600+512),0xfFFFFFF8u);
    memcpy(block(3280+65534),"Hi",2);
}
static void check32(void){
    fixture32();
    int f=fat_import("/M\x82mo.txt",DOCS);
    assert(f>=5&&files[f].size==2&&!memcmp(fs_data(f),"Hi",2));
    assert(contains(fat_status(),"FAT32"));
    fixture32();wr32(block(2048)+44,999999);
    assert(fat_import("/MEMO~1.TXT",DOCS)<0);
    fixture32();wr32(block(0)+446+8,0xffffffe0u);
    assert(fat_import("/MEMO~1.TXT",DOCS)<0);
}
static void reject(void){
    assert(fat_import("/inbox/Summer~1.txt",DOCS)<0);
    assert(fs_find(DOCS,"Summer notes 1995.txt")<0&&fs_find(DOCS,"SUMMER~1.TXT")<0);
}
static void malformed(void){
    fixture16();wr16(block(1)+10,5);reject();
    fixture16();wr16(block(1)+10,65535);reject();
    fixture16();wr16(block(1)+10,65527);reject();
    fixture16();wr32(block(69)+32+28,32769);reject();
    fixture16();wr32(block(69)+32+28,3);reject();
    fixture16();wr16(block(0)+22,1);reject();
    fixture16();block(0)[13]=0;reject();
    fixture16();fail_lba=72;reject();
    fixture16();delay=100;reject();
    fixture16();disk_size=0;reject();
    fixture16();memset(block(69),0xe5,512);wr16(block(1)+8,3);reject();
    assert(contains(fat_status(),"cycle"));
    assert(fat_import(NULL,DOCS)<0&&fat_import("",DOCS)<0);
    /* Exercise all possible sequence indicator bytes at the spill boundary. */
    LongName l={0};
    for(int i=0;i<256;++i){
        u8 slot[32]={0};slot[0]=i;
        collect(&l,slot);
    }
}
int main(void){
    check16();check32();malformed();
    puts("FAT16/FAT32 + VFAT import passed (native synthetic sector fixtures).");
}
