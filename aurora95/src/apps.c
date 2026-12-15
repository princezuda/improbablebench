/* Infinity 95 desktop utilities. Each app owns its data, never framebuffer pointers. */
#include "os.h"

static int bound(int n, int lo, int hi) {
    return n < lo ? lo : n > hi ? hi : n;
}
static int hit(int x, int y, int left, int top, int width, int height) {
    return x >= left && x < left + width && y >= top && y < top + height;
}

/* Signal Relay. Lay out a circuit by growing a spanning tree from the
   generator. Rotations preserve every part, so every stage has a solution. */
enum { NORTH=1, EAST=2, SOUTH=4, WEST=8, CELLS=80 };
static struct {
    int cols, rows, n, source, cursor, moves, powered, level, hints;
    unsigned char goal[CELLS], tile[CELLS], live[CELLS];
    unsigned int seed;
} relay;

static unsigned int die(void) {
    relay.seed = 1664525u * relay.seed + 1013904223u;
    return relay.seed >> 8;
}
static int turn(int t) { return (t >> 3) | ((t << 1) & 15); }
static int neighbor(int i, int d) {
    int c = relay.cols;
    if (d == NORTH) return i >= c ? i-c : -1;
    if (d == SOUTH) return i+c < relay.n ? i+c : -1;
    if (d == WEST) return i%c ? i-1 : -1;
    return (i+1)%c ? i+1 : -1;
}
static void connect_relay(void) {
    int q[CELLS], head = 0, tail = 0;
    for (int i=0; i<relay.n; ++i) relay.live[i]=0;
    relay.live[relay.source] = 1;
    q[tail++]=relay.source;
    while (head<tail) {
        int i=q[head++];
        for (int d=NORTH; d<=WEST; d*=2) {
            int j=neighbor(i,d);
            if (j<0 || relay.live[j] || !(relay.tile[i]&d) ||
                    !(relay.tile[j]&turn(turn(d)))) continue;
            relay.live[j]=1;
            q[tail++]=j;
        }
    }
    relay.powered=tail;
}
static void relay_stage(int level) {
    relay.level = level > 9999 ? 1 : level;
    relay.cols = bound(4 + level/2, 4, 10);
    relay.rows = bound(3 + level/3, 3, 8);
    relay.n = relay.cols*relay.rows;
    relay.seed = 987631u * level;
    relay.moves = relay.hints = 0;
    relay.cursor = relay.source = die()%relay.n;
    for (int i=0; i<relay.n; i++) {
        relay.goal[i]=0;
        relay.live[i]= (i==relay.source);
    }
    for (int count=1; count<relay.n; count++) {
        int choices=0, edge=0, here=0, there=0;
        for (int i=0; i<relay.n; i++) if (relay.live[i]) {
            for (int d=NORTH; d<=WEST; d*=2) {
                int j=neighbor(i,d);
                if (j<0 || relay.live[j]) continue;
                if (!(die()%(++choices))) {edge=d;here=i;there=j;}
            }
        }
        relay.goal[here] |= edge;
        relay.goal[there] |= turn(turn(edge));
        relay.live[there]=1;
    }
    for (int i=0; i<relay.n; i++) {
        int t=relay.goal[i];
        for (int k=die()&3; k; k--) t=turn(t);
        relay.tile[i]=t;
    }
    connect_relay();
    if (relay.powered==relay.n) {
        /* A tree has at least one leaf, hence a non-symmetric tile. */
        int i=0;
        while (i<relay.n && relay.tile[i]==15) i++;
        if (i<relay.n) relay.tile[i]=turn(relay.tile[i]);
        connect_relay();
    }
}
static void relay_rotate(int count) {
    if (relay.powered==relay.n) return;
    int i=relay.cursor;
    if (count==0) {
        /* Reveal the first incorrect tile at or after the cursor. */
        while (relay.tile[i]==relay.goal[i]) i=(i+1)%relay.n;
        relay.tile[i]=relay.goal[i];
        relay.cursor=i;
        relay.hints++;
    } else {
        while (count--) relay.tile[i]=turn(relay.tile[i]);
        if (relay.moves<999999) relay.moves++;
    }
    connect_relay();
}

