/* Infinity Files (FILES.EXE): the file manager.
 *
 * Folder tree on the left (My Computer, drives, folders loaded on demand),
 * contents on the right in large icons, list or details view. Address bar
 * with Back / Forward / Up; a search box that searches the current folder
 * and everything below it on a worker thread; cut / copy / paste through
 * the clipboard as CF_HDROP (a DROPFILES block) plus the registered
 * "Preferred DropEffect" format; drag and drop between Files windows (move,
 * Ctrl = copy) carried by WM_COPYDATA; delete, rename in place, new folder,
 * properties, open with the associated program.
 *
 * Command line: FILES.EXE [folder]
 */
#include "files.h"

#define APP "Infinity Files"
enum {
    ID_TREE = 10, ID_LIST, ID_ADDR, ID_GO, ID_SEARCH, ID_FIND, ID_BACK, ID_FWD, ID_UP,
    CM_OPEN = 100, CM_NEWFOLDER, CM_DELETE, CM_RENAME, CM_PROPS, CM_CLOSE, CM_NEWWINDOW,
    CM_CUT = 120, CM_COPY, CM_PASTE, CM_SELALL, CM_INVERT, CM_COPYTO, CM_MOVETO,
    CM_ICONS = 140, CM_LIST, CM_DETAILS, CM_REFRESH, CM_SORTNAME, CM_SORTTYPE, CM_SORTSIZE, CM_SORTDATE, CM_HIDDEN,
    CM_BACK = 160, CM_FWD, CM_UP, CM_MYCOMP, CM_FIND, CM_STOPFIND,
    CM_ABOUT = 180,
    CM_VERB = 200,                  /* + index into the document's extra verbs */
};

/* the "copy data" carried from one Files window to another on a drop */
#define DROP_MAGIC 0x46494C45u
typedef struct {
    DWORD magic, effect;        /* 1 copy, 2 move */
    POINT pt;                   /* screen point of the drop */
    DWORD count;
    char paths[1];              /* NUL-separated, double NUL at the end */
} dropdata;

static HWND mainw, tree, list, addr, searchbox, findbtn, backbtn, fwdbtn, upbtn, gobtn;
static HMENU menubar, viewmenu;
static char cur[MAX_PATH];      /* "" = My Computer */
static int split = 200;
static BOOL splitting;
static int sortcol, sortdesc;
#define MAX_VERBS 8
static char verbs[MAX_VERBS][32], verb_labels[MAX_VERBS][64];
static int nverbs;
static BOOL show_hidden;
static BOOL tree_sync;          /* selecting in the tree because the list navigated */
static char status[256];
static UINT cf_dropeffect, msg_dragover, msg_dragleave;

/* history */
#define HMAX 64
static char *hist[HMAX];
static int hpos = -1, hcount;

/* search */
static volatile LONG search_cancel;
static HANDLE search_thread;
static DWORD search_gen;
static BOOL searching, in_results;
static int search_hits, search_dirs;
static char search_base[MAX_PATH], search_pat[128];

static void navigate(const char *path, BOOL add_history);
static void refresh(void);
static void do_command(int id);

#define TOOLBAR_H 30
#define STATUS_H 20

/* ------------------------------------------------------------------ helpers */
static fentry *entry_of(int i)
{
    kl_item *it = kitlist_item(list, i);
    return it ? (fentry *)it->data : NULL;
}

static void entry_path(const fentry *e, char *out, int n)
{
    if (e->drive) {
        kit_fmt(out, n, "%c:\\", e->drive);
        return;
    }
    kit_path_join(out, n, e->folder[0] ? e->folder : cur, e->name);
}

static int kind_for(const char *name, DWORD attr)
{
    if (attr & FILE_ATTRIBUTE_DIRECTORY)
        return KI_FOLDER;
    const char *x = kit_path_ext(name);
    if (!kit_stricmp(x, ".exe") || !kit_stricmp(x, ".com") || !kit_stricmp(x, ".bat"))
        return KI_PROGRAM;
    if (!kit_stricmp(x, ".bmp") || !kit_stricmp(x, ".png") || !kit_stricmp(x, ".jpg") || !kit_stricmp(x, ".jpeg") ||
        !kit_stricmp(x, ".gif") || !kit_stricmp(x, ".webp") || !kit_stricmp(x, ".ico"))
        return KI_IMAGE;
    if (!kit_stricmp(x, ".txt") || !kit_stricmp(x, ".ini") || !kit_stricmp(x, ".inf") || !kit_stricmp(x, ".c") ||
        !kit_stricmp(x, ".h") || !kit_stricmp(x, ".cfg") || !kit_stricmp(x, ".md") || !kit_stricmp(x, ".htm"))
        return KI_TEXT;
    if (!kit_stricmp(x, ".log"))
        return KI_LOG;
    if (!kit_stricmp(x, ".reg"))
        return KI_REG;
    if (!kit_stricmp(x, ".dll") || !kit_stricmp(x, ".sys") || !kit_stricmp(x, ".drv") || !kit_stricmp(x, ".vxd"))
        return KI_SYSFILE;
    return KI_FILE;
}

static void type_name(const fentry *e, char *out, int n)
{
    if (e->drive) {
        UINT t = GetDriveTypeA((char[]){ (char)e->drive, ':', '\\', 0 });
        lstrcpynA(out, t == DRIVE_CDROM ? "CD-ROM Disc" : t == DRIVE_REMOVABLE ? "3\xBD Inch Floppy Disk" : t == DRIVE_REMOTE ? "Network Drive" : "Local Disk", n);
        return;
    }
    if (e->attr & FILE_ATTRIBUTE_DIRECTORY) {
        lstrcpynA(out, "File Folder", n);
        return;
    }
    const char *x = kit_path_ext(e->name);
    static const struct {
        const char *ext, *name;
    } names[] = { { ".exe", "Application" }, { ".com", "MS-DOS Application" }, { ".bat", "MS-DOS Batch File" },
                  { ".txt", "Text Document" }, { ".log", "Log File" }, { ".ini", "Configuration Settings" },
                  { ".dll", "Application Extension" }, { ".sys", "System file" }, { ".bmp", "Bitmap Image" },
                  { ".png", "PNG Image" }, { ".jpg", "JPEG Image" }, { ".jpeg", "JPEG Image" }, { ".gif", "GIF Image" },
                  { ".webp", "WebP Image" }, { ".reg", "Registration Entries" }, { ".cfg", "Configuration File" },
                  { ".inf", "Setup Information" }, { ".c", "C Source File" }, { ".h", "C Header File" },
                  { ".wav", "Wave Sound" }, { ".mid", "MIDI Sequence" }, { ".zip", "Compressed Archive" },
                  { ".htm", "HTML Document" }, { ".html", "HTML Document" }, { ".fon", "Font file" },
                  { ".ttf", "TrueType Font" }, { ".drv", "Device driver" } };
    for (int i = 0; i < KIT_ARRAY(names); i++)
        if (!kit_stricmp(x, names[i].ext)) {
            lstrcpynA(out, names[i].name, n);
            return;
        }
    if (x[0]) {
        char up[16];
        lstrcpynA(up, x + 1, sizeof up);
        CharUpperA(up);
        kit_fmt(out, n, "%s File", up);
    } else
        lstrcpynA(out, "File", n);
}

static void set_status(const char *s)
{
    lstrcpynA(status, s, sizeof status);
    RECT r;
    GetClientRect(mainw, &r);
    r.top = r.bottom - STATUS_H;
    InvalidateRect(mainw, &r, FALSE);
}

static void update_status(void)
{
    if (searching)
        return;
    int n = kitlist_count(list), s = kitlist_sel_count(list);
    char b[256];
    if (s) {
        unsigned long long bytes = 0;
        for (int i = kitlist_next_sel(list, -1); i >= 0; i = kitlist_next_sel(list, i)) {
            fentry *e = entry_of(i);
            if (e && !(e->attr & FILE_ATTRIBUTE_DIRECTORY))
                bytes += ((unsigned long long)e->size_hi << 32) | e->size_lo;
        }
        char sz[40];
        kit_fmt_size(sz, sizeof sz, (DWORD)bytes, (DWORD)(bytes >> 32));
        kit_fmt(b, sizeof b, "%d object(s) selected    %s", s, sz);
    } else if (in_results)
        kit_fmt(b, sizeof b, "%d file(s) found", n);
    else if (!cur[0])
        kit_fmt(b, sizeof b, "%d object(s)", n);
    else {
        ULARGE_INTEGER fa, tot, fr;
        char drv[4] = { cur[0], ':', '\\', 0 };
        char fs[40] = "";
        if (GetDiskFreeSpaceExA(drv, &fa, &tot, &fr))
            kit_fmt_size(fs, sizeof fs, fa.LowPart, fa.HighPart);
        kit_fmt(b, sizeof b, "%d object(s)%s%s%s", n, fs[0] ? "    (Disk free space: " : "", fs, fs[0] ? ")" : "");
    }
    set_status(b);
}

static void update_title(void)
{
    char t[MAX_PATH + 32];
    if (in_results)
        kit_fmt(t, sizeof t, "Search results - %s", APP);
    else if (!cur[0])
        kit_fmt(t, sizeof t, "My Computer - %s", APP);
    else
        kit_fmt(t, sizeof t, "%s - %s", cur, APP);
    SetWindowTextA(mainw, t);
    SetWindowTextA(addr, in_results ? search_base : (cur[0] ? cur : "My Computer"));
    EnableWindow(backbtn, hpos > 0);
    EnableWindow(fwdbtn, hpos < hcount - 1);
    EnableWindow(upbtn, cur[0] != 0 || in_results);
}

/* ------------------------------------------------------------------ list icons */
static void draw_entry_icon(HWND l, HDC dc, int x, int y, int size, kl_item *it)
{
    fentry *e = (fentry *)it->data;
    if (e && it->icon == KI_PROGRAM && !kit_stricmp(kit_path_ext(e->name), ".exe")) {
        char p[MAX_PATH];
        entry_path(e, p, sizeof p);
        HICON h = files_program_icon(p, size);
        if (h) {
            DrawIconEx(dc, x, y, h, size, size, 0, NULL, DI_NORMAL);
            return;
        }
    }
    kit_draw_icon(dc, x, y, size, it->icon);
}

