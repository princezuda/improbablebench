/* Shell links (.LNK): CLSID_ShellLink with IShellLinkA/W and IPersistFile,
 * which is how installers create Start Menu shortcuts, and the writer used by
 * SHAddToRecentDocs. The file layout is the documented shell link binary
 * format: a 0x4C-byte header, LinkInfo (volume + local base path) and the
 * counted string blocks. */
#include "sh.h"
#include <stddef.h>

#define LF_IDLIST 0x01
#define LF_LINKINFO 0x02
#define LF_NAME 0x04
#define LF_RELPATH 0x08
#define LF_WORKDIR 0x10
#define LF_ARGS 0x20
#define LF_ICON 0x40
#define LF_UNICODE 0x80

typedef struct {
    IShellLinkA sla;
    IShellLinkW slw;
    IPersistFile pf;
    LONG refs;
    char path[MAX_PATH], args[MAX_PATH * 2], dir[MAX_PATH], desc[MAX_PATH], icon[MAX_PATH], relpath[MAX_PATH];
    char curfile[MAX_PATH];
    int icon_index, show;
    WORD hotkey;
    BOOL dirty;
} LINK;

#define FROM_A(p) ((LINK *)((char *)(p)-offsetof(LINK, sla)))
#define FROM_W(p) ((LINK *)((char *)(p)-offsetof(LINK, slw)))
#define FROM_PF(p) ((LINK *)((char *)(p)-offsetof(LINK, pf)))

