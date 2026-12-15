// Infinity 95. Session volume, shell file browser and read-only media intake.
#include "os.h"

// On-disk values may be unaligned. Never cast a disk block to a native struct.
static unsigned le16(const unsigned char *p) {
    return p[0] | (unsigned)p[1]<<8;
}
static unsigned le32(const unsigned char *p) {
    return le16(p) | le16(p+2)<<16;
}

// Narrow FAT12 profile for 3.5" high-density media. Verify layout before using
// the sector and cluster constants below. Sector 33 is the first data sector.
static int fat144(const unsigned char *b) {
    return le16(b+11)==512 && b[13]==1 && le16(b+14)==1 && b[16]==2 &&
           le16(b+17)==224 && le16(b+19)==2880 && b[21]==0xf0 &&
           le16(b+22)==9 && le16(b+24)==18 && le16(b+26)==2;
}
static int fat_valid(unsigned c) { return c>=2 && c<=2848; }
static unsigned fat_next(const unsigned char *fat, unsigned c) {
    if(!fat_valid(c)) return 0;
    unsigned pair=le16(fat+c+c/2);
    return c&1 ? pair>>4 : pair&0xfff;
}
static int shortname(char *name,const unsigned char *p) {
    if(!*p || *p=='.' || *p==0xe5 || (p[11]&8)) return 0;
    int n=0;
    for(int i=0;i<11;i++) {
        if(p[i]==' ') continue;
        if(i==8) name[n++]='.';
        name[n++]=(!i && p[i]==5) ? (char)0xe5 : (char)p[i];
    }
    name[n]=0;
    return n>0;
}

// ISO 9660 primary volume, contiguous extents only. Both offsets and lengths
// come from the medium. Keep the full range inside the primary volume.
static int extent_ok(unsigned lba,unsigned size,unsigned blocks) {
    return lba<blocks && size/2048+(size%2048!=0)<=blocks-lba;
}

File files[MAX_FILES];
// The five permanent folders need no data slots. One extra terminating NUL
// per slot allows both binary and text clients to share the read interface.
static u8 slots[MAX_FILES-5][MAX_DATA+1];
static unsigned generation[MAX_FILES];
static struct {
    char name[MAX_NAME];
    int parent;
    unsigned gen;
} origin[MAX_FILES];
static struct {char key[48],val[128];} registry[48];

