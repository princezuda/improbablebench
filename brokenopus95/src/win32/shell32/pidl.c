/* Item ID lists (PIDLs) and a minimal desktop IShellFolder.
 *
 * Layout of the items this SHELL32 creates (all relative to the desktop):
 *   virtual root  cb=20  type 0x1F, sort byte, CLSID           My Computer, Network...
 *   drive         cb=8   type 0x2F, "C:\" NUL                  under My Computer
 *   UNC share            type 0x42, "\\server\share" NUL        under Network
 *   file system          type 0x31 (folder) / 0x32 (file), 0, DWORD size,
 *                        WORD date, WORD time, WORD attributes, name NUL
 * So "C:\A\B.TXT" is [My Computer][C:\][A][B.TXT] and the empty list is the
 * desktop. A file-system item directly under the desktop names a file in the
 * desktop directory. */
#include "sh.h"
#include "iids.inc"

#define T_ROOT 0x1F
#define T_DRIVE 0x2F
#define T_UNC 0x42
#define T_DIR 0x31
#define T_FILE 0x32
#define FS_HDR 14

static const GUID g_mycomputer = { 0x20D04FE0, 0x3AEA, 0x1069, { 0xA2, 0xD8, 0x08, 0x00, 0x2B, 0x30, 0x30, 0x9D } };
static const GUID g_network = { 0x208D2C60, 0x3AEA, 0x1069, { 0xA2, 0xD7, 0x08, 0x00, 0x2B, 0x30, 0x30, 0x9D } };
static const GUID g_recycle = { 0x645FF040, 0x5081, 0x101B, { 0x9F, 0x08, 0x00, 0xAA, 0x00, 0x2F, 0x95, 0x4E } };
static const GUID g_controls = { 0x21EC2020, 0x3AEA, 0x1069, { 0xA2, 0xDD, 0x08, 0x00, 0x2B, 0x30, 0x30, 0x9D } };
static const GUID g_printers = { 0x2227A280, 0x3AEA, 0x1069, { 0xA2, 0xDE, 0x08, 0x00, 0x2B, 0x30, 0x30, 0x9D } };
static const GUID g_internet = { 0x871C5380, 0x42A0, 0x1069, { 0xA2, 0xEA, 0x08, 0x00, 0x2B, 0x30, 0x30, 0x9D } };

static const struct {
    const GUID *g;
    int csidl;
    const char *name;
} roots[] = {
    { &g_mycomputer, CSIDL_DRIVES, "My Computer" },   { &g_network, CSIDL_NETWORK, "Network Neighborhood" },
    { &g_recycle, CSIDL_BITBUCKET, "Recycle Bin" },   { &g_controls, CSIDL_CONTROLS, "Control Panel" },
    { &g_printers, CSIDL_PRINTERS, "Printers" },      { &g_internet, CSIDL_INTERNET, "The Internet" },
};

static void StringFromGUID2_local(const GUID *g, char *out, int n);
#define NEXT(p) ((LPCITEMIDLIST)((const BYTE *)(p) + (p)->mkid.cb))

/* ANSI on Windows 95, Unicode on NT: a wide string is recognised by its second byte */
static LPCSTR any_path(PCWSTR p, char *buf)
{
    const BYTE *b = (const BYTE *)p;
    if (b && b[0] && !b[1])
        return sh_w2a(p, buf, MAX_PATH);
    return (LPCSTR)p;
}

UINT pidl_size(LPCITEMIDLIST p)
{
    UINT n = 2;
    if (p)
        for (; p->mkid.cb; p = NEXT(p))
            n += p->mkid.cb;
    return n;
}
static int pidl_count(LPCITEMIDLIST p)
{
    int n = 0;
    if (p)
        for (; p->mkid.cb; p = NEXT(p))
            n++;
    return n;
}
static BYTE item_type(LPCITEMIDLIST p) { return p->mkid.cb >= 3 ? p->mkid.abID[0] : 0; }
static const char *fs_name(LPCITEMIDLIST p) { return (const char *)p + FS_HDR; }
static const GUID *root_guid(LPCITEMIDLIST p) { return (const GUID *)((const BYTE *)p + 4); }

static LPITEMIDLIST pidl_alloc(UINT n)
{
    LPITEMIDLIST p = SHAlloc(n);
    if (p)
        memset(p, 0, n);
    return p;
}

/* growable builder */
typedef struct {
    BYTE *buf;
    UINT len, cap;
} BLD;
static BOOL bld_add(BLD *b, const void *item, UINT n)
{
    if (b->len + n + 2 > b->cap) {
        UINT cap = (b->len + n + 2) * 2;
        BYTE *nb = SHAlloc(cap);
        if (!nb)
            return FALSE;
        if (b->buf) {
            memcpy(nb, b->buf, b->len);
            SHFree(b->buf);
        }
        b->buf = nb;
        b->cap = cap;
    }
    memcpy(b->buf + b->len, item, n);
    b->len += n;
    b->buf[b->len] = b->buf[b->len + 1] = 0;
    return TRUE;
}
static LPITEMIDLIST bld_done(BLD *b)
{
    if (!b->buf)
        return pidl_alloc(2);
    return (LPITEMIDLIST)b->buf;
}