static const GUID clsid_shelllink = { 0x00021401, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

/* ------------------------------------------------------------------ file format */
typedef struct {
    BYTE *b;
    DWORD n, cap;
} OUTBUF;
static void ob_put(OUTBUF *o, const void *d, DWORD n)
{
    if (o->n + n > o->cap) {
        DWORD cap = (o->n + n) * 2 + 256;
        BYTE *nb = sh_alloc(cap);
        if (!nb)
            return;
        if (o->b) {
            memcpy(nb, o->b, o->n);
            sh_free(o->b);
        }
        o->b = nb;
        o->cap = cap;
    }
    memcpy(o->b + o->n, d, n);
    o->n += n;
}
static void ob_dword(OUTBUF *o, DWORD v) { ob_put(o, &v, 4); }
static void ob_str(OUTBUF *o, const char *s)
{
    WORD n = (WORD)lstrlenA(s);
    ob_put(o, &n, 2);
    ob_put(o, s, n);
}

static BOOL link_save(LINK *l, LPCSTR file)
{
    OUTBUF o = { 0 };
    WIN32_FIND_DATAA fd;
    memset(&fd, 0, sizeof fd);
    HANDLE fh = l->path[0] ? FindFirstFileA(l->path, &fd) : INVALID_HANDLE_VALUE;
    if (fh != INVALID_HANDLE_VALUE)
        FindClose(fh);
    DWORD flags = 0;
    if (l->path[0])
        flags |= LF_LINKINFO;
    if (l->desc[0])
        flags |= LF_NAME;
    if (l->relpath[0])
        flags |= LF_RELPATH;
    if (l->dir[0])
        flags |= LF_WORKDIR;
    if (l->args[0])
        flags |= LF_ARGS;
    if (l->icon[0])
        flags |= LF_ICON;
    ob_dword(&o, 0x4C);
    ob_put(&o, &clsid_shelllink, 16);
    ob_dword(&o, flags);
    ob_dword(&o, fd.dwFileAttributes);
    ob_put(&o, &fd.ftCreationTime, 8);
    ob_put(&o, &fd.ftLastAccessTime, 8);
    ob_put(&o, &fd.ftLastWriteTime, 8);
    ob_dword(&o, fd.nFileSizeLow);
    ob_dword(&o, (DWORD)l->icon_index);
    ob_dword(&o, l->show ? l->show : SW_SHOWNORMAL);
    WORD hk = l->hotkey, z16 = 0;
    ob_put(&o, &hk, 2);
    ob_put(&o, &z16, 2);
    ob_dword(&o, 0);
    ob_dword(&o, 0);
    if (flags & LF_LINKINFO) {
        char root[4] = { l->path[0], ':', '\\', 0 }, label[64] = "";
        DWORD serial = 0;
        GetVolumeInformationA(root, label, sizeof label, &serial, NULL, NULL, NULL, 0);
        DWORD vlen = 16 + lstrlenA(label) + 1;
        DWORD base_off = 0x1C + vlen;
        DWORD suffix_off = base_off + lstrlenA(l->path) + 1;
        DWORD total = suffix_off + 1;
        ob_dword(&o, total);
        ob_dword(&o, 0x1C);
        ob_dword(&o, 1); /* VolumeIDAndLocalBasePath */
        ob_dword(&o, 0x1C);
        ob_dword(&o, base_off);
        ob_dword(&o, 0);
        ob_dword(&o, suffix_off);
        ob_dword(&o, vlen);
        ob_dword(&o, GetDriveTypeA(root));
        ob_dword(&o, serial);
        ob_dword(&o, 0x10);
        ob_put(&o, label, lstrlenA(label) + 1);
        ob_put(&o, l->path, lstrlenA(l->path) + 1);
        ob_put(&o, "", 1);
    }
    if (flags & LF_NAME)
        ob_str(&o, l->desc);
    if (flags & LF_RELPATH)
        ob_str(&o, l->relpath);
    if (flags & LF_WORKDIR)
        ob_str(&o, l->dir);
    if (flags & LF_ARGS)
        ob_str(&o, l->args);
    if (flags & LF_ICON)
        ob_str(&o, l->icon);
    ob_dword(&o, 0); /* terminal extra-data block */
    if (!o.b)
        return FALSE;
    HANDLE h = CreateFileA(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    BOOL ok = FALSE;
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w;
        ok = WriteFile(h, o.b, o.n, &w, NULL) && w == o.n;
        CloseHandle(h);
    }
    sh_free(o.b);
    return ok;
}

static BOOL rd_str(const BYTE *b, DWORD n, DWORD *pos, BOOL uni, char *out, int max)
{
    if (*pos + 2 > n)
        return FALSE;
    WORD cnt = *(const WORD *)(b + *pos);
    *pos += 2;
    DWORD bytes = cnt * (uni ? 2 : 1);
    if (*pos + bytes > n)
        return FALSE;
    if (uni) {
        int k = WideCharToMultiByte(CP_ACP, 0, (LPCWSTR)(b + *pos), cnt, out, max - 1, NULL, NULL);
        out[k] = 0;
    } else {
        int k = cnt < max - 1 ? cnt : max - 1;
        memcpy(out, b + *pos, k);
        out[k] = 0;
    }
    *pos += bytes;
    return TRUE;
}

static BOOL link_load(LINK *l, LPCSTR file)
{
    HANDLE h = CreateFileA(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD n = GetFileSize(h, NULL), got = 0;
    BYTE *b = (n >= 0x4C && n < 1024 * 1024) ? sh_alloc(n) : NULL;
    BOOL ok = b && ReadFile(h, b, n, &got, NULL) && got == n;
    CloseHandle(h);
    if (!ok || *(DWORD *)b != 0x4C || memcmp(b + 4, &clsid_shelllink, 16)) {
        sh_free(b);
        return FALSE;
    }
    DWORD flags = *(DWORD *)(b + 20);
    l->icon_index = *(int *)(b + 56);
    l->show = *(int *)(b + 60);
    l->hotkey = *(WORD *)(b + 64);
    l->path[0] = l->args[0] = l->dir[0] = l->desc[0] = l->icon[0] = l->relpath[0] = 0;
    DWORD pos = 0x4C;
    if (flags & LF_IDLIST) {
        if (pos + 2 > n)
            goto bad;
        WORD sz = *(WORD *)(b + pos);
        pos += 2;
        LPCITEMIDLIST pidl = (LPCITEMIDLIST)(b + pos);
        char p[MAX_PATH];
        if (pos + sz <= n && pidl_to_path(pidl, p))
            lstrcpyA(l->path, p);
        pos += sz;
    }
    if (flags & LF_LINKINFO) {
        if (pos + 0x1C > n)
            goto bad;
        DWORD size = *(DWORD *)(b + pos), lflags = *(DWORD *)(b + pos + 8);
        DWORD base = *(DWORD *)(b + pos + 16), suffix = *(DWORD *)(b + pos + 24);
        if (size < 0x1C || pos + size > n)
            goto bad;
        if ((lflags & 1) && base && base < size) {
            char p[MAX_PATH];
            lstrcpynA(p, (const char *)b + pos + base, MAX_PATH);
            if (suffix && suffix < size && b[pos + suffix]) {
                int l0 = lstrlenA(p);
                if (l0 && p[l0 - 1] != '\\')
                    lstrcatA(p, "\\");
                lstrcatA(p, (const char *)b + pos + suffix);
            }
            lstrcpyA(l->path, p);
        }
        pos += size;
    }
    BOOL uni = (flags & LF_UNICODE) != 0;
    if ((flags & LF_NAME) && !rd_str(b, n, &pos, uni, l->desc, MAX_PATH))
        goto bad;
    if ((flags & LF_RELPATH) && !rd_str(b, n, &pos, uni, l->relpath, MAX_PATH))
        goto bad;
    if ((flags & LF_WORKDIR) && !rd_str(b, n, &pos, uni, l->dir, MAX_PATH))
        goto bad;
    if ((flags & LF_ARGS) && !rd_str(b, n, &pos, uni, l->args, sizeof l->args))
        goto bad;
    if ((flags & LF_ICON) && !rd_str(b, n, &pos, uni, l->icon, MAX_PATH))
        goto bad;
    if (!l->path[0] && l->relpath[0]) {
        char dir[MAX_PATH];
        lstrcpynA(dir, file, MAX_PATH);
        PathRemoveFileSpecA(dir);
        PathCombineA(l->path, dir, l->relpath);
    }
    sh_free(b);
    return TRUE;
bad:
    sh_free(b);
    return FALSE;
}

BOOL shelllink_write(LPCSTR lnk, LPCSTR target, LPCSTR args, LPCSTR dir, LPCSTR desc)
{
    LINK l;
    memset(&l, 0, sizeof l);
    lstrcpynA(l.path, target, MAX_PATH);
    if (args)
        lstrcpynA(l.args, args, sizeof l.args);
    if (dir)
        lstrcpynA(l.dir, dir, MAX_PATH);
    if (desc)
        lstrcpynA(l.desc, desc, MAX_PATH);
    return link_save(&l, lnk);
}

/* ------------------------------------------------------------------ IUnknown */
static HRESULT link_qi(LINK *l, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IShellLinkA))
        *out = &l->sla;
    else if (IsEqualIID(riid, &IID_IShellLinkW))
        *out = &l->slw;
    else if (IsEqualIID(riid, &IID_IPersistFile) || IsEqualIID(riid, &IID_IPersist))
        *out = &l->pf;
    else {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&l->refs);
    return S_OK;
}
static ULONG link_release(LINK *l)
{
    LONG r = InterlockedDecrement(&l->refs);
    if (!r)
        sh_free(l);
    return r;
}

