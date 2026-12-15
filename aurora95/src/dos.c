/*
 * Infinity 95 command interpreter. Console text remains in CP437 throughout.
 * No shell command runs in an interrupt handler. A batch file is a snapshot,
 * advanced a few statements at a time from the desktop event loop.
 */
#include "os.h"

enum { INPUT=256, ROWS=512, COLS=256, HIST=32, ARGS=16, SCRIPT=16384 };
static struct { int n; char s[COLS+1]; } rows[ROWS];
static int first, count, view, page=16, cwd;
static char entry[INPUT], saved_entry[INPUT], history[HIST][INPUT];
static int pen, latest, stored, rewind_pos;
static unsigned char ink=7, paper=0;
static int last_status;
static struct { char key[24], value[112]; } vars[16];
static struct {
    int running, paused, echo, len, pos, line, budget;
    char script[SCRIPT+1];
    char params[10][INPUT];
} job;

static int length(const char *s) {
    int n=0;
    while (s[n]) ++n;
    return n;
}
static int copystr(char *to,int cap,const char *from) {
    int i=0;
    while (i+1<cap && from[i]) { to[i]=from[i]; ++i; }
    to[i]=0;
    return !from[i];
}
static int append(char *s,int cap,const char *tail) {
    int n=length(s);
    return n<cap && copystr(s+n,cap-n,tail);
}
static unsigned char upper(unsigned char c) {
    return c>='a' && c<='z'? c-32:c;
}
static int equal(const char *a,const char *b) {
    for (;*a && upper(*a)==upper(*b); ++a,++b) {}
    return upper(*a)==upper(*b);
}
static int ends(const char *s,const char *suffix) {
    int k=length(s)-length(suffix);
    return k>=0 && equal(s+k,suffix);
}
static int whitespace(char c) { return c==' ' || c=='\t'; }
static char *skip(char *p) { while (whitespace(*p)) ++p; return p; }
static void trim(char *s) {
    int n=length(s);
    while (n && whitespace(s[n-1])) s[--n]=0;
}
static char *number(unsigned value,char buf[12]) {
    int n=11;
    buf[n]=0;
    do { buf[--n]='0'+value%10; } while ((value/=10)!=0);
    return buf+n;
}
static void advance(void) {
    if (count==ROWS) first=(first+1)%ROWS;
    else ++count;
    int i=(first+count-1)%ROWS;
    rows[i].n=0;
    rows[i].s[0]=0;
}
static void putch(unsigned char c) {
    if (!count) advance();
    int i=(first+count-1)%ROWS;
    if (c=='\n') { advance(); return; }
    if (c=='\r') return;
    if (c=='\t') {
        for (int j=8-rows[i].n%8; j; --j) putch(' ');
        return;
    }
    if (rows[i].n==COLS) { advance(); i=(first+count-1)%ROWS; }
    rows[i].s[rows[i].n++]=c ? c : ' ';
    rows[i].s[rows[i].n]=0;
}
static void out(const char *s) { while (*s) putch(*s++); }
static void value(unsigned v) { char b[12]; out(number(v,b)); }
static void puts_dos(const char *s) { out(s); putch('\n'); }
static int fail(const char *s) { puts_dos(s); return 1; }
static void clear_screen(void) { first=count=view=0; advance(); }

const char *net_config(void);
void net_report(const char *s) {
    dos_log(s);
    puts_dos(s);
    dirty();
}

/* The prompt is composed separately so network messages cannot overwrite
 * partly entered commands. Reflow from the bottom on every window resize. */