static int valid(int f) {return f>=0 && f<MAX_FILES && files[f].used;}
static int folder(int f) {return valid(f) && files[f].dir;}
static int under(int f,int ancestor) {
    while(valid(f)) {
        if(f==ancestor) return 1;
        f=files[f].parent;
    }
    return 0;
}
static int goodname(const char *s) {
    if(!s || !*s) return 0;
    int n=0;
    for(;s[n];n++) {
        unsigned char c=s[n];
        if(n>=MAX_NAME-1 || c<' ' || c=='/' || c=='\\' || c==':' ||
           c=='*' || c=='?' || c=='"' || c=='<' || c=='>' || c=='|') return 0;
    }
    return *s!=' ' && s[n-1]!=' ' && s[n-1]!='.';
}
int fs_find(int parent,const char *name) {
    if(!folder(parent) || !name) return -1;
    for(int i=1;i<MAX_FILES;i++)
        if(files[i].used && files[i].parent==parent && ieq(name,files[i].name)) return i;
    return -1;
}
static int slash(char c){return c=='/' || c=='\\';}
int fs_resolve(int cwd,const char *s) {
    if(!s || !*s || strlen(s)>=MAX_PATH) return -1;
    if(s[1]==':'){
        if(*s!='C' && *s!='c') return -1;
        cwd=ROOT;
        s+=2;
    }
    if(slash(*s)) cwd=ROOT;
    if(!folder(cwd)) return -1;
    while(*s) {
        if(!folder(cwd)) return -1;
        if(slash(*s)){s++;continue;}
        char part[MAX_NAME];
        int n=0;
        while(*s && !slash(*s)){
            if(n==MAX_NAME-1) return -1;
            part[n++]=*s++;
        }
        part[n]=0;
        if(!strcmp(part,".")) continue;
        if(!strcmp(part,"..")) {
            if(cwd!=ROOT) cwd=files[cwd].parent;
        } else cwd=fs_find(cwd,part);
    }
    return cwd;
}
static int pathlen(int f) {
    int len=3;
    while(f>ROOT){
        len+=strlen(files[f].name);
        f=files[f].parent;
        if(f!=ROOT) len++;
    }
    return len;
}
void fs_path(int f,char *buf,int cap) {
    if(!buf || cap<=0) return;
    *buf=0;
    if(!valid(f)) return;
    char p[MAX_PATH];
    int at=pathlen(f);
    p[at]=0;
    while(f!=ROOT){
        int len=strlen(files[f].name);
        at-=len;
        memcpy(p+at,files[f].name,len);
        p[--at]='\\';
        f=files[f].parent;
    }
    p[0]='C'; p[1]=':'; p[2]='\\';
    copy(buf,p,cap);
}
static int childlen(int parent,const char *name) {
    return pathlen(parent)+(parent!=ROOT)+strlen(name);
}
static int fits(int f,int parent,const char *name){
    int increase=childlen(parent,name)-pathlen(f);
    if(increase>0) for(int i=1;i<MAX_FILES;i++)
        if(under(i,f) && pathlen(i)+increase>=MAX_PATH) return 0;
    return 1;
}
int fs_create(int parent,const char *name,int dir) {
    if(!folder(parent) || under(parent,RECYCLE) || !goodname(name) ||
       fs_find(parent,name)>=0 || childlen(parent,name)>=MAX_PATH) return -1;
    for(int i=5;i<MAX_FILES;i++) if(!valid(i)){
        files[i]=(File){1,!!dir,parent,0,""};
        copy(files[i].name,name,MAX_NAME);
        memset(&origin[i],0,sizeof origin[i]);
        generation[i]++;
        origin[i].parent=-1;
        return i;
    }
    return -1;
}
const u8 *fs_data(int f) {
    return valid(f) && !files[f].dir ? slots[f-5] : (const u8*)"";
}
int fs_write(int f,const void *data,int size) {
    if(!valid(f) || files[f].dir || under(f,RECYCLE) || size<0 || size>MAX_DATA ||
       (!data && size)) return 0;
    if(size) memmove(slots[f-5],data,size);
    memset(slots[f-5]+size,0,MAX_DATA+1-size);
    files[f].size=size;
    return 1;
}
static void relocate(int f,int parent,const char *name) {
    char tmp[MAX_NAME];
    copy(tmp,name,MAX_NAME);
    files[f].parent=parent;
    copy(files[f].name,tmp,MAX_NAME);
}
int fs_move(int f,int parent,const char *name) {
    if(!valid(f) || f<=RECYCLE || under(f,RECYCLE) || !folder(parent) ||
       under(parent,RECYCLE) || under(parent,f) || !goodname(name)) return 0;
    int conflict=fs_find(parent,name);
    if((conflict!=-1 && conflict!=f) || !fits(f,parent,name)) return 0;
    relocate(f,parent,name);
    return 1;
}
static int children(int i,int p){return valid(i) && files[i].parent==p;}
static int subtree(int f,int *ids) {
    // Breadth-first keeps parents available before descendants during copy.
    ids[0]=f;
    int count=1;
    for(int i=0;i<count;i++) if(folder(ids[i]))
        for(int j=1;j<MAX_FILES;j++) if(children(j,ids[i])) ids[count++]=j;
    return count;
}
int fs_copy(int f,int parent,const char *name) {
    if(!valid(f) || f<=RECYCLE || under(f,RECYCLE) || !folder(parent) ||
       under(parent,RECYCLE) || under(parent,f) || !goodname(name) || !fits(f,parent,name)) return -1;
    int ids[MAX_FILES],map[MAX_FILES];
    int n=subtree(f,ids);
    for(int i=0;i<n;i++) {
        File *item=&files[ids[i]];
        int target=fs_create(i ? map[item->parent] : parent,i ? item->name : name,item->dir);
        if(target<0) {
            while(i>0){
                int t=map[ids[--i]];
                if(!files[t].dir) memset(slots[t-5],0,MAX_DATA+1);
                files[t].used=0;
            }
            return -1;
        }
        map[ids[i]]=target;
        if(!item->dir) fs_write(target,fs_data(ids[i]),item->size);
    }
    return map[f];
}
int fs_delete(int f) {
    if(!valid(f) || f<=RECYCLE) return 0;
    if(under(f,RECYCLE)){
        int ids[MAX_FILES],n=subtree(f,ids);
        while(n>0){
            int i=ids[--n];
            if(!files[i].dir) memset(slots[i-5],0,MAX_DATA+1);
            memset(&files[i],0,sizeof files[i]);
            memset(&origin[i],0,sizeof origin[i]);
        }
        return 1;
    }
    char name[MAX_NAME];
    copy(name,files[f].name,MAX_NAME);
    for(int i=1;fs_find(RECYCLE,name)>=0;i++)
        fmt(name,sizeof name,"Item-%d-%d",f,i);
    if(!fits(f,RECYCLE,name)) return 0;
    origin[f].parent=files[f].parent;
    origin[f].gen=generation[files[f].parent];
    copy(origin[f].name,files[f].name,MAX_NAME);
    relocate(f,RECYCLE,name);
    return 1;
}
int fs_restore(int f) {
    if(!children(f,RECYCLE)) return 0;
    int p=origin[f].parent;
    if(!folder(p) || under(p,RECYCLE) || generation[p]!=origin[f].gen) p=DOCS;
    if(fs_find(p,origin[f].name)>=0 || !fits(f,p,origin[f].name)) return 0;
    relocate(f,p,origin[f].name);
    return 1;
}
const char *reg_get(const char *key) {
    if(key && *key) for(int i=0;i<48;i++)
        if(ieq(key,registry[i].key)) return registry[i].val;
    return "";
}
int reg_set(const char *key,const char *val) {
    if(!key || !*key || strlen(key)>=48 || !val || strlen(val)>=128) return 0;
    for(int i=0;i<48;i++) if(!registry[i].key[0] || ieq(key,registry[i].key)){
        copy(registry[i].key,key,48);
        int len=strlen(val);
        memmove(registry[i].val,val,len);
        memset(registry[i].val+len,0,128-len);
        return 1;
    }
    return 0;
}
void fs_init(void) {
    memset(files,0,sizeof files);
    memset(slots,0,sizeof slots);
    memset(origin,0,sizeof origin);
    memset(generation,0,sizeof generation);
    memset(registry,0,sizeof registry);
    static const char *const permanent[]={"C:","Apps","Documents","WinApps","Recycle"};
    for(int i=0;i<=RECYCLE;i++){
        files[i]=(File){1,1,i?ROOT:-1,0,""};
        copy(files[i].name,permanent[i],MAX_NAME);
    }
    fs_write(fs_create(WINAPPS,"Relay.app",0),"Relay",5);
    fs_write(fs_create(WINAPPS,"Aurora.app",0),"Aurora",6);
}

