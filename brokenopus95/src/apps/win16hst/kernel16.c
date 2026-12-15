/* KERNEL: the Win16 kernel API (memory, modules, resources, files,
 * profiles, atoms, selectors, task startup), on top of kernel32 and the
 * host's own global/local heaps. */
#include "w16.h"

#define A(name) static u32 name(struct ctx16 *c, u32 *a)
#define V(name, val) static u32 name(struct ctx16 *c, u32 *a) { (void)c; (void)a; return (val); }
#define STR(i) ((const char *)a[i])
#define PTR(i) ((void *)a[i])

/* ------------------------------------------------------------------ misc */
V(K_GetVersion, 0x07005F03)                     /* Windows 3.95 on DOS 7.0 */
V(K_GetExeVersion, 0x030A)
V(K_GetWinFlags, 0x0C29)                        /* PMODE | CPU486 | ENHANCED | 80x87 | PAGING */
V(K_Zero, 0)
V(K_One, 1)
V(K_True, 1)
V(K_AHSHIFT, 3)
V(K_AHINCR, 8)
V(K_WINFLAGS, 0x0C29)

A(K_FatalExit)
{
    w16_log("WIN16: FatalExit(%d)", (s16)a[0]);
    task_exit(0xFF);
}

A(K_FatalAppExit)
{
    const char *m = STR(1);
    w16_messagebox(NULL, m ? m : "", task.appname, MB_OK | MB_ICONSTOP);
    task_exit(0xFF);
}

A(K_Yield)
{
    Sleep(0);
    return 0;
}

A(K_GetCurrentTask) { return MAKESEG(task.htask, task.htask); }
A(K_GetCurrentPDB) { return task.psp; }
A(K_GetTaskDS) { return task.hinst; }
A(K_IsTask) { return a[0] && a[0] == task.htask; }
A(K_GetNumTasks) { return 1; }

A(K_InitTask)
{
    /* register based: the program's startup code */
    AX(c) = 1;
    BX(c) = 0x81;
    CX(c) = task.stack_top;
    DX(c) = (u16)task.show;
    DI(c) = task.hinst;
    SI(c) = 0;
    ES(c) = task.psp;
    c->f->eflags &= ~1u;
    return 0;
}

A(K_OutputDebugString)
{
    const char *s = STR(0);
    if (s) {
        char b[256];
        w16_strncpy(b, s, sizeof b);
        int l = (int)strlen(b);
        while (l && (b[l - 1] == '\n' || b[l - 1] == '\r'))
            b[--l] = 0;
        w16_log("[16] %s", b);
    }
    return 0;
}

A(K_SetErrorMode)
{
    u32 old = task.errmode;
    task.errmode = a[0];
    SetErrorMode(a[0]);
    return old;
}

A(K_GetDOSEnvironment) { return MAKESEG(task.envsel, 0); }

A(K_GetWindowsDirectory)
{
    char w[MAX_PATH], s[MAX_PATH];
    sys_dirs(w, s);
    if (a[0])
        w16_strncpy(PTR(0), w, (u16)a[1]);
    return (u32)strlen(w);
}

A(K_GetSystemDirectory)
{
    char w[MAX_PATH], s[MAX_PATH];
    sys_dirs(w, s);
    if (a[0])
        w16_strncpy(PTR(0), s, (u16)a[1]);
    return (u32)strlen(s);
}

A(K_GetDriveType)
{
    char r[4] = { (char)('A' + (s16)a[0]), ':', '\\', 0 };
    UINT t = GetDriveTypeA(r);
    switch (t) {
    case DRIVE_REMOVABLE: return 2;
    case DRIVE_FIXED: return 3;
    case DRIVE_REMOTE: return 4;
    case DRIVE_CDROM: return 4;
    case DRIVE_RAMDISK: return 3;
    }
    return 0;
}

A(K_GetTempDrive) { return 'C'; }

A(K_GetFreeSpace) { return global_free_space(); }
A(K_GlobalCompact) { return global_free_space(); }

A(K_DebugBreak) { return 0; }