static const u32 colors[16]={
    0,0x0000aa,0x00aa00,0x00aaaa,0xaa0000,0xaa00aa,0xaa5500,0xcccccc,
    0x555555,0x5555ff,0x55ff55,0x55ffff,0xff5555,0xff55ff,0xffff55,0xffffff
};
static int prompt(char *s,int cap) {
    if (cwd<0 || cwd>=MAX_FILES || !files[cwd].used || !files[cwd].dir) cwd=ROOT;
    fs_path(cwd,s,cap);
    append(s,cap,">");
    return length(s);
}
static void draw(int w,int h) {
    int width=(w-8)/8;
    page=(h-8)/16;
    if (width<1 || page<1) return;
    char input[MAX_PATH+INPUT+2];
    int cursor=-1;
    input[0]=0;
    if (!job.running) {
        cursor=prompt(input,MAX_PATH+2)+pen;
        append(input,sizeof input,entry);
    }
    rect(0,0,w,h,colors[paper]);
    int total=0;
    for (int k=0;k<count;++k) {
        int end=k==count-1 ? length(input):rows[(first+k)%ROWS].n;
        if (k==count-1 && cursor==end) ++end;
        total+=end ? (end-1)/width+1 : 1;
    }
    if (view>total-page) view=total-page;
    if (view<0) view=0;
    int bottom=total<page ? total-1:page-1+view;
    for (int k=count-1;k>=0;--k) {
        int i=(first+k)%ROWS;
        const char *s=k==count-1 ? input:rows[i].s;
        int n=k==count-1 ? length(input):rows[i].n;
        int end=n;
        if (k==count-1 && cursor==n) ++end;
        int height=end ? (end-1)/width+1 : 1;
        int top=bottom-height+1;
        for (int y=top<0?0:top;y<=bottom && y<page;++y) {
            int offset=(y-top)*width;
            for (int j=0;j<width && offset+j<n;++j)
                glyph(4+j*8,4+y*16,(u8)s[offset+j],colors[ink]);
            if (k==count-1 && cursor>=offset && cursor<offset+width)
                rect(4+8*(cursor-offset),4+y*16+14,8,2,colors[ink]);
        }
        bottom=top-1;
    }
    if (view) {
        rect(w-52,0,52,16,colors[ink]);
        text(w-50,0,"PgDn v",colors[paper]);
    }
}

/* Helpers for DOS paths, filename masks and redirection. */
static int path_parent(const char *s,char *name) {
    char path[MAX_PATH];
    if (!copystr(path,sizeof path,s)) return -1;
    int i=length(path);
    while (i && path[i-1]!='/' && path[i-1]!='\\' && path[i-1]!=':') --i;
    if (!path[i] || !copystr(name,MAX_NAME,path+i)) return -1;
    if (!i) return cwd;
    path[i]=0;
    int p=fs_resolve(cwd,path);
    return p>=0 && files[p].dir ? p:-1;
}
static int match(const char *s,const char *mask) {
    if (equal(mask,"*.*")) return 1;
    const char *retry=NULL,*star=NULL;
    while (*s) {
        if (*mask=='*') { retry=s; star=++mask; }
        else if (*mask=='?' || upper(*s)==upper(*mask)) { ++s; ++mask; }
        else if (star) { s=++retry; mask=star; }
        else return 0;
    }
    while (*mask=='*') ++mask;
    return !*mask;
}
static int directory(int argc,char **argv) {
    char pattern[MAX_NAME]="*",path[MAX_PATH];
    int parent=cwd,bare=0,seen=0;
    for (int j=1;j<argc;++j) {
        if (equal(argv[j],"/B")) { bare=1; continue; }
        if (seen++) return fail("Usage: DIR [path or mask] [/B]");
        int f=fs_resolve(cwd,argv[j]);
        if (f>=0 && files[f].dir) parent=f;
        else parent=path_parent(argv[j],pattern);
        if (parent<0) return fail("Directory not found.");
    }
    int nf=0,nd=0,bytes=0;
    if (!bare) {
        fs_path(parent,path,sizeof path);
        out(" Directory of "); puts_dos(path);
    }
    for (int i=1;i<MAX_FILES;++i) {
        File *f=&files[i];
        if (!f->used || f->parent!=parent || !match(f->name,pattern)) continue;
        if (f->dir) ++nd;
        else { ++nf; bytes+=f->size; }
        if (!bare) {
            char b[12];
            const char *size=f->dir?"<DIR>":number(f->size,b);
            for (int k=length(size);k<10;++k) putch(' ');
            out(size); out("  ");
        }
        puts_dos(f->name);
    }
    if (!bare) {
        value(nf); out(" file(s), "); value(bytes); out(" bytes, ");
        value(nd); puts_dos(" folder(s)");
    }
    return !nd && !nf;
}
static int child(int parent,int after,int all) {
    for (int i=after+1;i<MAX_FILES;++i)
        if (files[i].used && files[i].parent==parent && (all || files[i].dir)) return i;
    return 0;
}
/* Depth first, iteratively. One continuation per level, no recursion on
 * the kernel stack even for a volume filled with nested folders. */