static BOOL add_root(BLD *b, const GUID *g)
{
    BYTE item[20];
    *(WORD *)item = 20;
    item[2] = T_ROOT;
    item[3] = 0x50;
    memcpy(item + 4, g, 16);
    return bld_add(b, item, 20);
}

static BOOL add_fs(BLD *b, const char *name, const char *fullpath)
{
    BYTE item[FS_HDR + MAX_PATH + 2];
    int nl = lstrlenA(name);
    if (nl >= MAX_PATH)
        return FALSE;
    UINT cb = (FS_HDR + nl + 1 + 1) & ~1u;
    memset(item, 0, sizeof item);
    *(WORD *)item = (WORD)cb;
    item[2] = T_FILE;
    WIN32_FIND_DATAA fd;
    HANDLE h = fullpath ? FindFirstFileA(fullpath, &fd) : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
        FindClose(h);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            item[2] = T_DIR;
        *(DWORD *)(item + 4) = fd.nFileSizeLow;
        FileTimeToDosDateTime(&fd.ftLastWriteTime, (WORD *)(item + 8), (WORD *)(item + 10));
        *(WORD *)(item + 12) = (WORD)fd.dwFileAttributes;
    } else if (fullpath) {
        DWORD a = GetFileAttributesA(fullpath);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
            item[2] = T_DIR;
            *(WORD *)(item + 12) = (WORD)a;
        }
    }
    memcpy(item + FS_HDR, name, nl + 1);
    return bld_add(b, item, cb);
}

/* the file-system items of a canonical path, starting after its root */
static BOOL add_components(BLD *b, const char *full, const char *rest)
{
    char acc[MAX_PATH * 2];
    int root_len = (int)(rest - full);
    memcpy(acc, full, root_len);
    acc[root_len] = 0;
    while (*rest) {
        const char *e = rest;
        while (*e && *e != '\\')
            e++;
        char name[MAX_PATH];
        int l = (int)(e - rest);
        if (l && l < MAX_PATH) {
            memcpy(name, rest, l);
            name[l] = 0;
            int al = lstrlenA(acc);
            if (al && acc[al - 1] != '\\')
                acc[al++] = '\\';
            lstrcpyA(acc + al, name);
            if (!add_fs(b, name, acc))
                return FALSE;
        }
        rest = *e ? e + 1 : e;
    }
    return TRUE;
}

LPITEMIDLIST pidl_from_path(LPCSTR path)
{
    char full[MAX_PATH];
    BLD b = { 0 };
    if (!path || !*path)
        return NULL;
    if (!GetFullPathNameA(path, MAX_PATH, full, NULL))
        return NULL;
    if (full[0] == '\\' && full[1] == '\\') {
        /* \\server\share\rest */
        const char *p = full + 2;
        int seps = 0;
        while (*p && !(*p == '\\' && ++seps == 2))
            p++;
        char share[MAX_PATH];
        int l = (int)(p - full);
        memcpy(share, full, l);
        share[l] = 0;
        BYTE item[MAX_PATH + 4];
        UINT cb = (3 + l + 1 + 1) & ~1u;
        memset(item, 0, sizeof item);
        *(WORD *)item = (WORD)cb;
        item[2] = T_UNC;
        memcpy(item + 3, share, l + 1);
        if (!add_root(&b, &g_network) || !bld_add(&b, item, cb) || !add_components(&b, full, *p ? p + 1 : p))
            goto fail;
        return bld_done(&b);
    }
    if (!full[0] || full[1] != ':')
        return NULL;
    BYTE drive[8] = { 8, 0, T_DRIVE, 0, ':', '\\', 0, 0 };
    drive[3] = (BYTE)(ULONG_PTR)CharUpperA((LPSTR)(ULONG_PTR)(BYTE)full[0]);
    if (!add_root(&b, &g_mycomputer) || !bld_add(&b, drive, 8))
        goto fail;
    if (!add_components(&b, full, full[2] == '\\' ? full + 3 : full + 2))
        goto fail;
    return bld_done(&b);
fail:
    SHFree(b.buf);
    return NULL;
}

BOOL pidl_to_path(LPCITEMIDLIST p, LPSTR out)
{
    char buf[MAX_PATH * 2];
    buf[0] = 0;
    if (!p || !out)
        return FALSE;
    out[0] = 0;
    if (!p->mkid.cb)
        return folder_path(CSIDL_DESKTOPDIRECTORY, out, FALSE);
    BYTE t = item_type(p);
    if (t == T_ROOT) {
        const GUID *g = root_guid(p);
        if (!IsEqualGUID(g, &g_mycomputer) && !IsEqualGUID(g, &g_network))
            return FALSE;
        p = NEXT(p);
        if (!p->mkid.cb)
            return FALSE; /* My Computer itself has no path */
        t = item_type(p);
        if (t == T_DRIVE) {
            lstrcpynA(buf, (const char *)p + 3, 4);
        } else if (t == T_UNC) {
            lstrcpynA(buf, (const char *)p + 3, MAX_PATH);
        } else
            return FALSE;
        p = NEXT(p);
    } else if (t == T_DIR || t == T_FILE) {
        if (!folder_path(CSIDL_DESKTOPDIRECTORY, buf, FALSE))
            return FALSE;
    } else if (t == T_DRIVE) {
        lstrcpynA(buf, (const char *)p + 3, 4);
        p = NEXT(p);
    } else
        return FALSE;
    for (; p->mkid.cb; p = NEXT(p)) {
        t = item_type(p);
        if (t != T_DIR && t != T_FILE)
            return FALSE;
        int l = lstrlenA(buf);
        if (l && buf[l - 1] != '\\')
            buf[l++] = '\\';
        if (l + lstrlenA(fs_name(p)) >= MAX_PATH)
            return FALSE;
        lstrcpyA(buf + l, fs_name(p));
    }
    lstrcpynA(out, buf, MAX_PATH);
    return TRUE;
}