// A media session never gives directory entries direct write access to C:.
// Only the selected file can be copied, after the whole chain has arrived.
typedef struct {
    char name[MAX_NAME];
    unsigned addr, size;
    int dir;
} Entry;
enum {IDLE, BOOT, FAT, PRIMARY, DIRECTORY, IMPORT};
static struct {
    int on,cd,job,count,depth,sector,total,partial;
    unsigned blocks,cluster;
    Entry dirs[16],list[MAX_FILES],source;
    u8 block[2048],fat[9*512],visited[357],payload[MAX_DATA];
} drive;

enum {BROWSE, FIND, ADDRESS, MKDIR, NEW, RENAME, CONFIRM, EMPTY};
typedef struct {
    int dir,selected,top,rows,last,drag,count,mode;
    unsigned last_tick,dirgen,pickgen;
    int ids[MAX_FILES];
    char query[MAX_NAME],edit[MAX_PATH],msg[96];
} Browser;
static Browser windows[2];
static int clipboard=-1,cut;
static unsigned clipgen;
static void reset_view(Browser *v) {
    v->selected=v->last=-1;
    v->top=v->drag=v->mode=v->count=0;
    v->query[0]=v->msg[0]=0;
}
static void visit(Browser *v,int dir) {
    if(v==windows) drive.on=drive.job=0;
    reset_view(v);
    v->dir=dir;
    v->dirgen=generation[dir];
}
static void note(Browser *v,const char *s){copy(v->msg,s,sizeof v->msg);}
static void highlight(Browser *v,int f) {
    v->selected=f;
    v->pickgen=valid(f)?generation[f]:0;
}
static void failed(const char *why) {
    if(drive.job==DIRECTORY) drive.count=0;
    drive.job=IDLE;
    note(windows,why);
    trace(why);
}
static void stop_directory(void) {
    drive.job=IDLE;
    note(windows,drive.partial ? "Listing truncated or unsupported entries" :
                 "Open a file to import it into the current folder");
}
static void media_directory(void) {
    reset_view(windows);
    drive.count=drive.sector=drive.partial=0;
    Entry *e=drive.dirs+drive.depth;
    drive.total=drive.cd ? (int)(e->size/2048+(e->size%2048!=0)) :
                drive.depth ? 64 : 14;
    drive.cluster=e->addr;
    memset(drive.visited,0,sizeof drive.visited);
    drive.job=DIRECTORY;
    if(!drive.total) stop_directory();
}
static void start_media(int cd) {
    drive.on=1;
    drive.cd=cd;
    drive.job=cd ? PRIMARY : BOOT;
    drive.count=drive.depth=drive.sector=0;
    reset_view(windows);
    copy(drive.dirs[0].name,cd ? "CD" : "A:",MAX_NAME);
    trace(cd?"Files: reading CD":"Files: reading diskette");
}
static void media_add(const char *name,unsigned addr,unsigned size,int dir) {
    if(!goodname(name) || drive.count>=MAX_FILES ||
       (drive.cd ? !extent_ok(addr,size,drive.blocks) : ((dir||size) && !fat_valid(addr)))) {
        drive.partial=1;
        return;
    }
    Entry *e=&drive.list[drive.count++];
    copy(e->name,name,MAX_NAME);
    e->addr=addr;
    e->size=size;
    e->dir=dir;
}
static void media_open(int index) {
    if(drive.job || index<0 || index>=drive.count) return;
    Entry e=drive.list[index];
    if(e.dir){
        if(drive.depth==15){note(windows,"Folder depth limit");return;}
        drive.dirs[++drive.depth]=e;
        media_directory();
        return;
    }
    if(e.size>MAX_DATA){note(windows,"File exceeds 32 KiB limit");return;}
    if(fs_find(windows->dir,e.name)>=0){note(windows,"Name already in use at destination");return;}
    drive.source=e;
    drive.sector=0;
    drive.job=IMPORT;
    drive.cluster=e.addr;
    memset(drive.visited,0,sizeof drive.visited);
}
static int mark_cluster(unsigned c){
    if(!fat_valid(c) || (drive.visited[c/8]&(1<<(c%8)))) return 0;
    drive.visited[c/8]|=1<<(c%8);
    return 1;
}
static int fat_directory(const u8 *b){
    for(int pos=0;pos<512;pos+=32){
        const u8 *r=b+pos;
        char name[MAX_NAME];
        if(!*r) return 1;
        if(shortname(name,r)) media_add(name,le16(r+26),le32(r+28),!!(r[11]&16));
    }
    return 0;
}
static void iso_directory(const u8 *b,int size){
    for(int pos=0;pos<size;) {
        const u8 *r=b+pos;
        int len=r[0];
        if(!len) break;
        if(len<34 || len>size-pos || 33+r[32]>len){drive.partial=1;break;}
        pos+=len;
        if(!r[32] || r[33]<2) continue;
        if((r[25]&128) || r[26] || r[27] || r[1]) {drive.partial=1;continue;}
        int n=0;
        while(n<r[32] && r[33+n] && r[33+n]!=';') n++;
        if(n && r[32+n]=='.') n--;
        if(!n || n>=MAX_NAME){drive.partial=1;continue;}
        char name[MAX_NAME];
        memcpy(name,r+33,n); name[n]=0;
        media_add(name,le32(r+2),le32(r+10),!!(r[25]&2));
    }
}
static void media_step(void){
    u8 *b=drive.block;
    const char *io="Media read failed";
    if(drive.job==BOOT) {
        if(!floppy_read(0,b)) {failed(io);return;}
        if(!fat144(b)) {failed("Expected a 1.44 MB FAT12 disk");return;}
        drive.job=FAT;
    } else if(drive.job==FAT){
        if(!floppy_read(drive.sector+1,drive.fat+drive.sector*512)) {failed(io);return;}
        if(++drive.sector==9) media_directory();
    } else if(drive.job==PRIMARY){
        if(!cd_read(16+drive.sector,b)) {failed(io);return;}
        if(memcmp(b+1,"CD001",5) || b[6]!=1 || b[0]==255 || drive.sector>=32)
            {failed("Expected an ISO 9660 data CD");return;}
        if(b[0]!=1){drive.sector++;return;}
        drive.blocks=le32(b+80);
        Entry *root=drive.dirs;
        root->addr=le32(b+158);
        root->size=le32(b+166);
        if(le16(b+128)!=2048 || b[156]<34 || b[157] || !(b[181]&2) ||
           !extent_ok(root->addr,root->size,drive.blocks)) {failed("Invalid CD root");return;}
        media_directory();
    } else if(drive.job==DIRECTORY){
        Entry *e=drive.dirs+drive.depth;
        int last=0;
        if(drive.cd){
            if(!cd_read(e->addr+drive.sector,b)) {failed(io);return;}
            unsigned left=e->size-drive.sector*2048;
            iso_directory(b,left>2048 ? 2048 : (int)left);
        } else {
            if(drive.depth && !mark_cluster(drive.cluster)) {failed("Broken FAT chain");return;}
            if(!floppy_read(drive.depth ? 31+drive.cluster : (unsigned)19+drive.sector,b))
                {failed(io);return;}
            last=fat_directory(b);
            if(drive.depth) {
                drive.cluster=fat_next(drive.fat,drive.cluster);
                if(drive.cluster>=0xff8) last=1;
            }
        }
        drive.sector++;
        if(last || (drive.sector==drive.total && (drive.cd || !drive.depth))) stop_directory();
        else if(drive.sector>=64 || drive.count==MAX_FILES){
            drive.partial=1;
            stop_directory();
        }
    } else if(drive.job==IMPORT){
        Entry *e=&drive.source;
        unsigned length=drive.cd?2048:512, offset=drive.sector*length;
        if(offset<e->size){
            if(drive.cd){
                if(!cd_read(e->addr+drive.sector,b)) {failed(io);return;}
            } else {
                if(!mark_cluster(drive.cluster)) {failed("Broken FAT chain");return;}
                if(!floppy_read(31+drive.cluster,b)) {failed(io);return;}
                drive.cluster=fat_next(drive.fat,drive.cluster);
            }
            unsigned n=e->size-offset;
            if(n>length)n=length;
            memcpy(drive.payload+offset,b,n);
            drive.sector++;
            if(offset+n<e->size) return;
        }
        int f=fs_create(windows->dir,e->name,0);
        if(f<0) {failed("Cannot create destination file");return;}
        fs_write(f,drive.payload,e->size);
        visit(windows,windows->dir);
        highlight(windows,f);
        note(windows,"Imported into RAM");
    }
}

