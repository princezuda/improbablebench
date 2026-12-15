#include <assert.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include "../src/files.c"

static void putword(unsigned char *p,unsigned n){p[0]=n;p[1]=n>>8;}
static void putlong(unsigned char *p,unsigned n){putword(p,n);putword(p+2,n>>16);}

static int diskfault;
int floppy_read(u32 lba,void *dst) {
    unsigned char *b=dst;
    if(diskfault || lba>=2880) return 0;
    for(int i=0;i<512;i++) b[i]=0;
    if(lba==0) {
        putword(b+11,512); b[13]=1; putword(b+14,1); b[16]=2;
        putword(b+17,224); putword(b+19,2880); b[21]=0xf0;
        putword(b+22,9); putword(b+24,18); putword(b+26,2);
    } else if(lba==1) {
        b[0]=0xf0; b[1]=b[2]=0xff;
        b[3]=5; // cluster 2 points to 5
        b[4]=0xf0; b[5]=0xff; // subdirectory at cluster 3
        b[7]=0xf0; b[8]=0xff;
    } else if(lba==19) {
        for(int i=0;i<11;i++) b[i]="INPUT   TXT"[i];
        putword(b+26,2); putlong(b+28,514);
        for(int i=0;i<11;i++) b[i+32]="SUBDIR     "[i];
        b[43]=16;putword(b+58,3);
    } else if(lba==34){
        for(int i=0;i<11;i++) b[i]="NESTED  TXT"[i];
        putword(b+26,5); putlong(b+28,2);
    } else if(lba==33) for(int i=0;i<512;i++) b[i]='a';
    else if(lba==36) b[0]=b[1]='b';
    return 1;
}
static void record(unsigned char *p,unsigned lba,unsigned size,const char *name,int len,int dir) {
    p[0]=(33+len+1)&~1;
    putlong(p+2,lba); putlong(p+10,size); p[25]=dir ? 2 : 0; p[32]=len;
    for(int i=0;i<len;i++) p[33+i]=name[i];
}
int cd_read(u32 lba,void *dst) {
    unsigned char *b=dst;
    if(diskfault || lba>=1024) return 0;
    for(int i=0;i<2048;i++) b[i]=0;
    if(lba==16) {
        b[0]=1; b[6]=1;
        for(int i=0;i<5;i++) b[i+1]="CD001"[i];
        putlong(b+80,1024); putword(b+128,2048);
        record(b+156,30,2048,"",1,1);
    } else if(lba==30){
        record(b,40,3,"DISC.TXT;1",10,0);
        record(b+44,31,2048,"TOOLS",5,1);
    } else if(lba==31) record(b,40,0,"EMPTY.;1",8,0);
    else if(lba==40) b[0]='H', b[1]='i', b[2]='!';
    return 1;
}

volatile u32 ticks;
u32 accent;
int ieq(const char *a,const char *b){return strcasecmp(a,b)==0;}
int contains(const char *a,const char *b){
    if(!*b)return 1;
    while(*a) if(!strncasecmp(a++,b,strlen(b)))return 1;
    return 0;
}
void copy(char *d,const char *s,int cap){
    if(cap<=0)return;
    int n=strlen(s);
    if(n>=cap)n=cap-1;
    memmove(d,s,n);d[n]=0;
}
void fmt(char *buf,int cap,const char *f,...){
    va_list ap;va_start(ap,f);vsnprintf(buf,cap,f,ap);va_end(ap);
}
void dirty(void){}
int open_file(int f){return valid(f);}
void launch(int id,int f){}
void trace(const char *msg){}
void button(int x,int y,int w,int h,const char *s,int down){assert(w>0&&h>0);}
void bevel(int x,int y,int w,int h,int down){assert(w>0&&h>0);}
void rect(int x,int y,int w,int h,u32 color){assert(w>0&&h>0);}
void text(int x,int y,const char *s,u32 color){assert(strlen(s)<MAX_PATH);}