static int tree(int argc,char **argv) {
    int all=0,root=cwd,depth=0;
    for (int i=1;i<argc;++i) {
        if (equal(argv[i],"/f")) all=1;
        else {
            root=fs_resolve(cwd,argv[i]);
            if (root<0 || !files[root].dir) return fail("Directory not found.");
        }
    }
    char path[MAX_PATH];
    fs_path(root,path,sizeof path);
    puts_dos(path);
    int todo[MAX_FILES];
    todo[0]=child(root,0,all);
    for (int budget=2*MAX_FILES;depth>=0 && budget;--budget) {
        int f=todo[depth];
        if (!f) { --depth; continue; }
        todo[depth]=child(files[f].parent,f,all);
        for (int i=0;i<depth;++i) {
            putch(todo[i]?179:' '); putch(' ');
        }
        putch(todo[depth]?195:192); putch(196);
        puts_dos(files[f].name);
        if (files[f].dir && depth<MAX_FILES-1) {
            todo[++depth]=child(f,0,all);
        }
    }
    return depth>=0;
}
static int find_text(const char *needle,int f) {
    if (!needle[0] || f<0 || files[f].dir) return fail("FIND text filename");
    const u8 *s=fs_data(f);
    int n=files[f].size,m=length(needle),found=0;
    for (int pos=0;pos<n;) {
        int start=pos;
        while (pos<n && s[pos]!='\n') ++pos;
        for (int i=start;i<=pos-m;++i) {
            int k=0;
            while (k<m && upper(s[i+k])==upper(needle[k])) ++k;
            if (k!=m) continue;
            for (int j=start;j<pos;++j) putch(s[j]);
            putch('\n');
            found=1;
            break;
        }
        ++pos;
    }
    return !found;
}
static int transfer(int src,const char *to,int moving) {
    char name[MAX_NAME];
    int target=fs_resolve(cwd,to);
    if (target>=0) {
        if (!files[target].dir) return fail("Destination exists.");
        copystr(name,MAX_NAME,files[src].name);
    } else target=path_parent(to,name);
    if (target<0) return fail("Invalid destination.");
    int ok=moving ? fs_move(src,target,name) : fs_copy(src,target,name)>=0;
    return ok ? 0:fail("Cannot transfer. Check name, space and permissions.");
}
static int emit(char *s) {
    int quoted=0;
    char *p=s;
    for (;*p;++p) {
        if (*p=='"') quoted=!quoted;
        if (!quoted && *p=='>') break;
    }
    if (!*p) { puts_dos(s); return 0; }
    *p++=0;
    int more=(*p=='>');
    if (more) ++p;
    trim(s);
    p=skip(p);
    int n=length(p);
    if (n>=2 && p[0]=='"' && p[n-1]=='"') { p[n-1]=0; ++p; }
    int f=fs_resolve(cwd,p);
    if (f<0) {
        char name[MAX_NAME];
        int d=path_parent(p,name);
        if (d>=0) f=fs_create(d,name,0);
    }
    if (f<0 || files[f].dir) return fail("Invalid output file.");
    static char data[MAX_DATA];
    int offset=more?files[f].size:0;
    n=length(s);
    if (offset<0 || offset>MAX_DATA-n-2) return fail("Output too large.");
    if (offset) memcpy(data,fs_data(f),offset);
    memcpy(data+offset,s,n);
    data[offset+n]='\r'; data[offset+n+1]='\n';
    return fs_write(f,data,offset+n+2)?0:fail("Write failed.");
}
static int variable(char *name,int setting) {
    int slot=-1;
    char *v=name;
    while (*v && *v!='=') ++v;
    if (*v) *v++=0;
    else setting=0;
    if (!name[0]) return fail("Expected a variable name.");
    for (int i=0;i<16;++i) {
        if (!vars[i].key[0] && slot<0) slot=i;
        if (!equal(vars[i].key,name)) continue;
        if (!setting) { puts_dos(vars[i].value); return 0; }
        slot=i; break;
    }
    if (!setting) return fail("Undefined variable.");
    if (slot<0 || length(name)>=24 || length(v)>=112)
        return fail("Environment full or variable too long.");
    copystr(vars[slot].key,24,*v?name:"");
    copystr(vars[slot].value,112,v);
    return 0;
}
static int expand(char *dst,const char *src) {
    int n=0;
    dst[0]=0;
    while (*src) {
        if (n>=INPUT-1) return 0;
        if (*src!='%') { dst[n++]=*src++; dst[n]=0; continue; }
        ++src;
        const char *v="";
        char key[24],buf[MAX_PATH];
        if (*src=='%') { v="%"; ++src; }
        else if (job.running && *src>='0' && *src<='9') v=job.params[*src++-'0'];
        else {
            int k=0;
            while (src[k] && src[k]!='%' && k<23) { key[k]=src[k]; ++k; }
            if (src[k]!='%') { dst[n++]='%';dst[n]=0;continue; }
            key[k]=0;
            src+=k+1;
            if (equal(key,"CD")) { fs_path(cwd,buf,sizeof buf); v=buf; }
            else if (equal(key,"ERRORLEVEL")) v=number(last_status,buf);
            else for (int j=0;j<16;++j)
                if (vars[j].key[0] && equal(key,vars[j].key)) { v=vars[j].value;break; }
        }
        if (!copystr(dst+n,INPUT-n,v)) return 0;
        n+=length(v);
    }
    return 1;
}
/* In-place tokenizer. Unclosed quotes and excess words reject the command. */
static int tokenize(char *s,char **argv) {
    int n=0;
    char *d=s;
    while (*(s=skip(s))) {
        if (n>=ARGS) return -1;
        argv[n++]=d;
        int q=0;
        while (*s && (q || !whitespace(*s))) {
            if (*s=='"') q=!q;
            else *d++=*s;
            ++s;
        }
        if (q) return -1;
        if (*s) ++s;
        *d++=0;
    }
    return n;
}
static int batch(int id,int n,char **args) {
    if (job.running) return fail("Batch nesting is unavailable.");
    if (id<0 || files[id].dir || files[id].size>SCRIPT) return fail("Invalid batch file (16K max).");
    job.len=files[id].size;
    memcpy(job.script,fs_data(id),job.len); job.script[job.len]=0;
    if (length(job.script)!=job.len) return fail("Binary data in batch file.");
    for (int i=0;i<10;++i)
        copystr(job.params[i],INPUT,i<n?args[i]:(i?"":files[id].name));
    job.pos=job.line=job.paused=0;
    job.running=job.echo=1;
    job.budget=4096;
    return 0;
}
static int jump(const char *label) {
    if (*label==':') ++label;
    if (equal(label,"EOF")) { job.running=0; return 0; }
    int lineno=0;
    for (int pos=0;pos<job.len;) {
        int start=pos;
        while (pos<job.len && job.script[pos]!='\n') ++pos;
        int end=pos;
        if (pos<job.len) ++pos;
        ++lineno;
        while (start<end && whitespace(job.script[start])) ++start;
        if (job.script[start]!=':') continue;
        ++start;
        while (end>start && (whitespace(job.script[end-1]) || job.script[end-1]=='\r')) --end;
        if (end-start!=length(label)) continue;
        int i=0;
        while (label[i] && upper(label[i])==upper(job.script[start+i])) ++i;
        if (!label[i]) { job.pos=pos; job.line=lineno; return 0; }
    }
    job.running=0;
    return fail("Label not found. Batch stopped.");
}
static int decimal(const char *s) {
    if (!*s) return -1;
    int v=0;
    for (;*s;++s) {
        if (*s<'0' || *s>'9' || v>99999) return -1;
        v=v*10+*s-'0';
    }
    return v;
}
static int hexdigit(char c) {
    c=upper(c);
    if (c>='0'&& c<='9') return c-'0';
    if (c>='A'&& c<='F') return c-'A'+10;
    return -1;
}