// Explorer and Recycle share their layout but keep independent selections,
// scroll positions, transient edits and search results.
static int media(Browser *v){return v==windows && drive.on;}
static int bin(Browser *v){return v==windows+1;}
static int bounded(int value,int max){return value<=0 || max<=0?0:value>max?max:value;}
static int selection(Browser *v){
    for(int i=0;i<v->count;i++) if(v->ids[i]==v->selected) return i;
    return -1;
}
static void reveal(Browser *v) {
    int i=selection(v);
    if(i<0) return;
    if(i<v->top) v->top=i;
    else if(i>=v->top+v->rows) v->top=i+1-v->rows;
}
static void refresh(Browser *v,int h) {
    if(!folder(v->dir) || generation[v->dir]!=v->dirgen || bin(v)!=under(v->dir,RECYCLE))
        visit(v,bin(v)?RECYCLE:ROOT);
    v->rows=(h-135)/19;
    if(v->rows<1) v->rows=1;
    v->count=0;
    if(media(v)){
        for(int i=0;i<drive.count;i++) v->ids[v->count++]=i;
    } else {
        for(int d=1;d>=0;d--) for(int i=1;i<MAX_FILES;i++){
            if(!valid(i) || files[i].dir!=d) continue;
            if(*v->query){
                if(i==v->dir || !under(i,v->dir) ||
                   (!bin(v) && i!=RECYCLE && under(i,RECYCLE)) ||
                   !contains(files[i].name,v->query)) continue;
            } else if(!children(i,v->dir)) continue;
            v->ids[v->count++]=i;
        }
    }
    if(selection(v)<0 || (!media(v) && v->pickgen!=generation[v->selected])){
        v->selected=-1;
        if(v->mode==RENAME || v->mode==CONFIRM) v->mode=BROWSE;
    }
    v->top=bounded(v->top,v->count-v->rows);
}
enum {UP=1,OPEN,COPY,CUT,PASTE,DELETE,RENAME_IT,FOLDER,TEXTFILE,RESTORE,PURGE,FD,CD,RETURN,RELOAD};
typedef struct {const char *label;int action;} Tool;
static const Tool regular[]={
    {"Up",UP},{"Open",OPEN},{"Copy",COPY},{"Cut",CUT},{"Paste",PASTE},
    {"Delete",DELETE},{"Rename",RENAME_IT},{"+Folder",FOLDER},{0,0}};