static void game_event(EVENT_ARGS) {
    (void)id;
    if (!relay.level) relay_stage(1);
    int size=bound((h-58)/relay.rows,8,76);
    if (size*relay.cols>w-8) size=(w-8)/relay.cols;
    if (size<6) return;
    int left=(w-size*relay.cols)/2, top=28+(h-52-size*relay.rows)/2;
    int won=relay.powered==relay.n;
    if (ev==EV_DOWN) {
        if (hit(a,b,4,3,62,22)) relay_stage(relay.level);
        else if (hit(a,b,70,3,62,22)) relay_rotate(0);
        else if (hit(a,b,136,3,62,22) && won) relay_stage(relay.level+1);
        else if (hit(a,b,left,top,size*relay.cols,size*relay.rows)) {
            relay.cursor=((b-top)/size)*relay.cols + (a-left)/size;
            relay_rotate(c&2 ? 3 : 1);
        }
    } else if (ev==EV_KEY) {
        int d=a==K_UP ? NORTH : a==K_DOWN ? SOUTH :
              a==K_LEFT ? WEST : a==K_RIGHT ? EAST : 0;
        if (d) {
            int i=neighbor(relay.cursor,d);
            if (i>=0) relay.cursor=i;
        } else if (a=='r' || a=='R') relay_stage(relay.level);
        else if (a=='h' || a=='H') relay_rotate(0);
        else if (a==' ' || a==13 || a==10) {
            if (won) relay_stage(relay.level+1);
            else relay_rotate(1);
        }
    } else if (ev==EV_DRAW) {
        char buf[80];
        rect(0,0,w,h,FACE);
        button(4,3,62,22,"Reset",0);
        button(70,3,62,22,"Hint",0);
        if (won) button(136,3,62,22,"Next >",0);
        fmt(buf,sizeof buf,"Level %d   %d/%d lit   Moves %d",relay.level,relay.powered,relay.n,relay.moves);
        text(207,6,buf,BLACK);
        rect(3,28,w-6,h-52,0x0a122a);
        for (int i=0;i<relay.n;i++) {
            int x=left+(i%relay.cols)*size, y=top+(i/relay.cols)*size;
            int m=size/2, t=relay.tile[i], on=relay.live[i];
            u32 color=on?0x54fbea:0x7785a8;
            if (i==relay.cursor) rect(x,y,size,size,0xffd66b);
            rect(x+2,y+2,size-4,size-4,on?0x13475a:0x202c49);
            if (t&NORTH) rect(x+m-2,y,4,m+1,color);
            if (t&EAST) rect(x+m,y+m-2,size-m,4,color);
            if (t&SOUTH) rect(x+m-2,y+m,4,size-m,color);
            if (t&WEST) rect(x,y+m-2,m+1,4,color);
            rect(x+m-5,y+m-5,10,10,0x070f24);
            rect(x+m-3,y+m-3,6,6,color);
            if (i==relay.source) {
                rect(x+m-7,y+m-7,14,14,0xffcc54);
                glyph(x+m-4,y+m-8,'+',BLACK);
            }
        }
        if (won) fmt(buf,sizeof buf,"Network online!  %d hints used.  Press Space for next.",relay.hints);
        else copy(buf,"Light every tile. Click to turn, right-click to reverse.",sizeof buf);
        text(6,h-20,buf,NAVY);
    }
}

/* Common document policy. A save forks a copy if the old path or contents
   changed while open. Unsaved buffers survive closing the app window. */
typedef struct {int used, id, changed; char path[MAX_PATH]; u32 hash;} Doc;
static u32 signature(int f) {
    const u8 *p=fs_data(f);
    u32 v=2166136261u;
    for(int i=0;i<files[f].size;i++) v=(v^p[i])*16777619u;
    return v;
}
static void attach(Doc *d,int f) {
    d->used=1; d->id=f; d->changed=0;
    d->path[0]=0;
    if (f>=0) {
        fs_path(f,d->path,sizeof d->path);
        d->hash=signature(f);
    }
}
static int valid_doc(int f) {
    return f>=0 && f<MAX_FILES && files[f].used && !files[f].dir &&
           files[f].size>=0 && files[f].size<=MAX_DATA && fs_data(f);
}
static int save_doc(Doc *d,const void *p,int n,const char *stem,const char *ext) {
    int f=d->id, created=0;
    char path[MAX_PATH], name[MAX_NAME];
    if (valid_doc(f)) {
        fs_path(f,path,sizeof path);
        if (strcmp(path,d->path) || signature(f)!=d->hash) f=-1;
    } else f=-1;
    if (f<0) {
        for (int i=1;i<=MAX_FILES;i++) {
            fmt(name,sizeof name,"%s%d.%s",stem,i,ext);
            if (fs_find(DOCS,name)<0) { f=fs_create(DOCS,name,0); break; }
        }
        created=1;
    }
    if (f<0 || !fs_write(f,p,n)) {
        if (created && f>=0) fs_delete(f);
        status("Cannot save. Check available space.");
        return 0;
    }
    attach(d,f);
    status(d->path);
    return 1;
}
static void doc_label(Doc *d, int x,int y,int room) {
    char s[MAX_NAME+3];
    const char *p=d->path;
    for (const char *q=p; *q; q++) if (*q=='/' || *q=='\\') p=q+1;
    fmt(s,sizeof s,"%s%s",d->changed?"*":"",*p?p:"Untitled");
    s[bound(room/8,0,sizeof s-1)]=0;
    text(x,y,s,NAVY);
}

/* Axis-independent scroll controls. The thumb maps to the same value
   during dragging as the one used to draw it. */
typedef struct {int x,y,len,vertical,span,extent,step;} Scroll;
static int scroll_max(Scroll s) { return s.extent>s.span ? s.extent-s.span : 0; }
static int thumb(Scroll s) {
    return bound((s.len-32)*s.span/s.extent,12,s.len-32);
}
static void slider(Scroll s,int pos) {
    int v=s.vertical, n=s.len, x=s.x, y=s.y, size=thumb(s);
    int t=16+(scroll_max(s)?(n-32-size)*pos/scroll_max(s):0);
    rect(x,y,v?16:n,v?n:16,0xe0e0e0);
    button(x,y,16,16,v?"^":"<",0);
    button(x+(v?0:n-16),y+(v?n-16:0),16,16,v?"v":">",0);
    bevel(x+(v?0:t),y+(v?t:0),v?16:size,v?size:16,0);
}
static int scroll_input(Scroll s,int *pos,int x,int y,int drag) {
    int v=s.vertical,n=s.len;
    if (!drag && !hit(x,y,s.x,s.y,v?16:n,v?n:16)) return 0;
    int t=v?y-s.y:x-s.x;
    if (t<16 && !drag) *pos-=s.step;
    else if (t>=n-16 && !drag) *pos+=s.step;
    else if (scroll_max(s) && n>32+thumb(s)) {
        *pos=(bound(t-16-thumb(s)/2,0,n-32-thumb(s))*scroll_max(s))/(n-32-thumb(s));
    }
    *pos=bound(*pos,0,scroll_max(s));
    return 1;
}

/* Notes. Offsets identify gaps in the text, including the gap after
   the last byte. An index makes scrolling independent of file length. */
