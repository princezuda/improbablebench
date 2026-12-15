/*
 * Minimal i386 PE image loader. All address arithmetic in the file parser
 * is RVA- or offset-based. Only the caller selects backing memory. Host tests
 * can therefore use ordinary buffers without mapping a process at 4 MiB.
 */
#include "os.h"

enum { BASE=0x400000, ARENA=0x600000, MODS=16, SECTIONS=64 };
typedef struct {
    int file;
    u8 *data;
    u32 va,size,headers,entry;
    u32 exports,nexports,imports,nimports;
} Module;

static struct {
    u8 *memory;
    Module list[MODS];
    int count,home;
    unsigned next,symbol_budget,lookup_budget;
    const char *error;
} loader;

static int bad(const char *s) {
    if (!loader.error) loader.error=s;
    return 0;
}
static int span(u32 limit,u32 at,u32 bytes) {
    return at<=limit && bytes<=limit-at;
}
static u32 word(const u8 *p) { return p[0]|((u32)p[1]<<8); }
static u32 dword(const u8 *p) { return word(p)|(word(p+2)<<16); }
static void store32(u8 *p,u32 v) {
    for (int i=0;i<4;++i) p[i]=(u8)(v>>(i*8));
}
static const char *cstring(Module *m,u32 at,u32 limit) {
    if (at>=m->size) return NULL;
    if (limit>m->size-at) limit=m->size-at;
    const u8 *p=m->data+at;
    for (u32 i=0;i<limit;++i) {
        if (!p[i]) return i ? (const char*)p:NULL;
        if (p[i]<32 || p[i]>=127) break;
    }
    return NULL;
}
static int straddles(u32 a,u32 n,u32 b,u32 m) {
    /* Both regions were previously checked against the six MiB limit. */
    return a<b+m && b<a+n;
}
static int rebase(Module *m,u32 delta,u32 table,u32 length) {
    if (!delta) return 1;
    if (!table || !length || !span(m->size,table,length))
        return bad("Missing base relocations");
    u32 remaining=length;
    unsigned budget=32768;
    while (remaining) {
        if (remaining<8 || !budget--) return bad("Malformed relocation table");
        u8 *block=m->data+table+length-remaining;
        u32 page=dword(block), bytes=dword(block+4);
        if (page>=m->size || (page&4095) || bytes<8 || bytes>remaining || bytes%2)
            return bad("Invalid relocation block");
        for (u32 k=8;k<bytes;k+=2) {
            if (!budget--) return bad("Too many relocations");
            u32 fix=word(block+k);
            if (!(fix>>12)) continue;
            u32 rva=page+(fix&4095);
            if (fix>>12!=3 || rva<m->headers || !span(m->size,rva,4) ||
                straddles(table,length,rva,4))
                return bad("Unsupported or invalid base relocation");
            store32(m->data+rva,dword(m->data+rva)+delta);
        }
        remaining-=bytes;
    }
    return 1;
}
/* Map a module once. Imports are handled in a later work-list traversal,
 * so a library that refers back to an earlier one never recurses. */
static int map(int file,int dll) {
    if (loader.count==MODS) return bad("Too many libraries");
    if (file<0 || file>=MAX_FILES || !files[file].used || files[file].dir ||
        files[file].size<64 || files[file].size>MAX_DATA)
        return bad("Invalid file");
    const u8 *src=fs_data(file);
    u32 length=files[file].size;
    u32 off=dword(src+60);
    if (word(src)!=0x5a4d || off<64 || !span(length,off,24))
        return bad("No PE header");
    const u8 *coff=src+off;
    u32 sections=word(coff+6),optional=word(coff+20),flags=word(coff+22);
    if (dword(coff)!=0x4550 || word(coff+4)!=0x14c || !(flags&2) ||
        !!(flags&0x2000)!=dll || !sections || sections>SECTIONS)
        return bad("Expected an i386 PE executable or library");
    if (optional<96 || !span(length,off+24,optional+40*sections))
        return bad("Truncated section table");
    const u8 *opt=coff+24;
    u32 preferred=dword(opt+28), size=dword(opt+56), headers=dword(opt+60);
    u32 entry=dword(opt+16), directories=dword(opt+92);
    if (word(opt)!=0x10b || size>ARENA || !size || headers>length ||
        headers>size || headers<off+24+optional+40*sections ||
        directories>(optional-96)/8 || directories>16)
        return bad("Invalid PE32 image size or layout");
    if (word(opt+68)!=2 && word(opt+68)!=3)
        return bad("Unsupported PE subsystem");
    if (dll && entry) return bad("DLL requires initialization");
    u32 dirs[16][2]={{0,0}};
    for (u32 i=0;i<directories;++i) {
        u32 start=dword(opt+96+8*i),bytes=dword(opt+100+8*i);
        if (bytes && (i==9 || i==13 || i==14)) return bad("TLS, delay-load or CLR is unsupported");
        if (bytes && i!=4 && (!start || !span(size,start,bytes)))
            return bad("Invalid data directory");
        dirs[i][0]=start; dirs[i][1]=bytes;
    }

    u32 at=loader.next;
    if (preferred>=BASE+at && !(preferred&65535) && span(ARENA,preferred-BASE,size))
        at=preferred-BASE;
    if (!span(ARENA,at,size)) return bad("PE image arena full");
    u8 *data=loader.memory+at;
    Module *m=&loader.list[loader.count];
    *m=(Module){file,data,BASE+at,size,headers,entry,
                dirs[0][0],dirs[0][1],dirs[1][0],dirs[1][1]};
    memcpy(data,src,headers);
    u32 last=headers;
    int executable=0;
    for (u32 i=0;i<sections;++i) {
        const u8 *s=opt+optional+40*i;
        u32 virtual_size=dword(s+8),rva=dword(s+12),raw=dword(s+16);
        u32 file_at=dword(s+20),mode=dword(s+36);
        u32 space=virtual_size>raw?virtual_size:raw;
        if (rva<last || !span(size,rva,space) ||
            (raw && (file_at<headers || !span(length,file_at,raw))))
            return bad("Invalid section range");
        if (raw) memcpy(data+rva,src+file_at,raw);
        if (entry>=rva && entry-rva<raw && (mode&0x20000000u)) executable=1;
        last=rva+space;
    }
    if (!dll && !executable) return bad("Invalid executable entry point");
    if (!rebase(m,m->va-preferred,dirs[5][0],dirs[5][1])) return 0;
    loader.next=(at+size+65535)&~65535u;
    ++loader.count;
    trace(files[file].name);
    return 1;
}