static const Tool trash[]={
    {"Restore",RESTORE},{"Delete forever",DELETE},{"Empty bin",PURGE},{0,0}};
static const Tool disk[]={
    {"Up",UP},{"Open / Import",OPEN},{"Reload",RELOAD},{"Return to RAM",RETURN},{0,0}};
static const Tool extra[]={{"+Text",TEXTFILE},{"3.5 inch",FD},{"CD-ROM",CD},{0,0}};
static int toolbar(const Tool *t,int draw,int y,int mx,int my){
    int x=4;
    for(;t->label;t++){
        int w=strlen(t->label)*8+18;
        if(draw) button(x,y,w,23,t->label,0);
        else if(mx>=x && mx<x+w && my>=y && my<y+23) return t->action;
        x+=w+3;
    }
    return 0;
}
static const Tool *tools_for(Browser *v){return media(v)?disk:bin(v)?trash:regular;}
static void open_selected(Browser *v){
    int f=v->selected;
    if(media(v)){media_open(f);return;}
    if(!valid(f)) return;
    if(bin(v)){
        if(fs_restore(f)){
            note(v,"Restored");
            v->selected=-1;
        } else note(v,"Cannot restore. Check for a name conflict.");
    } else if(f==RECYCLE) launch(BIN,-1);
    else if(folder(f)) visit(v,f);
    else if(!open_file(f)) note(v,"No application for this file");
}
static void paste(Browser *v) {
    int f=clipboard;
    if(!valid(f) || generation[f]!=clipgen || under(f,RECYCLE)){
        note(v,"Clipboard is empty");
        return;
    }
    char name[MAX_NAME];
    copy(name,files[f].name,sizeof name);
    if(!cut && fs_find(v->dir,name)>=0){
        // Retain the suffix when possible, including the extension.
        const char *suffix=files[f].name;
        if(strlen(suffix)>28) suffix+=strlen(suffix)-28;
        for(int i=1;fs_find(v->dir,name)>=0;i++)
            fmt(name,sizeof name,"Copy%d-%s",i,suffix);
    }
    if(cut) {
        if(!fs_move(f,v->dir,name)){note(v,"Move failed. Check destination and name.");return;}
        clipboard=-1;
    } else {
        f=fs_copy(f,v->dir,name);
        if(f<0){note(v,"Copy failed. Check destination and space.");return;}
    }
    reset_view(v);
    highlight(v,f);
    note(v,cut?"Moved":"Copied");
}
static void action(Browser *v,int act){
    int f=v->selected;
    v->mode=BROWSE;
    v->msg[0]=0;
    v->last=-1;
    if(media(v)){
        if(act==RETURN) visit(v,v->dir);
        else if(act==RELOAD) start_media(drive.cd);
        else if(act==UP){
            if(drive.depth){drive.depth--;media_directory();}
            else visit(v,v->dir);
        } else if(act==OPEN) open_selected(v);
        return;
    }
    if(act==PURGE && bin(v)){v->mode=EMPTY;return;}
    if(!bin(v)){
        if(act==UP){visit(v,v->dir?files[v->dir].parent:ROOT);return;}
        if(act==FD || act==CD){start_media(act==CD);return;}
        if(act==PASTE){paste(v);return;}
        if(act==TEXTFILE || act==FOLDER){
            v->mode=act==TEXTFILE?NEW:MKDIR;
            v->edit[0]=0;
            return;
        }
    }
    if(!valid(f)){note(v,"Select an item first");return;}
    if(act==OPEN || act==RESTORE){open_selected(v);return;}
    if(f<=RECYCLE){note(v,"System folders are protected");return;}
    if(bin(v)){
        if(act==DELETE) v->mode=CONFIRM;
        return;
    }
    if(act==DELETE){
        if(fs_delete(f)){v->selected=-1;note(v,"Moved to Recycle");}
        else note(v,"Unable to recycle this item");
    } else if(act==COPY || act==CUT){
        clipboard=f;
        cut=act==CUT;
        clipgen=generation[f];
        note(v,cut?"Cut. Choose a folder and paste.":"Copied. Choose a folder and paste.");
    } else if(act==RENAME_IT){
        copy(v->edit,files[f].name,sizeof v->edit);
        v->mode=RENAME;
    }
}
static void commit(Browser *v) {
    int f=v->selected,mode=v->mode;
    v->mode=BROWSE;
    if(mode==CONFIRM){
        if(children(f,RECYCLE)) fs_delete(f);
        v->selected=-1;
    } else if(mode==EMPTY){
        for(int i=5;i<MAX_FILES;i++) if(children(i,RECYCLE)) fs_delete(i);
        reset_view(v);
    } else if(mode==FIND){
        if(v->count) highlight(v,v->ids[0]);
    } else if(mode==ADDRESS){
        int target=fs_resolve(v->dir,v->edit);
        if(target<0) note(v,"Path not found");
        else if(under(target,RECYCLE)) launch(BIN,-1);
        else if(folder(target)) visit(v,target);
        else if(!open_file(target)) note(v,"Cannot open file");
    } else if(mode==RENAME || mode==MKDIR || mode==NEW){
        if(mode==RENAME){
            if(!valid(f) || !fs_move(f,files[f].parent,v->edit)) f=-1;
        } else {
            if(mode==NEW){
                int n=strlen(v->edit);
                if(n>0 && n<=MAX_NAME-5 && !contains(v->edit,".")) copy(v->edit+n,".txt",5);
            }
            f=fs_create(v->dir,v->edit,mode==MKDIR);
        }
        if(f<0){
            v->mode=mode;
            note(v,"Check name or volume capacity. Esc cancels.");
        } else {
            reset_view(v);
            highlight(v,f);
            if(mode==NEW) open_selected(v);
        }
    }
}
static void focus_box(Browser *v,int mode){
    if(media(v) || bin(v)) return;
    v->mode=mode;
    v->msg[0]=0;
    if(mode==ADDRESS) fs_path(v->dir,v->edit,sizeof v->edit);
}
static void key_event(Browser *v,int key,int mod) {
    if(key==27){
        if(media(v)) action(v,RETURN);
        else {v->mode=BROWSE;v->query[0]=v->msg[0]=0;}
        return;
    }
    if(v->mode!=BROWSE){
        if(key==13 || key==10){commit(v);return;}
        if(v->mode>=CONFIRM) return;
        char *buf=v->mode==FIND?v->query:v->edit;
        int n=strlen(buf),cap=v->mode==ADDRESS?MAX_PATH:MAX_NAME;
        if(key==8 && n) buf[n-1]=0;
        else if(mod&CTRL){if(key=='a') buf[0]=0;}
        else if(key>=32 && key<127 && n<cap-1) buf[n]=key,buf[n+1]=0;
        v->msg[0]=0;
        if(v->mode==FIND) v->top=0,v->selected=-1;
        return;
    }
    if(mod&CTRL){
        if(key=='c') action(v,COPY);
        if(key=='x') action(v,CUT);
        if(key=='v') action(v,PASTE);
        if(key=='n') action(v,FOLDER);
        if(key=='f') focus_box(v,FIND);
        if(key=='l') focus_box(v,ADDRESS);
    } else if(key==13 || key==10) action(v,OPEN);
    else if(key==8) action(v,UP);
    else if(key==K_DEL) action(v,DELETE);
    else if(key==K_F2) action(v,RENAME_IT);
    else if(key==K_F3) focus_box(v,FIND);
    else if(v->count){
        int i=selection(v);
        if(key==K_UP) i--;
        else if(key==K_DOWN) i++;
        else if(key==K_HOME) i=0;
        else if(key==K_END) i=v->count-1;
        else if(key==K_PGUP) i-=v->rows;
        else if(key==K_PGDN) i+=v->rows;
        else return;
        highlight(v,v->ids[bounded(i,v->count-1)]);
        v->msg[0]=0;
    }
}

