/* Icon extraction (ExtractIcon*, from EXE/DLL RT_GROUP_ICON resources and
 * .ICO files), SHGetFileInfo and the system image list. */
#include "sh.h"
#include "peres.h"
#include <commctrl.h>

#pragma pack(push, 2)
typedef struct {
    BYTE w, h, colors, res;
    WORD planes, bpp;
    DWORD bytes;
    WORD id;
} GRPENTRY;
typedef struct {
    BYTE w, h, colors, res;
    WORD planes, bpp;
    DWORD bytes;
    DWORD offset;
} FILEENTRY;
#pragma pack(pop)

/* choose the image nearest to size, deepest colour first */
static int pick_entry(const BYTE *dir, int n, BOOL file, int size)
{
    int best = -1, bestscore = 0x7FFFFFFF;
    for (int i = 0; i < n; i++) {
        int w, bpp;
        if (file) {
            const FILEENTRY *e = (const FILEENTRY *)(dir + 6) + i;
            w = e->w ? e->w : 256;
            bpp = e->bpp ? e->bpp : (e->colors == 0 ? 8 : e->colors <= 2 ? 1 : e->colors <= 16 ? 4 : 8);
        } else {
            const GRPENTRY *e = (const GRPENTRY *)(dir + 6) + i;
            w = e->w ? e->w : 256;
            bpp = e->bpp ? e->bpp : (e->colors == 0 ? 8 : e->colors <= 2 ? 1 : e->colors <= 16 ? 4 : 8);
        }
        int d = w - size;
        if (d < 0)
            d = -d * 2; /* prefer shrinking a bigger image */
        int score = d * 64 + (32 - (bpp > 32 ? 32 : bpp));
        if (score < bestscore) {
            bestscore = score;
            best = i;
        }
    }
    return best;
}

static HICON icon_from_bits(BYTE *bits, DWORD n, int size)
{
    if (!bits || n < sizeof(BITMAPINFOHEADER))
        return NULL;
    return CreateIconFromResourceEx(bits, n, TRUE, 0x00030000, size, size, LR_DEFAULTCOLOR);
}