LPITEMIDLIST pidl_virtual(int csidl)
{
    BLD b = { 0 };
    switch (csidl) {
    case CSIDL_DESKTOP:
        return pidl_alloc(2);
    case CSIDL_DRIVES:
        add_root(&b, &g_mycomputer);
        break;
    case CSIDL_NETWORK:
        add_root(&b, &g_network);
        break;
    case CSIDL_BITBUCKET:
        add_root(&b, &g_recycle);
        break;
    case CSIDL_INTERNET:
        add_root(&b, &g_internet);
        break;
    case CSIDL_CONTROLS:
        add_root(&b, &g_mycomputer);
        add_root(&b, &g_controls);
        break;
    case CSIDL_PRINTERS:
        add_root(&b, &g_mycomputer);
        add_root(&b, &g_printers);
        break;
    default:
        return NULL;
    }
    return bld_done(&b);
}

int pidl_virtual_kind(LPCITEMIDLIST p)
{
    if (!p)
        return -1;
    if (!p->mkid.cb)
        return CSIDL_DESKTOP;
    LPCITEMIDLIST last = p;
    while (NEXT(last)->mkid.cb)
        last = NEXT(last);
    if (item_type(last) != T_ROOT)
        return -1;
    for (unsigned i = 0; i < SH_ARRAY(roots); i++)
        if (IsEqualGUID(root_guid(last), roots[i].g))
            return roots[i].csidl;
    return -1;
}

/* display name of one item: "My Computer", "Infinity95 (C:)", "README.TXT" */
static void item_display(LPCITEMIDLIST it, char *out, int n, BOOL parsing)
{
    BYTE t = item_type(it);
    out[0] = 0;
    if (t == T_ROOT) {
        for (unsigned i = 0; i < SH_ARRAY(roots); i++)
            if (IsEqualGUID(root_guid(it), roots[i].g)) {
                if (parsing)
                    StringFromGUID2_local(roots[i].g, out, n);
                else
                    lstrcpynA(out, roots[i].name, n);
            }
    } else if (t == T_DRIVE) {
        const char *d = (const char *)it + 3;
        if (parsing)
            lstrcpynA(out, d, n);
        else {
            char label[64] = "";
            GetVolumeInformationA(d, label, sizeof label, NULL, NULL, NULL, NULL, 0);
            UINT type = GetDriveTypeA(d);
            if (!label[0])
                lstrcpyA(label, type == DRIVE_REMOVABLE ? "Floppy" : type == DRIVE_CDROM ? "CD-ROM" : "Local Disk");
            sh_fmt(out, n, "%s (%c:)", label, d[0]);
        }
    } else if (t == T_UNC) {
        lstrcpynA(out, (const char *)it + 3, n);
    } else if (t == T_DIR || t == T_FILE)
        lstrcpynA(out, fs_name(it), n);
}