/* ------------------------------------------------------------------ sorting */
static int cmp_entries(const kl_item *a, const kl_item *b, void *ctx)
{
    const fentry *x = (const fentry *)a->data, *y = (const fentry *)b->data;
    int dx = (x->attr & FILE_ATTRIBUTE_DIRECTORY) != 0, dy = (y->attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (x->drive || y->drive)
        return x->drive - y->drive;
    if (dx != dy)
        return dy - dx;
    int r = 0;
    switch (sortcol) {
    case 1:
        if (!in_results) {
            unsigned long long sx = ((unsigned long long)x->size_hi << 32) | x->size_lo;
            unsigned long long sy = ((unsigned long long)y->size_hi << 32) | y->size_lo;
            r = sx < sy ? -1 : sx > sy;
        } else
            r = kit_stricmp(x->folder, y->folder);
        break;
    case 2: {
        char tx[64], ty[64];
        type_name(x, tx, sizeof tx);
        type_name(y, ty, sizeof ty);
        r = kit_stricmp(tx, ty);
        break;
    }
    case 3:
        r = CompareFileTime(&x->mtime, &y->mtime);
        break;
    }
    if (!r)
        r = kit_stricmp(x->name, y->name);
    return sortdesc ? -r : r;
}

static void sort_list(void)
{
    kitlist_sort(list, cmp_entries, NULL);
    kitlist_redraw(list);
}

/* ------------------------------------------------------------------ filling the view */
static void clear_list(void)
{
    int n = kitlist_count(list);
    for (int i = 0; i < n; i++)
        kit_free(entry_of(i));
    kitlist_clear(list);
}

static void set_columns(BOOL results)
{
    /* KitList keeps its columns; rebuild the control's headers by recreating */
    static int mode = -1;
    if (mode == results)
        return;
    int view = kitlist_get_view(list);
    DestroyWindow(list);
    list = kitlist_create(mainw, ID_LIST, 0);
    kitlist_set_drawicon(list, draw_entry_icon);
    if (results) {
        kitlist_add_column(list, "Name", 170, FALSE);
        kitlist_add_column(list, "In Folder", 200, FALSE);
        kitlist_add_column(list, "Size", 80, TRUE);
        kitlist_add_column(list, "Type", 130, FALSE);
        kitlist_add_column(list, "Modified", 140, FALSE);
    } else {
        kitlist_add_column(list, "Name", 190, FALSE);
        kitlist_add_column(list, "Size", 80, TRUE);
        kitlist_add_column(list, "Type", 140, FALSE);
        kitlist_add_column(list, "Modified", 140, FALSE);
    }
    kitlist_set_view(list, view);
    mode = results;
    RECT r;
    GetClientRect(mainw, &r);
    SendMessageA(mainw, WM_SIZE, 0, MAKELPARAM(r.right, r.bottom));
}

/* "Local Disk (C:)", "3½ Floppy (A:)": a floppy drive is named without
 * looking at it, as Windows 95 does - listing My Computer never spins the
 * drive or complains that there is no disk */
static void drive_name(char d, char *out, int n)
{
    char drv[4] = { d, ':', '\\', 0 }, label[64] = "";
    UINT t = GetDriveTypeA(drv);
    if (t == DRIVE_REMOVABLE) {
        kit_fmt(out, n, "3\xBD Floppy (%c:)", d);
        return;
    }
    DWORD serial, maxc, fl;
    char fsn[16];
    if (!GetVolumeInformationA(drv, label, sizeof label, &serial, &maxc, &fl, fsn, sizeof fsn))
        label[0] = 0;
    kit_fmt(out, n, "%s (%c:)", label[0] ? label : t == DRIVE_CDROM ? "CD-ROM" : "Local Disk", d);
}

static int drive_icon(char d)
{
    UINT t = GetDriveTypeA((char[]){ d, ':', '\\', 0 });
    return t == DRIVE_CDROM ? KI_CDROM : t == DRIVE_REMOVABLE ? KI_FLOPPY : KI_DRIVE;
}

static void add_entry(fentry *e)
{
    char sz[40] = "", ty[64], tm[40];
    if (e->drive) {
        char drv[4] = { (char)e->drive, ':', '\\', 0 };
        char nm[128];
        UINT t = GetDriveTypeA(drv);
        drive_name((char)e->drive, nm, sizeof nm);
        lstrcpynA(e->name, nm, sizeof e->name);
        int i = kitlist_add(list, nm, drive_icon((char)e->drive), (LPARAM)e);
        type_name(e, ty, sizeof ty);
        ULARGE_INTEGER fa, tot, fr;
        char s1[40] = "", s2[40] = "";
        if (t != DRIVE_REMOVABLE && GetDiskFreeSpaceExA(drv, &fa, &tot, &fr)) {
            kit_fmt_size(s1, sizeof s1, tot.LowPart, tot.HighPart);
            kit_fmt_size(s2, sizeof s2, fa.LowPart, fa.HighPart);
        }
        kitlist_set_text(list, i, 1, s1);
        kitlist_set_text(list, i, 2, ty);
        char fr2[48];
        kit_fmt(fr2, sizeof fr2, "%s free", s2);
        kitlist_set_text(list, i, 3, s2[0] ? fr2 : "");
        return;
    }
    int i = kitlist_add(list, e->name, e->kind, (LPARAM)e);
    if (!(e->attr & FILE_ATTRIBUTE_DIRECTORY))
        kit_fmt_size(sz, sizeof sz, e->size_lo, e->size_hi);
    type_name(e, ty, sizeof ty);
    kit_fmt_filetime(tm, sizeof tm, &e->mtime);
    if (in_results) {
        kitlist_set_text(list, i, 1, e->folder);
        kitlist_set_text(list, i, 2, sz);
        kitlist_set_text(list, i, 3, ty);
        kitlist_set_text(list, i, 4, tm);
    } else {
        kitlist_set_text(list, i, 1, sz);
        kitlist_set_text(list, i, 2, ty);
        kitlist_set_text(list, i, 3, tm);
    }
}

static fentry *entry_from_find(const WIN32_FIND_DATAA *fd, const char *folder)
{
    fentry *e = kit_alloc(sizeof *e);
    lstrcpynA(e->name, fd->cFileName, sizeof e->name);
    if (folder)
        lstrcpynA(e->folder, folder, sizeof e->folder);
    e->attr = fd->dwFileAttributes;
    e->size_lo = fd->nFileSizeLow;
    e->size_hi = fd->nFileSizeHigh;
    e->mtime = fd->ftLastWriteTime;
    e->kind = kind_for(fd->cFileName, fd->dwFileAttributes);
    return e;
}

static void fill_list(void)
{
    set_columns(FALSE);
    clear_list();
    if (!cur[0]) {
        DWORD mask = GetLogicalDrives();
        for (int d = 0; d < 26; d++)
            if (mask & (1u << d)) {
                fentry *e = kit_alloc(sizeof *e);
                e->drive = 'A' + d;
                e->attr = FILE_ATTRIBUTE_DIRECTORY;
                e->kind = KI_DRIVE;
                add_entry(e);
            }
        kitlist_set_empty_text(list, "No drives were found.");
    } else {
        char spec[MAX_PATH];
        kit_path_join(spec, sizeof spec, cur, "*.*");
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA(spec, &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
                    continue;
                if (!show_hidden && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))
                    continue;
                add_entry(entry_from_find(&fd, NULL));
            } while (FindNextFileA(f, &fd));
            FindClose(f);
        }
        kitlist_set_empty_text(list, "This folder is empty.");
    }
    sort_list();
    update_status();
    update_title();
}

/* ------------------------------------------------------------------ tree */
static void tree_fill_children(kt_node *n)
{
    char path[MAX_PATH], spec[MAX_PATH];
    lstrcpynA(path, (const char *)n->data, sizeof path);
    kit_path_join(spec, sizeof spec, path, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(spec, &fd);
    if (f == INVALID_HANDLE_VALUE)
        return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !lstrcmpA(fd.cFileName, ".") ||
            !lstrcmpA(fd.cFileName, ".."))
            continue;
        if (!show_hidden && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))
            continue;
        char sub[MAX_PATH];
        kit_path_join(sub, sizeof sub, path, fd.cFileName);
        /* does it have subfolders? look for one */
        BOOL kids = FALSE;
        char sspec[MAX_PATH];
        kit_path_join(sspec, sizeof sspec, sub, "*.*");
        WIN32_FIND_DATAA f2;
        HANDLE g = FindFirstFileA(sspec, &f2);
        if (g != INVALID_HANDLE_VALUE) {
            do
                if ((f2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && lstrcmpA(f2.cFileName, ".") &&
                    lstrcmpA(f2.cFileName, "..")) {
                    kids = TRUE;
                    break;
                }
            while (FindNextFileA(g, &f2));
            FindClose(g);
        }
        kittree_add(tree, n, fd.cFileName, KI_FOLDER, KI_FOLDER_OPEN, (LPARAM)kit_strdup(sub), kids);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    kittree_sort_children(tree, n);
}

static void free_tree_data(kt_node *n)
{
    for (kt_node *c = n->child; c; c = c->next) {
        free_tree_data(c);
        kit_free((void *)c->data);
        c->data = 0;
    }
}

static kt_node *comp_node;

static void build_tree(void)
{
    kt_node *root = kittree_root(tree);
    free_tree_data(root);
    kittree_clear(tree);
    comp_node = kittree_add(tree, NULL, "My Computer", KI_COMPUTER, KI_COMPUTER, (LPARAM)kit_strdup(""), TRUE);
    comp_node->loaded = 1;
    DWORD mask = GetLogicalDrives();
    for (int d = 0; d < 26; d++)
        if (mask & (1u << d)) {
            char p[4] = { (char)('A' + d), ':', '\\', 0 }, t[96];
            drive_name((char)('A' + d), t, sizeof t);
            int ic = drive_icon((char)('A' + d));
            kittree_add(tree, comp_node, t, ic, ic, (LPARAM)kit_strdup(p), TRUE);
        }
    kittree_expand(tree, comp_node, TRUE);
}

/* select the tree node for a path, expanding along the way */
static void sync_tree(const char *path)
{
    tree_sync = TRUE;
    if (!path[0]) {
        kittree_select(tree, comp_node);
        tree_sync = FALSE;
        return;
    }
    kt_node *n = NULL;
    for (kt_node *c = comp_node->child; c; c = c->next)
        if ((((const char *)c->data)[0] | 32) == (path[0] | 32))
            n = c;
    if (!n) {
        tree_sync = FALSE;
        return;
    }
    const char *p = path + 3;
    while (*p) {
        char part[MAX_PATH];
        int l = 0;
        while (*p && *p != '\\' && l < MAX_PATH - 1)
            part[l++] = *p++;
        part[l] = 0;
        if (*p == '\\')
            p++;
        if (!n->loaded || !n->expanded)
            kittree_expand(tree, n, TRUE);
        kt_node *m = NULL;
        for (kt_node *c = n->child; c; c = c->next)
            if (!kit_stricmp(c->text, part))
                m = c;
        if (!m)
            break;
        n = m;
    }
    kittree_select(tree, n);
    tree_sync = FALSE;
}