/* .ICO file on disk */
static HICON ico_file_icon(LPCSTR file, int size, int *count)
{
    HANDLE h = CreateFileA(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD len = GetFileSize(h, NULL), got = 0;
    HICON r = NULL;
    BYTE *buf = (len > 6 && len < 4 * 1024 * 1024) ? sh_alloc(len) : NULL;
    if (buf && ReadFile(h, buf, len, &got, NULL) && got == len) {
        WORD type = *(WORD *)(buf + 2), n = *(WORD *)(buf + 4);
        if (*(WORD *)buf == 0 && type == 1 && n && 6 + n * 16u <= len) {
            if (count)
                *count = 1;
            int i = pick_entry(buf, n, TRUE, size);
            FILEENTRY *e = (FILEENTRY *)(buf + 6) + i;
            if (i >= 0 && e->offset < len && e->bytes <= len - e->offset)
                r = icon_from_bits(buf + e->offset, e->bytes, size);
        }
    }
    sh_free(buf);
    CloseHandle(h);
    return r;
}

static HICON group_icon(PEFILE *pe, BYTE *grp, DWORD gsize, int size)
{
    if (!grp || gsize < 6)
        return NULL;
    int n = *(WORD *)(grp + 4);
    if (6 + n * (int)sizeof(GRPENTRY) > (int)gsize)
        n = (gsize - 6) / sizeof(GRPENTRY);
    int i = pick_entry(grp, n, FALSE, size);
    if (i < 0)
        return NULL;
    GRPENTRY *e = (GRPENTRY *)(grp + 6) + i;
    DWORD isz = 0;
    BYTE *bits = pe_find(pe, RT_ICON, MAKEINTRESOURCEA(e->id), 0, &isz);
    return icon_from_bits(bits, isz, size);
}

/* number of icons in an EXE/DLL/ICO; 0 when none or not a module */
int icon_count_in_file(LPCSTR file)
{
    PEFILE pe;
    if (!StrCmpIA(PathFindExtensionA(file), ".ico"))
        return GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES ? 1 : 0;
    if (!pe_open(file, &pe))
        return 0;
    int n = pe_count(&pe, RT_GROUP_ICON);
    pe_close(&pe);
    return n;
}

/* index >= 0: the index-th group; index < 0: the group with resource id -index */
HICON icon_from_file(LPCSTR file, int index, int size)
{
    PEFILE pe;
    if (!file || !*file)
        return NULL;
    if (!StrCmpIA(PathFindExtensionA(file), ".ico") || !StrCmpIA(PathFindExtensionA(file), ".cur"))
        return index == 0 ? ico_file_icon(file, size, NULL) : NULL;
    if (!pe_open(file, &pe))
        return NULL;
    DWORD gs = 0;
    BYTE *grp = index >= 0 ? pe_nth(&pe, RT_GROUP_ICON, index, &gs, NULL)
                           : pe_find(&pe, RT_GROUP_ICON, MAKEINTRESOURCEA(-index), 0, &gs);
    HICON h = group_icon(&pe, grp, gs, size);
    pe_close(&pe);
    return h;
}

static char own_path[MAX_PATH];
static const char *self_path(void)
{
    if (!own_path[0])
        GetModuleFileNameA(sh_inst, own_path, MAX_PATH);
    return own_path;
}

/* one of SHELL32's own numbered icons, from the loaded module */
HICON shell_icon(int index, int size)
{
    HRSRC r = FindResourceA(sh_inst, MAKEINTRESOURCEA(index + 1), RT_GROUP_ICON);
    if (!r)
        return NULL;
    BYTE *grp = LockResource(LoadResource(sh_inst, r));
    DWORD gs = SizeofResource(sh_inst, r);
    if (!grp || gs < 6)
        return NULL;
    int n = *(WORD *)(grp + 4);
    int i = pick_entry(grp, n, FALSE, size);
    if (i < 0)
        return NULL;
    GRPENTRY *e = (GRPENTRY *)(grp + 6) + i;
    HRSRC ir = FindResourceA(sh_inst, MAKEINTRESOURCEA(e->id), RT_ICON);
    if (!ir)
        return NULL;
    return icon_from_bits(LockResource(LoadResource(sh_inst, ir)), SizeofResource(sh_inst, ir), size);
}

static int metric_size(BOOL small) { return GetSystemMetrics(small ? SM_CXSMICON : SM_CXICON); }

/* ------------------------------------------------------------------ ExtractIcon */
HICON WINAPI ExtractIconA(HINSTANCE inst, LPCSTR file, UINT index)
{
    char path[MAX_PATH];
    LPSTR fp;
    if (!file)
        return NULL;
    lstrcpynA(path, file, MAX_PATH);
    PathUnquoteSpacesA(path);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES &&
        !SearchPathA(NULL, file, NULL, MAX_PATH, path, &fp))
        return NULL;
    if (index == (UINT)-1) {
        int n = icon_count_in_file(path);
        if (!n && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES && !StrCmpIA(path, self_path()))
            n = SI_COUNT;
        return (HICON)(ULONG_PTR)n;
    }
    if (!StrCmpIA(path, self_path()))
        return shell_icon((int)index < 0 ? -(int)index - 1 : (int)index, metric_size(FALSE));
    HICON h = icon_from_file(path, (int)index, metric_size(FALSE));
    if (!h) {
        /* Windows answers 1 for a file that exists but is not an icon source */
        PEFILE pe;
        BOOL ispe = pe_open(path, &pe);
        pe_close(&pe);
        if (!ispe && StrCmpIA(PathFindExtensionA(path), ".ico"))
            return (HICON)1;
    }
    return h;
}

HICON WINAPI ExtractIconW(HINSTANCE inst, LPCWSTR file, UINT index)
{
    char a[MAX_PATH];
    return ExtractIconA(inst, sh_w2a(file, a, MAX_PATH), index);
}