static void field(int x,int w,const char *s,int focus) {
    bevel(x,31,w,23,1);
    rect(x+2,33,w-4,19,WHITE);
    int n=strlen(s),cap=(w-9)/8-focus;
    if(n>cap) s+=n-cap,n=cap;
    text(x+4,35,s,BLACK);
    if(focus) rect(x+4+n*8,34,2,16,BLACK);
}
static void icon(int y,int dir,int shade){
    u32 ink=shade?WHITE:0x404040;
    if(dir){
        rect(10,y+2,8,4,ink);
        rect(10,y+4,16,11,ink);
        rect(11,y+3,6,3,0xffae1b);
        rect(11,y+5,14,9,0xffce48);
        rect(11,y+6,14,2,0xfff49b);
    } else {
        rect(12,y+1,12,15,ink);
        rect(13,y+2,10,13,WHITE);
        rect(14,y+4,7,1,NAVY);
        rect(14,y+7,6,1,NAVY);
        rect(14,y+10,7,1,NAVY);
    }
}
static void draw_view(Browser *v,int w,int h){
    char s[MAX_PATH],info[MAX_PATH];
    toolbar(tools_for(v),1,4,0,0);
    if(media(v)){
        fs_path(v->dir,s,sizeof s);
        fmt(info,sizeof info,"%s  %s  ->  %s",drive.cd?"CD":"A:",drive.dirs[drive.depth].name,s);
        field(4,w-8,info,0);
    } else if(bin(v)){
        text(8,35,"Choose an item to restore it to its original folder.",BLACK);
    } else if(v->mode==RENAME || v->mode==NEW || v->mode==MKDIR) {
        text(8,35,v->mode==RENAME?"Rename":v->mode==NEW?"New text":"New folder",BLACK);
        field(94,w-236,v->edit,1);
        button(w-138,31,60,23,"OK",0);
        button(w-75,31,71,23,"Cancel",0);
    } else {
        fs_path(v->dir,s,sizeof s);
        field(4,w-205,v->mode==ADDRESS?v->edit:s,v->mode==ADDRESS);
        text(w-194,35,"Find",BLACK);
        field(w-156,152,v->query,v->mode==FIND);
    }
    bevel(3,57,w-6,h-109,1);
    rect(5,59,w-10,h-113,WHITE);
    bevel(5,59,w-182,21,0);
    text(10,62,"Name",BLACK);
    bevel(w-177,59,69,21,0);
    text(w-172,62,"Type",BLACK);
    bevel(w-108,59,85,21,0);
    text(w-103,62,"Bytes",BLACK);
    int x=w-23,bottom=h-54,height=bottom-116;
    button(x,80,18,18,"^",0);
    button(x,bottom-18,18,18,"v",0);
    rect(x,98,18,height,0xd9d9d9);
    if(v->count>v->rows){
        int span=height*v->rows/v->count;
        if(span<12)span=12;
        bevel(x,98+(height-span)*v->top/(v->count-v->rows),18,span,0);
    }
    if(!v->count) text(16,93,*v->query?"No matches":media(v)?"No entries":"Empty folder",0x666666);
    for(int i=0;i<v->rows && i+v->top<v->count;i++){
        int f=v->ids[v->top+i],y=81+i*19,dir,sel=f==v->selected;
        unsigned size;
        const char *name;
        if(media(v)) {
            Entry *e=&drive.list[f];
            name=e->name;dir=e->dir;size=e->size;
        } else {
            File *e=&files[f];
            name=e->name;dir=e->dir;size=e->size;
        }
        if(sel) rect(5,y,w-28,19,accent);
        u32 ink=sel?WHITE:BLACK;
        icon(y,dir,sel);
        int cap=(w-211)/8;
        copy(s,name,cap+1);
        text(31,y+1,s,ink);
        text(w-172,y+1,dir?"Folder":"File",ink);
        if(!dir){
            fmt(s,sizeof s,"%u",size);
            text(w-106,y+1,s,ink);
        }
    }
    bevel(4,h-51,w-8,22,1);
    if(media(v) && drive.job) fmt(s,sizeof s,"Reading media... sector %d  Esc cancels",drive.sector);
    else if(*v->msg) copy(s,v->msg,sizeof s);
    else if(v->mode==CONFIRM || v->mode==EMPTY)
        copy(s,"Permanently delete? Enter confirms. Esc cancels.",sizeof s);
    else if(v->mode!=BROWSE) copy(s,"Enter accepts. Ctrl+A clears. Esc cancels.",sizeof s);
    else if(!media(v) && valid(v->selected)) fs_path(v->selected,s,sizeof s);
    else if(bin(v)) copy(s,"Double-click to restore.",sizeof s);
    else copy(s,"Double-click to open. F3 finds items.",sizeof s);
    int max=(w-19)/8;
    text(9,h-48,s+((int)strlen(s)>max ? (int)strlen(s)-max : 0),BLACK);
    if(!media(v) && !bin(v)){
        toolbar(extra,1,h-26,0,0);
        button(228,h-26,99,23,"Save disk",0);
    }
    if(bin(v) && v->mode>=CONFIRM){
        button(4,h-26,81,23,"Confirm",0);
        button(89,h-26,76,23,"Cancel",0);
    }
    fmt(s,sizeof s,"%d items",v->count);
    text(w-108,h-22,s,BLACK);
}
static void scroll_at(Browser *v,int y,int h) {
    int span=h-170;
    if(span<1) return;
    v->top=bounded((y-98)*v->count/span-v->rows/2,v->count-v->rows);
}
static void click_view(Browser *v,int x,int y,int w,int h) {
    if(v->mode>=CONFIRM){
        if(y>=h-26 && x<85) commit(v);
        else v->mode=BROWSE;
        return;
    }
    if(v->mode==NEW || v->mode==MKDIR || v->mode==RENAME) {
        if(y>=31 && y<54 && x>=w-138) {
            if(x<w-75) commit(v);
            else v->mode=BROWSE;
        }
        return;
    }
    v->mode=BROWSE;
    int act=toolbar(tools_for(v),0,4,x,y);
    if(!media(v) && !bin(v)) {
        if(y>=h-26) {
            act=toolbar(extra,0,h-26,x,y);
            if(x>=228 && x<327){
                note(v,persist_save()?"Saved to Infinity disk":"Save failed. Check disk and system log.");
                return;
            }
        }
        if(y>=31 && y<54){focus_box(v,x<w-201?ADDRESS:FIND);return;}
    }
    if(act){action(v,act);return;}
    if(y<80 || y>=h-54) return;
    if(x>=w-23){
        if(y<98) v->top--;
        else if(y>=h-72) v->top++;
        else {v->drag=1;scroll_at(v,y,h);}
        return;
    }
    if(y<81)return;
    int i=(y-81)/19;
    int f=i<v->rows && v->top+i<v->count ? v->ids[v->top+i] : -1;
    v->msg[0]=0;
    if(f>=0 && f==v->selected && f==v->last && ticks-v->last_tick<45){
        action(v,OPEN);
        return;
    }
    highlight(v,f);
    if(f>RECYCLE&&!media(v)&&!bin(v))v->drag=2;
    v->last=f;
    v->last_tick=ticks;
}
void files_event(EVENT_ARGS) {
    Browser *v=windows+(id==BIN);
    if(ev==EV_CLOSE){visit(v,bin(v)?RECYCLE:ROOT);return;}
    if(ev==EV_OPEN){
        if(bin(v)) visit(v,RECYCLE);
        else if(valid(a) && under(a,RECYCLE)) launch(BIN,-1);
        else if(valid(a)){
            visit(v,folder(a)?a:files[a].parent);
            if(!folder(a)) highlight(v,a);
        } else if(b) visit(v,ROOT);
        refresh(v,h);reveal(v);
        return;
    }
    if(ev==EV_TICK){
        if(media(v) && drive.job){refresh(v,h);media_step();dirty();}
        return;
    }
    refresh(v,h);
    if(ev==EV_DRAW) {draw_view(v,w,h);return;}
    int old=v->selected;
    if(ev==EV_KEY) key_event(v,a,b);
    else if(ev==EV_WHEEL) v->top+=a;
    else if(ev==EV_DOWN && (c&1)) click_view(v,a,b,w,h);
    else if(ev==EV_UP){
        if(v->drag==2&&v->mode==BROWSE&&!media(v)&&!bin(v)&&a>=5&&a<w-23&&b>=81&&
           valid(v->selected)&&v->selected>RECYCLE&&generation[v->selected]==v->pickgen){
            int j=(b-81)/19;
            int dest=(j<v->rows&&j+v->top<v->count)?v->ids[j+v->top]:-1;
            int f=v->selected;
            if(dest!=f&&folder(dest)&&dest!=RECYCLE){
                int ok=fs_move(f,dest,files[f].name);
                note(v,ok?"Moved into folder":"Unable to move into that folder");
                v->last=-1;
            }
        }
        v->drag=0;
    }
    else if(ev==EV_MOVE && v->drag==1) scroll_at(v,b,h);
    else if(ev==EV_MOVE && v->drag==2)note(v,"Release over a folder to move this item");
    refresh(v,h);
    if((ev==EV_KEY || ev==EV_DOWN) && old!=v->selected) reveal(v);
}