static void refresh_tree_node_for(const char *folder)
{
    /* reload the children of the node showing `folder`, keeping expansion */
    kt_node *n = NULL;
    for (kt_node *c = comp_node->child; c && folder[0]; c = c->next)
        if ((((const char *)c->data)[0] | 32) == (folder[0] | 32))
            n = c;
    if (!n)
        return;
    const char *p = folder + 3;
    while (*p && n) {
        char part[MAX_PATH];
        int l = 0;
        while (*p && *p != '\\' && l < MAX_PATH - 1)
            part[l++] = *p++;
        part[l] = 0;
        if (*p == '\\')
            p++;
        kt_node *m = NULL;
        for (kt_node *c = n->child; c; c = c->next)
            if (!kit_stricmp(c->text, part))
                m = c;
        n = m;
    }
    if (!n || !n->loaded)
        return;
    BOOL exp = n->expanded;
    free_tree_data(n);
    kittree_delete_children(tree, n);
    n->has_children = 1;
    if (exp)
        kittree_expand(tree, n, TRUE);
    kittree_redraw(tree);
}

/* ------------------------------------------------------------------ navigation */
static void stop_search(void)
{
    if (search_thread) {
        InterlockedExchange(&search_cancel, 1);
        WaitForSingleObject(search_thread, 3000);
        CloseHandle(search_thread);
        search_thread = NULL;
    }
    searching = FALSE;
    SetWindowTextA(findbtn, "Find");
}

/* A floppy drive with no disk (or an unformatted one): Windows 95's "A:\ is
 * not accessible" box, with Retry for after the disk is in. 1 ready, 0 not
 * a floppy problem (the caller reports it), -1 cancelled. */
static int drive_ready(const char *n)
{
    char root[4] = { n[0], ':', '\\', 0 };
    if (!n[0] || n[1] != ':' || GetDriveTypeA(root) != DRIVE_REMOVABLE)
        return 0;
    for (;;) {
        DWORD a = GetFileAttributesA(n);
        if (a != INVALID_FILE_ATTRIBUTES)
            return 1;
        DWORD e = GetLastError();
        const char *why = e == ERROR_NOT_READY ? "The device is not ready."
                        : e == 1785 ? "The disk in the drive is not formatted."      /* ERROR_UNRECOGNIZED_MEDIA */
                        : e == ERROR_WRONG_DISK ? "The wrong diskette is in the drive."
                        : e == ERROR_CRC || e == ERROR_SECTOR_NOT_FOUND ? "Data error (cyclic redundancy check)."
                        : NULL;
        if (!why)
            return 0;
        char m[200];
        kit_fmt(m, sizeof m, "%s is not accessible.\n\n%s", root, why);
        if (kit_msgbox(mainw, m, APP, MB_RETRYCANCEL | MB_ICONERROR) != IDRETRY)
            return -1;
    }
}

static void navigate(const char *path, BOOL add_history)
{
    char n[MAX_PATH];
    if (!path[0] || !kit_stricmp(path, "My Computer"))
        n[0] = 0;
    else {
        kit_path_normalize(path, n, sizeof n);
        if (n[1] == ':' && !n[2]) {
            n[2] = '\\';
            n[3] = 0;
        }
        int ready = drive_ready(n);
        if (ready < 0) {
            update_title();
            return;
        }
        if (!kit_is_dir(n)) {
            if (kit_exists(n)) {
                kit_open_document(mainw, n);
                return;
            }
            char m[MAX_PATH + 100];
            kit_fmt(m, sizeof m, "Cannot find '%s'. Make sure the path is correct.", n);
            kit_msgbox(mainw, m, APP, MB_OK | MB_ICONEXCLAMATION);
            update_title();
            return;
        }
        /* show the name as stored on disk for the last component? keep as typed */
    }
    stop_search();
    in_results = FALSE;
    lstrcpynA(cur, n, sizeof cur);
    if (add_history) {
        if (hpos < 0 || kit_stricmp(hist[hpos], cur)) {
            for (int i = hpos + 1; i < hcount; i++)
                kit_free(hist[i]);
            hcount = hpos + 1;
            if (hcount == HMAX) {
                kit_free(hist[0]);
                memmove(hist, hist + 1, sizeof(char *) * (HMAX - 1));
                hcount--;
            }
            hist[hcount++] = kit_strdup(cur);
            hpos = hcount - 1;
        }
    }
    fill_list();
    sync_tree(cur);
    kit_log("folder %s", cur[0] ? cur : "(My Computer)");
}

static void refresh(void)
{
    if (in_results)
        return;
    if (cur[0] && !kit_is_dir(cur)) {
        char p[MAX_PATH];
        lstrcpynA(p, cur, sizeof p);
        while (p[0] && !kit_is_dir(p)) {
            char q[MAX_PATH];
            kit_path_parent(p, q, sizeof q);
            if (!lstrcmpA(q, p))
                break;
            lstrcpyA(p, q);
        }
        navigate(kit_is_dir(p) ? p : "", FALSE);
        return;
    }
    /* keep the selection by name */
    int n = kitlist_count(list), fsel = kitlist_focus(list);
    char **sel = kit_alloc(sizeof(char *) * (n + 1));
    int ns = 0;
    char focusname[MAX_PATH] = "";
    for (int i = 0; i < n; i++)
        if (kitlist_item(list, i)->sel)
            sel[ns++] = kit_strdup(entry_of(i)->name);
    if (fsel >= 0)
        lstrcpynA(focusname, entry_of(fsel)->name, sizeof focusname);
    fill_list();
    n = kitlist_count(list);
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < ns; k++)
            if (!kit_stricmp(entry_of(i)->name, sel[k]))
                kitlist_select(list, i, TRUE);
    }
    for (int k = 0; k < ns; k++)
        kit_free(sel[k]);
    kit_free(sel);
    if (cur[0])
        refresh_tree_node_for(cur);
    update_status();
}

static void go_up(void)
{
    if (in_results) {
        navigate(search_base, TRUE);
        return;
    }
    if (!cur[0])
        return;
    if (lstrlenA(cur) <= 3) {
        navigate("", TRUE);
        return;
    }
    char p[MAX_PATH], child[MAX_PATH];
    lstrcpynA(child, kit_path_name(cur), sizeof child);
    kit_path_parent(cur, p, sizeof p);
    navigate(p, TRUE);
    int n = kitlist_count(list);
    for (int i = 0; i < n; i++)
        if (!kit_stricmp(entry_of(i)->name, child)) {
            kitlist_set_focus(list, i);
            break;
        }
}

static void history(int d)
{
    int np = hpos + d;
    if (np < 0 || np >= hcount)
        return;
    hpos = np;
    navigate(hist[hpos], FALSE);
}

/* ------------------------------------------------------------------ search */
typedef struct {
    char base[MAX_PATH], pat[128];
    BOOL wild;
    HWND to;
    DWORD gen;
} sjob;

static int hits_posted;

static void search_dir(sjob *j, const char *dir, int depth)
{
    if (search_cancel || depth > 32 || hits_posted >= 5000)
        return;
    PostMessageA(j->to, WM_APP_SEARCHDIR, j->gen, (LPARAM)kit_strdup(dir));
    char spec[MAX_PATH];
    kit_path_join(spec, sizeof spec, dir, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(spec, &fd);
    if (f == INVALID_HANDLE_VALUE)
        return;
    char **subs = NULL;
    int nsub = 0, capsub = 0;
    do {
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        BOOL match = j->wild ? kit_wildmatch(j->pat, fd.cFileName) : kit_stristr(fd.cFileName, j->pat) != NULL;
        if (match) {
            fentry *e = entry_from_find(&fd, dir);
            e->gen = j->gen;
            if (!PostMessageA(j->to, WM_APP_SEARCHHIT, j->gen, (LPARAM)e))
                kit_free(e);
            hits_posted++;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (nsub == capsub) {
                capsub = capsub ? capsub * 2 : 16;
                subs = kit_realloc(subs, sizeof(char *) * capsub);
            }
            char sub[MAX_PATH];
            kit_path_join(sub, sizeof sub, dir, fd.cFileName);
            subs[nsub++] = kit_strdup(sub);
        }
    } while (!search_cancel && FindNextFileA(f, &fd));
    FindClose(f);
    for (int i = 0; i < nsub; i++) {
        search_dir(j, subs[i], depth + 1);
        kit_free(subs[i]);
    }
    kit_free(subs);
}

static DWORD WINAPI search_worker(LPVOID arg)
{
    sjob *j = arg;
    hits_posted = 0;
    if (!j->base[0]) {
        DWORD mask = GetLogicalDrives();
        for (int d = 2; d < 26 && !search_cancel; d++)
            if ((mask & (1u << d))) {
                char p[4] = { (char)('A' + d), ':', '\\', 0 };
                if (GetDriveTypeA(p) == DRIVE_FIXED)
                    search_dir(j, p, 0);
            }
    } else
        search_dir(j, j->base, 0);
    PostMessageA(j->to, WM_APP_SEARCHDONE, search_cancel ? 1 : 0, (LPARAM)j->gen);
    kit_free(j);
    return 0;
}

static void start_search(void)
{
    char pat[128];
    GetWindowTextA(searchbox, pat, sizeof pat);
    int l = lstrlenA(pat);
    while (l && pat[l - 1] == ' ')
        pat[--l] = 0;
    if (!pat[0]) {
        SetFocus(searchbox);
        return;
    }
    stop_search();
    sjob *j = kit_alloc(sizeof *j);
    lstrcpynA(j->base, in_results ? search_base : cur, sizeof j->base);
    lstrcpynA(j->pat, pat, sizeof j->pat);
    j->wild = FALSE;
    for (char *p = pat; *p; p++)
        if (*p == '*' || *p == '?')
            j->wild = TRUE;
    j->to = mainw;
    j->gen = ++search_gen;
    lstrcpynA(search_base, j->base, sizeof search_base);
    lstrcpynA(search_pat, pat, sizeof search_pat);
    in_results = TRUE;
    set_columns(TRUE);
    clear_list();
    kitlist_set_empty_text(list, "Searching...");
    search_hits = search_dirs = 0;
    searching = TRUE;
    search_cancel = 0;
    SetWindowTextA(findbtn, "Stop");
    update_title();
    search_thread = CreateThread(NULL, 0, search_worker, j, 0, NULL);
    if (!search_thread) {
        kit_free(j);
        searching = FALSE;
        kit_error(mainw, APP, "Cannot start the search.");
    }
    kit_log("search for '%s' in %s", pat, search_base[0] ? search_base : "all drives");
}

/* ------------------------------------------------------------------ selection helpers */
static int selected_paths(char ***out)
{
    int n = kitlist_sel_count(list), k = 0;
    char **v = kit_alloc(sizeof(char *) * (n + 1));
    for (int i = kitlist_next_sel(list, -1); i >= 0; i = kitlist_next_sel(list, i)) {
        fentry *e = entry_of(i);
        if (!e || e->drive)
            continue;
        char p[MAX_PATH];
        entry_path(e, p, sizeof p);
        v[k++] = kit_strdup(p);
    }
    *out = v;
    return k;
}

static void free_paths(char **v, int n)
{
    for (int i = 0; i < n; i++)
        kit_free(v[i]);
    kit_free(v);
}

/* ------------------------------------------------------------------ clipboard */
static void clip_put(BOOL cut)
{
    char **v;
    int n = selected_paths(&v);
    if (!n) {
        free_paths(v, n);
        return;
    }
    DWORD total = sizeof(DROPFILES) + 2;
    for (int i = 0; i < n; i++)
        total += lstrlenA(v[i]) + 1;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, total);
    HGLOBAL ge = GlobalAlloc(GMEM_MOVEABLE, 4);
    if (!g || !ge || !OpenClipboard(mainw)) {
        if (g) GlobalFree(g);
        if (ge) GlobalFree(ge);
        free_paths(v, n);
        kit_error(mainw, APP, "Cannot use the clipboard.");
        return;
    }
    DROPFILES *df = GlobalLock(g);
    df->pFiles = sizeof(DROPFILES);
    df->fWide = FALSE;
    char *p = (char *)df + sizeof(DROPFILES);
    for (int i = 0; i < n; i++) {
        lstrcpyA(p, v[i]);
        p += lstrlenA(v[i]) + 1;
    }
    *p = 0;
    GlobalUnlock(g);
    *(DWORD *)GlobalLock(ge) = cut ? 2 : 1;   /* DROPEFFECT_MOVE / DROPEFFECT_COPY */
    GlobalUnlock(ge);
    EmptyClipboard();
    SetClipboardData(CF_HDROP, g);
    SetClipboardData(cf_dropeffect, ge);
    /* plain text too, for pasting paths into an editor */
    HGLOBAL gt = GlobalAlloc(GMEM_MOVEABLE, total);
    if (gt) {
        char *t = GlobalLock(gt);
        t[0] = 0;
        for (int i = 0; i < n; i++) {
            lstrcatA(t, v[i]);
            if (i < n - 1)
                lstrcatA(t, "\r\n");
        }
        GlobalUnlock(gt);
        SetClipboardData(CF_TEXT, gt);
    }
    CloseClipboard();
    /* show cut items dimmed */
    int cnt = kitlist_count(list);
    for (int i = 0; i < cnt; i++)
        kitlist_item(list, i)->cut = (BYTE)(cut && kitlist_item(list, i)->sel);
    InvalidateRect(list, NULL, FALSE);
    char s[80];
    kit_fmt(s, sizeof s, "%d item(s) %s to the clipboard", n, cut ? "cut" : "copied");
    set_status(s);
    free_paths(v, n);
}