UINT WINAPI ExtractIconExA(LPCSTR file, int index, HICON *large, HICON *small, UINT n)
{
    char path[MAX_PATH];
    LPSTR fp;
    if (!file)
        return 0;
    lstrcpynA(path, file, MAX_PATH);
    PathUnquoteSpacesA(path);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES && !SearchPathA(NULL, file, NULL, MAX_PATH, path, &fp))
        return 0;
    BOOL self = !StrCmpIA(path, self_path());
    int total = self ? SI_COUNT : icon_count_in_file(path);
    if (index == -1 && !large && !small)
        return total;
    UINT got = 0;
    for (UINT i = 0; i < n; i++) {
        int idx = index < 0 ? index : index + (int)i;
        HICON l = NULL, s = NULL;
        if (self) {
            int k = idx < 0 ? -idx - 1 : idx;
            if (large)
                l = shell_icon(k, metric_size(FALSE));
            if (small)
                s = shell_icon(k, metric_size(TRUE));
        } else {
            if (large)
                l = icon_from_file(path, idx, metric_size(FALSE));
            if (small)
                s = icon_from_file(path, idx, metric_size(TRUE));
        }
        if (large)
            large[i] = l;
        if (small)
            small[i] = s;
        if (!l && !s)
            break;
        got++;
        if (index < 0)
            break;
    }
    return got;
}

UINT WINAPI ExtractIconExW(LPCWSTR file, int index, HICON *large, HICON *small, UINT n)
{
    char a[MAX_PATH];
    return ExtractIconExA(sh_w2a(file, a, MAX_PATH), index, large, small, n);
}


/* ------------------------------------------------------------------ icon locations */
static BOOL parse_location(const char *spec, char *file, int *index)
{
    char tmp[MAX_PATH * 2];
    lstrcpynA(tmp, spec, sizeof tmp);
    char *comma = StrRChrA(tmp, NULL, ',');
    *index = 0;
    if (comma) {
        *comma = 0;
        const char *p = comma + 1;
        int neg = 0, v = 0;
        while (*p == ' ')
            p++;
        if (*p == '-') {
            neg = 1;
            p++;
        }
        while (*p >= '0' && *p <= '9')
            v = v * 10 + (*p++ - '0');
        *index = neg ? -v : v;
    }
    PathUnquoteSpacesA(tmp);
    if (!tmp[0])
        return FALSE;
    char exp[MAX_PATH];
    if (ExpandEnvironmentStringsA(tmp, exp, MAX_PATH))
        lstrcpyA(tmp, exp);
    lstrcpynA(file, tmp, MAX_PATH);
    return TRUE;
}

/* where the icon for path lives: a file and an index (SHELL32 itself for the stock ones) */
BOOL icon_location_for(LPCSTR path, DWORD attrs, BOOL open, LPSTR file, int *index)
{
    char pid[MAX_PATH], key[MAX_PATH], spec[MAX_PATH * 2];
    lstrcpyA(file, self_path());
    *index = SI_DOC_UNKNOWN;
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        if (PathIsRootA(path)) {
            switch (GetDriveTypeA(path)) {
            case DRIVE_REMOVABLE:
                *index = (path[0] == 'A' || path[0] == 'a' || path[0] == 'B' || path[0] == 'b') ? SI_FLOPPY : SI_REMOVABLE;
                break;
            case DRIVE_CDROM: *index = SI_CDROM; break;
            case DRIVE_REMOTE: *index = SI_NETDRIVE; break;
            case DRIVE_RAMDISK: *index = SI_RAMDRIVE; break;
            default: *index = SI_DRIVE;
            }
        } else
            *index = open ? SI_FOLDER_OPEN : SI_FOLDER;
        return TRUE;
    }
    LPCSTR ext = PathFindExtensionA(path);
    if (!StrCmpIA(ext, ".exe")) {
        if (icon_count_in_file(path) > 0) {
            lstrcpynA(file, path, MAX_PATH);
            *index = 0;
        } else
            *index = SI_APP;
        return TRUE;
    }
    if (!StrCmpIA(ext, ".ico")) {
        lstrcpynA(file, path, MAX_PATH);
        *index = 0;
        return TRUE;
    }
    if (is_exe_ext(ext)) {
        *index = SI_APP;
        return TRUE;
    }
    if (assoc_progid(ext, pid, sizeof pid)) {
        sh_fmt(key, sizeof key, "%s\\DefaultIcon", pid);
        if (lr_get_string(HKEY_CLASSES_ROOT, key, NULL, spec, sizeof spec) && spec[0]) {
            if (!lstrcmpA(spec, "%1")) {
                lstrcpynA(file, path, MAX_PATH);
                *index = 0;
                return TRUE;
            }
            char f[MAX_PATH];
            int i;
            if (parse_location(spec, f, &i) && GetFileAttributesA(f) != INVALID_FILE_ATTRIBUTES) {
                lstrcpyA(file, f);
                *index = i;
                return TRUE;
            }
        }
    }
    /* the associated program's own icon, else a document */
    char cmd[MAX_PATH * 2];
    if (assoc_command(path, NULL, cmd, sizeof cmd, NULL, 0)) {
        char prog[MAX_PATH];
        const char *p = cmd;
        int o = 0;
        while (*p == ' ')
            p++;
        if (*p == '"') {
            p++;
            while (*p && *p != '"' && o < MAX_PATH - 1)
                prog[o++] = *p++;
        } else
            while (*p && *p != ' ' && o < MAX_PATH - 1)
                prog[o++] = *p++;
        prog[o] = 0;
        if (GetFileAttributesA(prog) != INVALID_FILE_ATTRIBUTES && icon_count_in_file(prog) > 0) {
            lstrcpyA(file, prog);
            *index = 0;
            return TRUE;
        }
        *index = SI_DOC;
        return TRUE;
    }
    *index = SI_DOC_UNKNOWN;
    return TRUE;
}