static Module *library(const char *name) {
    int file=fs_find(loader.home,name);
    if (file<0) file=fs_find(APPS,name);
    if (file<0) { bad("Missing imported library"); return NULL; }
    for (int i=1;i<loader.count;++i)
        if (loader.list[i].file==file) return &loader.list[i];
    if (!map(file,1)) return NULL;
    return &loader.list[loader.count-1];
}
static u32 lookup(Module *m,const char *symbol,u32 ordinal) {
    if (m->nexports<40) return bad("No export directory");
    const u8 *dir=m->data+m->exports;
    u32 first=dword(dir+16),functions=dword(dir+20),names=dword(dir+24);
    u32 addresses=dword(dir+28),strings=dword(dir+32),ordinals=dword(dir+36);
    if (!functions || functions>4096 || names>4096 ||
        !span(m->size,addresses,functions*4) ||
        !span(m->size,strings,names*4) || !span(m->size,ordinals,names*2))
        return bad("Invalid export directory");
    u32 index=functions;
    if (!symbol && ordinal>=first) index=ordinal-first;
    if (symbol) {
        for (u32 i=0;i<names;++i) {
            if (!loader.lookup_budget--) return bad("Too many export lookups");
            const char *s=cstring(m,dword(m->data+strings+i*4),256);
            if (!s) return bad("Invalid export name");
            if (!strcmp(symbol,s)) {
                index=word(m->data+ordinals+i*2);
                break;
            }
        }
    }
    if (index>=functions) return bad("Unresolved import");
    u32 rva=dword(m->data+addresses+index*4);
    if (rva<m->headers || rva>=m->size ||
        (rva>=m->exports && rva-m->exports<m->nexports))
        return bad("Invalid or forwarded export");
    return m->va+rva;
}

static int resolve(Module *m) {
    if (!m->nimports) return 1;
    for (u32 pos=0;pos+20<=m->nimports;pos+=20) {
        const u8 *d=m->data+m->imports+pos;
        u32 ref=dword(d),name=dword(d+12),iat=dword(d+16);
        if (!ref && !name && !iat && !dword(d+4) && !dword(d+8)) return 1;
        if (!ref) ref=iat;
        if (!name || !ref || iat<m->headers || pos>=128*20)
            return bad("Invalid import descriptor");
        const char *lib=cstring(m,name,MAX_NAME);
        if (!lib) return bad("Invalid library name");
        for (const char *p=lib;*p;++p)
            if (*p=='/' || *p=='\\' || *p==':') return bad("Invalid library path");
        /* IAT writes may target arbitrary in-image bytes. Keep any string
         * reused across writes separate from the image. */
        char dll[MAX_NAME];
        copy(dll,lib,sizeof dll);
        Module *dep=NULL;
        for (;;ref+=4,iat+=4) {
            if (!span(m->size,ref,4) || !span(m->size,iat,4) ||
                straddles(iat,4,m->imports,m->nimports))
                return bad("Invalid import thunk");
            u32 thunk=dword(m->data+ref);
            if (!thunk) break;
            if (!loader.symbol_budget--) return bad("Too many imports");
            const char *symbol=NULL;
            u32 address=0;
            if (!(thunk&0x80000000u)) {
                if (!span(m->size,thunk,3)) return bad("Invalid symbol RVA");
                symbol=cstring(m,thunk+2,256);
                if (!symbol) return bad("Invalid import name");
                address=pe_import(dll,symbol);
            }
            if (!address) {
                if (!dep) dep=library(dll);
                if (!dep) return 0;
                address=lookup(dep,symbol,thunk&65535);
                if (!address) return 0;
            }
            store32(m->data+iat,address);
        }
    }
    return bad("Missing import terminator");
}

u32 pe_load(int file,u8 *mem) {
    if (!mem) return 0;
    memset(mem,0,ARENA);
    memset(&loader,0,sizeof loader);
    loader.memory=mem;
    loader.symbol_budget=4096;
    loader.lookup_budget=131072;
    trace("PE32: loading");
    if (map(file,0)) {
        loader.home=files[file].parent;
        for (int i=0;i<loader.count;++i) if (!resolve(&loader.list[i])) break;
        if (!loader.error) {
            trace("PE32: linked");
            return loader.list[0].va+loader.list[0].entry;
        }
    }
    trace(loader.error ? loader.error:"PE32 load failed");
    memset(mem,0,ARENA);
    return 0;
}