typedef struct {
    int len,caret,mark;
    u8 bytes[MAX_DATA];
} Buffer;
static struct {
    Doc doc;
    Buffer now,prev;
    u16 row[MAX_DATA+2];
    u8 clip[MAX_DATA],disk[MAX_DATA];
    int copied,undo,lines,longest,top,left,drag,dos;
} notes;
#define N notes.now
static void index_lines(void) {
    int start=0;
    notes.lines=notes.longest=0;
    for (int i=0;i<=N.len;i++) if (i==N.len || N.bytes[i]==10) {
        if (i-start>notes.longest) notes.longest=i-start;
        notes.row[notes.lines++]=start;
        start=i+1;
    }
    notes.row[notes.lines]=N.len+1;
}
static int line_of(int pos) {
    int lo=0, hi=notes.lines;
    while (hi-lo>1) {
        int mid=(lo+hi)/2;
        if (notes.row[mid]>pos) hi=mid;
        else lo=mid;
    }
    return lo;
}
static int note_at(int line,int col) {
    int i=bound(line,0,notes.lines-1);
    return bound(notes.row[i]+col,notes.row[i],notes.row[i+1]-1);
}
static void note_change(const void *data,int n) {
    int lo=N.caret<N.mark?N.caret:N.mark;
    int hi=N.caret>N.mark?N.caret:N.mark;
    int size=N.len+n-(hi-lo);
    if (size>MAX_DATA) { status("Note full (32 KiB)"); return; }
    if (lo==hi && !n) return;
    memcpy(&notes.prev,&N,sizeof N);
    notes.undo=1;
    memmove(N.bytes+lo+n,N.bytes+hi,N.len-hi);
    if(n) memcpy(N.bytes+lo,data,n);
    N.caret=N.mark=lo+n;
    N.len=size;
    index_lines();
    notes.doc.changed=1;
}
static int note_save(void) {
    int n=0;
    if (notes.dos && N.len+notes.lines-1>MAX_DATA) {
        status("Too long for CRLF. Shorten the note.");
        return 0;
    }
    for (int i=0;i<N.len;i++) {
        if (notes.dos && N.bytes[i]==10) notes.disk[n++]=13;
        notes.disk[n++]=N.bytes[i];
    }
    return save_doc(&notes.doc,notes.disk,n,"Note","TXT");
}
static void note_load(int f) {
    if (f>=0) {
        if (!valid_doc(f)) {status("File unavailable");return;}
        for (int i=0;i<files[f].size;i++) if (!fs_data(f)[i]) {
            status("Notes cannot edit binary files");
            return;
        }
    }
    if (notes.doc.changed && !note_save()) return;
    attach(&notes.doc,f);
    N.len=N.caret=N.mark=notes.top=notes.left=notes.drag=notes.undo=notes.dos=0;
    if (f>=0) {
        const u8 *p=fs_data(f);
        for (int i=0;i<files[f].size;i++) {
            if (p[i]==13 && i+1<files[f].size && p[i+1]==10) notes.dos=1;
            else N.bytes[N.len++]=p[i];
        }
    }
    index_lines();
}
static void note_key(int k,int mods,int rows) {
    int row=line_of(N.caret), col=N.caret-notes.row[row];
    int lo=N.caret<N.mark?N.caret:N.mark, hi=N.caret>N.mark?N.caret:N.mark;
    if (mods&CTRL) {
        switch(k) {
        case 's': note_save(); break;
        case 'n': note_load(-1); break;
        case 'z':
            if (notes.undo) {
                memcpy(&N,&notes.prev,sizeof N);
                notes.undo=0;
                index_lines();
                notes.doc.changed=1;
            }
            break;
        case 'a': N.mark=0;N.caret=N.len;break;
        case 'c': case 'x':
            if (hi>lo) {
                notes.copied=hi-lo;
                memcpy(notes.clip,N.bytes+lo,notes.copied);
                if (k=='x') note_change(NULL,0);
            }
            break;
        case 'v': if (notes.copied) note_change(notes.clip,notes.copied); break;
        case K_HOME: N.caret=0; if (!(mods&SHIFT)) N.mark=0; break;
        case K_END: N.caret=N.len; if (!(mods&SHIFT)) N.mark=N.len; break;
        }
        return;
    }
    switch (k) {
    case K_LEFT: if (N.caret>0) N.caret--;break;
    case K_RIGHT: if (N.caret<N.len) N.caret++;break;
    case K_UP: if (row) N.caret=note_at(row-1,col);break;
    case K_DOWN: N.caret=note_at(row+1,col);break;
    case K_HOME: N.caret=note_at(row,0);break;
    case K_END: N.caret=notes.row[row+1]-1;break;
    case K_PGUP: N.caret=note_at(row-rows,col);break;
    case K_PGDN: N.caret=note_at(row+rows,col);break;
    case 8: case K_DEL:
        if (N.mark==N.caret) {
            if (k==8 && N.mark>0) N.mark--;
            if (k==K_DEL && N.mark<N.len) N.mark++;
            if (N.mark!=N.caret) {
                note_change(NULL,0);
                notes.prev.mark=notes.prev.caret;
            }
        } else note_change(NULL,0);
        break;
    case 9: note_change("    ",4-col%4);break;
    case 10:case 13: note_change("\n",1);break;
    default:
        if (k>=32 && k<=255) {
            u8 ch=k;
            note_change(&ch,1);
        }
        break;
    }
    if (!(mods&SHIFT)) N.mark=N.caret;
}
static void notes_event(EVENT_ARGS) {
    (void)id; (void)c;
    if (!notes.doc.used) note_load(-1);
    if (ev==EV_OPEN) { if (a>=0) note_load(a); return; }
    if (ev==EV_CLOSE || ev==EV_UP) { notes.drag=0; return; }
    if (ev==EV_TICK || w<160 || h<140) return;
    int cols=(w-28)/8,rows=(h-75)/16;
    Scroll v={w-19,29,h-68,1,rows,notes.lines,1};
    Scroll u={3,h-39,w-22,0,cols,notes.longest+1,1};
    notes.left=bound(notes.left,0,scroll_max(u));
    notes.top=bound(notes.top,0,scroll_max(v));
    if (ev==EV_WHEEL) notes.top=bound(notes.top+a,0,scroll_max(v));
    if (ev==EV_DOWN || ev==EV_MOVE) {
        if (ev==EV_DOWN) {
            notes.drag=0;
            const int key[]={'n','s','z','x','c','v'};
            if (hit(a,b,4,3,336,22)) {
                note_key(key[(a-4)/56],CTRL,rows);
                ev=EV_KEY;
                a=0;b=0;
            } else if (scroll_input(v,&notes.top,a,b,0)) notes.drag=1;
            else if (scroll_input(u,&notes.left,a,b,0)) notes.drag=2;
            else if (hit(a,b,4,30,w-24,h-70)) notes.drag=3;
        } else if (notes.drag==1) scroll_input(v,&notes.top,a,b,1);
        else if (notes.drag==2) scroll_input(u,&notes.left,a,b,1);
        if (notes.drag==3) {
            if (b<32 && notes.top>0) notes.top--;
            if (b>=32+16*rows && notes.top<scroll_max(v)) notes.top++;
            if (a<6 && notes.left>0) notes.left--;
            if (a>=6+8*cols && notes.left<scroll_max(u)) notes.left++;
            N.caret=note_at(notes.top+bound((b-32)/16,0,rows-1),
                            notes.left+bound((a-2)/8,0,cols-1));
            if (ev==EV_DOWN) N.mark=N.caret;
        }
    }
    if (ev==EV_KEY) {
        if (a) note_key(a,b,rows);
        int r=line_of(N.caret), col=N.caret-notes.row[r];
        notes.left=bound(notes.left,col-cols+1,col);
        notes.top=bound(notes.top,r-rows+1,r);
    } else if (ev==EV_DRAW) {
        const char *labels[]={"New","Save","Undo","Cut","Copy","Paste"};
        rect(0,0,w,h,FACE);
        for (int i=0;i<6;i++) button(4+i*56,3,54,22,labels[i],0);
        doc_label(&notes.doc,346,6,w-350);
        bevel(2,28,w-4,h-49,1);
        rect(4,30,w-24,h-70,WHITE);
        slider(v,notes.top);
        slider(u,notes.left);
        int lo=N.caret<N.mark?N.caret:N.mark;
        int hi=N.caret>N.mark?N.caret:N.mark;
        for (int j=0;j<rows && j+notes.top<notes.lines;j++) {
            int r=j+notes.top;
            for (int i=0;i<cols;i++) {
                int off=notes.row[r]+notes.left+i;
                if (off>=notes.row[r+1]) break;
                int x=6+i*8,y=32+j*16;
                int sel=off>=lo && off<hi;
                if (sel) rect(x,y,8,16,accent);
                if (off<N.len && N.bytes[off]!=10)
                    glyph(x,y,N.bytes[off]==9?26:N.bytes[off],sel?WHITE:BLACK);
                if (off==N.caret) rect(x,y,1,16,sel?WHITE:BLACK);
            }
        }
        char s[96];
        int row=line_of(N.caret);
        fmt(s,sizeof s,"Line %d   Col %d   %d bytes   %d selected   %s",
            row+1,N.caret-notes.row[row]+1,N.len,hi-lo,notes.dos?"CRLF":"LF");
        text(6,h-19,s,BLACK);
    }
}
#undef N