static void clip_paste(const char *dest)
{
    if (!dest[0] || in_results) {
        MessageBeep(0);
        return;
    }
    if (!OpenClipboard(mainw))
        return;
    HGLOBAL g = GetClipboardData(CF_HDROP);
    if (!g) {
        CloseClipboard();
        MessageBeep(0);
        return;
    }
    DWORD effect = 1;
    HGLOBAL ge = GetClipboardData(cf_dropeffect);
    if (ge) {
        DWORD *pe = GlobalLock(ge);
        if (pe)
            effect = *pe;
        GlobalUnlock(ge);
    }
    const DROPFILES *df = GlobalLock(g);
    char **v = NULL;
    int n = 0;
    if (df) {
        const BYTE *base = (const BYTE *)df + df->pFiles;
        SIZE_T lim = GlobalSize(g);
        for (int pass = 0; pass < 2; pass++) {
            const BYTE *p = base;
            n = 0;
            while ((SIZE_T)(p - (const BYTE *)df) < lim) {
                char path[MAX_PATH];
                int l = 0;
                if (df->fWide) {
                    const WORD *w = (const WORD *)p;
                    if (!*w)
                        break;
                    while (w[l] && l < MAX_PATH - 1) {
                        path[l] = w[l] < 256 ? (char)w[l] : '?';
                        l++;
                    }
                    p = (const BYTE *)(w + l + 1);
                } else {
                    if (!*p)
                        break;
                    while (p[l] && l < MAX_PATH - 1) {
                        path[l] = (char)p[l];
                        l++;
                    }
                    p += l + 1;
                }
                path[l] = 0;
                if (pass)
                    v[n] = kit_strdup(path);
                n++;
            }
            if (!pass)
                v = kit_alloc(sizeof(char *) * (n + 1));
        }
        GlobalUnlock(g);
    }
    BOOL move = (effect & 2) != 0;
    if (move)
        EmptyClipboard();    /* a cut can be pasted once */
    CloseClipboard();
    if (n)
        fileop_start(mainw, move ? OP_MOVE : OP_COPY, v, n, dest);
    free_paths(v, n);
}

/* ------------------------------------------------------------------ commands on items */
static void open_item(int i)
{
    fentry *e = entry_of(i);
    if (!e)
        return;
    char p[MAX_PATH];
    entry_path(e, p, sizeof p);
    if (e->drive || (e->attr & FILE_ATTRIBUTE_DIRECTORY)) {
        navigate(p, TRUE);
        return;
    }
    const char *x = kit_path_ext(p);
    if (!kit_stricmp(x, ".exe") || !kit_stricmp(x, ".com"))
        kit_run_program(mainw, p, NULL, NULL);
    else
        kit_open_document(mainw, p);
}

static void delete_selected(void)
{
    char **v;
    int n = selected_paths(&v);
    if (!n) {
        free_paths(v, n);
        return;
    }
    char m[MAX_PATH + 100];
    if (n == 1)
        kit_fmt(m, sizeof m, "Are you sure you want to delete '%s'%s?", kit_path_name(v[0]),
                kit_is_dir(v[0]) ? " and all of its contents" : "");
    else
        kit_fmt(m, sizeof m, "Are you sure you want to delete these %d items?", n);
    if (kit_msgbox(mainw, m, n == 1 ? (kit_is_dir(v[0]) ? "Confirm Folder Delete" : "Confirm File Delete")
                                    : "Confirm Multiple File Delete",
                   MB_YESNO | MB_ICONQUESTION) == IDYES)
        fileop_start(mainw, OP_DELETE, v, n, NULL);
    free_paths(v, n);
}

static BOOL valid_name(const char *s)
{
    if (!s[0])
        return FALSE;
    for (const char *p = s; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':' || *p == '*' || *p == '?' || *p == '"' || *p == '<' || *p == '>' ||
            *p == '|')
            return FALSE;
    return TRUE;
}

static void rename_done(int i, const char *text)
{
    fentry *e = entry_of(i);
    if (!e || !text || !lstrcmpA(text, e->name))
        return;
    if (!valid_name(text)) {
        kit_msgbox(mainw, "A file name cannot contain any of the following characters:\n\\ / : * ? \" < > |", "Rename",
                   MB_OK | MB_ICONEXCLAMATION);
        kitlist_edit_label(list, i);
        return;
    }
    char from[MAX_PATH], to[MAX_PATH];
    entry_path(e, from, sizeof from);
    kit_path_join(to, sizeof to, e->folder[0] ? e->folder : cur, text);
    if (kit_stricmp(from, to) && kit_exists(to)) {
        char m[MAX_PATH + 100];
        kit_fmt(m, sizeof m, "Cannot rename '%s': a file with the name you specified already exists.", e->name);
        kit_msgbox(mainw, m, "Error Renaming File", MB_OK | MB_ICONEXCLAMATION);
        return;
    }
    if (!MoveFileA(from, to)) {
        kit_error(mainw, "Error Renaming File", "Cannot rename '%s'.", e->name);
        return;
    }
    kit_log("renamed %s -> %s", from, to);
    lstrcpynA(e->name, text, sizeof e->name);
    kitlist_set_text(list, i, 0, text);
    e->kind = kind_for(text, e->attr);
    kitlist_item(list, i)->icon = e->kind;
    kitlist_redraw(list);
    if (e->attr & FILE_ATTRIBUTE_DIRECTORY)
        refresh_tree_node_for(e->folder[0] ? e->folder : cur);
}

static void new_folder(void)
{
    if (!cur[0] || in_results) {
        MessageBeep(0);
        return;
    }
    char p[MAX_PATH];
    for (int i = 1; i < 1000; i++) {
        char nm[32];
        if (i == 1)
            lstrcpyA(nm, "New Folder");
        else
            kit_fmt(nm, sizeof nm, "New Folder (%d)", i);
        kit_path_join(p, sizeof p, cur, nm);
        if (!kit_exists(p))
            break;
    }
    if (!CreateDirectoryA(p, NULL)) {
        kit_error(mainw, APP, "Cannot create the folder '%s'.", p);
        return;
    }
    refresh();
    int n = kitlist_count(list);
    for (int i = 0; i < n; i++)
        if (!kit_stricmp(entry_of(i)->name, kit_path_name(p))) {
            kitlist_set_focus(list, i);
            kitlist_edit_label(list, i);
            break;
        }
}

/* ------------------------------------------------------------------ properties */
typedef struct {
    char path[MAX_PATH];
    HWND dlg;
    volatile LONG stop;
    unsigned long long bytes;
    DWORD files, folders;
    BOOL isdir;
} propctx;

static void count_tree(propctx *c, const char *p)
{
    char spec[MAX_PATH];
    kit_path_join(spec, sizeof spec, p, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(spec, &fd);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD last = GetTickCount();
    do {
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            c->folders++;
            char sub[MAX_PATH];
            kit_path_join(sub, sizeof sub, p, fd.cFileName);
            count_tree(c, sub);
        } else {
            c->files++;
            c->bytes += ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        }
        if (GetTickCount() - last > 200) {
            last = GetTickCount();
            PostMessageA(c->dlg, WM_APP_PROGRESS, 0, 0);
        }
    } while (!c->stop && FindNextFileA(f, &fd));
    FindClose(f);
}

static DWORD WINAPI prop_worker(LPVOID a)
{
    propctx *c = a;
    count_tree(c, c->path);
    if (!c->stop)
        PostMessageA(c->dlg, WM_APP_PROGRESS, 1, 0);
    return 0;
}

static void show_size(propctx *c, HWND d)
{
    char a[40], b[40], t[160];
    kit_fmt_size(a, sizeof a, (DWORD)c->bytes, (DWORD)(c->bytes >> 32));
    kit_fmt_num(b, sizeof b, (DWORD)c->bytes);
    kit_fmt(t, sizeof t, "%s (%s bytes)", a, b);
    kit_dlg_settext(d, 110, t);
    if (c->isdir) {
        char f1[20], f2[20];
        kit_fmt_num(f1, sizeof f1, c->files);
        kit_fmt_num(f2, sizeof f2, c->folders);
        kit_fmt(t, sizeof t, "%s Files, %s Folders", f1, f2);
        kit_dlg_settext(d, 111, t);
    }
}