static HICON load_location(LPCSTR file, int index, int size)
{
    if (!StrCmpIA(file, self_path()))
        return shell_icon(index < 0 ? -index - 1 : index, size);
    HICON h = icon_from_file(file, index, size);
    return h ? h : shell_icon(SI_APP, size);
}

HICON WINAPI ExtractAssociatedIconA(HINSTANCE inst, LPSTR path, LPWORD index)
{
    char file[MAX_PATH];
    int idx;
    if (!path)
        return NULL;
    WORD want = index ? *index : 0;
    HICON h = NULL;
    if (icon_count_in_file(path) > (int)want)
        h = icon_from_file(path, want, metric_size(FALSE));
    if (h)
        return h;
    DWORD attrs = GetFileAttributesA(path);
    icon_location_for(path, attrs, FALSE, file, &idx);
    h = load_location(file, idx, metric_size(FALSE));
    if (h && index) {
        *index = (WORD)idx;
        if (StrCmpIA(file, path) && lstrlenA(file) < MAX_PATH)
            lstrcpyA(path, file);
    }
    return h;
}

HICON WINAPI ExtractAssociatedIconW(HINSTANCE inst, LPWSTR path, LPWORD index)
{
    char a[MAX_PATH];
    HICON h = ExtractAssociatedIconA(inst, sh_w2a(path, a, MAX_PATH), index);
    if (h && path)
        sh_a2w(a, path, MAX_PATH);
    return h;
}

HICON WINAPI DuplicateIcon(HINSTANCE inst, HICON icon) { return icon ? CopyIcon(icon) : NULL; }

/* ------------------------------------------------------------------ system image list */
typedef HIMAGELIST(WINAPI *IL_CREATE)(int, int, UINT, int, int);
typedef int(WINAPI *IL_REPLACEICON)(HIMAGELIST, int, HICON);

static HIMAGELIST sys_large, sys_small;
static BOOL sys_tried;
static IL_REPLACEICON il_replace;
static struct {
    char file[MAX_PATH];
    int index;
} *sys_map;
static int sys_n, sys_cap;

static void sysimage_init(void)
{
    if (sys_tried)
        return;
    sys_tried = TRUE;
    HMODULE cc = GetModuleHandleA("COMCTL32.DLL");
    if (!cc && GetFileAttributesA("C:\\INFINITY\\SYSTEM\\COMCTL32.DLL") != INVALID_FILE_ATTRIBUTES)
        cc = LoadLibraryA("COMCTL32.DLL");
    if (cc) {
        IL_CREATE create = (IL_CREATE)GetProcAddress(cc, "ImageList_Create");
        il_replace = (IL_REPLACEICON)GetProcAddress(cc, "ImageList_ReplaceIcon");
        if (create && il_replace) {
            sys_large = create(metric_size(FALSE), metric_size(FALSE), ILC_COLOR32 | ILC_MASK, 64, 32);
            sys_small = create(metric_size(TRUE), metric_size(TRUE), ILC_COLOR32 | ILC_MASK, 64, 32);
        }
    }
    /* the stock icons keep their Windows 95 positions: 0 document, 1 text, 2 app, 3/4 folders... */
    for (int i = 0; i < SI_COUNT; i++)
        sysimage_index(self_path(), i);
}