static void help(void) {
    puts_dos("Files  DIR [mask] [/B]  CD [path]  MD  RD  TYPE  EDIT");
    puts_dos("       TREE [path] [/F]  FIND text file  IMPORT D:/file");
    puts_dos("       COPY MOVE REN source dest   DEL  RESTORE name");
    puts_dos("Shell  CLS  HISTORY  SET [name=value]  VER  CHCP  EXIT");
    puts_dos("       COLOR [bgfg]  CHARMAP  BEEP [Hz ms]  UPTIME");
    puts_dos("       ECHO text [>file or >>file]   LOG [DOS/SYS/FAULT]");
    puts_dos("Apps   START name  TASKLIST  BASIC [file]  POWER");
    puts_dos("       Type an app name, .BAT file or .IBC program.");
    puts_dos("Tools  REG GET key / REG SET key value  IP  PING  DNS");
    puts_dos("Batch  REM, :label, GOTO, PAUSE, IF [NOT] EXIST f GOTO l");
    puts_dos("       %0..%9, %CD%, %ERRORLEVEL%, %name%, @ECHO OFF");
    puts_dos("Keys   Up/Down recall, F3 repeat, PgUp/PgDn, Ctrl+C");
    puts_dos("       Enclose names with spaces in double quotes.");
}
static int find_program(const char *name) {
    static const char *const suffixes[]={"",".bat",".ibc",".app",".bas",".com",".exe"};
    int dirs[]={cwd,APPS,WINAPPS};
    for (int i=0;i<3;++i) {
        for (unsigned j=0;j<sizeof suffixes/sizeof *suffixes;++j) {
            char path[MAX_PATH];
            if (!copystr(path,sizeof path,name) || !append(path,sizeof path,suffixes[j])) continue;
            int f=fs_resolve(dirs[i],path);
            if (f>=0 && (!files[f].dir || !j)) return f;
        }
    }
    return -1;
}
static int start(int n,char **args) {
    if (n<1 || !*args[0]) return fail("Expected an application or path.");
    int f=find_program(args[0]);
    if (f>=0 && !files[f].dir && ends(files[f].name,".BAT"))
        return batch(f,n,args);
    if (n>1) return fail("Only batch files accept parameters.");
    if (f>=0) return open_file(f) ? 0:fail("Cannot open file.");
    return run(args[0]) ? 0:fail("Bad command or file name. Press F1 for help.");
}