/* ------------------------------------------------------------------ IShellLinkA */
static HRESULT WINAPI la_qi(IShellLinkA *s, REFIID riid, void **out) { return link_qi(FROM_A(s), riid, out); }
static ULONG WINAPI la_addref(IShellLinkA *s) { return InterlockedIncrement(&FROM_A(s)->refs); }
static ULONG WINAPI la_release(IShellLinkA *s) { return link_release(FROM_A(s)); }
static HRESULT WINAPI la_getpath(IShellLinkA *s, LPSTR out, int n, WIN32_FIND_DATAA *fd, DWORD flags)
{
    LINK *l = FROM_A(s);
    if (!out || n <= 0)
        return E_INVALIDARG;
    lstrcpynA(out, l->path, n);
    if (fd) {
        memset(fd, 0, sizeof *fd);
        HANDLE h = l->path[0] ? FindFirstFileA(l->path, fd) : INVALID_HANDLE_VALUE;
        if (h != INVALID_HANDLE_VALUE)
            FindClose(h);
        else
            lstrcpynA(fd->cFileName, PathFindFileNameA(l->path), MAX_PATH);
    }
    if ((flags & SLGP_SHORTPATH) && l->path[0])
        GetShortPathNameA(l->path, out, n);
    return l->path[0] ? S_OK : S_FALSE;
}
static HRESULT WINAPI la_getidlist(IShellLinkA *s, LPITEMIDLIST *out)
{
    LINK *l = FROM_A(s);
    *out = l->path[0] ? pidl_from_path(l->path) : NULL;
    return *out ? S_OK : S_FALSE;
}
static HRESULT WINAPI la_setidlist(IShellLinkA *s, LPCITEMIDLIST p)
{
    LINK *l = FROM_A(s);
    char path[MAX_PATH];
    if (!pidl_to_path(p, path))
        return E_INVALIDARG;
    lstrcpyA(l->path, path);
    l->dirty = TRUE;
    return S_OK;
}
static HRESULT WINAPI la_getdesc(IShellLinkA *s, LPSTR out, int n)
{
    lstrcpynA(out, FROM_A(s)->desc, n);
    return S_OK;
}
static HRESULT WINAPI la_setdesc(IShellLinkA *s, LPCSTR v)
{
    lstrcpynA(FROM_A(s)->desc, v ? v : "", MAX_PATH);
    FROM_A(s)->dirty = TRUE;
    return S_OK;
}
static HRESULT WINAPI la_getdir(IShellLinkA *s, LPSTR out, int n)
{
    lstrcpynA(out, FROM_A(s)->dir, n);
    return S_OK;
}
static HRESULT WINAPI la_setdir(IShellLinkA *s, LPCSTR v)
{
    lstrcpynA(FROM_A(s)->dir, v ? v : "", MAX_PATH);
    FROM_A(s)->dirty = TRUE;
    return S_OK;
}
static HRESULT WINAPI la_getargs(IShellLinkA *s, LPSTR out, int n)
{
    lstrcpynA(out, FROM_A(s)->args, n);
    return S_OK;
}
static HRESULT WINAPI la_setargs(IShellLinkA *s, LPCSTR v)
{
    lstrcpynA(FROM_A(s)->args, v ? v : "", sizeof FROM_A(s)->args);
    FROM_A(s)->dirty = TRUE;
    return S_OK;
}
static HRESULT WINAPI la_gethotkey(IShellLinkA *s, WORD *hk)
{
    *hk = FROM_A(s)->hotkey;
    return S_OK;
}
static HRESULT WINAPI la_sethotkey(IShellLinkA *s, WORD hk)
{
    FROM_A(s)->hotkey = hk;
    FROM_A(s)->dirty = TRUE;
    return S_OK;
}
static HRESULT WINAPI la_getshow(IShellLinkA *s, int *show)
{
    *show = FROM_A(s)->show ? FROM_A(s)->show : SW_SHOWNORMAL;
    return S_OK;
}
static HRESULT WINAPI la_setshow(IShellLinkA *s, int show)
{
    FROM_A(s)->show = show;
    FROM_A(s)->dirty = TRUE;
    return S_OK;
}
static HRESULT WINAPI la_geticon(IShellLinkA *s, LPSTR out, int n, int *idx)
{
    lstrcpynA(out, FROM_A(s)->icon, n);
    *idx = FROM_A(s)->icon_index;
    return S_OK;
}
static HRESULT WINAPI la_seticon(IShellLinkA *s, LPCSTR v, int idx)
{
    lstrcpynA(FROM_A(s)->icon, v ? v : "", MAX_PATH);
    FROM_A(s)->icon_index = idx;
    FROM_A(s)->dirty = TRUE;
    return S_OK;
}
static HRESULT WINAPI la_setrel(IShellLinkA *s, LPCSTR v, DWORD r)
{
    lstrcpynA(FROM_A(s)->relpath, v ? v : "", MAX_PATH);
    return S_OK;
}
static HRESULT WINAPI la_resolve(IShellLinkA *s, HWND h, DWORD flags)
{
    LINK *l = FROM_A(s);
    return (!l->path[0] || GetFileAttributesA(l->path) != INVALID_FILE_ATTRIBUTES || PathIsURLA(l->path)) ? S_OK : S_FALSE;
}
static HRESULT WINAPI la_setpath(IShellLinkA *s, LPCSTR v)
{
    LINK *l = FROM_A(s);
    char tmp[MAX_PATH];
    if (!v)
        return E_INVALIDARG;
    lstrcpynA(tmp, v, MAX_PATH);
    PathUnquoteSpacesA(tmp);
    if (!PathIsURLA(tmp) || tmp[1] == ':') {
        char full[MAX_PATH];
        if (tmp[0] && GetFullPathNameA(tmp, MAX_PATH, full, NULL))
            lstrcpyA(tmp, full);
    }
    lstrcpyA(l->path, tmp);
    l->dirty = TRUE;
    return S_OK;
}