int sysimage_index(LPCSTR file, int index)
{
    sysimage_init();
    for (int i = 0; i < sys_n; i++)
        if (sys_map[i].index == index && !StrCmpIA(sys_map[i].file, file))
            return i;
    if (sys_n == sys_cap) {
        int cap = sys_cap ? sys_cap * 2 : 64;
        void *n = sh_alloc(cap * sizeof *sys_map);
        if (!n)
            return SI_DOC_UNKNOWN;
        if (sys_map) {
            memcpy(n, sys_map, sys_n * sizeof *sys_map);
            sh_free(sys_map);
        }
        sys_map = n;
        sys_cap = cap;
    }
    lstrcpynA(sys_map[sys_n].file, file, MAX_PATH);
    sys_map[sys_n].index = index;
    if (sys_large && il_replace) {
        HICON l = load_location(file, index, metric_size(FALSE));
        HICON s = load_location(file, index, metric_size(TRUE));
        il_replace(sys_large, -1, l);
        il_replace(sys_small, -1, s ? s : l);
        if (l)
            DestroyIcon(l);
        if (s)
            DestroyIcon(s);
    }
    return sys_n++;
}

HIMAGELIST sysimage_list(BOOL small)
{
    sysimage_init();
    return small ? sys_small : sys_large;
}

BOOL WINAPI Shell_GetImageLists(HIMAGELIST *large, HIMAGELIST *small)
{
    sysimage_init();
    if (large)
        *large = sys_large;
    if (small)
        *small = sys_small;
    return sys_large != NULL;
}

int WINAPI Shell_GetCachedImageIndex(PCWSTR file, int index, UINT flags)
{
    char a[MAX_PATH];
    const BYTE *b = (const BYTE *)file;
    if (b && b[0] && !b[1]) /* NT passes Unicode, Windows 95 ANSI */
        return sysimage_index(sh_w2a(file, a, MAX_PATH), index);
    return sysimage_index((LPCSTR)file, index);
}

/* ------------------------------------------------------------------ SHGetFileInfo */
static DWORD exe_type(LPCSTR path)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    IMAGE_DOS_HEADER dos;
    DWORD got, r = 0;
    if (ReadFile(h, &dos, sizeof dos, &got, NULL) && got == sizeof dos && dos.e_magic == IMAGE_DOS_SIGNATURE) {
        r = 0x5A4D; /* MZ: plain DOS */
        BYTE sig[4 + sizeof(IMAGE_FILE_HEADER) + sizeof(IMAGE_OPTIONAL_HEADER32)];
        if (dos.e_lfanew > 0 && SetFilePointer(h, dos.e_lfanew, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
            ReadFile(h, sig, sizeof sig, &got, NULL) && got >= 4) {
            if (sig[0] == 'P' && sig[1] == 'E' && !sig[2] && !sig[3] && got == sizeof sig) {
                IMAGE_OPTIONAL_HEADER32 *oh = (IMAGE_OPTIONAL_HEADER32 *)(sig + 4 + sizeof(IMAGE_FILE_HEADER));
                if (oh->Subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI)
                    r = 0x4550;
                else
                    r = MAKELONG(0x4550, MAKEWORD(oh->MinorSubsystemVersion, oh->MajorSubsystemVersion));
            } else if (sig[0] == 'N' && sig[1] == 'E') {
                WORD ver = got > 0x3F ? MAKEWORD(sig[0x3E], sig[0x3F]) : 0x0300;
                r = MAKELONG(0x454E, ver ? ver : 0x0300);
            }
        }
    } else if (!StrCmpIA(PathFindExtensionA(path), ".com") || !StrCmpIA(PathFindExtensionA(path), ".bat"))
        r = 0x5A4D;
    CloseHandle(h);
    return r;
}

