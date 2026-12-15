/* GetOpenFileName / GetSaveFileName: the Windows 95 Explorer-style file
 * dialog. A "Look in" combo shows the drives and the path to the current
 * folder, a small toolbar goes up a level, makes a folder and switches the
 * list between list and details views, the file list is a list view, and
 * under it sit the file name edit and the "Files of type" combo built from
 * lpstrFilter. Typing a folder, "..", a drive or a wildcard into the name
 * box navigates or filters instead of choosing. Hooks work both ways: an
 * old-style hook sees the dialog's messages first; an Explorer-style hook
 * (and custom template) lives in a child dialog that gets CDN_ notices and
 * may send CDM_ requests. Applications with an old-style template of their
 * own get it, with list boxes filled the Windows 3.1 way. */
#include "cdlg.h"

#define ID_TOOLBAR ctl1
enum { TB_UP = 0xA001, TB_NEWFOLDER, TB_LIST, TB_DETAILS };

typedef struct {
    char name[MAX_PATH];
    DWORD attr;
    DWORD size;
    FILETIME time;
} ENTRY;

typedef struct {
    char path[MAX_PATH];
    char label[MAX_PATH];
    int level;
    int icon;
} LOOKIN;

typedef struct {
    OPENFILENAMEA *ofn;
    void *hook_ofn;             /* what hooks are shown: the application's own structure */
    BOOL save, explorer, oldstyle_template;
    HWND dlg, list, edit, types, lookin, toolbar, child;
    HWND lb_files, lb_dirs, cb_drives;  /* old-style template controls */
    char dir[MAX_PATH];
    char pattern[260];
    char startdir[MAX_PATH];
    char defext[16];
    ENTRY *ents;
    int nents;
    LOOKIN look[40];
    int nlook;
    HIMAGELIST il_small, il_large;
    BOOL details;
    LPOFNHOOKPROC hook;
    UINT msg_fileok, msg_lbselch, msg_help;
    BOOL in_init;
} FD;

static const char fdprop[] = "CD32FileDlg";

/* ------------------------------------------------------------------ icons */
enum { IC_FOLDER, IC_OPENFOLDER, IC_FILE, IC_APP, IC_DISK, IC_FLOPPY, IC_CDROM, IC_COMPUTER, IC_NET, IC_COUNT };

typedef const char *ART[16];
static const ART icon_art[IC_COUNT] = {
    { "................", "................", "..kkkkk.........", ".kyyyyyk........", "kyyyyyyykkkkkk..",
      "kwwwwwwwwwwwwk..", "kwyyyyyyyyyyyok.", "kwyyyyyyyyyyyok.", "kwyyyyyyyyyyyok.", "kwyyyyyyyyyyyok.",
      "kwyyyyyyyyyyyok.", "kwyyyyyyyyyyyok.", "kwyyyyyyyyyyyok.", "kkkkkkkkkkkkkkk.", "................",
      "................" },
    { "................", "................", "..kkkkk.........", ".kyyyyyk........", "kyyyyyyykkkkkk..",
      "kyyyyyyyyyyyyk..", "kyykkkkkkkkkkkkk", "kyykwwwwwwwwwwwk", "kykwyyyyyyyyyok.", "kykwyyyyyyyyyok.",
      "kkwyyyyyyyyyok..", "kkwyyyyyyyyyok..", "kwyyyyyyyyyok...", "kkkkkkkkkkkkk...", "................",
      "................" },
    { "..kkkkkkkk......", "..kwwwwwwkk.....", "..kwwwwwwkwk....", "..kwwwwwwkkkk...", "..kwwwwwwwwwk...",
      "..kwkkkkkkwwk...", "..kwwwwwwwwwk...", "..kwkkkkkkwwk...", "..kwwwwwwwwwk...", "..kwkkkkkkwwk...",
      "..kwwwwwwwwwk...", "..kwkkkkkkwwk...", "..kwwwwwwwwwk...", "..kkkkkkkkkkk...", "................",
      "................" },
    { "................", "kkkkkkkkkkkkkkk.", "knnnnnnnnnnnnnk.", "knnnnnnnnnwkwnk.", "kkkkkkkkkkkkkkk.",
      "kwwwwwwwwwwwwwk.", "kwgggwwwwwwwwwk.", "kwwwwwwwwwwwwwk.", "kwgggggwwwwwwwk.", "kwwwwwwwwwwwwwk.",
      "kwggggwwwwwwwwk.", "kwwwwwwwwwwwwwk.", "kkkkkkkkkkkkkkk.", "................", "................",
      "................" },
    { "................", "................", "................", "................", "..kkkkkkkkkkkk..",
      ".kwwwwwwwwwwwwk.", ".kgggggggggggggk", ".kgggggggggggggk", ".kggggggggggeggk", ".kddddddddddddk.",
      "..kkkkkkkkkkkk..", "................", "................", "................", "................",
      "................" },
    { "................", "..kkkkkkkkkkk...", "..kddwwwwwkddk..", "..kddwwwwwkddk..", "..kddwwwkwkddk..",
      "..kddwwwwwkddk..", "..kdddddddddddk.", "..kdddddddddddk.", "..kddkkkkkkkddk.", "..kddkggggkkddk.",
      "..kddkggggkkddk.", "..kkkkkkkkkkkkk.", "................", "................", "................",
      "................" },
    { "................", "................", "....kkkkkkkk....", "..kkggggggggkk..", ".kggccgggggggggk",
      ".kgcggggggggggk.", "kggggggkkgggggk.", "kgggggkwwkgggggk", "kgggggkwwkgggggk", "kggggggkkggggggk",
      ".kggggggggggggk.", ".kggggggggggggk.", "..kkggggggggkk..", "....kkkkkkkk....", "................",
      "................" },
    { "................", "..kkkkkkkkkkk...", "..kgggggggggk...", "..kgkkkkkkkgk...", "..kgkbbbbbkgk...",
      "..kgkbbbbbkgk...", "..kgkbbbbbkgk...", "..kgkkkkkkkgk...", "..kgggggggggk...", "..kkkkkkkkkkk...",
      "....kgggggk.....", "..kkkkkkkkkkkk..", "..kgggggggggek..", "..kkkkkkkkkkkk..", "................",
      "................" },
    { "................", ".kkkkkk.........", ".kbbbbk.........", ".kbbbbk.........", ".kkkkkk...kkkkkk",
      "...kk.....kbbbbk", ".kkkkkk...kbbbbk", "....k.....kkkkkk", "....kkkkkkkk.kk.", "..........k.kkkk",
      ".kkkkkk...k.....", ".kbbbbkkkkk.....", ".kbbbbk.........", ".kkkkkk.........", ".kkkk...........",
      "................" },
};

static COLORREF art_color(char c)
{
    switch (c) {
    case 'k': return RGB(0, 0, 0);
    case 'w': return RGB(255, 255, 255);
    case 'g': return RGB(192, 192, 192);
    case 'd': return RGB(128, 128, 128);
    case 'y': return RGB(255, 255, 0);
    case 'o': return RGB(128, 128, 0);
    case 'b': return RGB(0, 0, 255);
    case 'n': return RGB(0, 0, 128);
    case 'c': return RGB(0, 255, 255);
    case 'e': return RGB(0, 255, 0);
    }
    return RGB(255, 0, 255);
}

static HIMAGELIST make_icons(int size)
{
    HIMAGELIST il = ImageList_Create(size, size, ILC_MASK | ILC_COLOR32, IC_COUNT, 4);
    if (!il)
        return NULL;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = size * IC_COUNT;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    DWORD *px;
    HDC dc = GetDC(NULL);
    HBITMAP b = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    ReleaseDC(NULL, dc);
    if (!b)
        return il;
    for (int i = 0; i < IC_COUNT; i++)
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++) {
                COLORREF c = art_color(icon_art[i][y * 16 / size][x * 16 / size]);
                px[y * size * IC_COUNT + i * size + x] = (GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c);
            }
    ImageList_AddMasked(il, b, RGB(255, 0, 255));
    DeleteObject(b);
    return il;
}