static u8 test_disk[32768][512];
static int writes,reads_to_fail=-1,writes_to_fail=-1,failflush=-1;
static int wrong_id;
int volume_ident(u16 *w){
    memset(w,0,512);
    w[60]=32768;
    w[49]=512;
    w[83]=0x5000;
    w[10]=wrong_id;
    return 1;
}
int volume_io(u32 lba,void *p,int writing){
    assert(lba<32768);
    if(writing){
        assert(lba>0 && lba<24577);
        writes++;
        if(writes_to_fail==0) return 0;
        if(writes_to_fail>0) writes_to_fail--;
        memcpy(test_disk[lba],p,512);
    } else {
        if(reads_to_fail==0){reads_to_fail=-1;return 0;}
        if(reads_to_fail>0) reads_to_fail--;
        memcpy(p,test_disk[lba],512);
    }
    return 1;
}
int volume_flush(void){if(failflush==0)return 0;if(failflush>0)failflush--;return 1;}
static void check_fs(void){
    fs_init();
    assert(fs_resolve(ROOT,"C:")==ROOT && fs_resolve(ROOT,"../")==ROOT);
    int d=fs_create(DOCS,"One",1),u=fs_create(d,"Two",1),f=fs_create(u,"File.txt",0);
    assert(f>0 && fs_write(f,"Hello",5));
    assert(fs_write(f,fs_data(f)+1,3));
    assert(!strcmp((char*)fs_data(f),"ell"));
    assert(!fs_write(f,NULL,1) && !fs_write(f,"",MAX_DATA+1));
    assert(fs_resolve(ROOT,"C:/DoCuMents/one/two/./FILE.txt")==f);
    assert(fs_resolve(u,"../")==d && fs_resolve(f,"../")==-1);
    char path[MAX_PATH];
    fs_path(f,path,sizeof path);
    assert(!strcmp(path,"C:\\Documents\\One\\Two\\File.txt"));
    assert(!fs_move(d,u,"Bad") && fs_copy(d,u,"Bad")<0);
    assert(fs_create(u,"FiLE.txt",0)<0 && fs_create(u,".",0)<0 && fs_create(d,"a/b",0)<0);
    int c=fs_copy(d,ROOT,"Copy");
    assert(c>0);
    assert(!strcmp((char*)fs_data(fs_resolve(c,"two/file.txt")),"ell"));
    assert(fs_delete(d) && !fs_write(f,"Z",1) && fs_restore(d));
    assert(fs_delete(f) && fs_delete(u) && fs_delete(u));
    int reused=fs_create(d,"Replacement",1);
    assert(reused==u && fs_restore(f) && files[f].parent==DOCS);
    int t=fs_create(reused,"FILE.TXT",0);
    assert(fs_delete(t) && fs_delete(f));
    assert(!ieq(files[t].name,files[f].name));
    assert(fs_restore(f) && fs_restore(t));
    int deep=DOCS;
    for(int i=0;i<6;i++) deep=fs_create(deep,"012345678901234567890123456789012345678",1);
    assert(deep>=0 && fs_create(deep,"abcde",1)<0);
    assert(!fs_move(c,deep,"C"));
    assert(validate_tree());
    int last=0;
    for(int i=0;i<MAX_FILES;i++){
        char n[20];fmt(n,sizeof n,"node%d",i);
        int item=fs_create(ROOT,n,0);
        if(item<0)break;
        last=item;
    }
    assert(last && fs_delete(last) && fs_delete(last));
    assert(fs_copy(c,DOCS,"partial")<0 && fs_find(DOCS,"partial")==-1 && validate_tree());
}
static void event(int e,int a,int b){
    files_event(FILES,e,a,b,1,512,336);
}
static void check_ui(void){
    fs_init();event(EV_OPEN,DOCS,1);
    for(int i=0;i<70;i++){
        char n[20];fmt(n,sizeof n,"row%d",i);
        assert(fs_create(DOCS,n,0)>=0);
    }
    event(EV_WHEEL,5,0);assert(windows->top==5);
    event(EV_KEY,K_END,0);event(EV_DRAW,0,0);
    assert(windows->selected==fs_find(DOCS,"row69") && windows->top>40);
    event(EV_KEY,'f',CTRL);
    const char *q="row20";
    while(*q) event(EV_KEY,*q++,0);
    assert(windows->count==1);
    event(EV_KEY,13,0);event(EV_KEY,'c',CTRL);
    event(EV_KEY,8,0);event(EV_KEY,'v',CTRL);
    int t=fs_find(ROOT,"row20");
    assert(t>=0 && windows->selected==t);
    event(EV_KEY,'x',CTRL);event(EV_OPEN,APPS,1);event(EV_KEY,'v',CTRL);
    assert(fs_find(APPS,"row20")==t && fs_find(ROOT,"row20")==-1);
    event(EV_KEY,K_DEL,0);assert(files[t].parent==RECYCLE);
    files_event(BIN,EV_OPEN,-1,1,0,512,336);
    files_event(BIN,EV_KEY,K_HOME,0,0,512,336);
    files_event(BIN,EV_KEY,13,0,0,512,336);
    assert(files[t].parent==APPS);
}
static void finish_job(void){
    for(int i=0;i<80 && drive.job;i++) event(EV_TICK,0,0);
    assert(!drive.job);
}
static void stress(void){
    static const int keys[]={13,8,27,K_LEFT,K_RIGHT,K_HOME,K_END,K_UP,K_DOWN,K_PGUP,K_PGDN,K_F2,K_F3,K_DEL,
                         'c','v','x','f','a','l','n','1','b','/','Z'};
    unsigned seed=8;
    for(int i=0;i<25000;i++) {
        seed=seed*1664525u+1013904223u;
        int x=(seed>>9)%512, y=(seed>>18)%336;
        int id=(seed&32)?FILES:BIN;
        int mode=(seed>>12)%8;
        if(mode==0) files_event(id,EV_DOWN,x,y,1,512,336);
        else if(mode==1) files_event(id,EV_MOVE,x-200,y+200,1,512,336);
        else if(mode==2) files_event(id,EV_UP,x,y,0,512,336);
        else if(mode==3) files_event(id,EV_WHEEL,(int)(seed%9)-4,y,0,512,336);
        else files_event(id,EV_KEY,keys[seed%(sizeof keys/sizeof *keys)],seed&CTRL,0,512,336);
        ticks++;
        files_event(FILES,EV_TICK,0,0,0,512,336);
        files_event(id,EV_DRAW,0,0,0,512,336);
        if(i%100==0) assert(validate_tree());
    }
    assert(validate_tree());
    event(EV_CLOSE,0,0);
}
static void check_media(void){
    fs_init(); event(EV_OPEN,DOCS,1);
    start_media(0);finish_job();assert(drive.count==2);
    media_open(1);finish_job();assert(drive.count==1 && drive.depth==1);
    media_open(0);finish_job();
    int nested=fs_find(DOCS,"NESTED.TXT");
    assert(nested>0 && files[nested].size==2 && fs_data(nested)[0]=='b');
    start_media(0);finish_job();
    media_open(0);finish_job();
    int f=fs_find(DOCS,"INPUT.TXT");
    assert(f>0 && files[f].size==514 && fs_data(f)[511]=='a' && fs_data(f)[512]=='b');
    assert(fs_delete(f));
    start_media(0);finish_job();drive.fat[3]=2;
    media_open(0);finish_job();
    assert(fs_find(DOCS,"INPUT.TXT")==-1);
    start_media(1);finish_job();assert(drive.count==2);
    media_open(1);finish_job();assert(drive.depth==1 && drive.count==1);
    event(EV_KEY,8,0);finish_job();assert(drive.count==2 && drive.depth==0);
    media_open(1);finish_job();media_open(0);finish_job();
    int empty=fs_find(DOCS,"EMPTY");
    assert(empty>0 && !files[empty].size);
    start_media(1);finish_job();
    media_open(0);finish_job();
    f=fs_find(DOCS,"DISC.TXT");
    assert(f>0 && !strcmp((char*)fs_data(f),"Hi!"));
    diskfault=1;
    start_media(1);finish_job();assert(!drive.count);
    diskfault=0;event(EV_KEY,27,0);
    static u8 fuzz[2048];
    u32 seed=1;
    for(int i=0;i<10000;i++){
        for(int k=0;k<2048;k++){
            seed=seed*1664525u+1013904223u;
            fuzz[k]=seed>>24;
        }
        drive.count=0;drive.cd=1;iso_directory(fuzz,(seed&2047)+1);
        drive.count=0;drive.cd=0;fat_directory(fuzz);
    }
}