static DWORD file_attributes_sfgao(LPCSTR path, DWORD attrs)
{
    DWORD r = SFGAO_CANCOPY | SFGAO_CANMOVE | SFGAO_CANLINK | SFGAO_HASPROPSHEET | SFGAO_FILESYSTEM;
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return r;
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        r |= SFGAO_FOLDER | SFGAO_FILESYSANCESTOR | SFGAO_DROPTARGET | SFGAO_HASSUBFOLDER;
        if (PathIsRootA(path))
            r &= ~(SFGAO_CANMOVE | SFGAO_CANCOPY);
        else
            r |= SFGAO_CANDELETE | SFGAO_CANRENAME;
    } else
        r |= SFGAO_CANDELETE | SFGAO_CANRENAME;
    if (attrs & FILE_ATTRIBUTE_READONLY)
        r |= SFGAO_READONLY;
    if (attrs & FILE_ATTRIBUTE_HIDDEN)
        r |= SFGAO_GHOSTED;
    if (!StrCmpIA(PathFindExtensionA(path), ".lnk") || !StrCmpIA(PathFindExtensionA(path), ".pif"))
        r |= SFGAO_LINK;
    return r;
}

DWORD_PTR WINAPI SHGetFileInfoA(LPCSTR ppath, DWORD attrs, SHFILEINFOA *sfi, UINT cb, UINT flags)
{
    char path[MAX_PATH];
    DWORD_PTR ret = TRUE;
    if (!ppath)
        return 0;
    if (flags & SHGFI_PIDL) {
        if (!pidl_to_path((LPCITEMIDLIST)ppath, path)) {
            /* a virtual folder: stock icon and name */
            int kind = pidl_virtual_kind((LPCITEMIDLIST)ppath);
            if (kind < 0 || !sfi)
                return 0;
            memset(sfi, 0, sizeof *sfi);
            int idx = kind == CSIDL_DRIVES ? SI_COMPUTER : kind == CSIDL_NETWORK ? SI_NETHOOD
                     : kind == CSIDL_BITBUCKET ? SI_RECYCLE_EMPTY : kind == CSIDL_CONTROLS ? SI_CONTROLS
                     : kind == CSIDL_PRINTERS ? SI_PRINTERS : kind == CSIDL_INTERNET ? SI_GLOBE : SI_DESKTOP;
            const char *nm = kind == CSIDL_DRIVES ? "My Computer" : kind == CSIDL_NETWORK ? "Network Neighborhood"
                           : kind == CSIDL_BITBUCKET ? "Recycle Bin" : kind == CSIDL_CONTROLS ? "Control Panel"
                           : kind == CSIDL_PRINTERS ? "Printers" : kind == CSIDL_INTERNET ? "The Internet" : "Desktop";
            if (flags & SHGFI_DISPLAYNAME)
                lstrcpynA(sfi->szDisplayName, nm, MAX_PATH);
            if (flags & SHGFI_TYPENAME)
                lstrcpynA(sfi->szTypeName, "System Folder", 80);
            if (flags & SHGFI_ATTRIBUTES)
                sfi->dwAttributes = SFGAO_FOLDER | SFGAO_HASSUBFOLDER;
            if (flags & (SHGFI_ICON | SHGFI_SYSICONINDEX))
                sfi->iIcon = sysimage_index(self_path(), idx);
            if (flags & SHGFI_ICON)
                sfi->hIcon = shell_icon(idx, metric_size((flags & SHGFI_SMALLICON) != 0));
            if (flags & SHGFI_SYSICONINDEX)
                return (DWORD_PTR)sysimage_list((flags & SHGFI_SMALLICON) != 0);
            return TRUE;
        }
    } else
        lstrcpynA(path, ppath, MAX_PATH);

    DWORD fa;
    if (flags & SHGFI_USEFILEATTRIBUTES)
        fa = attrs;
    else {
        fa = GetFileAttributesA(path);
        if (fa == INVALID_FILE_ATTRIBUTES && !(flags & SHGFI_EXETYPE))
            return 0;
    }
    if (flags & SHGFI_EXETYPE)
        return (flags & SHGFI_USEFILEATTRIBUTES) ? 0 : exe_type(path);
    if (!sfi)
        return (flags & (SHGFI_ICON | SHGFI_SYSICONINDEX | SHGFI_DISPLAYNAME | SHGFI_TYPENAME | SHGFI_ATTRIBUTES))
                   ? 0
                   : TRUE;
    if (flags & SHGFI_DISPLAYNAME) {
        sfi->szDisplayName[0] = 0;
        if (PathIsRootA(path) && path[1] == ':') {
            char label[64] = "";
            GetVolumeInformationA(path, label, sizeof label, NULL, NULL, NULL, NULL, 0);
            if (!label[0]) {
                UINT t = GetDriveTypeA(path);
                lstrcpyA(label, t == DRIVE_REMOVABLE ? "Floppy" : t == DRIVE_CDROM ? "CD-ROM" : "Local Disk");
            }
            sh_fmt(sfi->szDisplayName, MAX_PATH, "%s (%c:)", label, path[0]);
        } else
            lstrcpynA(sfi->szDisplayName, PathFindFileNameA(path), MAX_PATH);
    }
    if (flags & SHGFI_TYPENAME)
        assoc_type_name(path, fa, sfi->szTypeName, 80);
    if (flags & SHGFI_ATTRIBUTES) {
        DWORD a = file_attributes_sfgao(path, fa);
        sfi->dwAttributes = (flags & SHGFI_ATTR_SPECIFIED) ? (sfi->dwAttributes & a) : a;
    }
    if (flags & (SHGFI_ICON | SHGFI_SYSICONINDEX | SHGFI_ICONLOCATION)) {
        char file[MAX_PATH];
        int idx;
        BOOL open = (flags & SHGFI_OPENICON) != 0;
        if (flags & SHGFI_USEFILEATTRIBUTES) {
            /* do not touch the file: only the type decides */
            if (fa & FILE_ATTRIBUTE_DIRECTORY) {
                lstrcpyA(file, self_path());
                idx = open ? SI_FOLDER_OPEN : SI_FOLDER;
            } else if (!StrCmpIA(PathFindExtensionA(path), ".exe")) {
                lstrcpyA(file, self_path());
                idx = SI_APP;
            } else
                icon_location_for(path, fa, open, file, &idx);
        } else
            icon_location_for(path, fa, open, file, &idx);
        if (flags & SHGFI_ICONLOCATION) {
            lstrcpynA(sfi->szDisplayName, file, MAX_PATH);
            sfi->iIcon = idx;
        }
        if (flags & (SHGFI_SYSICONINDEX | SHGFI_ICON))
            sfi->iIcon = sysimage_index(file, idx);
        if (flags & SHGFI_ICON) {
            int size = (flags & SHGFI_SHELLICONSIZE) ? metric_size(FALSE) : metric_size((flags & SHGFI_SMALLICON) != 0);
            sfi->hIcon = load_location(file, idx, size);
            if (!sfi->hIcon)
                ret = FALSE;
        }
        if (flags & SHGFI_SYSICONINDEX)
            ret = (DWORD_PTR)sysimage_list((flags & SHGFI_SMALLICON) != 0);
    }
    return ret;
}