int dib_read(const u8 *,int,u8 *,int,int,const u32 *);
int dib_write(u8 *,int,const u8 *,int,int,const u32 *);
enum { PW=256, PH=248, AREA=PW*PH, INKSIZE=4+AREA/2 };
static const u32 inks[16]={
    BLACK,0x535465,0x81102a,0x984d00,0x0a7142,0x00698c,0x17208c,0x713289,
    WHITE,0xbabaca,0xf33248,0xffbe27,0x57db60,0x16dbe3,0x416aff,0xff7cdc
};
static struct {
    Doc doc;
    int pen,brush,zoom,drag,color,left,top,lastx,lasty,undo;
    u8 pixels[AREA], backup[AREA],scratch[AREA],disk[MAX_DATA];
    u16 queue[AREA];
} paint;

static int paint_save(void) {
    memcpy(paint.disk,"INK1",4);
    for (int i=0;i<AREA;i+=2)
        paint.disk[4+i/2]=(paint.pixels[i]<<4)|paint.pixels[i+1];
    return save_doc(&paint.doc,paint.disk,INKSIZE,"Art","INK");
}
static void paint_load(int f) {
    int imported=0;
    if (f>=0) {
        if (!valid_doc(f)) {status("Image unavailable");return;}
        imported=files[f].size!=INKSIZE || memcmp(fs_data(f),"INK1",4);
        if (imported && !dib_read(fs_data(f),files[f].size,paint.scratch,PW,PH,inks)) {
            status("Invalid image or unsupported bitmap");
            return;
        }
    }
    if (paint.doc.changed && !paint_save()) return;
    attach(&paint.doc,imported ? -1 : f);
    paint.left=paint.top=paint.drag=paint.undo=paint.pen=paint.brush=0;
    paint.zoom=2;
    if (f<0) memset(paint.pixels,8,AREA);
    else if (imported) {
        memcpy(paint.pixels,paint.scratch,AREA);
        status("Imported as 16 colors. BMP exports a copy.");
    } else for (int i=0;i<AREA;i+=2) {
        u8 b=fs_data(f)[4+i/2];
        paint.pixels[i]=b>>4;
        paint.pixels[i+1]=b&15;
    }
}
static void fill(int at,int ink) {
    int original=paint.pixels[at];
    if (original==ink) return;
    paint.pixels[at]=ink;
    paint.queue[0]=at;
    int first=0,last=1;
    while (first<last) {
        int i=paint.queue[first++];
        const int adj[4]={ i%PW ? i-1 : -1,(i+1)%PW ? i+1 : -1,i-PW,i+PW };
        for (int k=0;k<4;k++) {
            int j=adj[k];
            if (j<0 || j>=AREA || paint.pixels[j]!=original) continue;
            paint.pixels[j]=ink; // Mark at enqueue time to bound queue length.
            paint.queue[last++]=j;
        }
    }
}
static void stroke(int x,int y,int tx,int ty) {
    int dx=tx>x?tx-x:x-tx,dy=ty>y?ty-y:y-ty;
    int n=dx>dy?dx:dy;
    int r=paint.brush==1 ? 1 : 0;
    if (!n) n=1;
    for (int i=0;i<=n;i++) {
        int px=x+(tx-x)*i/n, py=y+(ty-y)*i/n;
        for (int a=px-r;a<=px+r;a++)
            for (int b=py-r;b<=py+r;b++)
                if (hit(a,b,0,0,PW,PH)) paint.pixels[b*PW+a]=paint.color;
    }
}
static void paint_action(int i) {
    if (i==0) paint_load(-1);
    if (i==1) paint_save();
    if (i==2 && paint.undo) {
        memcpy(paint.pixels,paint.backup,AREA);
        paint.undo=0;
        paint.doc.changed=1;
    }
    if (i>=3 && i<=5) paint.brush=i-3;
    if (i==6) paint.zoom=paint.zoom%5+1;
    if (i==7) {
        int n=dib_write(paint.disk,MAX_DATA,paint.pixels,PW,PH,inks);
        Doc dest;
        attach(&dest,-1);
        if (n) save_doc(&dest,paint.disk,n,"Art","BMP");
        else status("BMP conversion failed");
    }
}
static void paint_event(EVENT_ARGS) {
    (void)id;
    if (!paint.doc.used) paint_load(-1);
    if (ev==EV_OPEN) { if(a>=0) paint_load(a); return; }
    if (ev==EV_CLOSE || ev==EV_UP) {paint.drag=0;return;}
    if (ev==EV_TICK || w<160 || h<140) return;
    int z=paint.zoom, cols=(w-24)/z, rows=(h-79)/z;
    Scroll v={w-19,29,h-77,1,rows,PH,5};
    Scroll u={3,h-48,w-22,0,cols,PW,5};
    paint.left=bound(paint.left,0,scroll_max(u));
    paint.top=bound(paint.top,0,scroll_max(v));
    if (ev==EV_KEY) {
        if (b&CTRL) {
            if (a=='n') paint_action(0);
            if (a=='s') paint_action(1);
            if (a=='z') paint_action(2);
        } else if (a=='+' || a=='=') paint_action(6);
        else if (a==K_LEFT) paint.left-=5;
        else if (a==K_RIGHT) paint.left+=5;
        else if (a==K_UP) paint.top-=5;
        else if (a==K_DOWN) paint.top+=5;
        else if (a==K_PGUP) paint.top-=rows;
        else if (a==K_PGDN) paint.top+=rows;
    } else if (ev==EV_WHEEL) paint.top=bound(paint.top+5*a,0,scroll_max(v));
    else if (ev==EV_DRAW) {
        char zoom[8];
        fmt(zoom,sizeof zoom,"%dx",z);
        const char *labels[]={"New","Save","Undo","Pen","Brush","Fill",zoom,"BMP"};
        rect(0,0,w,h,FACE);
        for (int i=0;i<8;i++) button(4+i*54,3,52,22,labels[i],i==paint.brush+3);
        doc_label(&paint.doc,438,6,w-442);
        bevel(2,28,w-4,h-58,1);
        rect(4,30,w-24,h-79,0x606060);
        slider(v,paint.top);
        slider(u,paint.left);
        for (int j=0;j<rows && j+paint.top<PH;j++) {
            int offset=(j+paint.top)*PW+paint.left;
            for (int i=0;i<cols && i+paint.left<PW;) {
                int start=i;
                int color=paint.pixels[offset+i++];
                while (i<cols && i+paint.left<PW && paint.pixels[offset+i]==color) i++;
                rect(4+start*z,30+j*z,(i-start)*z,z,inks[color]);
            }
        }
        for (int i=0;i<16;i++) {
            int x=4+i*22;
            bevel(x,h-26,21,21,i==paint.pen);
            rect(x+3,h-23,15,15,inks[i]);
            if (i==paint.pen) {
                rect(x+6,h-20,9,9,BLACK);
                rect(x+8,h-18,5,5,WHITE);
            }
        }
        text(363,h-23,"Right drag erases",BLACK);
    } else if (ev==EV_DOWN || ev==EV_MOVE) {
        int x=paint.left+(a-4)/z, y=paint.top+(b-30)/z;
        int inside=hit(a,b,4,30,cols*z,rows*z) && hit(x,y,0,0,PW,PH);
        if (ev==EV_DOWN) {
            paint.drag=0;
            if (hit(a,b,4,3,8*54,22)) paint_action((a-4)/54);
            else if (hit(a,b,4,h-26,16*22,21)) paint.pen=(a-4)/22;
            else if (scroll_input(v,&paint.top,a,b,0)) paint.drag=1;
            else if (scroll_input(u,&paint.left,a,b,0)) paint.drag=2;
            else if (inside) {
                memcpy(paint.backup,paint.pixels,AREA);
                paint.undo=paint.doc.changed=1;
                paint.color=c&2 ? 8 : paint.pen;
                if (paint.brush==2) fill(y*PW+x,paint.color);
                else {paint.drag=3; paint.lastx=x;paint.lasty=y;}
            }
        } else if (paint.drag==1) scroll_input(v,&paint.top,a,b,1);
        else if (paint.drag==2) scroll_input(u,&paint.left,a,b,1);
        if (paint.drag==3) {
            if (!inside) {paint.lastx=-1;return;}
            if (paint.lastx<0) {paint.lastx=x;paint.lasty=y;}
            stroke(paint.lastx,paint.lasty,x,y);
            paint.lastx=x;paint.lasty=y;
        }
    }
}