#define IS(word) equal(a[0],word)
static int dispatch(int n,char **a) {
    if (!n) return 0;
    if (IS("VER")) { puts_dos("Infinity 95 command interpreter 0.1"); return 0; }
    if (IS("HELP") || IS("/?")) { help(); return 0; }
    if (IS("CLS")) { clear_screen(); return 0; }
    if (IS("REM") || a[0][0]==':') return 0;
    if (IS("EXIT")) {
        if (job.running) job.running=0;
        else close_app(DOS);
        return 0;
    }
    if (IS("CHCP")) { puts_dos("Active code page: 437"); return 0; }
    if (IS("CHARMAP")) {
        for (int i=0;i<256;++i) {
            int k=(first+count-1)%ROWS;
            if (!(i%16)) {
                putch("0123456789ABCDEF"[i/16]); out("0 ");
                k=(first+count-1)%ROWS;
            }
            rows[k].s[rows[k].n++]=i?i:' ';
            putch(' ');
            if (i%16==15) putch('\n');
        }
        return 0;
    }
    if (IS("COLOR")) {
        if (n==1) { ink=7; paper=0; return 0; }
        int len=length(a[1]);
        int bg=len==2?hexdigit(a[1][0]):0,fg=len?hexdigit(a[1][len-1]):-1;
        if (len>2 || bg<0 || fg<0 || bg==fg) return fail("Use COLOR 1F for white on blue.");
        ink=fg; paper=bg; return 0;
    }
    if (IS("UPTIME")) { value(ticks/100); puts_dos(" seconds"); return 0; }
    if (IS("HISTORY")) {
        for (int i=stored;i>0;--i) puts_dos(history[(latest+HIST-i)%HIST]);
        return 0;
    }
    if (IS("BEEP")) {
        int hz=n>1?decimal(a[1]):660,ms=n>2?decimal(a[2]):150;
        if (hz<20 || hz>16000 || ms<1 || ms>5000) return fail("Use BEEP [20-16000 Hz] [1-5000 ms]");
        beep(hz,ms); return 0;
    }
    if (IS("IP") || IS("IPCONFIG")) { puts_dos(net_config()); return 0; }
    if (IS("PING") || IS("DNS")) {
        if (n!=2) return fail("Expected one host name or address.");
        if (IS("PING") ? net_ping(a[1]):net_dns(a[1])) return 0;
        return fail(net_status());
    }
    if (IS("TASKLIST")) {
        for (int i=0;i<APP_COUNT;++i) if (app_open(i)) puts_dos(app_name(i));
        return 0;
    }
    if (IS("REG")) {
        if (n==3 && (equal(a[1],"GET") || equal(a[1],"QUERY"))) {
            puts_dos(reg_get(a[2])); return 0;
        }
        if (n==4 && equal(a[1],"SET"))
            return reg_set(a[2],a[3])?0:fail("Key or value too long, or registry full.");
        return fail("Usage: REG GET key  or  REG SET key value");
    }
    if (IS("LOG")) {
        int mode=1;
        if (n>=2) {
            if (equal(a[1],"SYS")) mode=0;
            else if (equal(a[1],"FAULT")) mode=2;
            else if (!equal(a[1],"DOS")) return fail("Use LOG DOS, LOG SYS or LOG FAULT");
        }
        int entries=log_count(mode);
        if (!entries) puts_dos("(log empty)");
        for (int i=0;i<entries;++i) puts_dos(log_line(mode,i));
        return 0;
    }
    if (IS("GOTO") && job.running && n==2) return jump(a[1]);
    if (IS("PAUSE") && job.running) {
        job.paused=1; puts_dos("Press any key to continue..."); return 0;
    }
    if (IS("IF") && job.running) {
        int neg=n>1 && equal(a[1],"NOT");
        if (n==5+neg && equal(a[3+neg],"GOTO")) {
            int yes;
            if (equal(a[1+neg],"EXIST")) yes=fs_resolve(cwd,a[2+neg])>=0;
            else if (equal(a[1+neg],"ERRORLEVEL") && decimal(a[2+neg])>=0)
                yes=last_status>=decimal(a[2+neg]);
            else return fail("Expected EXIST or ERRORLEVEL.");
            return yes!=neg ? jump(a[4+neg]):last_status;
        }
        return fail("IF [NOT] EXIST path GOTO label");
    }
    if (IS("SET")) {
        for (int i=0;i<16;++i) if (*vars[i].key) {
            out(vars[i].key); putch('='); puts_dos(vars[i].value);
        }
        return 0;
    }
    if (IS("IMPORT")) {
        if (n!=2) return fail("Use IMPORT D:/folder/file.ext");
        int f=fat_import(a[1],DOCS);
        puts_dos(fat_status());
        return f<0;
    }
    if (IS("TREE")) return tree(n,a);
    if (IS("FIND")) return n==3 ? find_text(a[1],fs_resolve(cwd,a[2])):fail("FIND text filename");
    if (IS("DIR") || IS("LS")) return directory(n,a);
    if ((IS("CD") || IS("CHDIR") || IS("PWD")) && n==1) {
        char path[MAX_PATH]; fs_path(cwd,path,sizeof path); puts_dos(path); return 0;
    }
    if (IS("CD") || IS("CHDIR") || IS("C:") ||
        (upper(a[0][0])=='C' && upper(a[0][1])=='D' &&
         (a[0][2]=='.' || a[0][2]=='/' || a[0][2]=='\\'))) {
        int d=IS("C:")?ROOT:fs_resolve(cwd,n>1?a[1]:a[0]+2);
        if (d<0 || !files[d].dir) return fail("Directory not found.");
        cwd=d; return 0;
    }
    if (IS("MD") || IS("MKDIR")) {
        char name[MAX_NAME];
        int d=n==2?path_parent(a[1],name):-1;
        return d>=0 && fs_create(d,name,1)>=0 ? 0:fail("Cannot create folder.");
    }
    int f=n>=2?fs_resolve(cwd,a[1]):-1;
    if (IS("DEL") || IS("ERASE") || IS("RD") || IS("RMDIR")) {
        int dir=IS("RD") || IS("RMDIR");
        if (n!=2 || f<0 || !!files[f].dir!=dir) return fail("Check file or directory name.");
        for (int i=f;i>ROOT;i=files[i].parent)
            if (i==RECYCLE) return fail("Use Bin for permanent deletion.");
        for (int i=cwd;i>ROOT;i=files[i].parent)
            if (i==f) return fail("Directory is in use.");
        if (dir) for (int i=1;i<MAX_FILES;++i)
            if (files[i].used && files[i].parent==f) return fail("Directory is not empty.");
        return fs_delete(f)?0:fail("Cannot recycle.");
    }
    if (IS("RESTORE") || IS("UNDEL")) {
        int file=n==2?fs_find(RECYCLE,a[1]):-1;
        return file>=0 && fs_restore(file)?0:fail("Cannot restore from Bin.");
    }
    if (IS("COPY") || IS("MOVE") || IS("REN") || IS("RENAME")) {
        if (n!=3 || f<=ROOT) return fail("Expected source and destination.");
        if (IS("REN") || IS("RENAME"))
            return fs_move(f,files[f].parent,a[2])?0:fail("Cannot rename.");
        return transfer(f,a[2],IS("MOVE"));
    }
    if (IS("TYPE") || IS("CAT")) {
        if (n!=2 || f<0 || files[f].dir) return fail("Expected a file.");
        const u8 *s=fs_data(f);
        int size=files[f].size;
        for (int i=0;i<size;++i) putch(s[i]);
        if (size && s[size-1]!='\n') putch('\n');
        return 0;
    }
    if (IS("EDIT") || IS("BASIC") || IS("QBASIC")) {
        if (n==2 && f<0) {
            char name[MAX_NAME];
            int d=path_parent(a[1],name);
            if (d>=0) f=fs_create(d,name,0);
        }
        if (n>2 || (n==2 && (f<0 || files[f].dir))) return fail("Cannot open file.");
        launch(IS("EDIT")?NOTES:BASIC,f);
        return 0;
    }
    if (IS("START") || (IS("RUN") && n>1)) return start(n-1,a+1);
    return start(n,a);
}
#undef IS

