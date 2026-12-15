/* Exercise the production event dispatcher, window manager, compositor
   and application handlers directly on a native host. */
#include <stdio.h>
#include <assert.h>
#include "../src/shell.c"

volatile u32 ticks,switches,heartbeats,demand;
volatile int user_state;
static int traces,dos_lines,native_opens,power_calls,audio_calls;
static char last_command[256];
void trace(const char *s) { assert(s);traces++; }
void dos_log(const char *s) {
    assert(s);dos_lines++;copy(last_command,s,sizeof last_command);
}
void fault_log(const char *s) { assert(s); }
int log_count(int d) { return 0; }
const char *log_line(int d,int n) { return ""; }
int persist_load(void) { return 0; }
int persist_save(void) { return 0; }
void user_stop(int reason) {}
void native_event(EVENT_ARGS) { if (ev==EV_OPEN) native_opens++; }
void devices_event(EVENT_ARGS) {}
void web_event(EVENT_ARGS) {}
void power(int restart) { power_calls++; }
void beep(int hz,int ms) { if (hz>0) audio_calls++; }
void adlib(int hz,int ms) { if (hz>0) audio_calls++; }
int pcm(const u8 *bytes,int size,int rate) { audio_calls++;return 0; }
int floppy_read(u32 block,void *d) { return 0; }
int cd_read(u32 block,void *d) { return 0; }
int fat_import(const char *p,int dest) { return -1; }
const char *fat_status(void) { return "No media in host test."; }
int net_ping(const char *s) { return 0; }
int net_dns(const char *s) { return 0; }
const char *net_config(void) { return "No link."; }
const char *net_status(void) { return "Offline."; }

/* Tiny PNG writer. The payload is the RGB framebuffer, in order, stored
   in uncompressed DEFLATE blocks. No resizing, overlays or postprocessing. */
static u8 png[600*(800*3+6)+6];
static void big(u8 *p,u32 v) {
    p[0]=v>>24;p[1]=v>>16;p[2]=v>>8;p[3]=v;
}
static u32 crc(u32 c,u8 b) {
    c^=b;
    for(int i=0;i<8;i++) c=(c>>1)^(c&1?0xedb88320u:0);
    return c;
}
static void chunk(FILE *fp,const char *label,const u8 *data,int n) {
    u8 v[4];
    big(v,n);
    fwrite(v,1,4,fp);
    fwrite(label,1,4,fp);
    if(n) fwrite(data,1,n,fp);
    u32 check=0xffffffff;
    for(int i=0;i<4;i++) check=crc(check,label[i]);
    for(int i=0;i<n;i++) check=crc(check,data[i]);
    big(v,~check);
    fwrite(v,1,4,fp);
}
static void capture_png(const char *path) {
    assert(sw<=800 && sh<=600);
    render();
    FILE *fp=fopen(path,"wb");
    assert(fp);
    const u8 tag[]={137,80,78,71,13,10,26,10};
    u8 hdr[13]={0};
    fwrite(tag,1,8,fp);
    big(hdr,sw);big(hdr+4,sh);hdr[8]=8;hdr[9]=2;
    chunk(fp,"IHDR",hdr,13);
    u8 *p=png;
    *p++=0x78;*p++=1;
    u32 a=1,b=0;
    for(int y=0;y<sh;y++) {
        int size=1+3*sw;
        *p++=y==sh-1;
        *p++=size;*p++=size>>8;
        *p++=255-(size&255);*p++=255-(size>>8);
        const u8 *start=p;
        *p++=0;
        for(int x=0;x<sw;x++) {
            u32 col=screen[y][x];
            *p++=col>>16;*p++=col>>8;*p++=col;
        }
        for(;start<p;start++) {a=(a+*start)%65521;b=(b+a)%65521;}
    }
    big(p,b*65536+a);
    chunk(fp,"IDAT",png,(int)(p+4-png));
    chunk(fp,"IEND",NULL,0);
    assert(!ferror(fp));
    assert(!fclose(fp));
}