static IShellLinkAVtbl la_vtbl = { la_qi,      la_addref, la_release,  la_getpath,  la_getidlist, la_setidlist,
                                   la_getdesc, la_setdesc, la_getdir,  la_setdir,   la_getargs,   la_setargs,
                                   la_gethotkey, la_sethotkey, la_getshow, la_setshow, la_geticon, la_seticon,
                                   la_setrel,  la_resolve, la_setpath };

/* ------------------------------------------------------------------ IShellLinkW */
#define A_OF(s) (&FROM_W(s)->sla)
static HRESULT wret(HRESULT hr, const char *a, LPWSTR out, int n)
{
    if (out && n > 0)
        sh_a2w(a, out, n);
    return hr;
}
static HRESULT WINAPI lw_qi(IShellLinkW *s, REFIID riid, void **out) { return link_qi(FROM_W(s), riid, out); }
static ULONG WINAPI lw_addref(IShellLinkW *s) { return InterlockedIncrement(&FROM_W(s)->refs); }
static ULONG WINAPI lw_release(IShellLinkW *s) { return link_release(FROM_W(s)); }
static HRESULT WINAPI lw_getpath(IShellLinkW *s, LPWSTR out, int n, WIN32_FIND_DATAW *fd, DWORD flags)
{
    char a[MAX_PATH];
    WIN32_FIND_DATAA fa;
    HRESULT hr = la_getpath(A_OF(s), a, MAX_PATH, fd ? &fa : NULL, flags);
    if (fd) {
        memset(fd, 0, sizeof *fd);
        fd->dwFileAttributes = fa.dwFileAttributes;
        fd->ftCreationTime = fa.ftCreationTime;
        fd->ftLastAccessTime = fa.ftLastAccessTime;
        fd->ftLastWriteTime = fa.ftLastWriteTime;
        fd->nFileSizeLow = fa.nFileSizeLow;
        sh_a2w(fa.cFileName, fd->cFileName, MAX_PATH);
    }
    return wret(hr, a, out, n);
}
static HRESULT WINAPI lw_getidlist(IShellLinkW *s, LPITEMIDLIST *out) { return la_getidlist(A_OF(s), out); }
static HRESULT WINAPI lw_setidlist(IShellLinkW *s, LPCITEMIDLIST p) { return la_setidlist(A_OF(s), p); }
static HRESULT WINAPI lw_getdesc(IShellLinkW *s, LPWSTR out, int n) { return wret(S_OK, FROM_W(s)->desc, out, n); }
static HRESULT WINAPI lw_setdesc(IShellLinkW *s, LPCWSTR v)
{
    char a[MAX_PATH];
    return la_setdesc(A_OF(s), sh_w2a(v, a, MAX_PATH));
}
static HRESULT WINAPI lw_getdir(IShellLinkW *s, LPWSTR out, int n) { return wret(S_OK, FROM_W(s)->dir, out, n); }
static HRESULT WINAPI lw_setdir(IShellLinkW *s, LPCWSTR v)
{
    char a[MAX_PATH];
    return la_setdir(A_OF(s), sh_w2a(v, a, MAX_PATH));
}
static HRESULT WINAPI lw_getargs(IShellLinkW *s, LPWSTR out, int n) { return wret(S_OK, FROM_W(s)->args, out, n); }
static HRESULT WINAPI lw_setargs(IShellLinkW *s, LPCWSTR v)
{
    char a[MAX_PATH * 2];
    return la_setargs(A_OF(s), sh_w2a(v, a, sizeof a));
}
static HRESULT WINAPI lw_gethotkey(IShellLinkW *s, WORD *hk) { return la_gethotkey(A_OF(s), hk); }
static HRESULT WINAPI lw_sethotkey(IShellLinkW *s, WORD hk) { return la_sethotkey(A_OF(s), hk); }
static HRESULT WINAPI lw_getshow(IShellLinkW *s, int *show) { return la_getshow(A_OF(s), show); }
static HRESULT WINAPI lw_setshow(IShellLinkW *s, int show) { return la_setshow(A_OF(s), show); }
static HRESULT WINAPI lw_geticon(IShellLinkW *s, LPWSTR out, int n, int *idx)
{
    *idx = FROM_W(s)->icon_index;
    return wret(S_OK, FROM_W(s)->icon, out, n);
}
static HRESULT WINAPI lw_seticon(IShellLinkW *s, LPCWSTR v, int idx)
{
    char a[MAX_PATH];
    return la_seticon(A_OF(s), sh_w2a(v, a, MAX_PATH), idx);
}
static HRESULT WINAPI lw_setrel(IShellLinkW *s, LPCWSTR v, DWORD r)
{
    char a[MAX_PATH];
    return la_setrel(A_OF(s), sh_w2a(v, a, MAX_PATH), r);
}
static HRESULT WINAPI lw_resolve(IShellLinkW *s, HWND h, DWORD flags) { return la_resolve(A_OF(s), h, flags); }
static HRESULT WINAPI lw_setpath(IShellLinkW *s, LPCWSTR v)
{
    char a[MAX_PATH];
    return la_setpath(A_OF(s), sh_w2a(v, a, MAX_PATH));
}
static IShellLinkWVtbl lw_vtbl = { lw_qi,      lw_addref,  lw_release, lw_getpath,  lw_getidlist, lw_setidlist,
                                   lw_getdesc, lw_setdesc, lw_getdir,  lw_setdir,   lw_getargs,   lw_setargs,
                                   lw_gethotkey, lw_sethotkey, lw_getshow, lw_setshow, lw_geticon, lw_seticon,
                                   lw_setrel,  lw_resolve, lw_setpath };