// Version 1 image schema. Serialized in i386 little endian order. This is
// invoked during boot before any app can inspect a candidate snapshot.
_Static_assert(sizeof(File)==56 && sizeof(origin[0])==48 && sizeof(registry[0])==176,
               "update volume schema version if metadata changes");
static int terminated(const char *s,int max) {
    for(int i=0;i<max;i++) if(!s[i]) return 1;
    return 0;
}
static int validate_tree(void){
    // Never call a tree walker on unvalidated ancestry.
    for(int i=5;i<MAX_FILES;i++){
        File *e=&files[i];
        if(!e->used) continue;
        if(e->used!=1 || (e->dir!=0 && e->dir!=1) || e->size<0 || e->size>MAX_DATA ||
           (e->dir && e->size) || !terminated(e->name,MAX_NAME) || !goodname(e->name)) return 0;
        if(e->parent==RECYCLE && (!terminated(origin[i].name,MAX_NAME) ||
                                  !goodname(origin[i].name))) return 0;
    }
    for(int i=5;i<MAX_FILES;i++){
        File *e=&files[i];
        if(!e->used) continue;
        int p=e->parent;
        for(int depth=0;p!=ROOT;depth++){
            if(depth>=MAX_FILES || !folder(p)) return 0;
            p=files[p].parent;
        }
        if(pathlen(i)>=MAX_PATH) return 0;
        for(int j=1;j<i;j++) if(children(j,e->parent) && ieq(files[j].name,e->name)) return 0;
    }
    int empty=0;
    for(int i=0;i<48;i++){
        if(!terminated(registry[i].key,48) || !terminated(registry[i].val,128)) return 0;
        if(!registry[i].key[0]){empty=1; continue;}
        if(empty)return 0;
        for(int j=0;j<i;j++) if(ieq(registry[i].key,registry[j].key)) return 0;
    }
    return 1;
}
int fs_stream(int loading,int (*transfer)(void*,u32)) {
    if(!transfer(files+5,sizeof(File)*(MAX_FILES-5)) ||
       !transfer(generation,sizeof generation) || !transfer(origin,sizeof origin) ||
       !transfer(registry,sizeof registry) || !validate_tree()) return 0;
    for(int i=5;i<MAX_FILES;i++){
        if(loading) memset(slots[i-5],0,MAX_DATA+1);
        if(valid(i) && !files[i].dir && !transfer(slots[i-5],files[i].size)) return 0;
    }
    return 1;
}