/* Pulse uses independent monophonic lanes so a speaker, OPL and DSP
   can play at once. Time is accumulated in 1/1500ths of a sixteenth. */
enum { TRACKS=3, STEPS=16, KEYS=13 };
typedef struct { u8 magic[4], bpm, note[TRACKS][STEPS]; } Sequence;
static struct {
    Doc doc;
    Sequence seq;
    int track,x,y,playing,step,phase,drag,muted[TRACKS],pcm_warn;
    u32 last;
} pulse;
static const Sequence song={
    {'S','E','Q','1'}, 104,
    {{1,0,8,5, 0,8,0,13, 10,0,8,0, 5,0,3,0},
     {5,0,0,0, 3,0,0,0, 6,0,0,0, 8,0,0,0},
     {1,0,0,0, 8,0,0,0, 6,0,0,0, 8,0,0,0}}
};
static void sound_note(int track,int n) {
    static const int pitch[]={0,262,277,294,311,330,349,370,392,415,440,466,494,523};
    if (n<1 || n>KEYS || pulse.muted[track]) return;
    int ms=11500/pulse.seq.bpm;
    if (!track) beep(pitch[n],ms);
    else if (track==1) adlib(pitch[n]/2,ms);
    else {
        static u8 pluck[2048];
        int len=ms*8;
        unsigned phase=0;
        for (int i=0;i<len;i++) {
            int v=(phase>>8)&255;
            int wave=(v<128?v:255-v)-64;
            pluck[i]=128+wave*(len-i)/len;
            phase+=pitch[n]*65536/32000;
        }
        pulse.pcm_warn=!pcm(pluck,len,8000);
    }
}
static void pulse_step(void) {
    for (int t=0;t<TRACKS;t++)
        sound_note(t,pulse.seq.note[t][pulse.step]);
}
static void pulse_play(int play) {
    if (!play && pulse.playing) {beep(0,0);adlib(0,0);}
    pulse.playing=play;
    pulse.step=pulse.phase=0;
    pulse.last=ticks;
    if (play) pulse_step();
}
static int pulse_save(void) {
    return save_doc(&pulse.doc,&pulse.seq,sizeof song,"Loop","SEQ");
}
static void pulse_load(int f) {
    if (f>=0) {
        if (!valid_doc(f) || files[f].size!=(int)sizeof song ||
            memcmp(fs_data(f),"SEQ1",4)) {status("Invalid sequence");return;}
        const u8 *p=fs_data(f);
        if (p[4]<50 || p[4]>220) {status("Bad tempo");return;}
        for (int i=5;i<(int)sizeof song;i++) if (p[i]>KEYS) {
            status("Invalid note");
            return;
        }
    }
    if (pulse.doc.changed && !pulse_save()) return;
    pulse_play(0);
    attach(&pulse.doc,f);
    memcpy(&pulse.seq,&song,sizeof song);
    if (f>=0) memcpy(&pulse.seq,fs_data(f),sizeof song);
    if (f==-2) memset(pulse.seq.note,0,sizeof pulse.seq.note);
    memset(pulse.muted,0,sizeof pulse.muted);
    pulse.pcm_warn=pulse.track=pulse.x=pulse.drag=0;
    pulse.y=KEYS-1;
}
static void toggle_note(int x,int y,int erase) {
    int pitch=KEYS-y,t=pulse.track;
    pulse.x=x;pulse.y=y;
    if (erase) pitch=0;
    pulse.seq.note[t][x]=pitch;
    pulse.doc.changed=1;
    if (!pulse.playing) sound_note(t,pitch);
}
static void pulse_action(int i) {
    switch (i) {
    case 0: pulse_play(!pulse.playing);break;
    case 1: pulse_save();break;
    case 2: pulse_load(-2);break;
    case 3:
        memset(pulse.seq.note[pulse.track],0,STEPS);
        pulse.doc.changed=1;
        break;
    case 4: case 5:
        pulse.seq.bpm=bound(pulse.seq.bpm+(i==4?-2:2),50,220);
        pulse.doc.changed=1;
        break;
    case 6: pulse.muted[pulse.track]^=1;break;
    }
}
static void pulse_event(EVENT_ARGS) {
    (void)id;
    if (!pulse.doc.used) pulse_load(-1);
    if (ev==EV_OPEN) { if(a>=0) pulse_load(a); return; }
    if (ev==EV_CLOSE) { pulse_play(0); pulse.drag=0; return; }
    if (ev==EV_TICK) {
        if (pulse.playing) {
            u32 now=ticks,delta=now-pulse.last;
            pulse.last=now;
            if (delta>100) delta=100;
            pulse.phase+=pulse.seq.bpm*delta;
            if (pulse.phase>=1500) {
                pulse.step=(pulse.step+pulse.phase/1500)%STEPS;
                pulse.phase%=1500;
                pulse_step();
                dirty();
            }
        }
        return;
    }
    if (w<200 || h<160) return;
    int sw=(w-40)/STEPS,sh=(h-98)/KEYS;
    int t=pulse.track;
    if (ev==EV_KEY) {
        if (a==' ') pulse_action(0);
        else if (a=='s' && (b&CTRL)) pulse_action(1);
        else if (a=='n' && (b&CTRL)) pulse_action(2);
        else if (a=='-') pulse_action(4);
        else if (a=='+' || a=='=') pulse_action(5);
        else if (a=='m' || a=='M') pulse_action(6);
        else if (a>='1' && a<='3') pulse.track=a-'1';
        else if (a==K_LEFT) pulse.x=(pulse.x+STEPS-1)%STEPS;
        else if (a==K_RIGHT) pulse.x=(pulse.x+1)%STEPS;
        else if (a==K_UP) pulse.y=(pulse.y+KEYS-1)%KEYS;
        else if (a==K_DOWN) pulse.y=(pulse.y+1)%KEYS;
        else if (a==13 || a==10 || a==K_DEL) toggle_note(pulse.x,pulse.y,
                a==K_DEL || pulse.seq.note[t][pulse.x]==KEYS-pulse.y);
    } else if (ev==EV_DRAW) {
        char tempo[20];
        const char *label[]={pulse.playing?"Stop":"Play","Save","New","Clear","-","+"};
        const char *tracks[]={"1 Speaker","2 FM","3 PCM"};
        const char *key[]={"C5","B","A#","A","G#","G","F#","F","E","D#","D","C#","C4"};
        const u32 colors[]={0x66f1c1,0xffcb50,0xff869a};
        rect(0,0,w,h,FACE);
        for (int i=0;i<6;i++) button(4+54*i,3,52,22,label[i],!i && pulse.playing);
        fmt(tempo,sizeof tempo,"%d BPM",pulse.seq.bpm);
        text(336,6,tempo,BLACK);
        doc_label(&pulse.doc,405,6,w-408);
        for (int i=0;i<3;i++) {
            button(4+i*90,29,88,22,tracks[i],i==t);
            rect(6+i*90,31,4,17,pulse.muted[i]?0x707070:colors[i]);
        }
        button(278,29,76,22,pulse.muted[t]?"Unmute":"Mute",pulse.muted[t]);
        if (pulse.pcm_warn) text(360,32,"PCM busy/absent",0x8d1322);
        rect(3,55,w-6,h-78,0x111830);
        for (int j=0;j<KEYS;j++) {
            int y=75+j*sh;
            rect(6,y,27,sh-1,key[j][1]=='#'?0x202434:WHITE);
            text(10,y+(sh-16)/2,key[j],key[j][1]=='#'?WHITE:BLACK);
        }
        for (int i=0;i<STEPS;i++) {
            int x=36+i*sw,active=pulse.playing && pulse.step==i;
            char number[5];
            fmt(number,sizeof number,"%d",i+1);
            if (active) rect(x,57,sw-2,17,colors[t]);
            text(x+(sw-8*strlen(number))/2,58,number,active?BLACK:WHITE);
            for (int j=0;j<KEYS;j++) {
                int y=75+j*sh;
                int selected=pulse.x==i && pulse.y==j;
                u32 bg=active?0x49597a:(i/4)%2?0x2d394e:0x222d43;
                rect(x,y,sw-2,sh-1,selected?WHITE:bg);
                if (selected) rect(x+1,y+1,sw-4,sh-3,bg);
                if (pulse.seq.note[t][i]==KEYS-j)
                    rect(x+2,y+2,sw-6,sh-5,colors[t]);
            }
        }
        text(5,h-19,"Click or drag notes. Right drag erases. Space plays.",BLACK);
    } else if (ev==EV_UP) pulse.drag=0;
    else if (ev==EV_DOWN || ev==EV_MOVE) {
        if (ev==EV_DOWN) {
            pulse.drag=0;
            if (hit(a,b,4,3,324,22)) pulse_action((a-4)/54);
            if (hit(a,b,4,29,270,22)) pulse.track=(a-4)/90;
            if (hit(a,b,278,29,76,22)) pulse_action(6);
        }
        if (hit(a,b,36,75,STEPS*sw,KEYS*sh)) {
            int i=(a-36)/sw,j=(b-75)/sh;
            if (ev==EV_DOWN)
                pulse.drag=(c&2) || pulse.seq.note[t][i]==KEYS-j ? 2 : 1;
            if (pulse.drag && (ev==EV_DOWN || i!=pulse.x || j!=pulse.y))
                toggle_note(i,j,pulse.drag==2);
        }
    }
}