static void type_keys(const char *s) {
    while(*s) input_key((u8)*s++,0);
}
static void click(int x,int y) {
    input_mouse(x,y,1,0);
    input_mouse(x,y,0,0);
    assert(drag==-1 && capture==-1);
}
static void move_to(int id,int x,int y) {
    Window *v=win+id;
    assert(v->open && !v->mini && top()==id);
    input_mouse(v->x+38,v->y+12,1,0);
    assert(drag==id);
    input_mouse(x+38,y+12,1,0);
    input_mouse(x+38,y+12,0,0);
    assert(v->x==x && v->y==y && drag==-1);
}
static void key_search(const char *s,int expected) {
    input_key(K_F12,0);
    assert(menu);
    type_keys(s);
    input_key(13,0);
    assert(!menu && top()==expected);
}
static void advance(int n) {
    while(n-->0) { ticks++;ui_tick(); }
}
static void close_all(void) {
    while(count) close_app(order[count-1]);
    assert(top()<0);
}
static void check_windows(void) {
    int n=0;
    for(int i=0;i<APP_COUNT;i++) {
        if (!win[i].open) continue;
        n++;
        Window *v=win+i;
        assert(v->x>=0 && v->x+v->w+8<=sw);
        if(v->y<0 || v->y+v->h+63>sh) fprintf(stderr,"frame overflow id=%d y=%d h=%d sh=%d\n",i,v->y,v->h,sh);
        assert(v->y>=0 && v->y+v->h+63<=sh);
        int found=0;
        for(int j=0;j<count;j++) if(order[j]==i) found++;
        assert(found==1);
    }
    assert(n==count);
}
static void snapshots(void) {
    assert(top()==ABOUT && count==1 && sw==800 && sh==600);
    input_mouse(636,457,0,0);
    capture_png("build/welcome.png");
    click(win[ABOUT].x+192,win[ABOUT].y+140);
    assert(top()==FILES && !app_open(ABOUT));
    move_to(FILES,151,18);
    key_search("aurora",AURORA);
    move_to(AURORA,267,186);
    input_mouse(732,481,0,0);
    capture_png("build/desktop.png");
    check_windows();
    assert(screen[win[AURORA].y+7][win[AURORA].x+65]==accent);
    assert(screen[win[FILES].y+7][win[FILES].x+65]==0x747474);
    close_all();
}
static void test_run(void) {
    input_key('r',ALT);
    assert(top()==RUN);
    type_keys("wrong_name.missing");
    for(int j=0;j<128;j++) {
        input_key(13,0);
        advance(1);
        assert(top()==RUN && *runmsg && count==1 && !native_opens);
    }
    render();
    while(command[0]) input_key(8,0);
    type_keys("welcome.txt");
    input_key(13,0);
    assert(top()==NOTES && !app_open(RUN));
    input_key(K_END,CTRL);
    type_keys("Saved from Notes.");
    input_key('s',CTRL);
    int f=fs_find(DOCS,"Welcome.txt");
    assert(f>=0 && contains((const char*)fs_data(f),"Saved from Notes."));
    input_key(K_F4,ALT);
    assert(!count);
    key_search("welcome.txt",NOTES);
    input_key(K_F4,ALT);
    input_key(K_F12,0);
    type_keys("no such application");
    input_key(13,0);
    assert(menu && !nr && !count);
    input_key(27,0);
    assert(!menu);
    advance(301);
    assert(!*notice);
}
static void test_dos(void) {
    key_search("DOS",DOS);
    type_keys("cd Documents\rcd ../\recho Checked>probe.txt\r");
    assert(dos_lines>=3);
    int f=fs_find(ROOT,"probe.txt");
    assert(f>=0 && contains((const char*)fs_data(f),"Checked"));
    assert(contains(last_command,"probe.txt"));
    type_keys("dir\r");
    render();
    input_key(K_DEL,CTRL|ALT);
    assert(top()==TASKS && count==2);
    input_key(K_F4,ALT);
    assert(top()==DOS);
    input_key('r',ALT);
    type_keys("Rain.ibc\r");
    assert(top()==BASIC);
    advance(32);
    render();
    input_key(K_F4,ALT);
    assert(top()==DOS);
    type_keys("exit\r");
    assert(!count);
}
static void test_files(void) {
    int root=fs_create(ROOT,"Catalogue",1);
    assert(root>=5);
    for(int i=0;i<35;i++) {
        char name[16];
        fmt(name,sizeof name,"item%02d.txt",i);
        int f=fs_create(root,name,0);
        assert(f>=0 && fs_write(f,name,strlen(name)));
    }
    int from=fs_create(ROOT,"From",1);
    int drop=fs_create(from,"Box",1);
    int dragfile=fs_create(from,"Drag me",0);
    assert(dragfile>0&&drop>0);
    launch(FILES,from);
    int gx=win[FILES].x+39,gy=win[FILES].y+27+89;
    input_mouse(gx,gy+19,1,0);
    input_mouse(gx,gy,1,0);
    input_mouse(gx,gy,0,0);
    assert(files[dragfile].parent==drop);
    launch(FILES,root);
    int x=win[FILES].x+45,y=win[FILES].y+27+89;
    input_mouse(x,y,0,14);
    click(x,y);
    input_key('c',CTRL);
    input_key('v',CTRL);
    int copy_id=fs_find(root,"Copy1-item14.txt");
    assert(copy_id>=0 && !strcmp((const char*)fs_data(copy_id),"item14.txt"));
    input_key('x',CTRL);
    input_key(8,0);
    input_key('v',CTRL);
    assert(files[copy_id].parent==ROOT);
    input_key(K_DEL,0);
    assert(files[copy_id].parent==RECYCLE);
    key_search("bin",BIN);
    input_key(K_HOME,0);
    input_key(13,0);
    assert(files[copy_id].parent==ROOT);
    input_key(K_F4,ALT);
    assert(top()==FILES);
    input_key('f',CTRL);
    type_keys("item34.txt\r\r");
    assert(top()==NOTES);
    input_key(K_END,CTRL);
    type_keys(" found");
    input_key('s',CTRL);
    assert(!strcmp((const char*)fs_data(fs_find(root,"item34.txt")),"item34.txt found"));
    close_all();
}
static void test_focus(void) {
    key_search("Files",FILES);
    move_to(FILES,3,3);
    key_search("paint",PAINT);
    move_to(PAINT,sw-520,sh-399);
    check_windows();
    click(11,12);
    assert(top()==FILES);
    input_key(9,ALT);
    assert(top()==PAINT);
    Window *v=win+PAINT;
    int x=v->x,y=v->y;
    click(v->x+v->w-29,v->y+11);
    assert(v->max && v->x==0 && v->y==0 && v->w==sw-8);
    render();
    click(v->x+v->w-29,v->y+11);
    assert(!v->max && v->x==x && v->y==y);
    click(v->x+v->w-49,v->y+11);
    assert(v->mini && top()==FILES);
    click(91+task_width(),sh-19);
    assert(top()==PAINT && !v->mini);
    input_mouse(v->x+30,v->y+65,1,0);
    assert(capture==PAINT);
    input_mouse(-10,-10,1,0);
    input_mouse(-10,-10,0,0);
    assert(capture==-1 && top()==PAINT);
    input_key(K_F4,ALT);
    assert(top()==FILES);
    click(win[FILES].x+win[FILES].w-10,win[FILES].y+15);
    assert(!count);
}
static void stress(void) {
    int list[]={FILES,PAINT,PULSE,BASIC,NOTES,DOS,RELAY,AURORA};
    for(int i=0;i<LEN(list);i++) launch(list[i],-1);
    assert(count==LEN(list));
    for(int i=0;i<192;i++) {
        int id=list[(i*5)%LEN(list)];
        launch(id,-1);
        Window *v=win+id;
        move_to(id,i*47%(sw-v->w-7),i*71%(sh-v->h-62));
        advance(4);
        check_windows();
        render();
        assert(top()==id);
        if (i%16==0) {
            static u32 copy_screen[600][800];
            memcpy(copy_screen,screen,sizeof screen);
            render();
            assert(!memcmp(copy_screen,screen,sizeof screen));
        }
    }
    close_all();
}
int main(void) {
    video();ui_init();
    snapshots();
    assert(fs_find(APPS,"Orbit.ibc")>=0);
    assert(run("soak")&&soaking);
    advance(6600);assert(frames>600&&soaking);
    assert(run("soak")&&!soaking);close_all();
    test_run();test_dos();test_files();test_focus();stress();
    sw=640;sh=480;
    test_focus();stress();
    assert(traces>0 && !power_calls && !native_opens);
    puts("Desktop: 800x600 + 640x480, focus, overlap, 384 drags, Run recovery, file search/scroll/move/restore, DOS, Notes and BASIC passed");
    return 0;
}