A(K_WinExec)
{
    const char *cmd = STR(0);
    if (!cmd)
        return 2;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = (WORD)a[1];
    char buf[512];
    w16_strncpy(buf, cmd, sizeof buf);
    if (!CreateProcessA(NULL, buf, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return 2;
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 33;
}

/* ------------------------------------------------------------------ local heap */
A(K_LocalInit) { return LocalInit16(a[0] ? (u16)a[0] : DS(c), (u16)a[1], (u16)a[2]); }
A(K_LocalAlloc) { return LocalAlloc16(DS(c), (u16)a[0], (u16)a[1]); }
A(K_LocalReAlloc) { return LocalReAlloc16(DS(c), (u16)a[0], (u16)a[1], (u16)a[2]); }
A(K_LocalFree) { return LocalFree16(DS(c), (u16)a[0]); }
A(K_LocalLock) { return MAKESEG(DS(c), LocalLock16(DS(c), (u16)a[0])); }
A(K_LocalUnlock) { return LocalUnlock16(DS(c), (u16)a[0]); }
A(K_LocalSize) { return LocalSize16(DS(c), (u16)a[0]); }
A(K_LocalHandle) { return LocalHandle16(DS(c), (u16)a[0]); }
A(K_LocalFlags) { return LocalFlags16(DS(c), (u16)a[0]); }
A(K_LocalCompact) { return LocalCompact16(DS(c), (u16)a[0]); }
A(K_LocalShrink) { return LocalHeapSize16(a[0] ? (u16)a[0] : DS(c)); }
A(K_LocalCountFree) { return LocalCountFree16(DS(c)); }
A(K_LocalHeapSize) { return LocalHeapSize16(DS(c)); }
A(K_LocalHandleDelta) { return 16; }
A(K_LocalNotify) { return 0; }

/* ------------------------------------------------------------------ global heap */
A(K_GlobalAlloc) { return GlobalAlloc16((u16)a[0], a[1], task.hinst); }
A(K_GlobalReAlloc) { return GlobalReAlloc16((u16)a[0], a[1], (u16)a[2]); }
A(K_GlobalFree) { return GlobalFree16((u16)a[0]); }
A(K_GlobalLock) { return GlobalLock16((u16)a[0]); }
A(K_GlobalUnlock) { return GlobalUnlock16((u16)a[0]); }
A(K_GlobalSize) { return GlobalSize16((u16)a[0]); }
A(K_GlobalHandle) { return GlobalHandle16((u16)a[0]); }
A(K_GlobalFlags) { return GlobalFlags16((u16)a[0]); }
A(K_GlobalWire) { return GlobalLock16((u16)a[0]); }
A(K_GlobalUnWire) { return !GlobalUnlock16((u16)a[0]); }
A(K_GlobalFix) { GlobalLock16((u16)a[0]); return 0; }
A(K_GlobalUnfix) { GlobalUnlock16((u16)a[0]); return 0; }
A(K_GlobalPageLock) { return 1; }
A(K_GlobalPageUnlock) { return 0; }
A(K_LockSegment)
{
    u16 s = (u16)a[0] == 0xFFFF ? DS(c) : (u16)a[0];
    GlobalLock16(s);
    return s;
}
A(K_UnlockSegment)
{
    u16 s = (u16)a[0] == 0xFFFF ? DS(c) : (u16)a[0];
    GlobalUnlock16(s);
    return s;
}
A(K_GlobalDOSAlloc)
{
    u16 h = GlobalAlloc16(GM_FIXED, a[0], task.hinst);
    if (!h)
        return 0;
    /* no real-mode address exists: the paragraph half is a placeholder */
    return MAKESEG(0x9000 + (h >> 3), h | 1);
}
A(K_GlobalDOSFree) { return GlobalFree16((u16)a[0]); }
A(K_GlobalNotify) { return 0; }
A(K_GetHeapSpaces) { return MAKESEG(0xFFF0, 0x8000); }

/* ------------------------------------------------------------------ selectors */
A(K_AllocSelector)
{
    u16 n = sel_alloc(1);
    if (n && a[0] && sel_valid((u16)a[0]))
        sel_set(n, w16_selbase[(u16)a[0] >> 3], w16_sellimit[(u16)a[0] >> 3],
                (w16_selflags[(u16)a[0] >> 3] & SF_CODE) ? LDT_F_CODE : 0);
    return n;
}
A(K_AllocSelectorArray) { return sel_alloc((u16)a[0]); }
A(K_FreeSelector)
{
    u16 s = (u16)a[0];
    struct gblock *g = gblock_of(s);
    if (g && g->sel == (s | 1))
        return s;                   /* a global block's own selector: GlobalFree does that */
    sel_free(s, 1);
    return 0;
}
A(K_AllocCStoDSAlias) { return sel_alias((u16)a[0], false); }
A(K_AllocDStoCSAlias) { return sel_alias((u16)a[0], true); }
A(K_AllocAlias) { return sel_alias((u16)a[0], false); }
A(K_PrestoChangoSelector)
{
    u16 src = (u16)a[0], dst = (u16)a[1];
    if (!sel_valid(src) || !sel_valid(dst))
        return 0;
    bool code = !(w16_selflags[src >> 3] & SF_CODE);
    sel_set(dst, w16_selbase[src >> 3], w16_sellimit[src >> 3], code ? LDT_F_CODE : 0);
    return dst;
}
A(K_GetSelectorBase) { return sel_valid((u16)a[0]) ? w16_selbase[(u16)a[0] >> 3] : 0; }
A(K_SetSelectorBase) { return sel_set_base((u16)a[0], a[1]) ? a[0] : 0; }
A(K_GetSelectorLimit) { return sel_get_limit((u16)a[0]); }
A(K_SetSelectorLimit) { return sel_set_limit((u16)a[0], a[1]) ? a[0] : 0; }
A(K_SelectorAccessRights)
{
    u16 s = (u16)a[0];
    if (!sel_valid(s))
        return 0;
    if (a[1] == 0) {
        u16 r = 0x00F2;
        if (w16_selflags[s >> 3] & SF_CODE)
            r = 0x00FA;
        if (w16_selflags[s >> 3] & SF_32)
            r |= 0x4000;
        return r;
    }
    bool code = (a[2] & 0x08) != 0;
    sel_set(s, w16_selbase[s >> 3], w16_sellimit[s >> 3], code ? LDT_F_CODE : 0);
    return 0;
}
A(K_LongPtrAdd)
{
    SEGPTR p = a[0];
    u32 add = a[1];
    u16 s = SELOF(p);
    if (!sel_valid(s))
        return 0;
    u16 n = sel_alloc(1);
    if (!n)
        return 0;
    sel_set(n, w16_selbase[s >> 3] + OFFOF(p) + add, 0xFFFF, 0);
    return MAKESEG(n, 0);
}
A(K_MapSL) { return (u32)MapSL(a[0]); }
A(K_MapLS) { return MapLS((void *)a[0]); }
A(K_UnMapLS) { return 0; }
A(K_GetCodeHandle)
{
    SEGPTR p = a[0];
    return SELOF(p);
}
A(K_GetCodeInfo)
{
    /* SEGINFO: offset, size, flags, minalloc, handle, alignment */
    u16 *out = PTR(1);
    SEGPTR p = a[0];
    struct module16 *m = module_by_sel(SELOF(p));
    if (!out || !m)
        return 0;
    memset(out, 0, 12);
    for (int i = 0; i < m->nseg; i++)
        if (m->seg[i].sel == SELOF(p)) {
            out[0] = (u16)(m->seg[i].foff >> 9);
            out[1] = (u16)m->seg[i].flen;
            out[2] = m->seg[i].flags;
            out[3] = (u16)m->seg[i].minalloc;
            out[4] = m->seg[i].sel;
            out[5] = 9;
            return 1;
        }
    return 0;
}

static bool readable(SEGPTR p, u32 n)
{
    u16 s = SELOF(p);
    if (!sel_valid(s))
        return false;
    return (u32)OFFOF(p) + (n ? n - 1 : 0) <= w16_sellimit[s >> 3];
}
A(K_IsBadReadPtr) { return !readable(a[0], (u16)a[1]); }
A(K_IsBadWritePtr) { return !readable(a[0], (u16)a[1]) || (w16_selflags[SELOF(a[0]) >> 3] & SF_CODE); }
A(K_IsBadHugeReadPtr) { return !readable(a[0], a[1]); }
A(K_IsBadCodePtr) { return !sel_valid(SELOF(a[0])) || !(w16_selflags[SELOF(a[0]) >> 3] & SF_CODE); }
A(K_IsBadStringPtr)
{
    SEGPTR p = a[0];
    if (!sel_valid(SELOF(p)))
        return 1;
    u32 lim = w16_sellimit[SELOF(p) >> 3];
    const char *s = MapSL(p);
    for (u32 i = 0; i < (u16)a[1]; i++) {
        if (OFFOF(p) + i > lim)
            return 1;
        if (!s[i])
            return 0;
    }
    return 0;
}

/* ------------------------------------------------------------------ strings */
A(K_lstrcpy)
{
    char *d = MapSL(a[0]);
    const char *s = STR(1);
    if (!d)
        return 0;
    w16_strcpy(d, s ? s : "");
    return a[0];
}
A(K_lstrcpyn)
{
    char *d = MapSL(a[0]);
    const char *s = STR(1);
    if (!d || (s16)a[2] <= 0)
        return a[0];
    w16_strncpy(d, s ? s : "", (s16)a[2]);
    return a[0];
}
A(K_lstrcat)
{
    char *d = MapSL(a[0]);
    const char *s = STR(1);
    if (d && s)
        w16_strcat(d, s);
    return a[0];
}
A(K_lstrcatn)
{
    char *d = MapSL(a[0]);
    const char *s = STR(1);
    int n = (s16)a[2];
    if (d && s) {
        int l = (int)strlen(d);
        if (l < n)
            w16_strncpy(d + l, s, n - l);
    }
    return a[0];
}
A(K_lstrlen) { return a[0] ? (u32)strlen(STR(0)) : 0; }
A(K_lstrcmp) { return (u32)(s32)lstrcmpA(STR(0) ? STR(0) : "", STR(1) ? STR(1) : ""); }
A(K_IsDBCSLeadByte) { return 0; }

/* ------------------------------------------------------------------ modules */
A(K_GetModuleHandle)
{
    SEGPTR p = a[0];
    struct module16 *m;
    if (!SELOF(p))
        m = module_by_handle(OFFOF(p));
    else {
        const char *n = MapSL(p);
        m = n ? module_by_name(n) : NULL;
    }
    return m ? MAKESEG(m->hinstance, m->hmodule) : 0;
}
A(K_GetModuleUsage)
{
    struct module16 *m = module_by_handle((u16)a[0]);
    return m ? m->refs : 0;
}
A(K_GetModuleFileName)
{
    struct module16 *m = module_by_handle((u16)a[0]);
    char *buf = PTR(1);
    int n = (s16)a[2];
    if (!m || !buf || n <= 0)
        return 0;
    w16_strncpy(buf, m->path, n);
    return (u32)strlen(buf);
}
A(K_GetModuleName)
{
    struct module16 *m = module_by_handle((u16)a[0]);
    char *buf = PTR(1);
    if (!m || !buf)
        return 0;
    w16_strncpy(buf, m->name, (u16)a[2]);
    return 1;
}
A(K_GetExePtr)
{
    struct module16 *m = module_by_handle((u16)a[0]);
    return m ? m->hmodule : 0;
}
A(K_GetProcAddress)
{
    struct module16 *m = module_by_handle((u16)a[0]);
    if (!m)
        return 0;
    SEGPTR n = a[1];
    SEGPTR r;
    if (!SELOF(n))
        r = module_entry(m, OFFOF(n));
    else {
        const char *s = MapSL(n);
        r = s ? module_proc_by_name(m, s) : 0;
    }
    if (!r)
        w16_log("WIN16: GetProcAddress(%s, %s) failed", m->name, SELOF(n) ? (const char *)MapSL(n) : "#ord");
    return r;
}
A(K_MakeProcInstance) { return a[0]; }
A(K_FreeProcInstance) { return 0; }
A(K_LoadLibrary)
{
    const char *n = STR(0);
    if (!n)
        return 2;
    int err = 0;
    struct module16 *m = module_load(n, &err);
    if (!m) {
        w16_log("WIN16: LoadLibrary(%s) failed (%d)", n, err);
        return err == 11 ? 11 : 2;
    }
    return m->hinstance;
}
A(K_FreeLibrary)
{
    struct module16 *m = module_by_handle((u16)a[0]);
    if (m && m != task_module)
        module_free(m);
    return 0;
}
A(K_LoadModule)
{
    const char *n = STR(0);
    if (!n)
        return 2;
    int err = 0;
    /* a program: start it in its own host */
    char buf[400];
    rtl_snprintf(buf, sizeof buf, "%s", n);
    struct module16 *m = module_by_name(n);
    if (m && m->dll)
        return m->hinstance;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(NULL, buf, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        m = module_load(n, &err);
        return m ? m->hinstance : 2;
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 33;
}
A(K_FreeModule)
{
    struct module16 *m = module_by_handle((u16)a[0]);
    if (m && m != task_module)
        module_free(m);
    return 0;
}
A(K_GetInstanceData)
{
    u16 inst = (u16)a[0], off = (u16)a[1], n = (u16)a[2];
    u8 *src = sel_lin(inst), *dst = sel_lin(DS(c));
    if (!src || !dst)
        return 0;
    memcpy(dst + off, src + off, n);
    return n;
}
A(K_GetExpWinVer) { return 0x030A; }

/* ------------------------------------------------------------------ Catch / Throw */
A(K_Catch)
{
    u16 *cb = PTR(0);
    if (!cb)
        return 0;
    struct frame16 *f = c->f;
    cb[0] = f->ip;
    cb[1] = f->cs;
    cb[2] = (u16)(c->sp + sizeof(struct frame16) + 4);    /* SP after Catch returns */
    cb[3] = (u16)f->ebp;
    cb[4] = (u16)f->esi;
    cb[5] = (u16)f->edi;
    cb[6] = (u16)f->ds;
    cb[7] = c->ss;
    cb[8] = 0x5A5A;
    return 0;
}
A(K_Throw)
{
    const u16 *cb = PTR(0);
    if (!cb || cb[8] != 0x5A5A || cb[7] != c->ss) {
        w16_log("WIN16: Throw with a bad CATCHBUF");
        return 0;
    }
    /* rebuild a frame just below the Catch caller's SP */
    u8 *base = sel_lin(c->ss);
    u32 nsp = cb[2] - 56u;
    struct frame16 *nf = (struct frame16 *)(base + nsp);
    struct frame16 *f = c->f;
    u32 flags = f->eflags;
    nf->gs = 0;
    nf->fs = 0;
    nf->es = 0;
    nf->ds = cb[6];
    nf->edi = cb[5];
    nf->esi = cb[4];
    nf->ebp = cb[3];
    nf->esp = 0;
    nf->ebx = 0;
    nf->ecx = 0;
    nf->edx = 0;
    nf->eax = (u16)a[1];
    nf->eflags = flags;
    *(u16 *)((u8 *)nf + 52) = cb[0];
    *(u16 *)((u8 *)nf + 54) = cb[1];
    c->new_sp = nsp;
    return 0;
}

/* ------------------------------------------------------------------ resources */
struct hrsrc { struct module16 *m; struct res16 r; u16 hglobal; };
static struct hrsrc rtab[512];
static int nrtab;

A(K_FindResource)
{
    struct module16 *m = module_by_handle((u16)a[0]);
    char nb[128], tb[64];
    const char *name = res_name16(a[1], nb, sizeof nb), *type = res_name16(a[2], tb, sizeof tb);
    struct res16 r;
    if (!m || !res_find(m, type, name, &r))
        return 0;
    for (int i = 0; i < nrtab; i++)
        if (rtab[i].m == m && rtab[i].r.off == r.off)
            return i + 1;
    if (nrtab >= 512)
        return 0;
    rtab[nrtab].m = m;
    rtab[nrtab].r = r;
    rtab[nrtab].hglobal = 0;
    return ++nrtab;
}
static struct hrsrc *hr(u16 h) { return (h && h <= nrtab) ? &rtab[h - 1] : NULL; }
A(K_LoadResource)
{
    struct hrsrc *r = hr((u16)a[1]);
    if (!r)
        return 0;
    if (r->hglobal && gblock_of(r->hglobal))
        return r->hglobal;
    r->hglobal = res_load(r->m, &r->r);
    return r->hglobal;
}
A(K_LockResource) { return GlobalLock16((u16)a[0]); }
A(K_FreeResource)
{
    u16 h = (u16)a[0];
    for (int i = 0; i < nrtab; i++)
        if (rtab[i].hglobal == h) {
            GlobalFree16(h);
            rtab[i].hglobal = 0;
            return 0;
        }
    return 0;
}
A(K_SizeofResource)
{
    struct hrsrc *r = hr((u16)a[1]);
    return r ? r->r.len : 0;
}
A(K_AccessResource)
{
    struct hrsrc *r = hr((u16)a[1]);
    if (!r)
        return 0xFFFF;
    int fd = dos_open(r->m->path, 0, false, 0);
    if (fd < 0)
        return 0xFFFF;
    SetFilePointer(dos_handle(fd), r->r.off, NULL, FILE_BEGIN);
    return fd;
}
A(K_AllocResource)
{
    struct hrsrc *r = hr((u16)a[1]);
    u32 n = a[2] ? a[2] : (r ? r->r.len : 0);
    return GlobalAlloc16(GM_MOVEABLE, n, task.hinst);
}
A(K_SetResourceHandler) { return 0; }

/* ------------------------------------------------------------------ atoms (local) */
static char *atoms[512];
static u16 atom_refs[512];

static u16 atom_int(const char *s, SEGPTR p, bool *isint)
{
    *isint = true;
    if (!SELOF(p))
        return OFFOF(p);
    if (s && s[0] == '#') {
        u16 v = 0;
        for (const char *q = s + 1; *q >= '0' && *q <= '9'; q++)
            v = v * 10 + (*q - '0');
        return v;
    }
    *isint = false;
    return 0;
}
A(K_InitAtomTable) { return 1; }
A(K_AddAtom)
{
    const char *s = MapSL(a[0]);
    bool isint;
    u16 v = atom_int(s, a[0], &isint);
    if (isint)
        return v;
    if (!s)
        return 0;
    int free_i = -1;
    for (int i = 0; i < 512; i++) {
        if (atoms[i] && !w16_stricmp(atoms[i], s)) {
            atom_refs[i]++;
            return 0xC000 + i;
        }
        if (!atoms[i] && free_i < 0)
            free_i = i;
    }
    if (free_i < 0)
        return 0;
    atoms[free_i] = HeapAlloc(GetProcessHeap(), 0, strlen(s) + 1);
    w16_strcpy(atoms[free_i], s);
    atom_refs[free_i] = 1;
    return 0xC000 + free_i;
}
A(K_FindAtom)
{
    const char *s = MapSL(a[0]);
    bool isint;
    u16 v = atom_int(s, a[0], &isint);
    if (isint)
        return v;
    for (int i = 0; s && i < 512; i++)
        if (atoms[i] && !w16_stricmp(atoms[i], s))
            return 0xC000 + i;
    return 0;
}
A(K_DeleteAtom)
{
    u16 at = (u16)a[0];
    if (at >= 0xC000 && at < 0xC000 + 512 && atoms[at - 0xC000] && --atom_refs[at - 0xC000] == 0) {
        HeapFree(GetProcessHeap(), 0, atoms[at - 0xC000]);
        atoms[at - 0xC000] = NULL;
    }
    return 0;
}
A(K_GetAtomName)
{
    u16 at = (u16)a[0];
    char *buf = PTR(1);
    int n = (s16)a[2];
    if (!buf || n <= 0)
        return 0;
    if (at < 0xC000) {
        rtl_snprintf(buf, n, "#%u", at);
        return (u32)strlen(buf);
    }
    if (at - 0xC000 >= 512 || !atoms[at - 0xC000])
        return 0;
    w16_strncpy(buf, atoms[at - 0xC000], n);
    return (u32)strlen(buf);
}
A(K_GetAtomHandle) { return a[0]; }

/* ------------------------------------------------------------------ profiles */
A(K_GetProfileInt) { return GetProfileIntA(STR(0), STR(1), (s16)a[2]); }
A(K_GetProfileString)
{
    if (!a[3])
        return 0;
    return GetProfileStringA(STR(0), STR(1), STR(2) ? STR(2) : "", PTR(3), (u16)a[4]);
}
A(K_WriteProfileString) { return WriteProfileStringA(STR(0), STR(1), STR(2)); }
static const char *ini_path(const char *f, char *buf)
{
    if (!f)
        return NULL;
    /* a bare name means the Windows directory; a relative path the current one */
    if (w16_strchr(f, '\\') || w16_strchr(f, ':'))
        return f;
    char w[MAX_PATH], s[MAX_PATH];
    sys_dirs(w, s);
    rtl_snprintf(buf, MAX_PATH, "%s\\%s", w, f);
    return buf;
}
A(K_GetPrivateProfileInt)
{
    char p[MAX_PATH];
    return GetPrivateProfileIntA(STR(0), STR(1), (s16)a[2], ini_path(STR(3), p));
}
A(K_GetPrivateProfileString)
{
    char p[MAX_PATH];
    if (!a[3])
        return 0;
    return GetPrivateProfileStringA(STR(0), STR(1), STR(2) ? STR(2) : "", PTR(3), (u16)a[4], ini_path(STR(5), p));
}
A(K_WritePrivateProfileString)
{
    char p[MAX_PATH];
    return WritePrivateProfileStringA(STR(0), STR(1), STR(2), ini_path(STR(3), p));
}
A(K_GetPrivateProfileSection)
{
    char p[MAX_PATH];
    return GetPrivateProfileSectionA(STR(0), PTR(1), (u16)a[2], ini_path(STR(3), p));
}
A(K_WritePrivateProfileSection)
{
    char p[MAX_PATH];
    return WritePrivateProfileSectionA(STR(0), STR(1), ini_path(STR(2), p));
}
A(K_GetProfileSection) { return GetProfileSectionA(STR(0), PTR(1), (u16)a[2]); }
A(K_WriteProfileSection) { return WriteProfileSectionA(STR(0), STR(1)); }
A(K_WriteOutProfiles) { return 0; }

/* ------------------------------------------------------------------ files */
A(K_lopen)
{
    const char *p = STR(0);
    if (!p)
        return 0xFFFF;
    int fd = dos_open(p, (u16)a[1] & 3, false, 0);
    return fd < 0 ? 0xFFFF : (u32)fd;
}
A(K_lcreat)
{
    const char *p = STR(0);
    if (!p)
        return 0xFFFF;
    int fd = dos_open(p, 2, true, (u16)a[1]);
    return fd < 0 ? 0xFFFF : (u32)fd;
}
A(K_lclose)
{
    if (!dos_handle((u16)a[0]))
        return 0xFFFF;
    dos_close((u16)a[0]);
    return 0;
}
static u32 xread(u16 fd, SEGPTR buf, u32 n)
{
    HANDLE h = dos_handle(fd);
    u8 *p = MapSL(buf);
    if (!h || (!p && n))
        return 0xFFFFFFFF;
    if (!n)
        return 0;
    /* stay inside the segment (huge buffers are contiguous in our heap) */
    DWORD got = 0;
    if (!ReadFile(h, p, n, &got, NULL))
        return 0xFFFFFFFF;
    return got;
}
static u32 xwrite(u16 fd, SEGPTR buf, u32 n)
{
    HANDLE h = dos_handle(fd);
    u8 *p = MapSL(buf);
    if (!h)
        return 0xFFFFFFFF;
    if (!n) {
        SetEndOfFile(h);
        return 0;
    }
    if (!p)
        return 0xFFFFFFFF;
    DWORD put = 0;
    if (!WriteFile(h, p, n, &put, NULL))
        return 0xFFFFFFFF;
    return put;
}
A(K_lread) { return (u16)xread((u16)a[0], a[1], (u16)a[2]); }
A(K_lwrite) { return (u16)xwrite((u16)a[0], a[1], (u16)a[2]); }
A(K_hread) { return xread((u16)a[0], a[1], a[2]); }
A(K_hwrite) { return xwrite((u16)a[0], a[1], a[2]); }
A(K_llseek)
{
    HANDLE h = dos_handle((u16)a[0]);
    if (!h)
        return 0xFFFFFFFF;
    DWORD r = SetFilePointer(h, (LONG)a[1], NULL, (s16)a[2] == 1 ? FILE_CURRENT : (s16)a[2] == 2 ? FILE_END : FILE_BEGIN);
    return r;
}

#define OF_READ_ 0x0000
#define OF_WRITE_ 0x0001
#define OF_READWRITE_ 0x0002
#define OF_PARSE_ 0x0100
#define OF_DELETE_ 0x0200
#define OF_VERIFY_ 0x0400
#define OF_CANCEL_ 0x0800
#define OF_CREATE_ 0x1000
#define OF_PROMPT_ 0x2000
#define OF_EXIST_ 0x4000
#define OF_REOPEN_ 0x8000

A(K_OpenFile)
{
    OFSTRUCT16 *of = PTR(1);
    u16 style = (u16)a[2];
    char path[MAX_PATH];
    const char *name = (style & OF_REOPEN_) && of ? of->szPathName : STR(0);
    if (!name || !of)
        return 0xFFFF;
    char norm[MAX_PATH];
    dos_path(name, norm);
    /* a bare name that does not exist here is searched for like a module */
    if (!(style & (OF_CREATE_ | OF_PARSE_)) && GetFileAttributesA(norm) == 0xFFFFFFFF && !w16_strchr(name, '\\') &&
        !w16_strchr(name, ':')) {
        char dirs[3][MAX_PATH];
        sys_dirs(dirs[0], dirs[1]);
        extern char w16_task_dir[MAX_PATH];
        w16_strncpy(dirs[2], w16_task_dir, MAX_PATH);
        for (int i = 0; i < 3; i++) {
            rtl_snprintf(path, sizeof path, "%s\\%s", dirs[i], name);
            if (GetFileAttributesA(path) != 0xFFFFFFFF) {
                w16_strncpy(norm, path, MAX_PATH);
                break;
            }
        }
    }
    GetFullPathNameA(norm, MAX_PATH, path, NULL);
    memset(of, 0, sizeof *of);
    of->cBytes = sizeof *of;
    of->fFixedDisk = 1;
    w16_strncpy(of->szPathName, path, sizeof of->szPathName);
    if (style & OF_PARSE_)
        return 0;
    if (style & OF_DELETE_) {
        if (!DeleteFileA(path)) {
            of->nErrCode = 2;
            return 0xFFFF;
        }
        return 1;
    }
    int fd = dos_open(path, style & 3, (style & OF_CREATE_) != 0, 0);
    if (fd < 0) {
        of->nErrCode = dos_errno();
        return 0xFFFF;
    }
    if (style & OF_EXIST_) {
        dos_close(fd);
        return 1;
    }
    return fd;
}
A(K_GetTempFileName)
{
    char *out = PTR(3);
    const char *prefix = STR(1);
    char dir[MAX_PATH];
    if (!GetTempPathA(sizeof dir, dir))
        w16_strcpy(dir, "C:\\");
    u16 unique = (u16)a[2];
    if (!unique)
        unique = (u16)(GetTickCount() & 0x7FFF) | 1;
    char pf[4] = { 0 };
    w16_strncpy(pf, prefix ? prefix : "TMP", 4);
    if (out)
        rtl_snprintf(out, 144, "%s~%s%04X.TMP", dir, pf, unique);
    if (out && !a[2]) {
        HANDLE h = CreateFileA(out, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
    return unique;
}
A(K_GetCurrentDirectory) { return GetCurrentDirectoryA(a[0], PTR(1)); }
A(K_SetCurrentDirectory) { return SetCurrentDirectoryA(STR(0)); }
A(K_GetFileAttributes) { return GetFileAttributesA(STR(0)); }
A(K_SetFileAttributes) { return SetFileAttributesA(STR(0), a[1]); }
A(K_SetHandleCount) { return (u16)a[0] < 20 ? 20 : a[0]; }
A(K_GetDiskFreeSpace)
{
    DWORD spc = 0, bps = 0, fc = 0, tc = 0;
    BOOL ok = GetDiskFreeSpaceA(STR(0), &spc, &bps, &fc, &tc);
    if (a[1]) *(u32 *)PTR(1) = spc;
    if (a[2]) *(u32 *)PTR(2) = bps;
    if (a[3]) *(u32 *)PTR(3) = fc;
    if (a[4]) *(u32 *)PTR(4) = tc;
    return ok;
}

/* DOS3Call and friends: the registers are the arguments */
A(K_DOS3Call)
{
    struct dosregs r;
    struct frame16 *f = c->f;
    r.eax = f->eax;
    r.ebx = f->ebx;
    r.ecx = f->ecx;
    r.edx = f->edx;
    r.esi = f->esi;
    r.edi = f->edi;
    r.ebp = f->ebp;
    r.ds = (u16)f->ds;
    r.es = (u16)f->es;
    r.flags = f->eflags & 0x41;
    int21(&r);
    f->eax = r.eax;
    f->ebx = r.ebx;
    f->ecx = r.ecx;
    f->edx = r.edx;
    f->esi = r.esi;
    f->edi = r.edi;
    f->ds = r.ds;
    f->es = r.es;
    f->eflags = (f->eflags & ~0x41u) | (r.flags & 0x41);
    return 0;
}
A(K_NetBIOSCall)
{
    AX(c) = (AX(c) & 0xFF00) | 0xFF;
    return 0;
}
A(K_GetSetKernelDOSProc) { return 0; }
A(K_GetTaskQueueDS) { DS(c) = 0; return 0; }
A(K_GetTaskQueueES) { ES(c) = 0; return 0; }

/* the real-mode memory selectors: dummy memory so reads do not fault */
static u16 rm_sel(u32 base)
{
    static u16 sels[16];
    static u8 *bda;
    int k = base >> 12;
    if (k >= 16)
        return 0;
    if (!sels[k]) {
        sels[k] = alloc_segment(0x10000, false, 0);
        if (base == 0x400 && !bda)
            bda = sel_lin(sels[k]);
        if (base == 0xF0000) {
            u8 *p = sel_lin(sels[k]);
            p[0xFFFE] = 0xFC;           /* AT model byte */
        }
    }
    return sels[k];
}
static u16 sel0040;
u8 *bios_data_area(void) { return sel0040 ? sel_lin(sel0040) : NULL; }
A(K_0040H)
{
    if (!sel0040) {
        sel0040 = alloc_segment(0x300, false, 0);
        u8 *p = sel_lin(sel0040);
        *(u16 *)(p + 0x10) = 0x4027;                /* equipment */
        *(u16 *)(p + 0x13) = 640;
        p[0x49] = 3;                                /* video mode */
        *(u16 *)(p + 0x4A) = 80;
        p[0x84] = 24;
    }
    return sel0040;
}
A(K_0000H) { return rm_sel(0); }
A(K_A000H) { return rm_sel(0xA000 << 4 >> 4 == 0xA000 ? 0 : 0) ? rm_sel(0x1000) : rm_sel(0x1000); }
A(K_B000H) { return rm_sel(0x2000); }
A(K_B800H) { return rm_sel(0x3000); }
A(K_C000H) { return rm_sel(0x4000); }
A(K_D000H) { return rm_sel(0x5000); }
A(K_E000H) { return rm_sel(0x6000); }
A(K_F000H) { return rm_sel(0xF0000 >> 4 >> 4 >> 4 == 0xF ? 0xF000 : 0xF000); }
A(K_ROMBIOS) { return rm_sel(0xF000); }

A(K_LogParamError) { return 0; }
A(K_LogError) { return 0; }

/* ------------------------------------------------------------------ the table */
static const struct api16 kernel_apis[] = {
    { 1, "FatalExit", "s", K_FatalExit },
    { 2, "ExitKernel", "w", K_Zero, AF_NOLOG },
    { 3, "GetVersion", "", K_GetVersion },
    { 4, "LocalInit", "www", K_LocalInit },
    { 5, "LocalAlloc", "ww", K_LocalAlloc },
    { 6, "LocalReAlloc", "www", K_LocalReAlloc },
    { 7, "LocalFree", "w", K_LocalFree },
    { 8, "LocalLock", "w", K_LocalLock },
    { 9, "LocalUnlock", "w", K_LocalUnlock },
    { 10, "LocalSize", "w", K_LocalSize },
    { 11, "LocalHandle", "w", K_LocalHandle },
    { 12, "LocalFlags", "w", K_LocalFlags },
    { 13, "LocalCompact", "w", K_LocalCompact },
    { 14, "LocalNotify", "l", K_LocalNotify },
    { 15, "GlobalAlloc", "wl", K_GlobalAlloc },
    { 16, "GlobalReAlloc", "wlw", K_GlobalReAlloc },
    { 17, "GlobalFree", "w", K_GlobalFree },
    { 18, "GlobalLock", "w", K_GlobalLock },
    { 19, "GlobalUnlock", "w", K_GlobalUnlock },
    { 20, "GlobalSize", "w", K_GlobalSize },
    { 21, "GlobalHandle", "w", K_GlobalHandle },
    { 22, "GlobalFlags", "w", K_GlobalFlags },
    { 23, "LockSegment", "w", K_LockSegment },
    { 24, "UnlockSegment", "w", K_UnlockSegment },
    { 25, "GlobalCompact", "l", K_GlobalCompact },
    { 26, "GlobalFreeAll", "w", K_Zero, AF_NOLOG },
    { 27, "GetModuleName", "wpw", K_GetModuleName },
    { 28, "GlobalMasterHandle", "", K_Zero, AF_NOLOG },
    { 29, "Yield", "", K_Yield },
    { 30, "WaitEvent", "w", K_Zero },
    { 31, "PostEvent", "w", K_Zero, AF_NOLOG },
    { 32, "SetPriority", "ws", K_Zero, AF_NOLOG },
    { 33, "LockCurrentTask", "s", K_Zero, AF_NOLOG },
    { 34, "SetTaskQueue", "ww", K_Zero, AF_NOLOG },
    { 35, "GetTaskQueue", "w", K_Zero, AF_NOLOG },
    { 36, "GetCurrentTask", "", K_GetCurrentTask },
    { 37, "GetCurrentPDB", "", K_GetCurrentPDB },
    { 38, "SetTaskSignalProc", "wl", K_Zero, AF_NOLOG },
    { 41, "EnableDos", "", K_Zero, AF_NOLOG },
    { 42, "DisableDos", "", K_Zero, AF_NOLOG },
    { 45, "LoadModule", "pP", K_LoadModule },
    { 46, "FreeModule", "w", K_FreeModule },
    { 47, "GetModuleHandle", "P", K_GetModuleHandle },
    { 48, "GetModuleUsage", "w", K_GetModuleUsage },
    { 49, "GetModuleFileName", "wps", K_GetModuleFileName },
    { 50, "GetProcAddress", "wP", K_GetProcAddress },
    { 51, "MakeProcInstance", "Pw", K_MakeProcInstance },
    { 52, "FreeProcInstance", "P", K_FreeProcInstance },
    { 54, "GetInstanceData", "www", K_GetInstanceData },
    { 55, "Catch", "p", K_Catch },
    { 56, "Throw", "ps", K_Throw },
    { 57, "GetProfileInt", "pps", K_GetProfileInt },
    { 58, "GetProfileString", "pppps", K_GetProfileString },
    { 59, "WriteProfileString", "ppp", K_WriteProfileString },
    { 60, "FindResource", "wPP", K_FindResource },
    { 61, "LoadResource", "ww", K_LoadResource },
    { 62, "LockResource", "w", K_LockResource },
    { 63, "FreeResource", "w", K_FreeResource },
    { 64, "AccessResource", "ww", K_AccessResource },
    { 65, "SizeofResource", "ww", K_SizeofResource },
    { 66, "AllocResource", "wwl", K_AllocResource },
    { 67, "SetResourceHandler", "wPP", K_SetResourceHandler },
    { 68, "InitAtomTable", "s", K_InitAtomTable },
    { 69, "FindAtom", "P", K_FindAtom },
    { 70, "AddAtom", "P", K_AddAtom },
    { 71, "DeleteAtom", "w", K_DeleteAtom },
    { 72, "GetAtomName", "wps", K_GetAtomName },
    { 73, "GetAtomHandle", "w", K_GetAtomHandle },
    { 74, "OpenFile", "ppw", K_OpenFile },
    { 81, "_lclose", "w", K_lclose },
    { 82, "_lread", "wPw", K_lread },
    { 83, "_lcreat", "ps", K_lcreat },
    { 84, "_llseek", "wls", K_llseek },
    { 85, "_lopen", "ps", K_lopen },
    { 86, "_lwrite", "wPw", K_lwrite },
    { 87, "lstrcmp", "pp", K_lstrcmp },
    { 88, "lstrcpy", "Pp", K_lstrcpy },
    { 89, "lstrcat", "Pp", K_lstrcat },
    { 90, "lstrlen", "p", K_lstrlen },
    { 91, "InitTask", "", K_InitTask, AF_REGS },
    { 92, "GetTempDrive", "w", K_GetTempDrive },
    { 93, "GetCodeHandle", "P", K_GetCodeHandle },
    { 94, "DefineHandleTable", "w", K_True, AF_NOLOG },
    { 95, "LoadLibrary", "p", K_LoadLibrary },
    { 96, "FreeLibrary", "w", K_FreeLibrary },
    { 97, "GetTempFileName", "wpwp", K_GetTempFileName },
    { 98, "GetLastDiskChange", "", K_Zero, AF_NOLOG },
    { 99, "GetLPErrMode", "", K_Zero, AF_NOLOG },
    { 100, "ValidateCodeSegments", "", K_Zero, AF_NOLOG },
    { 101, "NoHookDosCall", "", K_DOS3Call, AF_REGS },
    { 102, "DOS3Call", "", K_DOS3Call, AF_REGS },
    { 103, "NetBIOSCall", "", K_NetBIOSCall, AF_REGS },
    { 104, "GetCodeInfo", "Pp", K_GetCodeInfo },
    { 105, "GetExeVersion", "", K_GetExeVersion },
    { 106, "SetSwapAreaSize", "w", K_Zero, AF_NOLOG },
    { 107, "SetErrorMode", "w", K_SetErrorMode },
    { 108, "SwitchStackTo", "www", K_Zero },
    { 109, "SwitchStackBack", "", K_Zero },
    { 110, "PatchCodeHandle", "w", K_Zero, AF_NOLOG },
    { 111, "GlobalWire", "w", K_GlobalWire },
    { 112, "GlobalUnWire", "w", K_GlobalUnWire },
    { 113, "__AHSHIFT", NULL, K_AHSHIFT, AF_VAR },
    { 114, "__AHINCR", NULL, K_AHINCR, AF_VAR },
    { 115, "OutputDebugString", "p", K_OutputDebugString },
    { 117, "OldYield", "", K_Yield },
    { 118, "GetTaskQueueDS", "", K_GetTaskQueueDS, AF_REGS },
    { 119, "GetTaskQueueES", "", K_GetTaskQueueES, AF_REGS },
    { 121, "LocalShrink", "ww", K_LocalShrink },
    { 122, "IsTaskLocked", "", K_Zero, AF_NOLOG },
    { 124, "EnableKernel", "", K_Zero, AF_NOLOG },
    { 125, "DisableKernel", "", K_Zero, AF_NOLOG },
    { 127, "GetPrivateProfileInt", "ppsp", K_GetPrivateProfileInt },
    { 128, "GetPrivateProfileString", "ppppsp", K_GetPrivateProfileString },
    { 129, "WritePrivateProfileString", "pppp", K_WritePrivateProfileString },
    { 131, "GetDOSEnvironment", "", K_GetDOSEnvironment },
    { 132, "GetWinFlags", "", K_GetWinFlags },
    { 133, "GetExePtr", "w", K_GetExePtr },
    { 134, "GetWindowsDirectory", "pw", K_GetWindowsDirectory },
    { 135, "GetSystemDirectory", "pw", K_GetSystemDirectory },
    { 136, "GetDriveType", "s", K_GetDriveType },
    { 137, "FatalAppExit", "wp", K_FatalAppExit },
    { 138, "GetHeapSpaces", "w", K_GetHeapSpaces },
    { 139, "DoSignal", "", K_Zero, AF_NOLOG },
    { 140, "SetSigHandler", "PPpww", K_Zero, AF_NOLOG },
    { 150, "DirectedYield", "w", K_Yield },
    { 152, "GetNumTasks", "", K_GetNumTasks },
    { 154, "GlobalNotify", "P", K_GlobalNotify },
    { 155, "GetTaskDS", "", K_GetTaskDS },
    { 156, "LimitEMSPages", "l", K_Zero, AF_NOLOG },
    { 157, "GetCurPID", "l", K_Zero, AF_NOLOG },
    { 158, "IsWinOldApTask", "w", K_Zero, AF_NOLOG },
    { 159, "GlobalHandleNoRIP", "w", K_GlobalHandle },
    { 161, "LocalCountFree", "", K_LocalCountFree },
    { 162, "LocalHeapSize", "", K_LocalHeapSize },
    { 163, "GlobalLRUOldest", "w", K_GlobalHandle },
    { 164, "GlobalLRUNewest", "w", K_GlobalHandle },
    { 166, "WinExec", "pw", K_WinExec },
    { 167, "GetExpWinVer", "w", K_GetExpWinVer },
    { 169, "GetFreeSpace", "w", K_GetFreeSpace },
    { 170, "AllocCStoDSAlias", "w", K_AllocCStoDSAlias },
    { 171, "AllocDStoCSAlias", "w", K_AllocDStoCSAlias },
    { 172, "AllocAlias", "w", K_AllocAlias },
    { 173, "__ROMBIOS", NULL, K_ROMBIOS, AF_VAR },
    { 174, "__A000H", NULL, K_A000H, AF_VAR },
    { 175, "AllocSelector", "w", K_AllocSelector },
    { 176, "FreeSelector", "w", K_FreeSelector },
    { 177, "PrestoChangoSelector", "ww", K_PrestoChangoSelector },
    { 178, "__WINFLAGS", NULL, K_WINFLAGS, AF_VAR },
    { 179, "__D000H", NULL, K_D000H, AF_VAR },
    { 180, "LongPtrAdd", "ll", K_LongPtrAdd },
    { 181, "__B000H", NULL, K_B000H, AF_VAR },
    { 182, "__B800H", NULL, K_B800H, AF_VAR },
    { 183, "__0000H", NULL, K_0000H, AF_VAR },
    { 184, "GlobalDOSAlloc", "l", K_GlobalDOSAlloc },
    { 185, "GlobalDOSFree", "w", K_GlobalDOSFree },
    { 186, "GetSelectorBase", "w", K_GetSelectorBase },
    { 187, "SetSelectorBase", "wl", K_SetSelectorBase },
    { 188, "GetSelectorLimit", "w", K_GetSelectorLimit },
    { 189, "SetSelectorLimit", "wl", K_SetSelectorLimit },
    { 190, "__E000H", NULL, K_E000H, AF_VAR },
    { 191, "GlobalPageLock", "w", K_GlobalPageLock },
    { 192, "GlobalPageUnlock", "w", K_GlobalPageUnlock },
    { 193, "__0040H", NULL, K_0040H, AF_VAR },
    { 194, "__F000H", NULL, K_F000H, AF_VAR },
    { 195, "__C000H", NULL, K_C000H, AF_VAR },
    { 196, "SelectorAccessRights", "www", K_SelectorAccessRights },
    { 197, "GlobalFix", "w", K_GlobalFix },
    { 198, "GlobalUnfix", "w", K_GlobalUnfix },
    { 199, "SetHandleCount", "w", K_SetHandleCount },
    { 200, "ValidateFreeSpaces", "", K_Zero, AF_NOLOG },
    { 203, "DebugBreak", "", K_DebugBreak },
    { 206, "AllocSelectorArray", "w", K_AllocSelectorArray },
    { 207, "IsDBCSLeadByte", "w", K_IsDBCSLeadByte },
    { 310, "LocalHandleDelta", "w", K_LocalHandleDelta },
    { 311, "GetSetKernelDOSProc", "P", K_GetSetKernelDOSProc },
    { 315, "WriteOutProfiles", "", K_WriteOutProfiles },
    { 316, "GetFreeMemInfo", "", K_Zero, AF_NOLOG },
    { 318, "FatalExitHook", "P", K_Zero, AF_NOLOG },
    { 319, "FlushCachedFileHandle", "w", K_Zero, AF_NOLOG },
    { 320, "IsTask", "w", K_IsTask },
    { 323, "IsRomModule", "w", K_Zero, AF_NOLOG },
    { 324, "LogError", "wP", K_LogError },
    { 325, "LogParamError", "wPP", K_LogParamError },
    { 326, "IsRomFile", "w", K_Zero, AF_NOLOG },
    { 334, "IsBadReadPtr", "Pw", K_IsBadReadPtr },
    { 335, "IsBadWritePtr", "Pw", K_IsBadWritePtr },
    { 336, "IsBadCodePtr", "P", K_IsBadCodePtr },
    { 337, "IsBadStringPtr", "Pw", K_IsBadStringPtr },
    { 338, "HasGPHandler", "P", K_Zero, AF_NOLOG },
    { 339, "DiagQuery", "", K_Zero, AF_NOLOG },
    { 340, "DiagOutput", "p", K_Zero, AF_NOLOG },
    { 341, "ToolHelpHook", "P", K_Zero, AF_NOLOG },
    { 345, "IsSharedSelector", "w", K_Zero, AF_NOLOG },
    { 346, "IsBadHugeReadPtr", "Pl", K_IsBadHugeReadPtr },
    { 347, "IsBadHugeWritePtr", "Pl", K_IsBadHugeReadPtr },
    { 349, "_hread", "wPl", K_hread },
    { 350, "_hwrite", "wPl", K_hwrite },
    { 352, "lstrcatn", "Pps", K_lstrcatn },
    { 353, "lstrcpyn", "Pps", K_lstrcpyn },
    { 354, "GetAppCompatFlags", "w", K_Zero, AF_NOLOG },
    { 355, "GetWinDebugInfo", "Pw", K_Zero, AF_NOLOG },
    { 356, "SetWinDebugInfo", "P", K_Zero, AF_NOLOG },
    { 357, "MapSL", "l", K_MapSL },
    { 358, "MapLS", "l", K_MapLS },
    { 359, "UnMapLS", "l", K_UnMapLS },
    { 403, "FarSetOwner", "ww", K_Zero, AF_NOLOG },
    { 404, "FarGetOwner", "w", K_Zero, AF_NOLOG },
    { 411, "GetCurrentDirectory", "lp", K_GetCurrentDirectory },
    { 412, "SetCurrentDirectory", "p", K_SetCurrentDirectory },
    { 416, "WritePrivateProfileSection", "ppp", K_WritePrivateProfileSection },
    { 417, "WriteProfileSection", "pp", K_WriteProfileSection },
    { 418, "GetPrivateProfileSection", "ppwp", K_GetPrivateProfileSection },
    { 419, "GetProfileSection", "ppw", K_GetProfileSection },
    { 420, "GetFileAttributes", "p", K_GetFileAttributes },
    { 421, "SetFileAttributes", "pl", K_SetFileAttributes },
    { 422, "GetDiskFreeSpace", "ppppp", K_GetDiskFreeSpace },
};

const struct api16 *kernel_table(int *n)
{
    *n = sizeof kernel_apis / sizeof kernel_apis[0];
    return kernel_apis;
}