static INT_PTR prop_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *vc)
{
    propctx *c = vc;
    if (m == WM_APP_PROGRESS) {
        show_size(c, d);
        return TRUE;
    }
    if (m == WM_COMMAND && LOWORD(w) == IDOK) {
        DWORD a = GetFileAttributesA(c->path);
        if (a != INVALID_FILE_ATTRIBUTES && c->path[3]) {
            DWORD na = a & ~(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_SYSTEM);
            if (kit_dlg_checked(d, 120)) na |= FILE_ATTRIBUTE_READONLY;
            if (kit_dlg_checked(d, 121)) na |= FILE_ATTRIBUTE_HIDDEN;
            if (kit_dlg_checked(d, 122)) na |= FILE_ATTRIBUTE_ARCHIVE;
            if (kit_dlg_checked(d, 123)) na |= FILE_ATTRIBUTE_SYSTEM;
            if (na != a && !SetFileAttributesA(c->path, na & ~FILE_ATTRIBUTE_DIRECTORY))
                kit_error(d, "Properties", "Cannot change the attributes of '%s'.", c->path);
        }
        kit_dlg_end(d, IDOK);
        return TRUE;
    }
    return FALSE;
}

static void properties(const char *path)
{
    propctx c;
    memset(&c, 0, sizeof c);
    lstrcpynA(c.path, path, sizeof c.path);
    BOOL drive = lstrlenA(path) <= 3 && path[1] == ':';
    WIN32_FILE_ATTRIBUTE_DATA fa;
    memset(&fa, 0, sizeof fa);
    if (!drive && !GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) {
        kit_error(mainw, "Properties", "Cannot read the properties of '%s'.", path);
        return;
    }
    c.isdir = drive || (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    char title[MAX_PATH + 20];
    kit_fmt(title, sizeof title, "%s Properties", drive ? path : kit_path_name(path));
    HWND d = kit_dlg_begin(mainw, title, 340, drive ? 250 : 330);
    c.dlg = d;
    int y = 12;
    kit_dlg_item(d, "Static", "", WS_VISIBLE | SS_ICON, 14, y, 32, 32, 99);
    char nm[MAX_PATH];
    lstrcpynA(nm, drive ? path : kit_path_name(path), sizeof nm);
    kit_dlg_item(d, "Static", nm, WS_VISIBLE | SS_NOPREFIX, 70, y + 8, 260, 16, 100);
    y += 44;
    kit_dlg_item(d, "Static", "", WS_VISIBLE | SS_ETCHEDHORZ, 12, y, 316, 2, 98);
    y += 10;
    fentry tmp;
    memset(&tmp, 0, sizeof tmp);
    lstrcpynA(tmp.name, kit_path_name(path), sizeof tmp.name);
    tmp.attr = fa.dwFileAttributes;
    if (drive)
        tmp.drive = path[0];
    char ty[64], loc[MAX_PATH];
    type_name(&tmp, ty, sizeof ty);
    kit_path_parent(path, loc, sizeof loc);
#define ROW(label, text, id)                                                                                         \
    do {                                                                                                             \
        kit_dlg_item(d, "Static", label, WS_VISIBLE, 14, y, 80, 16, 0);                                              \
        kit_dlg_item(d, "Static", text, WS_VISIBLE | SS_NOPREFIX | SS_LEFTNOWORDWRAP, 100, y, 228, 16, id);          \
        y += 22;                                                                                                     \
    } while (0)
    ROW("Type:", ty, 101);
    if (drive) {
        ULARGE_INTEGER fr, tot, fr2;
        char a[40] = "?", b[40] = "?", u[40] = "?", t1[80];
        if (GetDiskFreeSpaceExA(path, &fr, &tot, &fr2)) {
            unsigned long long used = tot.QuadPart - fr.QuadPart;
            kit_fmt_size(a, sizeof a, fr.LowPart, fr.HighPart);
            kit_fmt_size(b, sizeof b, tot.LowPart, tot.HighPart);
            kit_fmt_size(u, sizeof u, (DWORD)used, (DWORD)(used >> 32));
        }
        char label[64] = "", fs[16] = "";
        DWORD s1, s2, s3;
        GetVolumeInformationA(path, label, sizeof label, &s1, &s2, &s3, fs, sizeof fs);
        ROW("Label:", label[0] ? label : "(none)", 102);
        ROW("File system:", fs, 103);
        ROW("Used space:", u, 104);
        ROW("Free space:", a, 105);
        kit_fmt(t1, sizeof t1, "%s", b);
        ROW("Capacity:", t1, 106);
    } else {
        ROW("Location:", loc, 102);
        ROW("Size:", c.isdir ? "Calculating..." : "", 110);
        if (c.isdir)
            ROW("Contains:", "Calculating...", 111);
        char t[60];
        kit_fmt_filetime(t, sizeof t, &fa.ftCreationTime);
        ROW("Created:", t, 112);
        kit_fmt_filetime(t, sizeof t, &fa.ftLastWriteTime);
        ROW("Modified:", t, 113);
        kit_fmt_filetime(t, sizeof t, &fa.ftLastAccessTime);
        ROW("Accessed:", t, 114);
        kit_dlg_item(d, "Static", "Attributes:", WS_VISIBLE, 14, y + 2, 80, 16, 0);
        kit_dlg_item(d, "Button", "&Read-only", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 100, y, 100, 18, 120);
        kit_dlg_item(d, "Button", "&Hidden", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 210, y, 100, 18, 121);
        y += 22;
        kit_dlg_item(d, "Button", "&Archive", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 100, y, 100, 18, 122);
        kit_dlg_item(d, "Button", "&System", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 210, y, 100, 18, 123);
        kit_dlg_check(d, 120, (fa.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0);
        kit_dlg_check(d, 121, (fa.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0);
        kit_dlg_check(d, 122, (fa.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE) != 0);
        kit_dlg_check(d, 123, (fa.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) != 0);
    }
#undef ROW
    int bh = drive ? 250 : 330;
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 170, bh - 34, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 253, bh - 34, 75, 23, IDCANCEL);
    HANDLE t = NULL;
    if (!drive) {
        if (c.isdir) {
            t = CreateThread(NULL, 0, prop_worker, &c, 0, NULL);
        } else {
            c.bytes = ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
            show_size(&c, d);
        }
    }
    kit_dlg_run(d, prop_proc, &c);
    if (t) {
        InterlockedExchange(&c.stop, 1);
        WaitForSingleObject(t, 5000);
        CloseHandle(t);
    }
    refresh();
}

/* ------------------------------------------------------------------ drag and drop */
static BOOL dragging;

/* the folder a point in THIS window would drop into, and highlight it */
static BOOL drop_target_here(POINT spt, char *dest, int n, BOOL hilite, char **srcs, int nsrc)
{
    dest[0] = 0;
    HWND w = WindowFromPoint(spt);
    int li = -1;
    kt_node *tn = NULL;
    if (w == list) {
        POINT c = spt;
        ScreenToClient(list, &c);
        li = kitlist_hit(list, c.x, c.y);
        if (li >= 0) {
            fentry *e = entry_of(li);
            if (e && (e->drive || (e->attr & FILE_ATTRIBUTE_DIRECTORY)))
                entry_path(e, dest, n);
            else
                li = -1;
        }
        if (li < 0 && cur[0] && !in_results)
            lstrcpynA(dest, cur, n);
    } else if (w == tree) {
        POINT c = spt;
        ScreenToClient(tree, &c);
        tn = kittree_hit(tree, c.x, c.y);
        if (tn && tn->data && ((const char *)tn->data)[0])
            lstrcpynA(dest, (const char *)tn->data, n);
        else
            tn = NULL;
    }
    /* never onto one of the dragged items themselves */
    for (int i = 0; i < nsrc && dest[0]; i++)
        if (!kit_stricmp(srcs[i], dest)) {
            dest[0] = 0;
            li = -1;
            tn = NULL;
        }
    if (hilite) {
        kitlist_set_drophilite(list, li);
        kittree_set_drophilite(tree, tn);
    }
    return dest[0] != 0;
}

static void clear_hilite(void)
{
    kitlist_set_drophilite(list, -1);
    kittree_set_drophilite(tree, NULL);
}

static HWND files_window_at(POINT pt)
{
    HWND w = WindowFromPoint(pt);
    while (w && (GetWindowLongA(w, GWL_STYLE) & WS_CHILD))
        w = GetParent(w);
    char cls[32] = "";
    if (w)
        GetClassNameA(w, cls, sizeof cls);
    return lstrcmpA(cls, "InfinityFiles") ? NULL : w;
}

static void do_drag(void)
{
    char **v;
    int n = selected_paths(&v);
    if (!n) {
        free_paths(v, n);
        return;
    }
    dragging = TRUE;
    SetCapture(mainw);
    HCURSOR arrow = LoadCursorA(NULL, IDC_ARROW), no = LoadCursorA(NULL, IDC_NO);
    HWND other = NULL;
    BOOL done = FALSE, cancel = FALSE;
    POINT pt;
    MSG m;
    set_status("Drag to a folder: release to move, hold Ctrl to copy, Esc cancels");
    while (!done && GetMessageA(&m, NULL, 0, 0) > 0) {
        switch (m.message) {
        case WM_MOUSEMOVE:
        case WM_LBUTTONUP: {
            GetCursorPos(&pt);
            HWND fw = files_window_at(pt);
            if (fw != other && other)
                SendMessageA(other, msg_dragleave, 0, 0);
            other = fw && fw != mainw ? fw : NULL;
            char dest[MAX_PATH];
            BOOL ok;
            if (fw == mainw)
                ok = drop_target_here(pt, dest, sizeof dest, TRUE, v, n);
            else {
                clear_hilite();
                ok = other && SendMessageA(other, msg_dragover, 0, MAKELPARAM(pt.x, pt.y));
            }
            SetCursor(ok ? arrow : no);
            if (m.message == WM_LBUTTONUP) {
                done = TRUE;
                BOOL copy = GetKeyState(VK_CONTROL) < 0;
                if (fw == mainw && ok)
                    fileop_start(mainw, copy ? OP_COPY : OP_MOVE, v, n, dest);
                else if (other && ok) {
                    DWORD size = sizeof(dropdata) + 2;
                    for (int i = 0; i < n; i++)
                        size += lstrlenA(v[i]) + 1;
                    dropdata *dd = kit_alloc(size);
                    dd->magic = DROP_MAGIC;
                    dd->effect = copy ? 1 : 2;
                    dd->pt = pt;
                    dd->count = n;
                    char *p = dd->paths;
                    for (int i = 0; i < n; i++) {
                        lstrcpyA(p, v[i]);
                        p += lstrlenA(v[i]) + 1;
                    }
                    *p = 0;
                    COPYDATASTRUCT cds = { DROP_MAGIC, size, dd };
                    SendMessageA(other, WM_COPYDATA, (WPARAM)mainw, (LPARAM)&cds);
                    kit_free(dd);
                }
            }
            break;
        }
        case WM_KEYDOWN:
            if (m.wParam == VK_ESCAPE) {
                done = cancel = TRUE;
                break;
            }
            break;
        case WM_RBUTTONDOWN:
        case WM_CAPTURECHANGED:
            done = cancel = TRUE;
            break;
        default:
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
    }
    if (other)
        SendMessageA(other, msg_dragleave, 0, 0);
    ReleaseCapture();
    clear_hilite();
    dragging = FALSE;
    SetCursor(arrow);
    update_status();
    free_paths(v, n);
    (void)cancel;
}

/* ------------------------------------------------------------------ menus */
static void build_menus(void)
{
    menubar = kit_menu_bar();
    HMENU f = kit_menu_popup(), e = kit_menu_popup(), v = kit_menu_popup(), g = kit_menu_popup(),
          t = kit_menu_popup(), h = kit_menu_popup(), nw = kit_menu_popup(), ar = kit_menu_popup();
    kit_menu_add(f, CM_OPEN, "&Open\tEnter");
    kit_menu_add(f, CM_NEWWINDOW, "Open in New &Window");
    kit_menu_sep(f);
    kit_menu_add(nw, CM_NEWFOLDER, "&Folder");
    kit_menu_sub(f, nw, "Ne&w");
    kit_menu_sep(f);
    kit_menu_add(f, CM_DELETE, "&Delete\tDel");
    kit_menu_add(f, CM_RENAME, "Rena&me\tF2");
    kit_menu_add(f, CM_PROPS, "P&roperties\tAlt+Enter");
    kit_menu_sep(f);
    kit_menu_add(f, CM_CLOSE, "&Close");
    kit_menu_add(e, CM_CUT, "Cu&t\tCtrl+X");
    kit_menu_add(e, CM_COPY, "&Copy\tCtrl+C");
    kit_menu_add(e, CM_PASTE, "&Paste\tCtrl+V");
    kit_menu_sep(e);
    kit_menu_add(e, CM_COPYTO, "Copy to &Folder...");
    kit_menu_add(e, CM_MOVETO, "Mo&ve to Folder...");
    kit_menu_sep(e);
    kit_menu_add(e, CM_SELALL, "Select &All\tCtrl+A");
    kit_menu_add(e, CM_INVERT, "&Invert Selection");
    kit_menu_add(v, CM_ICONS, "Lar&ge Icons");
    kit_menu_add(v, CM_LIST, "&List");
    kit_menu_add(v, CM_DETAILS, "&Details");
    kit_menu_sep(v);
    kit_menu_add(ar, CM_SORTNAME, "by &Name");
    kit_menu_add(ar, CM_SORTTYPE, "by &Type");
    kit_menu_add(ar, CM_SORTSIZE, "by &Size");
    kit_menu_add(ar, CM_SORTDATE, "by &Date");
    kit_menu_sub(v, ar, "Arrange &Icons");
    kit_menu_add(v, CM_HIDDEN, "Show &Hidden Files");
    kit_menu_sep(v);
    kit_menu_add(v, CM_REFRESH, "&Refresh\tF5");
    kit_menu_add(g, CM_BACK, "&Back\tAlt+Left");
    kit_menu_add(g, CM_FWD, "&Forward\tAlt+Right");
    kit_menu_add(g, CM_UP, "&Up One Level\tBackspace");
    kit_menu_sep(g);
    kit_menu_add(g, CM_MYCOMP, "&My Computer");
    kit_menu_add(t, CM_FIND, "&Find Files or Folders...\tCtrl+F");
    kit_menu_add(t, CM_STOPFIND, "&Stop Search");
    kit_menu_add(h, CM_ABOUT, "&About Infinity Files");
    kit_menu_sub(menubar, f, "&File");
    kit_menu_sub(menubar, e, "&Edit");
    kit_menu_sub(menubar, v, "&View");
    kit_menu_sub(menubar, g, "&Go");
    kit_menu_sub(menubar, t, "&Tools");
    kit_menu_sub(menubar, h, "&Help");
    viewmenu = v;
}

static void update_menus(void)
{
    int view = kitlist_get_view(list);
    kit_menu_check(menubar, CM_ICONS, view == KL_ICON);
    kit_menu_check(menubar, CM_LIST, view == KL_LIST);
    kit_menu_check(menubar, CM_DETAILS, view == KL_DETAILS);
    kit_menu_check(menubar, CM_HIDDEN, show_hidden);
    kit_menu_check(menubar, CM_SORTNAME, sortcol == 0);
    kit_menu_check(menubar, CM_SORTSIZE, sortcol == 1);
    kit_menu_check(menubar, CM_SORTTYPE, sortcol == 2);
    kit_menu_check(menubar, CM_SORTDATE, sortcol == 3);
    BOOL sel = kitlist_sel_count(list) > 0;
    BOOL real = cur[0] || in_results;
    kit_menu_enable(menubar, CM_CUT, sel && real);
    kit_menu_enable(menubar, CM_COPY, sel && real);
    kit_menu_enable(menubar, CM_DELETE, sel && real);
    kit_menu_enable(menubar, CM_RENAME, kitlist_sel_count(list) == 1 && real);
    kit_menu_enable(menubar, CM_COPYTO, sel && real);
    kit_menu_enable(menubar, CM_MOVETO, sel && real);
    kit_menu_enable(menubar, CM_PASTE, cur[0] && !in_results && IsClipboardFormatAvailable(CF_HDROP));
    kit_menu_enable(menubar, CM_NEWFOLDER, cur[0] && !in_results);
    kit_menu_enable(menubar, CM_BACK, hpos > 0);
    kit_menu_enable(menubar, CM_FWD, hpos < hcount - 1);
    kit_menu_enable(menubar, CM_UP, cur[0] || in_results);
    kit_menu_enable(menubar, CM_STOPFIND, searching);
}

static void context_menu(BOOL on_item)
{
    POINT pt;
    GetCursorPos(&pt);
    HMENU m = kit_menu_popup();
    BOOL real = cur[0] || in_results;
    if (on_item) {
        kit_menu_add(m, CM_OPEN, "&Open");
        nverbs = 0;
        if (kitlist_sel_count(list) == 1) {
            fentry *e = entry_of(kitlist_focus(list));
            if (e && (e->attr & FILE_ATTRIBUTE_DIRECTORY))
                kit_menu_add(m, CM_NEWWINDOW, "Open in New &Window");
            else if (e && !e->drive) {
                char p[MAX_PATH];
                entry_path(e, p, sizeof p);
                nverbs = kit_document_verbs(kit_path_ext(p), verbs, verb_labels, MAX_VERBS);
                for (int i = 0; i < nverbs; i++)
                    kit_menu_add(m, CM_VERB + i, verb_labels[i]);
            }
        }
        kit_menu_sep(m);
        if (real) {
            kit_menu_add(m, CM_CUT, "Cu&t");
            kit_menu_add(m, CM_COPY, "&Copy");
            kit_menu_sep(m);
            kit_menu_add(m, CM_DELETE, "&Delete");
            kit_menu_add(m, CM_RENAME, "Rena&me");
            kit_menu_sep(m);
        }
        kit_menu_add(m, CM_PROPS, "P&roperties");
        if (!real)
            ;
        kit_menu_enable(m, CM_RENAME, kitlist_sel_count(list) == 1);
    } else {
        HMENU v = kit_menu_popup();
        kit_menu_add(v, CM_ICONS, "Lar&ge Icons");
        kit_menu_add(v, CM_LIST, "&List");
        kit_menu_add(v, CM_DETAILS, "&Details");
        int view = kitlist_get_view(list);
        kit_menu_check(v, CM_ICONS, view == KL_ICON);
        kit_menu_check(v, CM_LIST, view == KL_LIST);
        kit_menu_check(v, CM_DETAILS, view == KL_DETAILS);
        kit_menu_sub(m, v, "&View");
        kit_menu_add(m, CM_REFRESH, "R&efresh");
        kit_menu_sep(m);
        kit_menu_add(m, CM_PASTE, "&Paste");
        kit_menu_enable(m, CM_PASTE, cur[0] && !in_results && IsClipboardFormatAvailable(CF_HDROP));
        kit_menu_sep(m);
        kit_menu_add(m, CM_NEWFOLDER, "New &Folder");
        kit_menu_enable(m, CM_NEWFOLDER, cur[0] && !in_results);
        kit_menu_sep(m);
        kit_menu_add(m, CM_PROPS, "P&roperties");
        kitlist_select_all(list, FALSE);
    }
    UINT id = kit_menu_track(m, mainw, pt.x, pt.y);
    if (id >= CM_VERB && id < CM_VERB + (UINT)nverbs) {
        fentry *e = entry_of(kitlist_focus(list));
        if (e) {
            char p[MAX_PATH];
            entry_path(e, p, sizeof p);
            kit_open_document_verb(mainw, p, verbs[id - CM_VERB]);
        }
    } else if (id)
        do_command(id);
}

/* ------------------------------------------------------------------ choosing a folder */
static BOOL pick_folder(const char *title, char *out, int n)
{
    lstrcpynA(out, cur, n);
    if (!kit_input(mainw, title, "Folder to use (type a path):", out, n))
        return FALSE;
    char t[MAX_PATH];
    kit_path_normalize(out, t, sizeof t);
    if (!kit_is_dir(t)) {
        char m[MAX_PATH + 80];
        kit_fmt(m, sizeof m, "The folder '%s' does not exist.", t);
        kit_msgbox(mainw, m, title, MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    lstrcpynA(out, t, n);
    return TRUE;
}

/* ------------------------------------------------------------------ commands */
static void do_command(int id)
{
    switch (id) {
    case CM_OPEN: {
        int i = kitlist_focus(list);
        if (i >= 0 && kitlist_item(list, i)->sel)
            open_item(i);
        else if ((i = kitlist_next_sel(list, -1)) >= 0)
            open_item(i);
        break;
    }
    case CM_NEWWINDOW: {
        int i = kitlist_next_sel(list, -1);
        char p[MAX_PATH], exe[MAX_PATH];
        if (i >= 0)
            entry_path(entry_of(i), p, sizeof p);
        else
            lstrcpynA(p, cur, sizeof p);
        GetModuleFileNameA(NULL, exe, sizeof exe);
        char args[MAX_PATH + 4];
        kit_fmt(args, sizeof args, "\"%s\"", p);
        kit_run_program(mainw, exe, args, NULL);
        break;
    }
    case CM_NEWFOLDER: new_folder(); break;
    case CM_DELETE: delete_selected(); break;
    case CM_RENAME: {
        int i = kitlist_focus(list);
        if (i < 0 || !kitlist_item(list, i)->sel)
            i = kitlist_next_sel(list, -1);
        if (i >= 0 && !entry_of(i)->drive)
            kitlist_edit_label(list, i);
        break;
    }
    case CM_PROPS: {
        int i = kitlist_focus(list);
        if (i < 0 || !kitlist_item(list, i)->sel)
            i = kitlist_next_sel(list, -1);
        char p[MAX_PATH];
        if (i >= 0)
            entry_path(entry_of(i), p, sizeof p);
        else if (cur[0])
            lstrcpynA(p, cur, sizeof p);
        else
            break;
        properties(p);
        break;
    }
    case CM_CLOSE: DestroyWindow(mainw); break;
    case CM_CUT: clip_put(TRUE); break;
    case CM_COPY: clip_put(FALSE); break;
    case CM_PASTE: {
        /* pasting onto a single selected folder goes into it */
        char dest[MAX_PATH];
        lstrcpynA(dest, cur, sizeof dest);
        clip_paste(dest);
        break;
    }
    case CM_COPYTO:
    case CM_MOVETO: {
        char dest[MAX_PATH], **v;
        if (!pick_folder(id == CM_COPYTO ? "Copy to Folder" : "Move to Folder", dest, sizeof dest))
            break;
        int n = selected_paths(&v);
        fileop_start(mainw, id == CM_COPYTO ? OP_COPY : OP_MOVE, v, n, dest);
        free_paths(v, n);
        break;
    }
    case CM_SELALL: kitlist_select_all(list, TRUE); update_status(); break;
    case CM_INVERT: {
        int n = kitlist_count(list);
        for (int i = 0; i < n; i++)
            kitlist_select(list, i, !kitlist_item(list, i)->sel);
        update_status();
        break;
    }
    case CM_ICONS:
    case CM_LIST:
    case CM_DETAILS: {
        int v = id == CM_ICONS ? KL_ICON : id == CM_LIST ? KL_LIST : KL_DETAILS;
        kitlist_set_view(list, v);
        kit_set_setting("Files", "View", v);
        break;
    }
    case CM_SORTNAME: case CM_SORTSIZE: case CM_SORTTYPE: case CM_SORTDATE:
        sortcol = id == CM_SORTNAME ? 0 : id == CM_SORTSIZE ? 1 : id == CM_SORTTYPE ? 2 : 3;
        sortdesc = 0;
        sort_list();
        break;
    case CM_HIDDEN:
        show_hidden = !show_hidden;
        kit_set_setting("Files", "ShowHidden", show_hidden);
        build_tree();
        refresh();
        sync_tree(cur);
        break;
    case CM_REFRESH:
        if (in_results)
            start_search();
        else
            refresh();
        break;
    case CM_BACK: history(-1); break;
    case CM_FWD: history(1); break;
    case CM_UP: go_up(); break;
    case CM_MYCOMP: navigate("", TRUE); break;
    case CM_FIND: SetFocus(searchbox); SendMessageA(searchbox, EM_SETSEL, 0, -1); break;
    case CM_STOPFIND:
        if (searching) {
            stop_search();
            kitlist_set_empty_text(list, "The search was stopped.");
            update_status();
        }
        break;
    case CM_ABOUT:
        kit_msgbox(mainw, "Infinity Files\nThe Infinity 95 file manager.\n\nDrag files between windows to move them; "
                          "hold Ctrl to copy.", "About Infinity Files", MB_OK | MB_ICONINFORMATION);
        break;
    }
}

/* ------------------------------------------------------------------ layout and painting */
static void layout(void)
{
    RECT r;
    kit_client_rect(mainw, &r);
    int top = r.top, w = r.right, h = r.bottom;
    int y = top + 4;
    MoveWindow(backbtn, 4, y, 28, 22, TRUE);
    MoveWindow(fwdbtn, 34, y, 28, 22, TRUE);
    MoveWindow(upbtn, 64, y, 28, 22, TRUE);
    int sw = w > 700 ? 200 : 140;
    int ax = 150, aw = w - ax - sw - 40 - 70 - 44;
    if (aw < 80)
        aw = 80;
    MoveWindow(addr, ax, y, aw, 22, TRUE);
    MoveWindow(gobtn, ax + aw + 2, y, 36, 22, TRUE);
    int sx = ax + aw + 2 + 36 + 52;
    MoveWindow(searchbox, sx, y, sw, 22, TRUE);
    MoveWindow(findbtn, sx + sw + 2, y, 50, 22, TRUE);
    int pt = top + TOOLBAR_H, ph = h - pt - STATUS_H;
    if (split < 80)
        split = 80;
    if (split > w - 120)
        split = w - 120 > 80 ? w - 120 : 80;
    MoveWindow(tree, 0, pt, split, ph, TRUE);
    MoveWindow(list, split + 4, pt, w - split - 4, ph, TRUE);
}

static void paint_main(HDC dc)
{
    RECT r;
    kit_client_rect(mainw, &r);
    RECT tb = { 0, r.top, r.right, r.top + TOOLBAR_H };
    FillRect(dc, &tb, GetSysColorBrush(COLOR_BTNFACE));
    RECT line = { 0, r.top, r.right, r.top + 2 };
    DrawEdge(dc, &line, EDGE_ETCHED, BF_TOP);
    HGDIOBJ of = SelectObject(dc, kit_font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    RECT al = { 98, r.top + 4, 148, r.top + 26 };
    DrawTextA(dc, "Address", -1, &al, DT_SINGLELINE | DT_VCENTER);
    RECT gr, sr;
    GetWindowRect(gobtn, &gr);
    POINT p = { gr.right, gr.top };
    ScreenToClient(mainw, &p);
    sr.left = p.x + 6;
    sr.top = r.top + 4;
    sr.right = sr.left + 46;
    sr.bottom = r.top + 26;
    DrawTextA(dc, "Search", -1, &sr, DT_SINGLELINE | DT_VCENTER);
    /* splitter */
    RECT sp = { split, r.top + TOOLBAR_H, split + 4, r.bottom - STATUS_H };
    FillRect(dc, &sp, GetSysColorBrush(COLOR_BTNFACE));
    /* status bar */
    RECT st = { 0, r.bottom - STATUS_H, r.right, r.bottom };
    FillRect(dc, &st, GetSysColorBrush(COLOR_BTNFACE));
    RECT pane = { 2, st.top + 2, r.right - 2, st.bottom - 1 };
    DrawEdge(dc, &pane, BDR_SUNKENOUTER, BF_RECT);
    RECT tx = { pane.left + 4, pane.top, pane.right - 4, pane.bottom };
    DrawTextA(dc, status, -1, &tx, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, of);
}

/* ------------------------------------------------------------------ window procedure */
static void handle_list_notify(kl_notify *n)
{
    switch (n->hdr.code) {
    case KLN_ACTIVATE:
        open_item(n->item);
        break;
    case KLN_SELCHANGE:
        update_status();
        break;
    case KLN_RCLICK:
        context_menu(TRUE);
        break;
    case KLN_BGRCLICK:
        context_menu(FALSE);
        break;
    case KLN_BEGINDRAG:
        if (cur[0] || in_results)
            do_drag();
        break;
    case KLN_ENDEDIT:
        rename_done(n->item, n->text);
        break;
    case KLN_COLUMNCLICK: {
        int col = n->col;
        if (!cur[0] && !in_results)
            break;
        /* map columns to sort keys: name, size/folder, type, date */
        int key = in_results ? (col == 0 ? 0 : col == 1 ? 1 : col == 2 ? 1 : col == 3 ? 2 : 3)
                             : (col == 0 ? 0 : col == 1 ? 1 : col == 2 ? 2 : 3);
        if (in_results && col == 2)
            key = 1;
        if (key == sortcol)
            sortdesc = !sortdesc;
        else {
            sortcol = key;
            sortdesc = 0;
        }
        sort_list();
        break;
    }
    case KLN_KEYDOWN: {
        BOOL ctrl = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
        switch (n->key) {
        case VK_BACK: go_up(); break;
        case VK_DELETE: delete_selected(); break;
        case VK_F2: do_command(CM_RENAME); break;
        case VK_F5: do_command(CM_REFRESH); break;
        case VK_TAB: SetFocus(tree); break;
        case 'A': if (ctrl) do_command(CM_SELALL); break;
        case 'C': if (ctrl) do_command(CM_COPY); break;
        case 'X': if (ctrl) do_command(CM_CUT); break;
        case 'V': if (ctrl) do_command(CM_PASTE); break;
        case 'F': if (ctrl) do_command(CM_FIND); break;
        case VK_APPS: context_menu(kitlist_sel_count(list) > 0); break;
        }
        (void)alt;
        break;
    }
    }
}

static void handle_tree_notify(kt_notify *n)
{
    switch (n->hdr.code) {
    case KTN_EXPANDING:
        if (n->node != comp_node && n->node->data)
            tree_fill_children(n->node);
        break;
    case KTN_SELCHANGE:
        if (!tree_sync && n->node && n->node->data) {
            const char *p = (const char *)n->node->data;
            if (in_results || kit_stricmp(p, cur))
                navigate(p, TRUE);
        }
        break;
    case KTN_KEYDOWN:
        if (n->key == VK_TAB)
            SetFocus(list);
        else if (n->key == VK_F5)
            do_command(CM_REFRESH);
        break;
    case KTN_RCLICK: {
        POINT pt;
        GetCursorPos(&pt);
        HMENU m = kit_menu_popup();
        kit_menu_add(m, 1, "&Open");
        kit_menu_add(m, 2, "Open in New &Window");
        kit_menu_sep(m);
        kit_menu_add(m, 3, "P&roperties");
        UINT id = kit_menu_track(m, mainw, pt.x, pt.y);
        const char *p = (const char *)n->node->data;
        if (id == 1)
            navigate(p, TRUE);
        else if (id == 2 && p) {
            char exe[MAX_PATH], args[MAX_PATH + 4];
            GetModuleFileNameA(NULL, exe, sizeof exe);
            kit_fmt(args, sizeof args, "\"%s\"", p);
            kit_run_program(mainw, exe, args, NULL);
        } else if (id == 3 && p && p[0])
            properties(p);
        break;
    }
    }
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == msg_dragover && m) {
        POINT pt = { (short)LOWORD(l), (short)HIWORD(l) };
        char dest[MAX_PATH];
        return drop_target_here(pt, dest, sizeof dest, TRUE, NULL, 0);
    }
    if (m == msg_dragleave && m) {
        clear_hilite();
        return 0;
    }
    switch (m) {
    case WM_CREATE:
        return 0;
    case WM_SIZE:
        if (list)
            layout();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint_main(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_INITMENUPOPUP:
        update_menus();
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(w), code = HIWORD(w);
        if (id == ID_ADDR && code == KITEN_RETURN) {
            char p[MAX_PATH];
            GetWindowTextA(addr, p, sizeof p);
            navigate(p, TRUE);
            SetFocus(list);
            return 0;
        }
        if (id == ID_ADDR && code == KITEN_ESCAPE) {
            update_title();
            SetFocus(list);
            return 0;
        }
        if (id == ID_SEARCH && code == KITEN_RETURN) {
            start_search();
            return 0;
        }
        if (id == ID_SEARCH && code == KITEN_ESCAPE) {
            if (searching)
                do_command(CM_STOPFIND);
            SetFocus(list);
            return 0;
        }
        if (id == ID_GO) {
            char p[MAX_PATH];
            GetWindowTextA(addr, p, sizeof p);
            navigate(p, TRUE);
            return 0;
        }
        if (id == ID_FIND) {
            if (searching)
                do_command(CM_STOPFIND);
            else
                start_search();
            return 0;
        }
        if (id == ID_BACK) { history(-1); return 0; }
        if (id == ID_FWD) { history(1); return 0; }
        if (id == ID_UP) { go_up(); return 0; }
        if (id >= CM_OPEN)
            do_command(id);
        return 0;
    }
    case WM_NOTIFY: {
        NMHDR *nh = (NMHDR *)l;
        if (nh->idFrom == ID_LIST)
            handle_list_notify((kl_notify *)l);
        else if (nh->idFrom == ID_TREE)
            handle_tree_notify((kt_notify *)l);
        return 0;
    }
    case WM_APP_SEARCHDIR:
        if (w == search_gen && searching) {
            char s[MAX_PATH + 40];
            search_dirs++;
            kit_fmt(s, sizeof s, "Searching %s  (%d found)", (char *)l, search_hits);
            set_status(s);
        }
        kit_free((void *)l);
        return 0;
    case WM_APP_SEARCHHIT: {
        fentry *e = (fentry *)l;
        if (w != search_gen || !in_results) {
            kit_free(e);
            return 0;
        }
        search_hits++;
        add_entry(e);
        if (search_hits < 50 || search_hits % 25 == 0)
            kitlist_redraw(list);
        return 0;
    }
    case WM_APP_SEARCHDONE:
        if ((DWORD)l == search_gen) {
            if (search_thread) {
                CloseHandle(search_thread);
                search_thread = NULL;
            }
            searching = FALSE;
            SetWindowTextA(findbtn, "Find");
            kitlist_set_empty_text(list, "No files matched the search.");
            sort_list();
            char s[160];
            kit_fmt(s, sizeof s, "%d file(s) found for '%s'%s", search_hits, search_pat, w ? " (stopped)" : "");
            set_status(s);
            kit_log("search done: %d hits in %d folders", search_hits, search_dirs);
        }
        return 0;
    case WM_APP_REFRESH:
        if (!in_results)
            refresh();
        if (cur[0])
            refresh_tree_node_for(cur);
        return 0;
    case WM_COPYDATA: {
        COPYDATASTRUCT *cd = (COPYDATASTRUCT *)l;
        if (!cd || cd->dwData != DROP_MAGIC || cd->cbData < sizeof(dropdata))
            return FALSE;
        dropdata *dd = cd->lpData;
        if (dd->magic != DROP_MAGIC)
            return FALSE;
        char dest[MAX_PATH];
        if (!drop_target_here(dd->pt, dest, sizeof dest, FALSE, NULL, 0))
            return FALSE;
        clear_hilite();
        char **v = kit_alloc(sizeof(char *) * (dd->count + 1));
        int n = 0;
        const char *p = dd->paths, *end = (const char *)cd->lpData + cd->cbData;
        while (p < end && *p && n < (int)dd->count) {
            v[n++] = (char *)p;
            p += lstrlenA(p) + 1;
        }
        kit_log("drop of %d item(s) into %s (%s)", n, dest, dd->effect == 1 ? "copy" : "move");
        /* copy the pointers' strings: fileop_start duplicates them */
        fileop_start(h, dd->effect == 1 ? OP_COPY : OP_MOVE, v, n, dest);
        kit_free(v);
        SetForegroundWindow(h);
        return TRUE;
    }
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(l);
        RECT r;
        kit_client_rect(h, &r);
        int y = (short)HIWORD(l);
        if (x >= split && x < split + 4 && y > r.top + TOOLBAR_H) {
            splitting = TRUE;
            SetCapture(h);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(l);
        RECT r;
        kit_client_rect(h, &r);
        if (splitting) {
            split = x;
            layout();
            InvalidateRect(h, NULL, FALSE);
        }
        if (splitting || (x >= split && x < split + 4 && (short)HIWORD(l) > r.top + TOOLBAR_H))
            SetCursor(LoadCursorA(NULL, IDC_SIZEWE));
        return 0;
    }
    case WM_LBUTTONUP:
        if (splitting) {
            splitting = FALSE;
            ReleaseCapture();
            kit_set_setting("Files", "Split", split);
        }
        return 0;
    case WM_SETFOCUS:
        SetFocus(list);
        return 0;
    case WM_CLOSE:
        if (fileop_busy() &&
            kit_msgbox(h, "A file operation is still running. Close anyway?", APP, MB_YESNO | MB_ICONQUESTION) != IDYES)
            return 0;
        DestroyWindow(h);
        return 0;
    case WM_DESTROY: {
        stop_search();
        RECT wr;
        GetWindowRect(h, &wr);
        if (!IsIconic(h)) {
            kit_set_setting("Files", "X", wr.left);
            kit_set_setting("Files", "Y", wr.top);
            kit_set_setting("Files", "W", wr.right - wr.left);
            kit_set_setting("Files", "H", wr.bottom - wr.top);
        }
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcA(h, m, w, l);
}

static HWND tool_button(const char *text, int id)
{
    HWND b = CreateWindowExA(0, "Button", text, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, mainw,
                             (HMENU)(INT_PTR)id, kit_inst, NULL);
    SendMessageA(b, WM_SETFONT, (WPARAM)kit_font, 0);
    return b;
}

static const kit_accel accels[] = {
    { 1, 0, 0, 'C', CM_COPY }, { 1, 0, 0, 'X', CM_CUT }, { 1, 0, 0, 'V', CM_PASTE }, { 1, 0, 0, 'A', CM_SELALL },
    { 1, 0, 0, 'F', CM_FIND }, { 0, 0, 1, VK_LEFT, CM_BACK }, { 0, 0, 1, VK_RIGHT, CM_FWD },
    { 0, 0, 0, VK_F5, CM_REFRESH }, { 0, 0, 1, VK_RETURN, CM_PROPS }, { 0, 0, 1, VK_UP, CM_UP },
    { 1, 0, 0, 'N', CM_NEWWINDOW },
};

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    kit_init(inst);
    cf_dropeffect = RegisterClipboardFormatA("Preferred DropEffect");
    msg_dragover = RegisterWindowMessageA("InfinityFilesDragOver");
    msg_dragleave = RegisterWindowMessageA("InfinityFilesDragLeave");
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    if (!wc.hIcon)
        wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "InfinityFiles";
    RegisterClassA(&wc);
    split = (int)kit_get_setting("Files", "Split", 200);
    show_hidden = kit_get_setting("Files", "ShowHidden", 0) != 0;
    int x = (int)kit_get_setting("Files", "X", 60), y = (int)kit_get_setting("Files", "Y", 40);
    int w = (int)kit_get_setting("Files", "W", 720), hh = (int)kit_get_setting("Files", "H", 500);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (w < 300 || w > sw) w = 720 < sw ? 720 : sw;
    if (hh < 200 || hh > sh) hh = 500 < sh ? 500 : sh;
    if (x < 0 || x > sw - 100) x = 60;
    if (y < 0 || y > sh - 100) y = 40;
    /* a second window opens offset from the first */
    if (FindWindowA("InfinityFiles", NULL)) {
        x += 30;
        y += 30;
    }
    mainw = CreateWindowExA(0, "InfinityFiles", APP, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, hh, NULL, NULL,
                            inst, NULL);
    if (!mainw) {
        kit_error(NULL, APP, "Cannot create the main window.");
        return 1;
    }
    backbtn = tool_button("<", ID_BACK);
    fwdbtn = tool_button(">", ID_FWD);
    upbtn = tool_button("Up", ID_UP);
    gobtn = tool_button("Go", ID_GO);
    findbtn = tool_button("Find", ID_FIND);
    addr = CreateWindowExA(WS_EX_CLIENTEDGE, kit_edit_class(), "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0,
                           0, 10, 10, mainw, (HMENU)ID_ADDR, inst, NULL);
    searchbox = CreateWindowExA(WS_EX_CLIENTEDGE, kit_edit_class(), "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                0, 0, 10, 10, mainw, (HMENU)ID_SEARCH, inst, NULL);
    SendMessageA(addr, WM_SETFONT, (WPARAM)kit_font, 0);
    SendMessageA(searchbox, WM_SETFONT, (WPARAM)kit_font, 0);
    kit_edit_keys(addr);
    kit_edit_keys(searchbox);
    tree = kittree_create(mainw, ID_TREE, 0);
    list = kitlist_create(mainw, ID_LIST, 0);
    kitlist_set_drawicon(list, draw_entry_icon);
    kitlist_add_column(list, "Name", 190, FALSE);
    int view = (int)kit_get_setting("Files", "View", KL_DETAILS);
    if (view != KL_ICON && view != KL_LIST && view != KL_DETAILS)
        view = KL_DETAILS;
    kitlist_set_view(list, view);
    build_menus();
    kit_menu_set(mainw, menubar);
    build_tree();
    layout();
    /* start folder: the command line, else My Computer */
    char start[MAX_PATH] = "";
    const char *c = cmd;
    while (*c == ' ')
        c++;
    int k = 0;
    if (*c == '"') {
        c++;
        while (*c && *c != '"' && k < MAX_PATH - 1)
            start[k++] = *c++;
    } else
        while (*c && k < MAX_PATH - 1)
            start[k++] = *c++;
    start[k] = 0;
    while (k && start[k - 1] == ' ')
        start[--k] = 0;
    ShowWindow(mainw, show);
    UpdateWindow(mainw);
    navigate(start, TRUE);
    SetFocus(list);
    kit_log("started in %s", cur[0] ? cur : "My Computer");
    return kit_run(mainw, accels, KIT_ARRAY(accels));
}