/* {xxxxxxxx-...} for a root item's parsing name (OLE32 is not imported) */
static void StringFromGUID2_local(const GUID *g, char *out, int n)
{
    sh_fmt(out, n, "::{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", (unsigned)g->Data1, g->Data2, g->Data3,
           g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

/* ================================================================== IL* */
UINT WINAPI ILGetSize(LPCITEMIDLIST p) { return p ? pidl_size(p) : 0; }
LPITEMIDLIST WINAPI ILGetNext(LPCITEMIDLIST p)
{
    if (!p || !p->mkid.cb)
        return NULL;
    p = NEXT(p);
    return p->mkid.cb ? (LPITEMIDLIST)p : NULL;
}
LPITEMIDLIST WINAPI ILClone(LPCITEMIDLIST p)
{
    if (!p)
        return NULL;
    UINT n = pidl_size(p);
    LPITEMIDLIST r = SHAlloc(n);
    if (r)
        memcpy(r, p, n);
    return r;
}
LPITEMIDLIST WINAPI ILCloneFirst(LPCITEMIDLIST p)
{
    if (!p)
        return NULL;
    UINT n = p->mkid.cb;
    LPITEMIDLIST r = SHAlloc(n + 2);
    if (r) {
        memcpy(r, p, n);
        *(WORD *)((BYTE *)r + n) = 0;
    }
    return r;
}
void WINAPI ILFree(LPITEMIDLIST p) { SHFree(p); }
LPITEMIDLIST WINAPI ILGlobalClone(LPCITEMIDLIST p) { return ILClone(p); }
void WINAPI ILGlobalFree(LPITEMIDLIST p) { SHFree(p); }

LPITEMIDLIST WINAPI ILFindLastID(LPCITEMIDLIST p)
{
    if (!p)
        return NULL;
    LPCITEMIDLIST last = p;
    for (; p->mkid.cb; p = NEXT(p))
        last = p;
    return (LPITEMIDLIST)last;
}
BOOL WINAPI ILRemoveLastID(LPITEMIDLIST p)
{
    if (!p || !p->mkid.cb)
        return FALSE;
    LPITEMIDLIST last = ILFindLastID(p);
    last->mkid.cb = 0;
    return TRUE;
}
LPITEMIDLIST WINAPI ILCombine(LPCITEMIDLIST a, LPCITEMIDLIST b)
{
    if (!a && !b)
        return NULL;
    if (!a)
        return ILClone(b);
    if (!b)
        return ILClone(a);
    UINT na = pidl_size(a) - 2, nb = pidl_size(b);
    LPITEMIDLIST r = SHAlloc(na + nb);
    if (r) {
        memcpy(r, a, na);
        memcpy((BYTE *)r + na, b, nb);
    }
    return r;
}
LPITEMIDLIST WINAPI ILAppendID(LPITEMIDLIST p, LPCSHITEMID item, BOOL end)
{
    ITEMIDLIST *one = SHAlloc(item->cb + 2);
    if (!one)
        return NULL;
    memcpy(one, item, item->cb);
    *(WORD *)((BYTE *)one + item->cb) = 0;
    LPITEMIDLIST r = end ? ILCombine(p, one) : ILCombine(one, p);
    SHFree(one);
    SHFree(p);
    return r;
}
static BOOL item_equal(LPCITEMIDLIST a, LPCITEMIDLIST b)
{
    if (a->mkid.cb != b->mkid.cb)
        return FALSE;
    BYTE t = item_type(a);
    if ((t == T_DIR || t == T_FILE) && (item_type(b) == T_DIR || item_type(b) == T_FILE))
        return !StrCmpIA(fs_name(a), fs_name(b));
    return !memcmp(a, b, a->mkid.cb);
}
BOOL WINAPI ILIsEqual(LPCITEMIDLIST a, LPCITEMIDLIST b)
{
    if (!a || !b)
        return FALSE;
    for (; a->mkid.cb && b->mkid.cb; a = NEXT(a), b = NEXT(b))
        if (!item_equal(a, b))
            return FALSE;
    return !a->mkid.cb && !b->mkid.cb;
}
BOOL WINAPI ILIsParent(LPCITEMIDLIST parent, LPCITEMIDLIST child, BOOL immediate)
{
    if (!parent || !child)
        return FALSE;
    for (; parent->mkid.cb; parent = NEXT(parent), child = NEXT(child))
        if (!child->mkid.cb || !item_equal(parent, child))
            return FALSE;
    if (!child->mkid.cb)
        return FALSE;
    return !immediate || !NEXT(child)->mkid.cb;
}
LPITEMIDLIST WINAPI ILFindChild(LPITEMIDLIST parent, LPCITEMIDLIST child)
{
    if (!parent || !child)
        return NULL;
    for (; parent->mkid.cb; parent = (LPITEMIDLIST)NEXT(parent), child = NEXT(child))
        if (!child->mkid.cb || !item_equal(parent, child))
            return NULL;
    return (LPITEMIDLIST)child;
}

LPITEMIDLIST WINAPI ILCreateFromPathA(LPCSTR path) { return pidl_from_path(path); }
LPITEMIDLIST WINAPI ILCreateFromPathW(LPCWSTR path)
{
    char a[MAX_PATH];
    return pidl_from_path(sh_w2a(path, a, MAX_PATH));
}
LPITEMIDLIST WINAPI ILCreateFromPath(PCWSTR path)
{
    char a[MAX_PATH];
    return pidl_from_path(any_path(path, a));
}
LPITEMIDLIST WINAPI SHSimpleIDListFromPath(PCWSTR path)
{
    char a[MAX_PATH];
    return pidl_from_path(any_path(path, a));
}
HRESULT WINAPI SHILCreateFromPath(PCWSTR wpath, LPITEMIDLIST *out, DWORD *attrs)
{
    char a[MAX_PATH];
    LPCSTR path = any_path(wpath, a);
    if (!out)
        return E_INVALIDARG;
    *out = pidl_from_path(path);
    if (!*out)
        return E_FAIL;
    if (attrs && *attrs) {
        DWORD a = GetFileAttributesA(path);
        DWORD r = SFGAO_FILESYSTEM | SFGAO_CANCOPY | SFGAO_CANMOVE | SFGAO_CANDELETE | SFGAO_CANRENAME;
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
            r |= SFGAO_FOLDER | SFGAO_FILESYSANCESTOR | SFGAO_HASSUBFOLDER;
        *attrs &= r;
    }
    return S_OK;
}
BOOL WINAPI ILGetDisplayName(LPCITEMIDLIST p, LPSTR out)
{
    if (pidl_to_path(p, out))
        return TRUE;
    LPCITEMIDLIST last = ILFindLastID(p);
    if (!last || !last->mkid.cb)
        return FALSE;
    item_display(last, out, MAX_PATH, FALSE);
    return out[0] != 0;
}

BOOL WINAPI SHGetPathFromIDListA(LPCITEMIDLIST p, LPSTR out)
{
    if (!out)
        return FALSE;
    return pidl_to_path(p, out);
}
BOOL WINAPI SHGetPathFromIDListW(LPCITEMIDLIST p, LPWSTR out)
{
    char a[MAX_PATH];
    if (!out)
        return FALSE;
    out[0] = 0;
    if (!pidl_to_path(p, a))
        return FALSE;
    sh_a2w(a, out, MAX_PATH);
    return TRUE;
}

HRESULT WINAPI SHGetDataFromIDListA(IShellFolder *sf, LPCITEMIDLIST p, int fmt, void *out, int cb)
{
    char path[MAX_PATH];
    if (!p || !out)
        return E_INVALIDARG;
    if (fmt == SHGDFIL_FINDDATA) {
        if (cb < (int)sizeof(WIN32_FIND_DATAA))
            return E_INVALIDARG;
        if (!pidl_to_path(p, path)) {
            /* a single relative item: use its stored data */
            LPCITEMIDLIST last = ILFindLastID(p);
            BYTE t = last && last->mkid.cb ? item_type(last) : 0;
            if (t != T_DIR && t != T_FILE)
                return E_INVALIDARG;
            WIN32_FIND_DATAA *fd = out;
            memset(fd, 0, sizeof *fd);
            fd->dwFileAttributes = *(WORD *)((BYTE *)last + 12);
            fd->nFileSizeLow = *(DWORD *)((BYTE *)last + 4);
            DosDateTimeToFileTime(*(WORD *)((BYTE *)last + 8), *(WORD *)((BYTE *)last + 10), &fd->ftLastWriteTime);
            lstrcpynA(fd->cFileName, fs_name(last), MAX_PATH);
            return S_OK;
        }
        HANDLE h = FindFirstFileA(path, out);
        if (h == INVALID_HANDLE_VALUE)
            return E_FAIL;
        FindClose(h);
        return S_OK;
    }
    if (fmt == SHGDFIL_DESCRIPTIONID) {
        SHDESCRIPTIONID *d = out;
        if (cb < (int)sizeof *d)
            return E_INVALIDARG;
        memset(d, 0, sizeof *d);
        int k = pidl_virtual_kind(p);
        if (k == CSIDL_DRIVES)
            d->dwDescriptionId = SHDID_ROOT_REGITEM;
        else if (pidl_to_path(p, path)) {
            UINT t = PathIsRootA(path) ? GetDriveTypeA(path) : 0;
            if (PathIsRootA(path))
                d->dwDescriptionId = t == DRIVE_REMOVABLE ? SHDID_COMPUTER_REMOVABLE
                                     : t == DRIVE_CDROM   ? SHDID_COMPUTER_CDROM
                                     : t == DRIVE_REMOTE  ? SHDID_COMPUTER_NETDRIVE
                                                          : SHDID_COMPUTER_FIXED;
            else
                d->dwDescriptionId = PathIsDirectoryA(path) ? SHDID_FS_DIRECTORY : SHDID_FS_FILE;
        } else
            d->dwDescriptionId = SHDID_ROOT_REGITEM;
        return S_OK;
    }
    return E_INVALIDARG;
}
HRESULT WINAPI SHGetDataFromIDListW(IShellFolder *sf, LPCITEMIDLIST p, int fmt, void *out, int cb)
{
    if (fmt == SHGDFIL_FINDDATA) {
        WIN32_FIND_DATAA a;
        WIN32_FIND_DATAW *w = out;
        if (cb < (int)sizeof *w)
            return E_INVALIDARG;
        HRESULT hr = SHGetDataFromIDListA(sf, p, fmt, &a, sizeof a);
        if (FAILED(hr))
            return hr;
        memset(w, 0, sizeof *w);
        w->dwFileAttributes = a.dwFileAttributes;
        w->ftCreationTime = a.ftCreationTime;
        w->ftLastAccessTime = a.ftLastAccessTime;
        w->ftLastWriteTime = a.ftLastWriteTime;
        w->nFileSizeHigh = a.nFileSizeHigh;
        w->nFileSizeLow = a.nFileSizeLow;
        sh_a2w(a.cFileName, w->cFileName, MAX_PATH);
        sh_a2w(a.cAlternateFileName, w->cAlternateFileName, 14);
        return S_OK;
    }
    return SHGetDataFromIDListA(sf, p, fmt, out, cb);
}

/* ================================================================== IShellFolder */
typedef struct {
    IShellFolder sf;
    LONG refs;
    LPITEMIDLIST abs; /* absolute location; empty list = desktop */
} FOLDER;

typedef struct {
    IEnumIDList e;
    LONG refs;
    LPITEMIDLIST *items;
    int n, pos;
} ENUMIDS;

static IShellFolderVtbl folder_vtbl;
static IEnumIDListVtbl enum_vtbl;

static HRESULT WINAPI en_qi(IEnumIDList *e, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IEnumIDList)) {
        *out = e;
        e->lpVtbl->AddRef(e);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI en_addref(IEnumIDList *e) { return InterlockedIncrement(&((ENUMIDS *)e)->refs); }
static ULONG WINAPI en_release(IEnumIDList *e)
{
    ENUMIDS *x = (ENUMIDS *)e;
    LONG r = InterlockedDecrement(&x->refs);
    if (!r) {
        for (int i = 0; i < x->n; i++)
            SHFree(x->items[i]);
        sh_free(x->items);
        sh_free(x);
    }
    return r;
}
static HRESULT WINAPI en_next(IEnumIDList *e, ULONG want, LPITEMIDLIST *out, ULONG *got)
{
    ENUMIDS *x = (ENUMIDS *)e;
    ULONG k = 0;
    while (k < want && x->pos < x->n)
        out[k++] = ILClone(x->items[x->pos++]);
    if (got)
        *got = k;
    return k == want ? S_OK : S_FALSE;
}
static HRESULT WINAPI en_skip(IEnumIDList *e, ULONG n)
{
    ENUMIDS *x = (ENUMIDS *)e;
    x->pos += n;
    if (x->pos > x->n) {
        x->pos = x->n;
        return S_FALSE;
    }
    return S_OK;
}
static HRESULT WINAPI en_reset(IEnumIDList *e)
{
    ((ENUMIDS *)e)->pos = 0;
    return S_OK;
}
static HRESULT WINAPI en_clone(IEnumIDList *e, IEnumIDList **out)
{
    *out = NULL;
    return E_NOTIMPL;
}
static IEnumIDListVtbl enum_vtbl = { en_qi, en_addref, en_release, en_next, en_skip, en_reset, en_clone };

static void enum_add(ENUMIDS *x, LPITEMIDLIST it)
{
    if (!it)
        return;
    if (!(x->n & 31)) {
        LPITEMIDLIST *n = sh_alloc((x->n + 32) * sizeof *n);
        if (!n) {
            SHFree(it);
            return;
        }
        if (x->items) {
            memcpy(n, x->items, x->n * sizeof *n);
            sh_free(x->items);
        }
        x->items = n;
    }
    x->items[x->n++] = it;
}

/* the last item of a freshly built absolute pidl, as a one-item list */
static LPITEMIDLIST last_item_of(LPITEMIDLIST full)
{
    if (!full)
        return NULL;
    LPITEMIDLIST r = ILCloneFirst(ILFindLastID(full));
    SHFree(full);
    return r;
}

static void enum_directory(ENUMIDS *x, const char *dir, DWORD flags)
{
    char pat[MAX_PATH + 4], full[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    lstrcpynA(pat, dir, MAX_PATH);
    PathAppendA(pat, "*.*");
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        if (fd.cFileName[0] == '.' && (!fd.cFileName[1] || (fd.cFileName[1] == '.' && !fd.cFileName[2])))
            continue;
        BOOL isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (isdir && !(flags & SHCONTF_FOLDERS))
            continue;
        if (!isdir && !(flags & SHCONTF_NONFOLDERS))
            continue;
        if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) && !(flags & SHCONTF_INCLUDEHIDDEN))
            continue;
        lstrcpynA(full, dir, MAX_PATH);
        PathAppendA(full, fd.cFileName);
        BLD b = { 0 };
        add_fs(&b, fd.cFileName, full);
        enum_add(x, bld_done(&b));
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static HRESULT folder_new(LPCITEMIDLIST abs, REFIID riid, void **out);

static FOLDER *F_(IShellFolder *s) { return (FOLDER *)s; }

static HRESULT WINAPI sf_qi(IShellFolder *s, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IShellFolder)) {
        *out = s;
        s->lpVtbl->AddRef(s);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI sf_addref(IShellFolder *s) { return InterlockedIncrement(&F_(s)->refs); }
static ULONG WINAPI sf_release(IShellFolder *s)
{
    LONG r = InterlockedDecrement(&F_(s)->refs);
    if (!r) {
        SHFree(F_(s)->abs);
        sh_free(s);
    }
    return r;
}

static HRESULT WINAPI sf_parse(IShellFolder *s, HWND h, LPBC bc, LPOLESTR name, ULONG *eaten, LPITEMIDLIST *out,
                               ULONG *attrs)
{
    char a[MAX_PATH], base[MAX_PATH], full[MAX_PATH * 2];
    if (!name || !out)
        return E_INVALIDARG;
    *out = NULL;
    sh_w2a(name, a, MAX_PATH);
    FOLDER *f = F_(s);
    LPITEMIDLIST abs;
    int skip = 0;
    if (!f->abs->mkid.cb) {
        if (a[0] == ':' && a[1] == ':') {
            for (unsigned i = 0; i < SH_ARRAY(roots); i++) {
                char g[64];
                StringFromGUID2_local(roots[i].g, g, sizeof g);
                if (!StrCmpIA(g, a)) {
                    *out = pidl_virtual(roots[i].csidl);
                    return *out ? S_OK : E_OUTOFMEMORY;
                }
            }
            return E_INVALIDARG;
        }
        abs = pidl_from_path(a);
    } else {
        if (!pidl_to_path(f->abs, base))
            return E_INVALIDARG;
        PathCombineA(full, base, a);
        abs = pidl_from_path(full);
        skip = pidl_count(f->abs);
    }
    if (!abs)
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    LPCITEMIDLIST p = abs;
    for (int i = 0; i < skip && p->mkid.cb; i++)
        p = NEXT(p);
    *out = ILClone(p);
    SHFree(abs);
    if (eaten)
        *eaten = lstrlenW(name);
    if (attrs && *attrs) {
        LPCITEMIDLIST one = *out;
        s->lpVtbl->GetAttributesOf(s, 1, &one, attrs);
    }
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT WINAPI sf_enum(IShellFolder *s, HWND h, SHCONTF flags, IEnumIDList **out)
{
    FOLDER *f = F_(s);
    char path[MAX_PATH];
    ENUMIDS *x = sh_zalloc(sizeof *x);
    if (!x)
        return E_OUTOFMEMORY;
    x->e.lpVtbl = &enum_vtbl;
    x->refs = 1;
    int kind = pidl_virtual_kind(f->abs);
    if (kind == CSIDL_DESKTOP) {
        if (flags & SHCONTF_FOLDERS) {
            enum_add(x, pidl_virtual(CSIDL_DRIVES));
            enum_add(x, pidl_virtual(CSIDL_NETWORK));
            enum_add(x, pidl_virtual(CSIDL_BITBUCKET));
        }
        if (folder_path(CSIDL_DESKTOPDIRECTORY, path, FALSE))
            enum_directory(x, path, flags);
    } else if (kind == CSIDL_DRIVES) {
        if (flags & SHCONTF_FOLDERS) {
            DWORD m = GetLogicalDrives();
            for (int d = 0; d < 26; d++)
                if (m & (1u << d)) {
                    char root[4] = { (char)('A' + d), ':', '\\', 0 };
                    enum_add(x, last_item_of(pidl_from_path(root)));
                }
        }
    } else if (pidl_to_path(f->abs, path))
        enum_directory(x, path, flags);
    *out = &x->e;
    return S_OK;
}

static HRESULT WINAPI sf_bind(IShellFolder *s, LPCITEMIDLIST p, LPBC bc, REFIID riid, void **out)
{
    if (!p || !out)
        return E_INVALIDARG;
    LPITEMIDLIST abs = ILCombine(F_(s)->abs, p);
    if (!abs)
        return E_OUTOFMEMORY;
    HRESULT hr = folder_new(abs, riid, out);
    SHFree(abs);
    return hr;
}
static HRESULT WINAPI sf_bindstorage(IShellFolder *s, LPCITEMIDLIST p, LPBC bc, REFIID riid, void **out)
{
    *out = NULL;
    return E_NOTIMPL;
}

static void full_display(IShellFolder *s, LPCITEMIDLIST rel, char *out, int n, BOOL parsing)
{
    LPITEMIDLIST abs = ILCombine(F_(s)->abs, rel);
    char path[MAX_PATH];
    if (parsing && abs && pidl_to_path(abs, path))
        lstrcpynA(out, path, n);
    else
        item_display(ILFindLastID(rel), out, n, parsing);
    SHFree(abs);
}

static HRESULT WINAPI sf_compare(IShellFolder *s, LPARAM lp, LPCITEMIDLIST a, LPCITEMIDLIST b)
{
    char x[MAX_PATH], y[MAX_PATH];
    if (!a || !b)
        return E_INVALIDARG;
    for (; a->mkid.cb && b->mkid.cb; a = NEXT(a), b = NEXT(b)) {
        BYTE ta = item_type(a), tb = item_type(b);
        int r = 0;
        if (ta != tb)
            r = (ta == T_ROOT || ta == T_DIR) ? -1 : (tb == T_ROOT || tb == T_DIR) ? 1 : (int)ta - (int)tb;
        else {
            item_display(a, x, MAX_PATH, TRUE);
            item_display(b, y, MAX_PATH, TRUE);
            r = StrCmpIA(x, y);
        }
        if (r)
            return MAKE_HRESULT(SEVERITY_SUCCESS, 0, (USHORT)(r < 0 ? -1 : 1));
    }
    if (a->mkid.cb)
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 1);
    if (b->mkid.cb)
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, (USHORT)-1);
    return S_OK;
}
static HRESULT WINAPI sf_view(IShellFolder *s, HWND h, REFIID riid, void **out)
{
    *out = NULL;
    return E_NOTIMPL;
}

static DWORD attrs_of(IShellFolder *s, LPCITEMIDLIST rel)
{
    LPCITEMIDLIST last = ILFindLastID(rel);
    BYTE t = last && last->mkid.cb ? item_type(last) : 0;
    if (t == T_ROOT) {
        DWORD r = SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_HASPROPSHEET;
        if (IsEqualGUID(root_guid(last), &g_mycomputer))
            r |= SFGAO_FILESYSANCESTOR;
        return r;
    }
    if (t == T_DRIVE || t == T_UNC)
        return SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_FILESYSTEM | SFGAO_FILESYSANCESTOR | SFGAO_HASPROPSHEET |
               SFGAO_CANLINK | SFGAO_DROPTARGET;
    if (t == T_DIR || t == T_FILE) {
        char path[MAX_PATH];
        LPITEMIDLIST abs = ILCombine(F_(s)->abs, rel);
        DWORD a = (abs && pidl_to_path(abs, path)) ? GetFileAttributesA(path) : *(WORD *)((BYTE *)last + 12);
        SHFree(abs);
        if (a == INVALID_FILE_ATTRIBUTES)
            a = 0;
        DWORD r = SFGAO_FILESYSTEM | SFGAO_CANCOPY | SFGAO_CANMOVE | SFGAO_CANDELETE | SFGAO_CANRENAME |
                  SFGAO_CANLINK | SFGAO_HASPROPSHEET | SFGAO_DROPTARGET;
        if (t == T_DIR || (a & FILE_ATTRIBUTE_DIRECTORY))
            r |= SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_FILESYSANCESTOR;
        if (a & FILE_ATTRIBUTE_READONLY)
            r |= SFGAO_READONLY;
        if (a & FILE_ATTRIBUTE_HIDDEN)
            r |= SFGAO_GHOSTED;
        if (!StrCmpIA(PathFindExtensionA(fs_name(last)), ".lnk"))
            r |= SFGAO_LINK;
        return r;
    }
    return 0;
}
static HRESULT WINAPI sf_attrs(IShellFolder *s, UINT n, LPCITEMIDLIST *items, SFGAOF *inout)
{
    if (!inout)
        return E_INVALIDARG;
    DWORD acc = 0xFFFFFFFF;
    for (UINT i = 0; i < n; i++)
        acc &= attrs_of(s, items[i]);
    if (!n)
        acc = attrs_of(s, F_(s)->abs);
    *inout &= acc;
    return S_OK;
}
static HRESULT WINAPI sf_uiobject(IShellFolder *s, HWND h, UINT n, LPCITEMIDLIST *items, REFIID riid, UINT *res,
                                  void **out)
{
    *out = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI sf_displayname(IShellFolder *s, LPCITEMIDLIST p, SHGDNF flags, STRRET *out)
{
    char a[MAX_PATH];
    if (!p || !out)
        return E_INVALIDARG;
    BOOL parsing = (flags & SHGDN_FORPARSING) != 0;
    if (!p->mkid.cb) {
        if (!pidl_to_path(F_(s)->abs, a))
            lstrcpyA(a, "Desktop");
        if (!parsing)
            lstrcpyA(a, pidl_virtual_kind(F_(s)->abs) == CSIDL_DESKTOP ? "Desktop" : PathFindFileNameA(a));
    } else if (parsing && !(flags & SHGDN_INFOLDER))
        full_display(s, p, a, MAX_PATH, TRUE);
    else
        item_display(ILFindLastID(p), a, MAX_PATH, FALSE);
    int n = MultiByteToWideChar(CP_ACP, 0, a, -1, NULL, 0);
    out->uType = STRRET_WSTR;
    out->pOleStr = SHAlloc(n * 2 + 2);
    if (!out->pOleStr)
        return E_OUTOFMEMORY;
    MultiByteToWideChar(CP_ACP, 0, a, -1, out->pOleStr, n);
    return S_OK;
}
static HRESULT WINAPI sf_setname(IShellFolder *s, HWND h, LPCITEMIDLIST p, LPCOLESTR name, SHGDNF flags,
                                 LPITEMIDLIST *out)
{
    char from[MAX_PATH], to[MAX_PATH], nm[MAX_PATH];
    if (out)
        *out = NULL;
    LPITEMIDLIST abs = ILCombine(F_(s)->abs, p);
    BOOL ok = abs && pidl_to_path(abs, from);
    SHFree(abs);
    if (!ok || !name)
        return E_INVALIDARG;
    sh_w2a(name, nm, MAX_PATH);
    lstrcpyA(to, from);
    PathRemoveFileSpecA(to);
    PathAppendA(to, nm);
    if (!MoveFileA(from, to))
        return HRESULT_FROM_WIN32(GetLastError());
    if (out)
        *out = last_item_of(pidl_from_path(to));
    return S_OK;
}

static IShellFolderVtbl folder_vtbl = { sf_qi,      sf_addref,  sf_release,  sf_parse,        sf_enum,
                                        sf_bind,    sf_bindstorage, sf_compare, sf_view,     sf_attrs,
                                        sf_uiobject, sf_displayname, sf_setname };

static HRESULT folder_new(LPCITEMIDLIST abs, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    FOLDER *f = sh_zalloc(sizeof *f);
    if (!f)
        return E_OUTOFMEMORY;
    f->sf.lpVtbl = &folder_vtbl;
    f->refs = 1;
    f->abs = abs ? ILClone(abs) : pidl_alloc(2);
    HRESULT hr = sf_qi(&f->sf, riid, out);
    sf_release(&f->sf);
    return hr;
}

HRESULT desktop_folder_create(LPCITEMIDLIST abs, REFIID riid, void **out) { return folder_new(abs, riid, out); }

HRESULT WINAPI SHGetDesktopFolder(IShellFolder **out)
{
    if (!out)
        return E_INVALIDARG;
    return folder_new(NULL, &IID_IShellFolder, (void **)out);
}