static int interpret(char *s) {
    char *a[ARGS],buffer[INPUT];
    if (cwd<0 || cwd>=MAX_FILES || !files[cwd].used || !files[cwd].dir) cwd=ROOT;
    s=skip(s); trim(s);
    if (!*s || *s==':') return last_status;
    if (*s=='@') s=skip(s+1);
    else if (job.running && job.echo) puts_dos(s);
    dos_log(s);
    if (!expand(buffer,s)) return fail("Expanded line too long.");
    s=skip(buffer);
    char *end=s;
    while (*end && !whitespace(*end)) ++end;
    char separator=*end;
    *end=0;
    char *rest=separator?skip(end+1):end;
    if (equal(s,"ECHO.")) return emit(rest);
    if (equal(s,"ECHO")) {
        if (job.running && (equal(rest,"ON") || equal(rest,"OFF"))) {
            job.echo=equal(rest,"ON");
            return 0;
        }
        return emit(rest);
    }
    if (equal(s,"SET") && *rest) return variable(rest,1);
    *end=separator;
    int argc=tokenize(s,a);
    if (argc<0) return fail("Too many words or unbalanced quotes.");
    return dispatch(argc,a);
}
static void tick_batch(void) {
    if (!job.running || job.paused) return;
    if (job.pos>=job.len) { job.running=0; dirty(); return; }
    if (job.budget--<=0) {
        net_report("Batch exceeded 4096 steps. Stopped.");
        job.running=0; last_status=1; return;
    }
    int begin=job.pos;
    while (job.pos<job.len && job.script[job.pos]!='\n') ++job.pos;
    int n=job.pos-begin;
    if (job.pos<job.len) ++job.pos;
    if (n && job.script[begin+n-1]=='\r') --n;
    ++job.line;
    if (n>=INPUT) {
        net_report("Batch line too long. Stopped.");
        job.running=0; last_status=1; return;
    }
    char s[INPUT]; memcpy(s,job.script+begin,n);s[n]=0;
    last_status=interpret(s);
    dirty();
}