static void check_persist(const char *img){
    fs_init();
    assert(!persist_save() && !persist_load() && !persist_save() && !writes);
    FILE *fp=fopen(img,"rb");assert(fp);
    assert(fread(test_disk,1,sizeof test_disk,fp)==sizeof test_disk);
    assert(fgetc(fp)==EOF);
    fclose(fp);
    test_disk[32767][16]^=1;
    assert(!persist_load() && !persist_save() && !writes);
    test_disk[32767][16]^=1;
    assert(!persist_load());
    wrong_id=1;assert(!persist_save() && !writes);wrong_id=0;
    assert(!persist_load());
    int t=fs_create(DOCS,"save",0);
    assert(fs_write(t,"initial",7) && reg_set("Theme","Night") && persist_save());
    fs_init();assert(persist_load() && !strcmp(reg_get("THEME"),"Night"));
    assert(!strcmp((char*)fs_data(t),"initial"));
    assert(fs_write(t,"second",6) && persist_save());
    fs_init();assert(persist_load());
    assert(!strcmp((char*)fs_data(t),"second"));
    // A read failure permits recovering the older snapshot for this boot,
    // while denying writes over a newer, potentially intact snapshot.
    reads_to_fail=4;
    fs_init(); assert(persist_load());
    assert(!strcmp((char*)fs_data(t),"initial") && !persist_save());
    fs_init(); assert(persist_load() && !strcmp((char*)fs_data(t),"second"));
    // Corrupt the newer generation payload. Fall back to the older one.
    test_disk[12290][3]^=1;
    fs_init();assert(persist_load() && !strcmp((char*)fs_data(t),"initial"));
    int expected=writes;
    test_disk[1][0]^=1;
    assert(!persist_save() && writes==expected);
    fs_init();assert(!persist_load() && !persist_save() && writes==expected);
    test_disk[1][0]^=1;
    for(int i=0;i<52;i++){
        fs_init();assert(persist_load());
        assert(fs_write(t,"incomplete",10));
        writes_to_fail=i;
        assert(!persist_save());
        writes_to_fail=-1;
        fs_init();assert(persist_load() && !strcmp((char*)fs_data(t),"initial"));
    }
    failflush=1; assert(!persist_save());failflush=-1;
    fs_init();assert(persist_load());
    assert(fs_delete(t));
    assert(persist_save()); fs_init();
    assert(persist_load() && fs_restore(t));
    assert(!strcmp((char*)fs_data(t),"initial"));
    static u8 large[MAX_DATA];
    memset(large,0xa7,sizeof large);
    for(int i=0;i<MAX_FILES;i++){
        char n[20];fmt(n,sizeof n,"full%d",i);
        int f=fs_create(ROOT,n,0);if(f<0)break;
        assert(fs_write(f,large,sizeof large));
    }
    assert(persist_save());
    fs_init(); assert(persist_load());
    assert(!memcmp(fs_data(MAX_FILES-1),large,sizeof large));
    files[t].parent=t; assert(!validate_tree()); files[t].parent=DOCS;
    memset(files[t].name,'a',MAX_NAME); assert(!validate_tree());
}
int main(int argc,char **argv){
    assert(argc==2);
    check_fs();check_ui();stress();check_media();check_persist(argv[1]);
    puts("Files passed paths, tree edits, 25000 UI events, FAT12 and ISO imports, 10000 malformed sectors, persistence and interrupted saves.");
    return 0;
}