/* Aurora. A rotating tube mesh with integer projection and scanline
   spans. Depth buckets avoid heap allocation or recursive sorting. */
enum { RINGS=96, SIDES=12, POINTS=RINGS*SIDES, DEPTH=256 };
typedef struct {int x,y,z,light;} Vertex;
static struct {
    int pause,wire,phase,speed;
    u32 last;
    Vertex point[POINTS];
    int head[DEPTH],next[POINTS];
} aurora;
static int wave(int angle) {
    int p=angle&511;
    int amplitude=p*(512-p)/64;
    return (angle&512)?-amplitude:amplitude;
}
static int cosine(int p) {return wave(p+256);}
static void twist(int *x,int *y,int s,int c) {
    int i=*x,j=*y;
    *x=(i*c-j*s)/1024;
    *y=(i*s+j*c)/1024;
}
static int root(int v) {
    int r=0;
    for (int bit=2048;bit;bit>>=1) if ((r+bit)*(r+bit)<=v) r+=bit;
    return r;
}
static int index_at(int i,int j) {
    return (i%RINGS)*SIDES+j%SIDES;
}
static void triangle(Vertex a,Vertex b,Vertex c,u32 color) {
    Vertex t;
    if (a.y>b.y) {t=a;a=b;b=t;}
    if (b.y>c.y) {t=b;b=c;c=t;}
    if (a.y>b.y) {t=a;a=b;b=t;}
    if (a.y==c.y) return;
    int longstep=(c.x-a.x)*4096/(c.y-a.y);
    int shortstep=a.y==b.y?0:(b.x-a.x)*4096/(b.y-a.y);
    int x=4096*a.x,z=x;
    for (int y=a.y;y<c.y;y++) {
        if (y==b.y) {
            shortstep=(c.x-b.x)*4096/(c.y-b.y);
            z=b.x*4096;
        }
        int left=x>>12,right=z>>12;
        if (left>right) {int k=left;left=right;right=k;}
        rect(left,y,right-left+1,1,color);
        x+=longstep;
        z+=shortstep;
    }
}
static void render_mesh(int w,int h,int phase) {
    int spin=wave(phase)/16, tilt=wave(phase*2)/35, roll=cosine(phase*3)/52;
    int s=wave(spin),c=cosine(spin),u=wave(tilt),v=cosine(tilt);
    int r=wave(roll),q=cosine(roll);
    int scale=bound(w*11/10,1,h*29/20);
    for (int i=0;i<DEPTH;i++) aurora.head[i]=-1;
    for (int i=0;i<RINGS;i++) {
        int a=i*1024/RINGS;
        int nx=-cosine(2*a)*4/5, ny=cosine(a), norm=root(nx*nx+ny*ny);
        if (!norm) norm=1;
        for (int j=0;j<SIDES;j++) {
            int b=j*1024/SIDES;
            int dx=cosine(b)*nx/norm,dy=cosine(b)*ny/norm,dz=wave(b);
            int x=(wave(a)*300+dx*51)/1024, y=(wave(2*a)*120+dy*51)/1024;
            int z=(cosine(a)*111+dz*51)/1024;
            twist(&x,&z,s,c); twist(&y,&z,u,v); twist(&x,&y,r,q);
            twist(&dx,&dz,s,c); twist(&dy,&dz,u,v); twist(&dx,&dy,r,q);
            z+=940;
            int k=index_at(i,j);
            aurora.point[k]=(Vertex){w/2+x*scale/z,h/2+y*scale/z,z,
                bound(110-(dx+dy*2+dz)/17,35,255)};
        }
    }
    for (int i=0;i<RINGS;i++) for(int j=0;j<SIDES;j++) {
        int k=index_at(i,j),l=index_at(i+1,j+1);
        int bucket=bound((aurora.point[k].z+aurora.point[l].z-800)/8,0,DEPTH-1);
        aurora.next[k]=aurora.head[bucket];
        aurora.head[bucket]=k;
    }
    for (int depth=DEPTH-1;depth>=0;depth--) {
        for (int k=aurora.head[depth];k>=0;k=aurora.next[k]) {
            int i=k/SIDES,j=k%SIDES;
            Vertex a=aurora.point[k],b=aurora.point[index_at(i+1,j)],
                   d=aurora.point[index_at(i,j+1)],e=aurora.point[index_at(i+1,j+1)];
            int light=(a.light+b.light+d.light+e.light)/4;
            int hue=wave(i*1024/RINGS+phase*4);
            u32 color=((140+hue/10)*light/256)<<16 |
                      ((143-hue/11)*light/256)<<8 | light;
            if (aurora.wire) {
                line(a.x,a.y,b.x,b.y,color);
                if (i%3==0) line(a.x,a.y,d.x,d.y,color);
            } else {
                triangle(a,b,e,color);
                triangle(a,e,d,color);
            }
        }
    }
}
static void aurora_event(EVENT_ARGS) {
    (void)id;(void)b;(void)c;
    if (ev==EV_OPEN && b) {
        aurora.last=ticks;
        aurora.speed=1;
        aurora.pause=0;
    } else if (ev==EV_TICK && !aurora.pause) {
        u32 now=ticks;
        if (now-aurora.last>=4) {
            aurora.phase=(aurora.phase+aurora.speed*4)&1023;
            aurora.last=now;
            dirty();
        }
    } else if (ev==EV_DOWN || ev==EV_KEY) {
        if (ev==EV_DOWN) a=(c&2)?'w':' ';
        if (a==' ') aurora.pause^=1;
        if (a=='w' || a=='W') aurora.wire^=1;
        if (a=='+' || a=='=') aurora.speed=bound(aurora.speed+1,1,5);
        if (a=='-') aurora.speed=bound(aurora.speed-1,1,5);
    } else if (ev==EV_DRAW && w>0 && h>0) {
        for (int i=0;i<32;i++)
            rect(0,h*i/32,w,h*(i+1)/32-h*i/32,0x030525+i*0x010101);
        u32 seed=103;
        for (int i=0;i<114;i++) {
            seed=seed*1664525+1013904223;
            int x=(seed>>9)%w, y=(seed>>16)%h;
            pixel(x,y,0x333f46+0x010101*(92+wave(seed%1024+aurora.phase*8)/11));
        }
        render_mesh(w,h,aurora.phase);
        text(12,8,"A U R O R A   /   3D",0x86ffed);
        text(12,h-24,aurora.pause?"Space: play   W: wireframe   +/- speed":
             "Space: pause   W: wireframe   +/- speed",WHITE);
    }
}
void apps_event(EVENT_ARGS) {
    switch (id) {
    case NOTES: notes_event(id,ev,a,b,c,w,h);break;
    case PAINT: paint_event(id,ev,a,b,c,w,h);break;
    case PULSE: pulse_event(id,ev,a,b,c,w,h);break;
    case RELAY: game_event(id,ev,a,b,c,w,h);break;
    case AURORA: aurora_event(id,ev,a,b,c,w,h);break;
    }
}