/* ------------------------------------------------------------------ paths */
static BOOL is_dir(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != 0xFFFFFFFF && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL exists_file(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != 0xFFFFFFFF && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static void add_slash(char *p)
{
    int n = lstrlenA(p);
    if (n && p[n - 1] != '\\')
        lstrcatA(p, "\\");
}

static const char *name_part(const char *p)
{
    const char *n = p;
    for (; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            n = p + 1;
    return n;
}

/* collapse ".", ".." and doubled separators; keep "X:\" for the root */
static void canonical(char *path)
{
    char in[MAX_PATH], out[MAX_PATH];
    lstrcpynA(in, path, sizeof in);
    for (char *p = in; *p; p++)
        if (*p == '/')
            *p = '\\';
    int k, root;
    const char *s;
    if (in[0] && in[1] == ':') {
        out[0] = (char)(ULONG_PTR)CharUpperA((LPSTR)(ULONG_PTR)(BYTE)in[0]);
        out[1] = ':';
        out[2] = '\\';
        k = root = 3;
        s = in + 2;
    } else if (in[0] == '\\' && in[1] == '\\') {
        /* \\server\share\ is the root of a network path */
        s = in + 2;
        out[0] = out[1] = '\\';
        k = 2;
        for (int part = 0; part < 2 && *s; part++) {
            while (*s == '\\')
                s++;
            if (part && k < MAX_PATH - 2)
                out[k++] = '\\';
            while (*s && *s != '\\' && k < MAX_PATH - 2)
                out[k++] = *s++;
        }
        out[k++] = '\\';
        root = k;
    } else if (in[0] == '\\') {
        out[0] = '\\';
        k = root = 1;
        s = in;
    } else {
        k = root = 0;
        s = in;
    }
    out[k] = 0;
    while (*s) {
        while (*s == '\\')
            s++;
        if (!*s)
            break;
        const char *e = s;
        while (*e && *e != '\\')
            e++;
        int len = (int)(e - s);
        if (len == 1 && s[0] == '.')
            ;
        else if (len == 2 && s[0] == '.' && s[1] == '.') {
            /* back up one component, never above the root */
            int j = k;
            if (j > root && out[j - 1] == '\\')
                j--;
            while (j > root && out[j - 1] != '\\')
                j--;
            k = j;
        } else {
            if (k > 0 && out[k - 1] != '\\' && k < MAX_PATH - 1)
                out[k++] = '\\';
            for (int i = 0; i < len && k < MAX_PATH - 1; i++)
                out[k++] = s[i];
        }
        out[k] = 0;
        s = e;
    }
    if (k > root && out[k - 1] == '\\')
        k--;
    out[k] = 0;
    lstrcpynA(path, out, MAX_PATH);
}

/* text typed relative to dir into a full path */
static void resolve(const char *dir, const char *text, char *out)
{
    char tmp[MAX_PATH * 2];
    if (text[0] && text[1] == ':') {
        if (!text[2]) {
            /* "C:" alone: that drive's root */
            tmp[0] = text[0];
            tmp[1] = ':';
            tmp[2] = '\\';
            tmp[3] = 0;
        } else if (text[2] != '\\' && text[2] != '/') {
            /* "C:name": relative to the root of that drive */
            wsprintfA(tmp, "%c:\\%s", text[0], text + 2);
        } else
            lstrcpynA(tmp, text, sizeof tmp);
    } else if ((text[0] == '\\' || text[0] == '/') && (text[1] == '\\' || text[1] == '/'))
        lstrcpynA(tmp, text, sizeof tmp);
    else if (text[0] == '\\' || text[0] == '/')
        wsprintfA(tmp, "%c:%s", dir[0] ? dir[0] : 'C', text);
    else {
        lstrcpynA(tmp, dir, sizeof tmp);
        add_slash(tmp);
        lstrcatA(tmp, text);
    }
    tmp[MAX_PATH - 1] = 0;
    canonical(tmp);
    lstrcpynA(out, tmp, MAX_PATH);
}

/* case-insensitive wildcard match of one pattern */
static BOOL wild(const char *p, const char *s)
{
    while (*p) {
        if (*p == '*') {
            while (*p == '*')
                p++;
            if (!*p)
                return TRUE;
            for (; *s; s++)
                if (wild(p, s))
                    return TRUE;
            /* "*." and "*.*" also match names without an extension */
            return (p[0] == '.' && (!p[1] || (p[1] == '*' && !p[2])));
        }
        if (!*s)
            return (p[0] == '.' && (!p[1] || (p[1] == '*' && !p[2])));
        if (*p != '?' && CharUpperA((LPSTR)(ULONG_PTR)(BYTE)*p) != CharUpperA((LPSTR)(ULONG_PTR)(BYTE)*s))
            return FALSE;
        p++;
        s++;
    }
    return !*s;
}

static BOOL match_spec(const char *spec, const char *name)
{
    if (!spec[0])
        return TRUE;
    char one[260];
    const char *p = spec;
    while (*p) {
        int k = 0;
        while (*p == ' ' || *p == ';')
            p++;
        while (*p && *p != ';' && k < (int)sizeof one - 1)
            one[k++] = *p++;
        while (k && one[k - 1] == ' ')
            k--;
        one[k] = 0;
        if (k && wild(one, name))
            return TRUE;
    }
    return FALSE;
}

static BOOL has_wild(const char *s)
{
    for (; *s; s++)
        if (*s == '*' || *s == '?')
            return TRUE;
    return FALSE;
}

/* ------------------------------------------------------------------ hooks and notifications */
static LRESULT cdn(FD *f, UINT code, const char *file)
{
    if (!f->child)
        return 0;
    OFNOTIFYA nm;
    nm.hdr.hwndFrom = f->dlg;
    nm.hdr.idFrom = 0;
    nm.hdr.code = code;
    nm.lpOFN = f->hook_ofn;
    nm.pszFile = (LPSTR)file;
    SetWindowLongA(f->child, DWL_MSGRESULT, 0);
    return SendMessageA(f->child, WM_NOTIFY, 0, (LPARAM)&nm);
}

/* ------------------------------------------------------------------ the list */
static int cmp_entries(const ENTRY *a, const ENTRY *b)
{
    BOOL da = (a->attr & FILE_ATTRIBUTE_DIRECTORY) != 0, db = (b->attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (da != db)
        return da ? -1 : 1;
    return lstrcmpiA(a->name, b->name);
}

static void read_dir(FD *f)
{
    CD_FREE(f->ents);
    f->ents = NULL;
    f->nents = 0;
    int cap = 0;
    char spec[MAX_PATH];
    lstrcpynA(spec, f->dir, sizeof spec);
    add_slash(spec);
    lstrcatA(spec, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(spec, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    BOOL show_hidden = FALSE;
    do {
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) && !show_hidden)
            continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !match_spec(f->pattern, fd.cFileName))
            continue;
        if (f->nents == cap) {
            cap = cap ? cap * 2 : 64;
            ENTRY *n = f->ents ? HeapReAlloc(GetProcessHeap(), 0, f->ents, cap * sizeof(ENTRY))
                               : HeapAlloc(GetProcessHeap(), 0, cap * sizeof(ENTRY));
            if (!n)
                break;
            f->ents = n;
        }
        ENTRY *e = &f->ents[f->nents++];
        lstrcpynA(e->name, fd.cFileName, sizeof e->name);
        e->attr = fd.dwFileAttributes;
        e->size = fd.nFileSizeLow;
        e->time = fd.ftLastWriteTime;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    /* insertion sort keeps this small and allocation free */
    for (int i = 1; i < f->nents; i++) {
        ENTRY t = f->ents[i];
        int j = i - 1;
        while (j >= 0 && cmp_entries(&f->ents[j], &t) > 0) {
            f->ents[j + 1] = f->ents[j];
            j--;
        }
        f->ents[j + 1] = t;
    }
}

static int entry_icon(ENTRY *e)
{
    if (e->attr & FILE_ATTRIBUTE_DIRECTORY)
        return IC_FOLDER;
    const char *dot = NULL;
    for (const char *p = e->name; *p; p++)
        if (*p == '.')
            dot = p;
    if (dot && (!lstrcmpiA(dot, ".exe") || !lstrcmpiA(dot, ".com") || !lstrcmpiA(dot, ".bat")))
        return IC_APP;
    return IC_FILE;
}

static void type_name(ENTRY *e, char *buf, int n)
{
    if (e->attr & FILE_ATTRIBUTE_DIRECTORY) {
        lstrcpynA(buf, "File Folder", n);
        return;
    }
    const char *dot = NULL;
    for (const char *p = e->name; *p; p++)
        if (*p == '.')
            dot = p;
    if (dot && dot[1]) {
        char ext[16];
        lstrcpynA(ext, dot + 1, sizeof ext);
        CharUpperA(ext);
        wsprintfA(buf, "%s File", ext);
    } else
        lstrcpynA(buf, "File", n);
}

static void fill_list(FD *f)
{
    if (f->lb_files) {
        /* old-style template: files and directories in list boxes */
        SendMessageA(f->lb_files, LB_RESETCONTENT, 0, 0);
        for (int i = 0; i < f->nents; i++)
            if (!(f->ents[i].attr & FILE_ATTRIBUTE_DIRECTORY)) {
                char lower[MAX_PATH];
                lstrcpynA(lower, f->ents[i].name, sizeof lower);
                CharLowerA(lower);
                SendMessageA(f->lb_files, LB_ADDSTRING, 0, (LPARAM)lower);
            }
        if (f->lb_dirs) {
            SendMessageA(f->lb_dirs, LB_RESETCONTENT, 0, 0);
            if (lstrlenA(f->dir) > 3)
                SendMessageA(f->lb_dirs, LB_ADDSTRING, 0, (LPARAM)"[..]");
            for (int i = 0; i < f->nents; i++)
                if (f->ents[i].attr & FILE_ATTRIBUTE_DIRECTORY) {
                    char b[MAX_PATH + 2];
                    wsprintfA(b, "[%s]", f->ents[i].name);
                    CharLowerA(b);
                    SendMessageA(f->lb_dirs, LB_ADDSTRING, 0, (LPARAM)b);
                }
        }
        SetDlgItemTextA(f->dlg, stc1, f->dir);
        return;
    }
    if (!f->list)
        return;
    SendMessageA(f->list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(f->list);
    for (int i = 0; i < f->nents; i++) {
        ENTRY *e = &f->ents[i];
        LVITEMA it;
        memset(&it, 0, sizeof it);
        it.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM;
        it.iItem = i;
        it.pszText = e->name;
        it.iImage = entry_icon(e);
        it.lParam = i;
        int at = ListView_InsertItem(f->list, &it);
        char b[64];
        if (!(e->attr & FILE_ATTRIBUTE_DIRECTORY)) {
            wsprintfA(b, "%uKB", (unsigned)((e->size + 1023) / 1024));
            ListView_SetItemText(f->list, at, 1, b);
        }
        type_name(e, b, sizeof b);
        ListView_SetItemText(f->list, at, 2, b);
        FILETIME lt;
        SYSTEMTIME st;
        FileTimeToLocalFileTime(&e->time, &lt);
        FileTimeToSystemTime(&lt, &st);
        wsprintfA(b, "%d/%d/%02d %d:%02d %s", st.wMonth, st.wDay, st.wYear % 100, st.wHour % 12 ? st.wHour % 12 : 12,
                  st.wMinute, st.wHour < 12 ? "AM" : "PM");
        ListView_SetItemText(f->list, at, 3, b);
    }
    SendMessageA(f->list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(f->list, NULL, TRUE);
}

/* the "Look in" combo: My Computer, the drives, and the path to the current folder */
static void fill_lookin(FD *f)
{
    if (f->cb_drives) {
        SendMessageA(f->cb_drives, CB_RESETCONTENT, 0, 0);
        DWORD mask = GetLogicalDrives();
        int sel = 0;
        for (int d = 0; d < 26; d++)
            if (mask & (1u << d)) {
                char b[16];
                wsprintfA(b, "%c:", 'a' + d);
                int i = SendMessageA(f->cb_drives, CB_ADDSTRING, 0, (LPARAM)b);
                if ((f->dir[0] | 0x20) == 'a' + d)
                    sel = i;
            }
        SendMessageA(f->cb_drives, CB_SETCURSEL, sel, 0);
        return;
    }
    if (!f->lookin)
        return;
    f->nlook = 0;
    LOOKIN *l = &f->look[f->nlook++];
    lstrcpyA(l->path, "");
    lstrcpyA(l->label, "My Computer");
    l->level = 0;
    l->icon = IC_COMPUTER;
    int cur = 0;
    DWORD mask = GetLogicalDrives();
    for (int d = 0; d < 26 && f->nlook < 38; d++) {
        if (!(mask & (1u << d)))
            continue;
        char root[4] = { (char)('A' + d), ':', '\\', 0 };
        l = &f->look[f->nlook++];
        lstrcpyA(l->path, root);
        UINT type = GetDriveTypeA(root);
        char vol[64] = "";
        if (type != DRIVE_REMOVABLE && type != DRIVE_CDROM)
            GetVolumeInformationA(root, vol, sizeof vol, NULL, NULL, NULL, NULL, 0);
        if (vol[0]) {
            /* "Infinity95 (C:)" in the original's mixed case */
            char pretty[64];
            lstrcpynA(pretty, vol, sizeof pretty);
            CharLowerA(pretty + 1);
            wsprintfA(l->label, "%s (%c:)", pretty, 'A' + d);
        } else
            wsprintfA(l->label, "%s (%c:)", type == DRIVE_REMOVABLE ? "3\xBD Floppy" : type == DRIVE_CDROM ? "CD-ROM" : "Disk",
                      'A' + d);
        l->level = 1;
        l->icon = type == DRIVE_REMOVABLE ? IC_FLOPPY : type == DRIVE_CDROM ? IC_CDROM : IC_DISK;
        if ((f->dir[0] & ~0x20) == 'A' + d) {
            cur = f->nlook - 1;
            /* the folders down to the current one */
            const char *p = f->dir + 3;
            char acc[MAX_PATH];
            lstrcpynA(acc, root, sizeof acc);
            int level = 2;
            while (*p && f->nlook < 38) {
                const char *e = p;
                while (*e && *e != '\\')
                    e++;
                int len = (int)(e - p);
                if (len) {
                    int al = lstrlenA(acc);
                    if (acc[al - 1] != '\\')
                        acc[al++] = '\\';
                    for (int i = 0; i < len && al < MAX_PATH - 1; i++)
                        acc[al++] = p[i];
                    acc[al] = 0;
                    l = &f->look[f->nlook++];
                    lstrcpyA(l->path, acc);
                    lstrcpynA(l->label, p, CD_MIN(len + 1, (int)sizeof l->label));
                    l->level = level++;
                    l->icon = IC_OPENFOLDER;
                    cur = f->nlook - 1;
                }
                p = *e ? e + 1 : e;
            }
        }
    }
    SendMessageA(f->lookin, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < f->nlook; i++)
        SendMessageA(f->lookin, CB_ADDSTRING, 0, (LPARAM)f->look[i].label);
    SendMessageA(f->lookin, CB_SETCURSEL, cur, 0);
}

static BOOL navigate(FD *f, const char *to)
{
    char path[MAX_PATH];
    lstrcpynA(path, to, sizeof path);
    canonical(path);
    if (!path[0])
        return FALSE;
    char spec[MAX_PATH + 4];
    lstrcpynA(spec, path, MAX_PATH);
    add_slash(spec);
    lstrcatA(spec, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(spec, &fd);
    if (h == INVALID_HANDLE_VALUE && !is_dir(path)) {
        char root[MAX_PATH];
        lstrcpynA(root, path, sizeof root);
        add_slash(root);
        cd_msgbox(f->dlg, MB_OK | MB_ICONEXCLAMATION, f->save ? "Save As" : "Open", "%s is not accessible.\n\nThe device is not ready.", root);
        return FALSE;
    }
    if (h != INVALID_HANDLE_VALUE)
        FindClose(h);
    lstrcpynA(f->dir, path, sizeof f->dir);
    SetCurrentDirectoryA(f->dir);
    read_dir(f);
    fill_list(f);
    fill_lookin(f);
    if (!f->in_init)
        cdn(f, CDN_FOLDERCHANGE, NULL);
    return TRUE;
}

static void go_up(FD *f)
{
    char up[MAX_PATH];
    resolve(f->dir, "..", up);
    if (lstrcmpiA(up, f->dir))
        navigate(f, up);
}

/* the filter currently chosen in "Files of type" */
static void set_filter_index(FD *f, int idx)
{
    OPENFILENAMEA *o = f->ofn;
    f->pattern[0] = 0;
    if (idx == 0 && o->lpstrCustomFilter && o->lpstrCustomFilter[0]) {
        const char *p = o->lpstrCustomFilter + lstrlenA(o->lpstrCustomFilter) + 1;
        lstrcpynA(f->pattern, p, sizeof f->pattern);
        return;
    }
    const char *p = o->lpstrFilter;
    for (int i = 1; p && *p; i++) {
        const char *spec = p + lstrlenA(p) + 1;
        if (i == idx) {
            lstrcpynA(f->pattern, spec, sizeof f->pattern);
            return;
        }
        p = spec + lstrlenA(spec) + 1;
    }
    if (!f->pattern[0])
        lstrcpyA(f->pattern, "*.*");
}

static void fill_types(FD *f)
{
    if (!f->types)
        return;
    OPENFILENAMEA *o = f->ofn;
    SendMessageA(f->types, CB_RESETCONTENT, 0, 0);
    if (o->lpstrCustomFilter && o->lpstrCustomFilter[0]) {
        int i = SendMessageA(f->types, CB_ADDSTRING, 0, (LPARAM)o->lpstrCustomFilter);
        SendMessageA(f->types, CB_SETITEMDATA, i, 0);
    }
    const char *p = o->lpstrFilter;
    for (int n = 1; p && *p; n++) {
        const char *spec = p + lstrlenA(p) + 1;
        int i = SendMessageA(f->types, CB_ADDSTRING, 0, (LPARAM)p);
        SendMessageA(f->types, CB_SETITEMDATA, i, n);
        p = spec + lstrlenA(spec) + 1;
    }
    int want = (int)o->nFilterIndex;
    if (want == 0 && !(o->lpstrCustomFilter && o->lpstrCustomFilter[0]))
        want = 1;
    int count = SendMessageA(f->types, CB_GETCOUNT, 0, 0);
    for (int i = 0; i < count; i++)
        if ((int)SendMessageA(f->types, CB_GETITEMDATA, i, 0) == want) {
            SendMessageA(f->types, CB_SETCURSEL, i, 0);
            return;
        }
    SendMessageA(f->types, CB_SETCURSEL, 0, 0);
}

static int current_filter_index(FD *f)
{
    if (!f->types)
        return f->ofn->nFilterIndex;
    int i = SendMessageA(f->types, CB_GETCURSEL, 0, 0);
    return i < 0 ? 1 : (int)SendMessageA(f->types, CB_GETITEMDATA, i, 0);
}

/* ------------------------------------------------------------------ choosing */
static void set_edit(FD *f, const char *s)
{
    if (f->edit)
        SetWindowTextA(f->edit, s);
}

static void selection_to_edit(FD *f)
{
    if (!f->list)
        return;
    char buf[2048] = "";
    int nsel = 0;
    BOOL multi = (f->ofn->Flags & OFN_ALLOWMULTISELECT) != 0;
    for (int i = ListView_GetNextItem(f->list, -1, LVNI_SELECTED); i >= 0;
         i = ListView_GetNextItem(f->list, i, LVNI_SELECTED)) {
        LVITEMA it;
        memset(&it, 0, sizeof it);
        it.mask = LVIF_PARAM;
        it.iItem = i;
        ListView_GetItem(f->list, &it);
        ENTRY *e = (int)it.lParam < f->nents ? &f->ents[it.lParam] : NULL;
        if (!e || (e->attr & FILE_ATTRIBUTE_DIRECTORY))
            continue;
        if (!multi) {
            lstrcpynA(buf, e->name, sizeof buf);
            nsel = 1;
            break;
        }
        if (lstrlenA(buf) + lstrlenA(e->name) + 4 < (int)sizeof buf) {
            if (nsel)
                lstrcatA(buf, " ");
            lstrcatA(buf, "\"");
            lstrcatA(buf, e->name);
            lstrcatA(buf, "\"");
        }
        nsel++;
    }
    if (nsel == 1 && multi) {
        /* one file needs no quotes */
        int n = lstrlenA(buf);
        if (n >= 2 && buf[0] == '"' && buf[n - 1] == '"') {
            memmove(buf, buf + 1, n - 2);
            buf[n - 2] = 0;
        }
    }
    if (nsel)
        set_edit(f, buf);
    cdn(f, CDN_SELCHANGE, NULL);
}

static int selected_folder(FD *f)
{
    if (!f->list || GetFocus() != f->list)
        return -1;
    int i = ListView_GetNextItem(f->list, -1, LVNI_FOCUSED);
    if (i < 0 || !(ListView_GetItemState(f->list, i, LVIS_SELECTED) & LVIS_SELECTED))
        return -1;
    LVITEMA it;
    memset(&it, 0, sizeof it);
    it.mask = LVIF_PARAM;
    it.iItem = i;
    ListView_GetItem(f->list, &it);
    if ((int)it.lParam < f->nents && (f->ents[it.lParam].attr & FILE_ATTRIBUTE_DIRECTORY))
        return (int)it.lParam;
    return -1;
}

static void split_offsets(const char *full, WORD *off, WORD *ext)
{
    const char *n = name_part(full);
    *off = (WORD)(n - full);
    const char *dot = NULL;
    for (const char *p = n; *p; p++)
        if (*p == '.')
            dot = p;
    *ext = dot ? (WORD)(dot + 1 - full) : 0;
}

/* the dialog's answer: copy the path(s) out, run the checks, ask the hooks */
static BOOL finish_single(FD *f, const char *full)
{
    OPENFILENAMEA *o = f->ofn;
    const char *title = o->lpstrTitle ? o->lpstrTitle : f->save ? "Save As" : "Open";
    const char *name = name_part(full);
    BOOL ex = exists_file(full);
    if (!f->save || (o->Flags & OFN_FILEMUSTEXIST)) {
        if ((o->Flags & OFN_FILEMUSTEXIST) && !ex) {
            cd_msgbox(f->dlg, MB_OK | MB_ICONEXCLAMATION, title,
                      "%s\nFile not found.\nPlease verify the correct file name was given.", name);
            return FALSE;
        }
    }
    if (!ex && (o->Flags & OFN_CREATEPROMPT)) {
        if (cd_msgbox(f->dlg, MB_YESNO | MB_ICONQUESTION, title, "%s\nThis file does not exist.\nDo you want to create it?",
                      name) != IDYES)
            return FALSE;
    }
    if (f->save && ex && (o->Flags & OFN_OVERWRITEPROMPT)) {
        if (cd_msgbox(f->dlg, MB_YESNO | MB_ICONEXCLAMATION, title, "%s already exists.\nDo you want to replace it?",
                      full) != IDYES)
            return FALSE;
    }
    if (ex && f->save && (GetFileAttributesA(full) & FILE_ATTRIBUTE_READONLY) && (o->Flags & OFN_NOREADONLYRETURN)) {
        cd_msgbox(f->dlg, MB_OK | MB_ICONEXCLAMATION, title, "%s\nThis file exists with Read Only attributes.\n"
                                                           "Please use a different file name.", name);
        return FALSE;
    }
    int need = lstrlenA(full) + 1;
    if ((int)o->nMaxFile < need) {
        if (o->lpstrFile && o->nMaxFile >= 2)
            *(WORD *)o->lpstrFile = (WORD)need;
        cd_set_error(FNERR_BUFFERTOOSMALL);
        EndDialog(f->dlg, IDABORT);
        return TRUE;
    }
    lstrcpyA(o->lpstrFile, full);
    split_offsets(full, &o->nFileOffset, &o->nFileExtension);
    if (o->lpstrFileTitle && o->nMaxFileTitle)
        lstrcpynA(o->lpstrFileTitle, name, o->nMaxFileTitle);
    o->Flags &= ~OFN_EXTENSIONDIFFERENT;
    if (f->defext[0] && o->nFileExtension && lstrcmpiA(full + o->nFileExtension, f->defext))
        o->Flags |= OFN_EXTENSIONDIFFERENT;
    return TRUE;
}

static BOOL ask_hooks(FD *f)
{
    if (f->child && cdn(f, CDN_FILEOK, NULL))
        return FALSE;
    if (!f->explorer && f->hook && f->hook(f->dlg, f->msg_fileok, 0, (LPARAM)f->hook_ofn))
        return FALSE;
    return TRUE;
}

static void end_ok(FD *f)
{
    OPENFILENAMEA *o = f->ofn;
    o->nFilterIndex = current_filter_index(f);
    if (o->lpstrCustomFilter && o->nMaxCustFilter && o->nFilterIndex == 0) {
        /* keep the pattern typed last in the custom filter's second string */
    }
    if (IsDlgButtonChecked(f->dlg, chx1))
        o->Flags |= OFN_READONLY;
    else
        o->Flags &= ~OFN_READONLY;
    EndDialog(f->dlg, IDOK);
}

static void on_ok(FD *f)
{
    OPENFILENAMEA *o = f->ofn;
    const char *title = o->lpstrTitle ? o->lpstrTitle : f->save ? "Save As" : "Open";
    char text[2048];
    GetWindowTextA(f->edit, text, sizeof text);
    /* trim */
    char *t = text;
    while (*t == ' ')
        t++;
    int n = lstrlenA(t);
    while (n && t[n - 1] == ' ')
        t[--n] = 0;
    if (!*t) {
        int fi = selected_folder(f);
        if (fi >= 0) {
            char to[MAX_PATH];
            resolve(f->dir, f->ents[fi].name, to);
            navigate(f, to);
        }
        return;
    }
    /* several quoted names */
    if ((o->Flags & OFN_ALLOWMULTISELECT) && t[0] == '"' && n >= 2 && t[n - 1] == '"') {
        const char *names[64];
        char work[2048];
        lstrcpynA(work, t, sizeof work);
        int cnt = 0;
        char *p = work;
        while (*p && cnt < 64) {
            while (*p == ' ')
                p++;
            if (*p != '"')
                break;
            char *s = ++p;
            while (*p && *p != '"')
                p++;
            if (*p)
                *p++ = 0;
            names[cnt++] = s;
        }
        if (cnt > 1) {
            for (int i = 0; i < cnt; i++) {
                char full[MAX_PATH];
                resolve(f->dir, names[i], full);
                if ((o->Flags & OFN_FILEMUSTEXIST) && !exists_file(full)) {
                    cd_msgbox(f->dlg, MB_OK | MB_ICONEXCLAMATION, title,
                              "%s\nFile not found.\nPlease verify the correct file name was given.", names[i]);
                    return;
                }
            }
            /* "dir\0name\0name\0\0" (Explorer) or "dir name name" (old style, short names) */
            int need = lstrlenA(f->dir) + 2;
            for (int i = 0; i < cnt; i++)
                need += lstrlenA(names[i]) + 1;
            if ((int)o->nMaxFile < need) {
                if (o->lpstrFile && o->nMaxFile >= 2)
                    *(WORD *)o->lpstrFile = (WORD)need;
                cd_set_error(FNERR_BUFFERTOOSMALL);
                EndDialog(f->dlg, IDABORT);
                return;
            }
            char *out = o->lpstrFile;
            lstrcpyA(out, f->dir);
            int k = lstrlenA(out);
            o->nFileOffset = (WORD)(k + 1);
            o->nFileExtension = 0;
            for (int i = 0; i < cnt; i++) {
                out[k++] = f->explorer ? 0 : ' ';
                lstrcpyA(out + k, names[i]);
                k += lstrlenA(names[i]);
            }
            out[k++] = 0;
            out[k] = 0;
            if (!ask_hooks(f))
                return;
            end_ok(f);
            return;
        }
        if (cnt == 1)
            lstrcpynA(t, names[0], sizeof text);
    } else if (t[0] == '"' && n >= 2 && t[n - 1] == '"') {
        t[n - 1] = 0;
        t++;
    }
    /* a wildcard filters the list (and may name a folder first) */
    if (has_wild(t)) {
        char full[MAX_PATH];
        resolve(f->dir, t, full);
        char folder[MAX_PATH];
        lstrcpynA(folder, full, sizeof folder);
        char *nm = (char *)name_part(folder);
        lstrcpynA(f->pattern, nm, sizeof f->pattern);
        *nm = 0;
        if (folder[0] && lstrcmpiA(folder, f->dir) && is_dir(folder)) {
            navigate(f, folder);
        } else {
            read_dir(f);
            fill_list(f);
        }
        set_edit(f, f->pattern);
        return;
    }
    char full[MAX_PATH];
    resolve(f->dir, t, full);
    if (is_dir(full)) {
        if (navigate(f, full))
            set_edit(f, "");
        return;
    }
    int tl = lstrlenA(t);
    if (tl && (t[tl - 1] == '\\' || t[tl - 1] == '/' || t[tl - 1] == ':')) {
        cd_msgbox(f->dlg, MB_OK | MB_ICONEXCLAMATION, title, "The folder '%s' does not exist.", t);
        return;
    }
    /* the name must be a valid file name */
    const char *nm = name_part(full);
    for (const char *p = nm; *p; p++)
        if (*p == '<' || *p == '>' || *p == '|' || *p == '"' || (BYTE)*p < ' ') {
            cd_msgbox(f->dlg, MB_OK | MB_ICONEXCLAMATION, title, "%s\nThe filename is not valid.", nm);
            return;
        }
    if (!*nm)
        return;
    /* its folder must exist */
    char parent[MAX_PATH];
    lstrcpynA(parent, full, sizeof parent);
    *((char *)name_part(parent)) = 0;
    canonical(parent);
    if (!is_dir(parent)) {
        cd_msgbox(f->dlg, MB_OK | MB_ICONEXCLAMATION, title,
                  "The path '%s' does not exist.\nPlease verify the correct path was given.", parent);
        return;
    }
    /* default extension */
    BOOL has_ext = FALSE;
    for (const char *p = nm; *p; p++)
        if (*p == '.')
            has_ext = TRUE;
    if (!has_ext && f->defext[0] && (f->save || !exists_file(full))) {
        char with[MAX_PATH];
        wsprintfA(with, "%s.%s", full, f->defext);
        if (f->save || exists_file(with) || (o->Flags & OFN_FILEMUSTEXIST))
            lstrcpynA(full, with, sizeof full);
    }
    if (!finish_single(f, full))
        return;
    if (!IsWindow(f->dlg))
        return;
    if (!ask_hooks(f))
        return;
    end_ok(f);
}

/* ------------------------------------------------------------------ building the dialog */
static const DLGTEMPLATE *build_template(DLGT *t, FD *f)
{
    OPENFILENAMEA *o = f->ofn;
    const char *title = o->lpstrTitle ? o->lpstrTitle : f->save ? "Save As" : "Open";
    dt_begin(t, WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_3DLOOK | WS_CLIPCHILDREN,
             280, 164, title);
    dt_item(t, WS_VISIBLE, 0, 7, 6, 42, 8, stc4, DT_STATIC, f->save ? "Save &in:" : "Look &in:");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS, 0, 50, 3,
            138, 150, cmb2, DT_COMBOBOX, "");
    dt_item(t, WS_VISIBLE | CCS_NORESIZE | CCS_NODIVIDER | CCS_NOPARENTALIGN | TBSTYLE_TOOLTIPS | TBSTYLE_FLAT, 0, 192, 2,
            84, 15, ID_TOOLBAR, TOOLBARCLASSNAMEA, "");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | LVS_LIST | LVS_SHOWSELALWAYS | LVS_EDITLABELS | LVS_AUTOARRANGE |
                   ((o->Flags & OFN_ALLOWMULTISELECT) ? 0 : LVS_SINGLESEL),
            WS_EX_CLIENTEDGE, 7, 21, 266, 83, lst1, WC_LISTVIEWA, "");
    dt_item(t, WS_VISIBLE, 0, 7, 112, 46, 8, stc3, DT_STATIC, "File &name:");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, 0, 55, 110, 159, 12, edt1, DT_EDIT, "");
    dt_item(t, WS_VISIBLE, 0, 7, 130, 46, 8, stc2, DT_STATIC, f->save ? "Save as &type:" : "Files of &type:");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 0, 55, 128, 159, 100, cmb1, DT_COMBOBOX, "");
    dt_item(t, ((o->Flags & OFN_HIDEREADONLY) ? 0 : WS_VISIBLE) | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 55, 145, 100, 10, chx1,
            DT_BUTTON, "Open as &read-only");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 223, 110, 50, 14, IDOK, DT_BUTTON,
            f->save ? "&Save" : "&Open");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 223, 128, 50, 14, IDCANCEL, DT_BUTTON, "Cancel");
    dt_item(t, ((o->Flags & OFN_SHOWHELP) ? WS_VISIBLE : 0) | WS_TABSTOP | BS_PUSHBUTTON, 0, 223, 145, 50, 14, pshHelp,
            DT_BUTTON, "&Help");
    return dt_get(t);
}

static void setup_toolbar(FD *f)
{
    if (!f->toolbar)
        return;
    SendMessageA(f->toolbar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    TBADDBITMAP ab = { HINST_COMMCTRL, IDB_VIEW_SMALL_COLOR };
    SendMessageA(f->toolbar, TB_ADDBITMAP, 12, (LPARAM)&ab);
    TBBUTTON b[5];
    memset(b, 0, sizeof b);
    b[0].iBitmap = VIEW_PARENTFOLDER;
    b[0].idCommand = TB_UP;
    b[0].fsState = TBSTATE_ENABLED;
    b[1].iBitmap = VIEW_NEWFOLDER;
    b[1].idCommand = TB_NEWFOLDER;
    b[1].fsState = TBSTATE_ENABLED;
    b[2].fsStyle = TBSTYLE_SEP;
    b[3].iBitmap = VIEW_LIST;
    b[3].idCommand = TB_LIST;
    b[3].fsState = TBSTATE_ENABLED | TBSTATE_CHECKED;
    b[3].fsStyle = TBSTYLE_CHECKGROUP;
    b[4].iBitmap = VIEW_DETAILS;
    b[4].idCommand = TB_DETAILS;
    b[4].fsState = TBSTATE_ENABLED;
    b[4].fsStyle = TBSTYLE_CHECKGROUP;
    for (int i = 0; i < 5; i++)
        b[i].iString = -1;
    SendMessageA(f->toolbar, TB_ADDBUTTONSA, 5, (LPARAM)b);
}

static void setup_list(FD *f)
{
    if (!f->list)
        return;
    ListView_SetImageList(f->list, f->il_small, LVSIL_SMALL);
    ListView_SetImageList(f->list, f->il_large, LVSIL_NORMAL);
    static const char *cols[] = { "Name", "Size", "Type", "Modified" };
    static const int widths[] = { 150, 60, 100, 110 };
    for (int i = 0; i < 4; i++) {
        LVCOLUMNA c;
        memset(&c, 0, sizeof c);
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        c.fmt = i == 1 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        c.cx = widths[i];
        c.pszText = (char *)cols[i];
        c.iSubItem = i;
        ListView_InsertColumn(f->list, i, &c);
    }
}

static void set_view(FD *f, BOOL details)
{
    f->details = details;
    if (!f->list)
        return;
    DWORD st = GetWindowLongA(f->list, GWL_STYLE);
    SetWindowLongA(f->list, GWL_STYLE, (st & ~LVS_TYPEMASK) | (details ? LVS_REPORT : LVS_LIST));
    SendMessageA(f->toolbar, TB_CHECKBUTTON, details ? TB_DETAILS : TB_LIST, TRUE);
}

static void new_folder(FD *f)
{
    char path[MAX_PATH];
    for (int i = 1; i < 100; i++) {
        char name[32];
        if (i == 1)
            lstrcpyA(name, "New Folder");
        else
            wsprintfA(name, "New Folder (%d)", i);
        resolve(f->dir, name, path);
        if (GetFileAttributesA(path) != 0xFFFFFFFF)
            continue;
        if (!CreateDirectoryA(path, NULL)) {
            cd_msgbox(f->dlg, MB_OK | MB_ICONEXCLAMATION, "Error Creating Folder", "Unable to create the folder '%s'.", name);
            return;
        }
        read_dir(f);
        fill_list(f);
        LVFINDINFOA fi;
        memset(&fi, 0, sizeof fi);
        fi.flags = LVFI_STRING;
        fi.psz = name;
        int at = ListView_FindItem(f->list, -1, &fi);
        if (at >= 0) {
            SetFocus(f->list);
            ListView_SetItemState(f->list, at, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EditLabel(f->list, at);
        }
        return;
    }
}

/* the Explorer hook's child dialog, made from its template or an empty one */
static INT_PTR CALLBACK nothing(HWND h, UINT m, WPARAM w, LPARAM l);

static void create_child(FD *f, BOOL wide, HINSTANCE app_inst)
{
    OPENFILENAMEA *o = f->ofn;
    const DLGTEMPLATE *tmpl = NULL;
    DLGT empty;
    memset(&empty, 0, sizeof empty);
    if (o->Flags & OFN_ENABLETEMPLATEHANDLE)
        tmpl = cd_app_template(o->hInstance, NULL, TRUE, wide);
    else if (o->Flags & OFN_ENABLETEMPLATE)
        tmpl = cd_app_template(o->hInstance, o->lpTemplateName, FALSE, wide);
    if (!tmpl) {
        dt_begin(&empty, WS_CHILD | DS_CONTROL | DS_3DLOOK | WS_CLIPSIBLINGS, 0, 0, "");
        tmpl = dt_get(&empty);
    }
    DLGPROC proc = (o->Flags & OFN_ENABLEHOOK) && o->lpfnHook ? (DLGPROC)o->lpfnHook : NULL;
    if (!proc)
        proc = nothing;
    f->child = wide ? CreateDialogIndirectParamW(app_inst, (LPCDLGTEMPLATEW)tmpl, f->dlg, proc, (LPARAM)f->hook_ofn)
                    : CreateDialogIndirectParamA(app_inst, tmpl, f->dlg, proc, (LPARAM)f->hook_ofn);
    dt_free(&empty);
    if (!f->child)
        return;
    /* the child's own controls go below the standard ones; the dialog grows to hold them */
    RECT cr, dr;
    GetWindowRect(f->child, &cr);
    GetClientRect(f->dlg, &dr);
    int cw = cr.right - cr.left, ch = cr.bottom - cr.top;
    HWND stc = GetDlgItem(f->child, stc32);
    int top = dr.bottom;
    if (stc) {
        /* a stc32 area marks where the standard controls go: keep them at the top-left */
        top = dr.bottom;
    }
    SetWindowPos(f->child, HWND_BOTTOM, 0, top, CD_MAX(cw, dr.right), ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (ch > 0 || cw > dr.right) {
        RECT wr;
        GetWindowRect(f->dlg, &wr);
        SetWindowPos(f->dlg, NULL, 0, 0, wr.right - wr.left + CD_MAX(0, cw - dr.right), wr.bottom - wr.top + ch,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static INT_PTR CALLBACK nothing(HWND h, UINT m, WPARAM w, LPARAM l) { return m == WM_INITDIALOG; }

static void init_dialog(FD *f, HWND dlg)
{
    OPENFILENAMEA *o = f->ofn;
    f->dlg = dlg;
    f->in_init = TRUE;
    SetPropA(dlg, fdprop, f);
    f->list = GetDlgItem(dlg, lst1);
    f->edit = GetDlgItem(dlg, edt1);
    f->types = GetDlgItem(dlg, cmb1);
    f->lookin = GetDlgItem(dlg, cmb2);
    f->toolbar = GetDlgItem(dlg, ID_TOOLBAR);
    /* an application template in the old style has list boxes instead */
    char cls[32] = "";
    if (f->list)
        GetClassNameA(f->list, cls, sizeof cls);
    if (f->list && !lstrcmpiA(cls, "ListBox")) {
        f->lb_files = f->list;
        f->list = NULL;
        f->lb_dirs = GetDlgItem(dlg, lst2);
        f->cb_drives = f->lookin;
        f->lookin = NULL;
    }
    f->il_small = make_icons(16);
    f->il_large = make_icons(32);
    setup_toolbar(f);
    setup_list(f);
    if (o->lpstrTitle)
        SetWindowTextA(dlg, o->lpstrTitle);
    if (o->Flags & OFN_READONLY)
        CheckDlgButton(dlg, chx1, BST_CHECKED);
    if (o->Flags & OFN_HIDEREADONLY)
        ShowWindow(GetDlgItem(dlg, chx1), SW_HIDE);
    if (!(o->Flags & OFN_SHOWHELP))
        ShowWindow(GetDlgItem(dlg, pshHelp), SW_HIDE);
    if (f->edit)
        SendMessageA(f->edit, EM_LIMITTEXT, MAX_PATH, 0);
    fill_types(f);
    set_filter_index(f, current_filter_index(f));
    /* where to start: the initial directory, the path in lpstrFile, or here */
    char start[MAX_PATH] = "", initial_name[MAX_PATH] = "";
    if (o->lpstrFile && o->lpstrFile[0]) {
        char tmp[MAX_PATH];
        lstrcpynA(tmp, o->lpstrFile, sizeof tmp);
        if (has_wild(tmp)) {
            lstrcpynA(f->pattern, name_part(tmp), sizeof f->pattern);
            lstrcpynA(initial_name, f->pattern, sizeof initial_name);
            *((char *)name_part(tmp)) = 0;
            if (tmp[0])
                resolve(f->startdir, tmp, start);
        } else if (name_part(tmp) != tmp) {
            char full[MAX_PATH];
            resolve(f->startdir, tmp, full);
            if (is_dir(full))
                lstrcpyA(start, full);
            else {
                lstrcpynA(initial_name, name_part(full), sizeof initial_name);
                *((char *)name_part(full)) = 0;
                canonical(full);
                lstrcpyA(start, full);
            }
        } else
            lstrcpynA(initial_name, tmp, sizeof initial_name);
    }
    if (!start[0] && o->lpstrInitialDir && o->lpstrInitialDir[0])
        resolve(f->startdir, o->lpstrInitialDir, start);
    if (!start[0] || !navigate(f, start)) {
        if (!navigate(f, f->startdir))
            navigate(f, "C:\\");
    }
    set_edit(f, initial_name);
    if (f->list)
        ListView_SetExtendedListViewStyle(f->list, 0);
    cd_center(dlg, o->hwndOwner);
    f->in_init = FALSE;
}

static void on_drawitem(FD *f, DRAWITEMSTRUCT *di)
{
    if (di->CtlID != cmb2 || (int)di->itemID < 0 || (int)di->itemID >= f->nlook)
        return;
    LOOKIN *l = &f->look[di->itemID];
    BOOL in_edit = (di->itemState & ODS_COMBOBOXEDIT) != 0;
    int x = di->rcItem.left + 2 + (in_edit ? 0 : l->level * 10);
    COLORREF bk = GetSysColor((di->itemState & ODS_SELECTED) ? COLOR_HIGHLIGHT : COLOR_WINDOW);
    COLORREF fg = GetSysColor((di->itemState & ODS_SELECTED) ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT);
    HBRUSH b = CreateSolidBrush(GetSysColor(COLOR_WINDOW));
    FillRect(di->hDC, &di->rcItem, b);
    DeleteObject(b);
    ImageList_Draw(f->il_small, l->icon, di->hDC, x, di->rcItem.top + (di->rcItem.bottom - di->rcItem.top - 16) / 2,
                   ILD_TRANSPARENT);
    RECT tr = di->rcItem;
    tr.left = x + 19;
    SIZE sz;
    GetTextExtentPoint32A(di->hDC, l->label, lstrlenA(l->label), &sz);
    tr.right = CD_MIN(tr.right, tr.left + sz.cx + 4);
    b = CreateSolidBrush(bk);
    FillRect(di->hDC, &tr, b);
    DeleteObject(b);
    SetBkMode(di->hDC, TRANSPARENT);
    SetTextColor(di->hDC, fg);
    tr.left += 2;
    DrawTextA(di->hDC, l->label, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    if (di->itemState & ODS_FOCUS) {
        tr.left -= 2;
        DrawFocusRect(di->hDC, &tr);
    }
}

static LRESULT cdm(FD *f, UINT msg, WPARAM wp, LPARAM lp)
{
    char buf[MAX_PATH * 2];
    const char *s = NULL;
    switch (msg) {
    case CDM_GETSPEC:
        GetWindowTextA(f->edit, buf, sizeof buf);
        s = buf;
        break;
    case CDM_GETFILEPATH: {
        char t[MAX_PATH];
        GetWindowTextA(f->edit, t, sizeof t);
        resolve(f->dir, t[0] ? t : ".", buf);
        s = buf;
        break;
    }
    case CDM_GETFOLDERPATH:
        s = f->dir;
        break;
    case CDM_GETFOLDERIDLIST:
        return 0;
    case CDM_SETCONTROLTEXT:
        SetDlgItemTextA(f->dlg, (int)wp, (const char *)lp);
        return 0;
    case CDM_HIDECONTROL:
        ShowWindow(GetDlgItem(f->dlg, (int)wp), SW_HIDE);
        return 0;
    case CDM_SETDEFEXT:
        lstrcpynA(f->defext, lp ? (const char *)lp : "", sizeof f->defext);
        return 0;
    }
    /* the answer is the size needed, whether or not it fitted */
    if (lp && (int)wp > 0)
        lstrcpynA((char *)lp, s, (int)wp);
    return lstrlenA(s) + 1;
}

static INT_PTR CALLBACK file_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    FD *f = GetPropA(dlg, fdprop);
    if (msg == WM_INITDIALOG) {
        f = (FD *)lp;
        init_dialog(f, dlg);
        if (f->explorer && (f->ofn->Flags & (OFN_ENABLEHOOK | OFN_ENABLETEMPLATE | OFN_ENABLETEMPLATEHANDLE)))
            create_child(f, FALSE, f->ofn->hInstance);
        if (f->child)
            cdn(f, CDN_INITDONE, NULL);
        BOOL r = TRUE;
        if (!f->explorer && f->hook)
            r = f->hook(dlg, WM_INITDIALOG, 0, (LPARAM)f->hook_ofn);
        if (f->edit && r) {
            SetFocus(f->edit);
            SendMessageA(f->edit, EM_SETSEL, 0, -1);
            return FALSE;
        }
        return r;
    }
    if (!f)
        return FALSE;
    /* an old-style hook sees everything first */
    if (!f->explorer && f->hook && msg != WM_INITDIALOG) {
        INT_PTR r = f->hook(dlg, msg, wp, lp);
        if (r)
            return r;
    }
    if (msg >= CDM_FIRST && msg <= CDM_SETDEFEXT) {
        SetWindowLongA(dlg, DWL_MSGRESULT, cdm(f, msg, wp, lp));
        return TRUE;
    }
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDOK:
            if (f->lb_dirs && GetFocus() == f->lb_dirs) {
                int i = SendMessageA(f->lb_dirs, LB_GETCURSEL, 0, 0);
                char b[MAX_PATH + 2], to[MAX_PATH];
                if (i >= 0 && SendMessageA(f->lb_dirs, LB_GETTEXT, i, (LPARAM)b) > 2) {
                    b[lstrlenA(b) - 1] = 0;
                    resolve(f->dir, b + 1, to);
                    navigate(f, to);
                }
                return TRUE;
            }
            on_ok(f);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        case pshHelp:
            cdn(f, CDN_HELP, NULL);
            if (f->ofn->hwndOwner)
                SendMessageA(f->ofn->hwndOwner, f->msg_help, (WPARAM)dlg, (LPARAM)f->hook_ofn);
            return TRUE;
        case TB_UP:
            go_up(f);
            return TRUE;
        case TB_NEWFOLDER:
            new_folder(f);
            return TRUE;
        case TB_LIST:
            set_view(f, FALSE);
            return TRUE;
        case TB_DETAILS:
            set_view(f, TRUE);
            return TRUE;
        case cmb1:
            if (HIWORD(wp) == CBN_SELCHANGE) {
                set_filter_index(f, current_filter_index(f));
                read_dir(f);
                fill_list(f);
                cdn(f, CDN_TYPECHANGE, NULL);
            }
            return TRUE;
        case cmb2:
            if (HIWORD(wp) == CBN_SELENDOK) {
                int i = SendMessageA((HWND)lp, CB_GETCURSEL, 0, 0);
                if (f->cb_drives) {
                    char b[8];
                    if (i >= 0 && SendMessageA(f->cb_drives, CB_GETLBTEXT, i, (LPARAM)b) >= 2) {
                        char to[4] = { b[0], ':', '\\', 0 };
                        if (!navigate(f, to))
                            fill_lookin(f);
                    }
                } else if (i >= 0 && i < f->nlook && f->look[i].path[0]) {
                    char to[MAX_PATH];
                    lstrcpyA(to, f->look[i].path);
                    if (!navigate(f, to))
                        fill_lookin(f);
                } else
                    fill_lookin(f);
            }
            return TRUE;
        case lst1:
            if (f->lb_files && (HIWORD(wp) == LBN_SELCHANGE || HIWORD(wp) == LBN_DBLCLK)) {
                int i = SendMessageA(f->lb_files, LB_GETCURSEL, 0, 0);
                char b[MAX_PATH];
                if (i >= 0 && SendMessageA(f->lb_files, LB_GETTEXT, i, (LPARAM)b) > 0) {
                    set_edit(f, b);
                    if (f->hook)
                        f->hook(dlg, f->msg_lbselch, lst1, MAKELPARAM(i, CD_LBSELCHANGE));
                    if (HIWORD(wp) == LBN_DBLCLK)
                        on_ok(f);
                }
            }
            return TRUE;
        case lst2:
            if (f->lb_dirs && HIWORD(wp) == LBN_DBLCLK) {
                int i = SendMessageA(f->lb_dirs, LB_GETCURSEL, 0, 0);
                char b[MAX_PATH + 2], to[MAX_PATH];
                if (i >= 0 && SendMessageA(f->lb_dirs, LB_GETTEXT, i, (LPARAM)b) > 2) {
                    b[lstrlenA(b) - 1] = 0;
                    resolve(f->dir, b + 1, to);
                    navigate(f, to);
                }
            }
            return TRUE;
        }
        break;
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        if (nm->code == TTN_NEEDTEXTA) {
            NMTTDISPINFOA *di = (NMTTDISPINFOA *)lp;
            static const char *tips[] = { "Up One Level", "Create New Folder", "List", "Details" };
            UINT id = (UINT)nm->idFrom;
            if (id >= TB_UP && id <= TB_DETAILS)
                lstrcpyA(di->szText, tips[id - TB_UP]);
            return TRUE;
        }
        if (nm->hwndFrom != f->list)
            break;
        switch (nm->code) {
        case LVN_ITEMCHANGED: {
            NMLISTVIEW *lv = (NMLISTVIEW *)lp;
            if ((lv->uChanged & LVIF_STATE) && ((lv->uNewState ^ lv->uOldState) & LVIS_SELECTED))
                selection_to_edit(f);
            return TRUE;
        }
        case NM_DBLCLK:
        case NM_RETURN: {
            int i = ListView_GetNextItem(f->list, -1, LVNI_FOCUSED);
            if (nm->code == NM_DBLCLK)
                i = ((NMITEMACTIVATE *)lp)->iItem >= 0 ? ((NMITEMACTIVATE *)lp)->iItem : -1;
            if (i < 0)
                return TRUE;
            LVITEMA it;
            memset(&it, 0, sizeof it);
            it.mask = LVIF_PARAM;
            it.iItem = i;
            ListView_GetItem(f->list, &it);
            if ((int)it.lParam >= f->nents)
                return TRUE;
            ENTRY *e = &f->ents[it.lParam];
            if (e->attr & FILE_ATTRIBUTE_DIRECTORY) {
                char to[MAX_PATH];
                resolve(f->dir, e->name, to);
                navigate(f, to);
            } else {
                set_edit(f, e->name);
                on_ok(f);
            }
            return TRUE;
        }
        case LVN_KEYDOWN:
            if (((NMLVKEYDOWN *)lp)->wVKey == VK_BACK)
                go_up(f);
            return TRUE;
        case LVN_ENDLABELEDITA: {
            NMLVDISPINFOA *di = (NMLVDISPINFOA *)lp;
            if (!di->item.pszText || !di->item.pszText[0])
                return TRUE;
            LVITEMA it;
            memset(&it, 0, sizeof it);
            it.mask = LVIF_PARAM;
            it.iItem = di->item.iItem;
            ListView_GetItem(f->list, &it);
            if ((int)it.lParam >= f->nents)
                return TRUE;
            char from[MAX_PATH], to[MAX_PATH];
            resolve(f->dir, f->ents[it.lParam].name, from);
            resolve(f->dir, di->item.pszText, to);
            BOOL ok = MoveFileA(from, to);
            if (!ok)
                cd_msgbox(dlg, MB_OK | MB_ICONEXCLAMATION, "Error Renaming File", "Cannot rename %s.",
                          f->ents[it.lParam].name);
            else
                lstrcpynA(f->ents[it.lParam].name, di->item.pszText, MAX_PATH);
            SetWindowLongA(dlg, DWL_MSGRESULT, ok);
            return TRUE;
        }
        }
        break;
    }
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *mi = (MEASUREITEMSTRUCT *)lp;
        if (mi->CtlID == cmb2) {
            mi->itemHeight = 16;
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM:
        if (wp == cmb2 && !f->cb_drives) {
            on_drawitem(f, (DRAWITEMSTRUCT *)lp);
            return TRUE;
        }
        break;
    case WM_DESTROY:
        if (f->child) {
            DestroyWindow(f->child);
            f->child = NULL;
        }
        RemovePropA(dlg, fdprop);
        return FALSE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ entry points */
static BOOL file_dialog(OPENFILENAMEA *o, void *hook_ofn, BOOL save, BOOL wide)
{
    cd_set_error(0);
    if (!o)
        return FALSE;
    if (o->lStructSize != sizeof(OPENFILENAMEA) && o->lStructSize != OPENFILENAME_SIZE_VERSION_400A) {
        cd_set_error(CDERR_STRUCTSIZE);
        return FALSE;
    }
    if (!o->lpstrFile || !cd_owner_ok(o->hwndOwner)) {
        cd_set_error(CDERR_INITIALIZATION);
        return FALSE;
    }
    if ((o->Flags & OFN_ENABLEHOOK) && !o->lpfnHook) {
        cd_set_error(CDERR_NOHOOK);
        return FALSE;
    }
    FD *f = CD_ALLOC(sizeof *f);
    if (!f) {
        cd_set_error(CDERR_MEMALLOCFAILURE);
        return FALSE;
    }
    f->ofn = o;
    f->hook_ofn = hook_ofn;
    f->save = save;
    f->explorer = (o->Flags & OFN_EXPLORER) || !(o->Flags & (OFN_ENABLEHOOK | OFN_ENABLETEMPLATE | OFN_ENABLETEMPLATEHANDLE));
    f->hook = (o->Flags & OFN_ENABLEHOOK) ? o->lpfnHook : NULL;
    f->msg_fileok = RegisterWindowMessageA(FILEOKSTRINGA);
    f->msg_lbselch = RegisterWindowMessageA(LBSELCHSTRINGA);
    f->msg_help = RegisterWindowMessageA(HELPMSGSTRINGA);
    GetCurrentDirectoryA(sizeof f->startdir, f->startdir);
    canonical(f->startdir);
    if (o->lpstrDefExt) {
        const char *e = o->lpstrDefExt;
        while (*e == '.')
            e++;
        lstrcpynA(f->defext, e, sizeof f->defext);
    }
    DLGT t;
    memset(&t, 0, sizeof t);
    const DLGTEMPLATE *tmpl = NULL;
    HINSTANCE tinst = cd_inst;
    if (!f->explorer && (o->Flags & (OFN_ENABLETEMPLATE | OFN_ENABLETEMPLATEHANDLE))) {
        /* the old style: the application's template replaces the whole dialog */
        tmpl = cd_app_template(o->hInstance, o->lpTemplateName, (o->Flags & OFN_ENABLETEMPLATEHANDLE) != 0, wide);
        tinst = o->hInstance;
        if (!tmpl) {
            CD_FREE(f);
            return FALSE;
        }
    } else
        tmpl = build_template(&t, f);
    if (!tmpl) {
        cd_set_error(CDERR_MEMALLOCFAILURE);
        CD_FREE(f);
        return FALSE;
    }
    INT_PTR r = DialogBoxIndirectParamA(tinst, tmpl, o->hwndOwner, file_proc, (LPARAM)f);
    dt_free(&t);
    if (f->il_small)
        ImageList_Destroy(f->il_small);
    if (f->il_large)
        ImageList_Destroy(f->il_large);
    CD_FREE(f->ents);
    /* the current directory follows the dialog unless asked not to */
    if (r != IDOK || (o->Flags & OFN_NOCHANGEDIR))
        SetCurrentDirectoryA(f->startdir);
    else
        SetCurrentDirectoryA(f->dir);
    CD_FREE(f);
    if (r == -1)
        cd_set_error(CDERR_DIALOGFAILURE);
    return r == IDOK;
}

BOOL WINAPI GetOpenFileNameA(LPOPENFILENAMEA o) { return file_dialog(o, o, FALSE, FALSE); }
BOOL WINAPI GetSaveFileNameA(LPOPENFILENAMEA o) { return file_dialog(o, o, TRUE, FALSE); }

/* the wide forms work on an ANSI copy and translate the results back */
static BOOL file_dialog_w(LPOPENFILENAMEW w, BOOL save)
{
    cd_set_error(0);
    if (!w)
        return FALSE;
    if (w->lStructSize != sizeof(OPENFILENAMEW) && w->lStructSize != OPENFILENAME_SIZE_VERSION_400W) {
        cd_set_error(CDERR_STRUCTSIZE);
        return FALSE;
    }
    OPENFILENAMEA a;
    memset(&a, 0, sizeof a);
    a.lStructSize = sizeof a;
    a.hwndOwner = w->hwndOwner;
    a.hInstance = w->hInstance;
    char *filter = cd_multi_w2a(w->lpstrFilter);
    a.lpstrFilter = filter;
    char *custom = NULL;
    if (w->lpstrCustomFilter && w->nMaxCustFilter) {
        custom = CD_ALLOC(w->nMaxCustFilter * 2 + 2);
        if (custom) {
            WideCharToMultiByte(CP_ACP, 0, w->lpstrCustomFilter, w->nMaxCustFilter, custom, w->nMaxCustFilter * 2, NULL,
                                NULL);
            a.lpstrCustomFilter = custom;
            a.nMaxCustFilter = w->nMaxCustFilter * 2;
        }
    }
    a.nFilterIndex = w->nFilterIndex;
    char *file = CD_ALLOC(w->nMaxFile * 2 + 2);
    if (!file) {
        CD_FREE(filter);
        CD_FREE(custom);
        cd_set_error(CDERR_MEMALLOCFAILURE);
        return FALSE;
    }
    if (w->lpstrFile)
        cd_w2a(w->lpstrFile, file, w->nMaxFile * 2);
    a.lpstrFile = w->lpstrFile ? file : NULL;
    a.nMaxFile = w->nMaxFile;
    char title[MAX_PATH] = "";
    a.lpstrFileTitle = w->lpstrFileTitle ? title : NULL;
    a.nMaxFileTitle = w->lpstrFileTitle ? CD_MIN(w->nMaxFileTitle, (DWORD)sizeof title) : 0;
    char *idir = cd_strdup_w(w->lpstrInitialDir), *ttl = cd_strdup_w(w->lpstrTitle), *ext = cd_strdup_w(w->lpstrDefExt);
    a.lpstrInitialDir = idir;
    a.lpstrTitle = ttl;
    a.lpstrDefExt = ext;
    a.Flags = w->Flags;
    a.lCustData = w->lCustData;
    a.lpfnHook = w->lpfnHook;
    a.lpTemplateName = (LPCSTR)w->lpTemplateName;   /* resources are looked up wide */
    BOOL ok = file_dialog(&a, w, save, TRUE);
    w->Flags = a.Flags;
    w->nFilterIndex = a.nFilterIndex;
    if (ok || CommDlgExtendedError() == FNERR_BUFFERTOOSMALL) {
        if (CommDlgExtendedError() == FNERR_BUFFERTOOSMALL) {
            if (w->nMaxFile >= 1)
                *(WORD *)w->lpstrFile = *(WORD *)file;
        } else {
            /* the result may be several strings: the folder, then each name */
            int len = lstrlenA(file) + 1;
            if ((a.Flags & OFN_ALLOWMULTISELECT) && a.nFileOffset && !file[a.nFileOffset - 1]) {
                while (file[len])
                    len += lstrlenA(file + len) + 1;
                len++;
            }
            MultiByteToWideChar(CP_ACP, 0, file, len, w->lpstrFile, w->nMaxFile);
            w->nFileOffset = a.nFileOffset;
            w->nFileExtension = a.nFileExtension;
            if (w->lpstrFileTitle && w->nMaxFileTitle)
                cd_a2w(title, w->lpstrFileTitle, w->nMaxFileTitle);
        }
    }
    CD_FREE(filter);
    CD_FREE(custom);
    CD_FREE(file);
    CD_FREE(idir);
    CD_FREE(ttl);
    CD_FREE(ext);
    return ok;
}

BOOL WINAPI GetOpenFileNameW(LPOPENFILENAMEW o) { return file_dialog_w(o, FALSE); }
BOOL WINAPI GetSaveFileNameW(LPOPENFILENAMEW o) { return file_dialog_w(o, TRUE); }