/* ------------------------------------------------------------------ IPersistFile */
static HRESULT WINAPI pf_qi(IPersistFile *s, REFIID riid, void **out) { return link_qi(FROM_PF(s), riid, out); }
static ULONG WINAPI pf_addref(IPersistFile *s) { return InterlockedIncrement(&FROM_PF(s)->refs); }
static ULONG WINAPI pf_release(IPersistFile *s) { return link_release(FROM_PF(s)); }
static HRESULT WINAPI pf_classid(IPersistFile *s, CLSID *c)
{
    *c = clsid_shelllink;
    return S_OK;
}
static HRESULT WINAPI pf_isdirty(IPersistFile *s) { return FROM_PF(s)->dirty ? S_OK : S_FALSE; }
static HRESULT WINAPI pf_load(IPersistFile *s, LPCOLESTR name, DWORD mode)
{
    char a[MAX_PATH];
    LINK *l = FROM_PF(s);
    if (!name)
        return E_INVALIDARG;
    sh_w2a(name, a, MAX_PATH);
    if (GetFileAttributesA(a) == INVALID_FILE_ATTRIBUTES)
        return STG_E_FILENOTFOUND;
    if (!link_load(l, a))
        return E_FAIL;
    lstrcpyA(l->curfile, a);
    l->dirty = FALSE;
    return S_OK;
}
static HRESULT WINAPI pf_save(IPersistFile *s, LPCOLESTR name, BOOL remember)
{
    char a[MAX_PATH];
    LINK *l = FROM_PF(s);
    if (name)
        sh_w2a(name, a, MAX_PATH);
    else if (l->curfile[0])
        lstrcpyA(a, l->curfile);
    else
        return E_INVALIDARG;
    char dir[MAX_PATH];
    lstrcpyA(dir, a);
    if (PathRemoveFileSpecA(dir) && dir[0] && !PathIsDirectoryA(dir))
        sh_mkdir_tree(dir);
    if (!link_save(l, a))
        return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_WRITE_FAULT);
    if (remember || !name)
        lstrcpyA(l->curfile, a);
    l->dirty = FALSE;
    SHChangeNotify(SHCNE_CREATE, SHCNF_PATHA, a, NULL);
    return S_OK;
}
static HRESULT WINAPI pf_savecompleted(IPersistFile *s, LPCOLESTR name) { return S_OK; }
static HRESULT WINAPI pf_getcurfile(IPersistFile *s, LPOLESTR *out)
{
    LINK *l = FROM_PF(s);
    if (!out)
        return E_POINTER;
    int n = lstrlenA(l->curfile) + 1;
    *out = SHAlloc(n * 2);
    if (!*out)
        return E_OUTOFMEMORY;
    sh_a2w(l->curfile, *out, n);
    return l->curfile[0] ? S_OK : S_FALSE;
}
static IPersistFileVtbl pf_vtbl = { pf_qi,   pf_addref, pf_release,       pf_classid,   pf_isdirty,
                                    pf_load, pf_save,   pf_savecompleted, pf_getcurfile };

HRESULT shelllink_create(REFIID riid, void **out)
{
    LINK *l = sh_zalloc(sizeof *l);
    if (!l)
        return E_OUTOFMEMORY;
    l->sla.lpVtbl = &la_vtbl;
    l->slw.lpVtbl = &lw_vtbl;
    l->pf.lpVtbl = &pf_vtbl;
    l->refs = 1;
    l->show = SW_SHOWNORMAL;
    HRESULT hr = link_qi(l, riid, out);
    link_release(l);
    return hr;
}