DWORD_PTR WINAPI SHGetFileInfoW(LPCWSTR path, DWORD attrs, SHFILEINFOW *sfi, UINT cb, UINT flags)
{
    char a[MAX_PATH];
    SHFILEINFOA s;
    memset(&s, 0, sizeof s);
    if (sfi)
        s.dwAttributes = sfi->dwAttributes;
    LPCSTR p = (flags & SHGFI_PIDL) ? (LPCSTR)path : sh_w2a(path, a, MAX_PATH);
    DWORD_PTR r = SHGetFileInfoA(p, attrs, sfi ? &s : NULL, sizeof s, flags);
    if (sfi) {
        sfi->hIcon = s.hIcon;
        sfi->iIcon = s.iIcon;
        sfi->dwAttributes = s.dwAttributes;
        sh_a2w(s.szDisplayName, sfi->szDisplayName, MAX_PATH);
        sh_a2w(s.szTypeName, sfi->szTypeName, 80);
    }
    return r;
}


/* SHMapPIDLToSystemImageListIndex */
int WINAPI SHMapPIDLToSystemImageListIndex(IShellFolder *sf, LPCITEMIDLIST pidl, int *open_index)
{
    SHFILEINFOA s;
    memset(&s, 0, sizeof s);
    SHGetFileInfoA((LPCSTR)pidl, 0, &s, sizeof s, SHGFI_PIDL | SHGFI_SYSICONINDEX);
    if (open_index) {
        SHFILEINFOA o;
        memset(&o, 0, sizeof o);
        SHGetFileInfoA((LPCSTR)pidl, 0, &o, sizeof o, SHGFI_PIDL | SHGFI_SYSICONINDEX | SHGFI_OPENICON);
        *open_index = o.iIcon;
    }
    return s.iIcon;
}