static void submit(void) {
    char path[MAX_PATH+2],s[INPUT];
    prompt(path,sizeof path);
    out(path); puts_dos(entry);
    if (*entry) {
        copystr(history[latest],INPUT,entry);
        latest=(latest+1)%HIST;
        if (stored<HIST) ++stored;
    }
    copystr(s,INPUT,entry);
    pen=rewind_pos=entry[0]=0;
    last_status=interpret(s);
}
static void key(int k,int mods) {
    if (k==K_PGUP) { view+=page-1; return; }
    if (k==K_PGDN) { view-=page-1; return; }
    view=0;
    if (((mods&CTRL) && k=='c') || k==3) {
        job.paused=job.running=rewind_pos=pen=entry[0]=0;
        net_report("^C"); last_status=1; return;
    }
    if (job.running) { job.paused=0; return; }
    int n=length(entry);
    if (k==K_F1) help();
    else if (k==13 || k==10) submit();
    else if (k==27) entry[0]=pen=rewind_pos=0;
    else if (k==K_HOME) pen=0;
    else if (k==K_END) pen=n;
    else if (k==K_LEFT && pen>0) --pen;
    else if (k==K_RIGHT && pen<n) ++pen;
    else if (k==8 && pen>0) { memmove(entry+pen-1,entry+pen,n-pen+1); --pen; }
    else if (k==K_DEL && pen<n) memmove(entry+pen,entry+pen+1,n-pen);
    else if (k==K_UP || k==K_DOWN || k==K_F3) {
        if (!rewind_pos) copystr(saved_entry,INPUT,entry);
        if (k==K_F3 && stored) rewind_pos=1;
        if (k==K_UP && rewind_pos<stored) ++rewind_pos;
        if (k==K_DOWN && rewind_pos>0) --rewind_pos;
        copystr(entry,INPUT,rewind_pos?history[(latest+HIST-rewind_pos)%HIST]:saved_entry);
        pen=length(entry);
    } else if (k>=32 && k<=255 && !(mods&(CTRL|ALT)) && n<INPUT-1) {
        memmove(entry+pen+1,entry+pen,n-pen+1); entry[pen++]=k;
    }
}
void dos_event(EVENT_ARGS) {
    (void)id; (void)c;
    switch (ev) {
    case EV_OPEN:
        if (!count) {
            clear_screen();
            puts_dos("Infinity 95 command interpreter    [CP437]");
            puts_dos("Press F1 for help.  PgUp / PgDn scroll.");
        }
        if (a>=0 && a<MAX_FILES && files[a].used && ends(files[a].name,".bat"))
            last_status=batch(a,0,NULL);
        break;
    case EV_CLOSE: job.running=job.paused=0; break;
    case EV_WHEEL: view-=a; break;
    case EV_DRAW: draw(w,h); break;
    case EV_KEY: key(a,b); break;
    case EV_TICK: tick_batch(); break;
    }
}
