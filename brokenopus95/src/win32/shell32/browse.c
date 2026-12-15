/* SHBrowseForFolder: a modal "Browse for Folder" window with a folder tree
 * drawn here (Desktop > My Computer > drives > folders), the BIF_* options
 * and the BFFM_* callback protocol. */
#include "sh.h"

enum { K_DESKTOP, K_COMPUTER, K_DRIVE, K_FOLDER };
#define ROW_H 18
#define INDENT 19

typedef struct NODE {
    struct NODE *parent, *child, *next;
    char name[MAX_PATH];
    char path[MAX_PATH]; /* empty for My Computer */
    int kind, depth;
    BOOL expanded, loaded, has_children;
} NODE;

typedef struct {
    BROWSEINFOA *bi;
    HWND dlg, tree, status, edit, ok;
    NODE *root, *sel;
    NODE **vis;
    int nvis, capvis, top;
    volatile BOOL done;
    BOOL result;
    BOOL wide_cb; /* the caller was SHBrowseForFolderW */
    HICON ic_folder, ic_open, ic_drive, ic_cd, ic_floppy, ic_computer, ic_desktop;
} BROWSE;

static NODE *node_new(NODE *parent, int kind, const char *name, const char *path)
{
    NODE *n = sh_zalloc(sizeof *n);
    if (!n)
        return NULL;
    n->parent = parent;
    n->kind = kind;
    n->depth = parent ? parent->depth + 1 : 0;
    lstrcpynA(n->name, name, MAX_PATH);
    if (path)
        lstrcpynA(n->path, path, MAX_PATH);
    n->has_children = TRUE;
    if (parent) {
        NODE **pp = &parent->child;
        while (*pp)
            pp = &(*pp)->next;
        *pp = n;
    }
    return n;
}

static void node_free(NODE *n)
{
    while (n) {
        NODE *next = n->next;
        node_free(n->child);
        sh_free(n);
        n = next;
    }
}

static BOOL dir_has_subdirs(const char *path)
{
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    PathCombineA(pat, path, "*.*");
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    BOOL any = FALSE;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && lstrcmpA(fd.cFileName, ".") &&
            lstrcmpA(fd.cFileName, "..") && !(fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) {
            any = TRUE;
            break;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return any;
}

/* sorted insertion of folders */
static void add_sorted_folder(NODE *parent, const char *name, const char *path)
{
    NODE *n = sh_zalloc(sizeof *n);
    if (!n)
        return;
    n->parent = parent;
    n->kind = K_FOLDER;
    n->depth = parent->depth + 1;
    lstrcpynA(n->name, name, MAX_PATH);
    lstrcpynA(n->path, path, MAX_PATH);
    n->has_children = TRUE;
    NODE **pp = &parent->child;
    while (*pp && ((*pp)->kind != K_FOLDER || StrCmpIA((*pp)->name, name) < 0))
        pp = &(*pp)->next;
    n->next = *pp;
    *pp = n;
}

static void load_folders(NODE *n, const char *dir)
{
    char pat[MAX_PATH], full[MAX_PATH];
    WIN32_FIND_DATAA fd;
    PathCombineA(pat, dir, "*.*");
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))
            continue;
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        PathCombineA(full, dir, fd.cFileName);
        add_sorted_folder(n, fd.cFileName, full);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static void node_load(BROWSE *b, NODE *n)
{
    if (n->loaded)
        return;
    n->loaded = TRUE;
    if (n->kind == K_DESKTOP) {
        node_new(n, K_COMPUTER, "My Computer", NULL);
        char docs[MAX_PATH];
        if (folder_path(CSIDL_PERSONAL, docs, FALSE) && PathIsDirectoryA(docs))
            node_new(n, K_FOLDER, "My Documents", docs);
        if (n->path[0])
            load_folders(n, n->path);
    } else if (n->kind == K_COMPUTER) {
        DWORD m = GetLogicalDrives();
        for (int d = 0; d < 26; d++)
            if (m & (1u << d)) {
                char root[4] = { (char)('A' + d), ':', '\\', 0 }, label[64] = "", name[96];
                UINT t = GetDriveTypeA(root);
                if (t != DRIVE_REMOVABLE && t != DRIVE_CDROM)
                    GetVolumeInformationA(root, label, sizeof label, NULL, NULL, NULL, NULL, 0);
                if (!label[0])
                    lstrcpyA(label, t == DRIVE_REMOVABLE ? "Floppy" : t == DRIVE_CDROM ? "CD-ROM" : "Local Disk");
                sh_fmt(name, sizeof name, "%s (%c:)", label, 'A' + d);
                node_new(n, K_DRIVE, name, root);
            }
    } else
        load_folders(n, n->path);
    if (n->kind == K_FOLDER || n->kind == K_DESKTOP)
        for (NODE *c = n->child; c; c = c->next)
            if (c->kind == K_FOLDER)
                c->has_children = dir_has_subdirs(c->path);
    n->has_children = n->child != NULL;
}

static void add_vis(BROWSE *b, NODE *n)
{
    if (b->nvis == b->capvis) {
        int cap = b->capvis ? b->capvis * 2 : 64;
        NODE **nv = sh_alloc(cap * sizeof *nv);
        if (!nv)
            return;
        if (b->vis) {
            memcpy(nv, b->vis, b->nvis * sizeof *nv);
            sh_free(b->vis);
        }
        b->vis = nv;
        b->capvis = cap;
    }
    b->vis[b->nvis++] = n;
    if (n->expanded)
        for (NODE *c = n->child; c; c = c->next)
            add_vis(b, c);
}

static void rebuild(BROWSE *b)
{
    b->nvis = 0;
    add_vis(b, b->root);
}

static int vis_index(BROWSE *b, NODE *n)
{
    for (int i = 0; i < b->nvis; i++)
        if (b->vis[i] == n)
            return i;
    return -1;
}

static int page_rows(BROWSE *b)
{
    RECT r;
    GetClientRect(b->tree, &r);
    int n = r.bottom / ROW_H;
    return n < 1 ? 1 : n;
}

static void update_scroll(BROWSE *b)
{
    int page = page_rows(b);
    if (b->top > b->nvis - page)
        b->top = b->nvis - page;
    if (b->top < 0)
        b->top = 0;
    SCROLLINFO si;
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    si.nMin = 0;
    si.nMax = b->nvis - 1;
    si.nPage = page;
    si.nPos = b->top;
    SetScrollInfo(b->tree, SB_VERT, &si, TRUE);
}

static void ensure_visible(BROWSE *b, NODE *n)
{
    int i = vis_index(b, n), page = page_rows(b);
    if (i < 0)
        return;
    if (i < b->top)
        b->top = i;
    else if (i >= b->top + page)
        b->top = i - page + 1;
    update_scroll(b);
}

static LPITEMIDLIST node_pidl(NODE *n)
{
    if (n->kind == K_DESKTOP)
        return pidl_virtual(CSIDL_DESKTOP);
    if (n->kind == K_COMPUTER)
        return pidl_virtual(CSIDL_DRIVES);
    return pidl_from_path(n->path);
}

static void set_status_ok(BROWSE *b)
{
    BOOL enable = TRUE;
    if (!b->sel)
        enable = FALSE;
    else if ((b->bi->ulFlags & BIF_RETURNONLYFSDIRS) && b->sel->kind == K_COMPUTER)
        enable = FALSE;
    else if ((b->bi->ulFlags & BIF_RETURNFSANCESTORS) && b->sel->kind == K_DESKTOP)
        enable = TRUE;
    EnableWindow(b->ok, enable);
}

static void call_back(BROWSE *b, UINT msg, LPARAM lp)
{
    if (b->bi->lpfn)
        b->bi->lpfn(b->dlg, msg, lp, b->bi->lParam);
}

static void select_node(BROWSE *b, NODE *n, BOOL notify)
{
    if (!n)
        return;
    b->sel = n;
    ensure_visible(b, n);
    InvalidateRect(b->tree, NULL, TRUE);
    set_status_ok(b);
    if (b->edit)
        SetWindowTextA(b->edit, n->name);
    if (notify && b->bi->lpfn) {
        LPITEMIDLIST p = node_pidl(n);
        call_back(b, BFFM_SELCHANGED, (LPARAM)p);
        SHFree(p);
    }
}

static void toggle(BROWSE *b, NODE *n, int want /* -1 toggle, 0 collapse, 1 expand */)
{
    if (!n)
        return;
    BOOL ex = want < 0 ? !n->expanded : want;
    if (ex) {
        node_load(b, n);
        if (!n->child)
            ex = FALSE;
    }
    if (n->expanded == ex)
        return;
    n->expanded = ex;
    if (!ex) {
        /* a hidden selection moves up to the collapsed node */
        for (NODE *p = b->sel; p; p = p->parent)
            if (p->parent == n) {
                select_node(b, n, TRUE);
                break;
            }
    }
    rebuild(b);
    update_scroll(b);
    InvalidateRect(b->tree, NULL, TRUE);
}

/* open the tree down to a path and select it */
static BOOL select_path(BROWSE *b, const char *path)
{
    char full[MAX_PATH];
    if (!path || !*path || !GetFullPathNameA(path, MAX_PATH, full, NULL))
        return FALSE;
    PathRemoveBackslashA(full);
    NODE *start = b->root;
    if (b->root->kind == K_DESKTOP) {
        node_load(b, b->root);
        start = b->root->child; /* My Computer */
    }
    NODE *cur = start;
    if (cur->kind == K_COMPUTER) {
        toggle(b, cur, 1);
        NODE *d;
        for (d = cur->child; d; d = d->next)
            if (!StrCmpNIA(d->path, full, 2))
                break;
        if (!d)
            return FALSE;
        cur = d;
    } else if (StrCmpNIA(cur->path, full, lstrlenA(cur->path)))
        return FALSE;
    /* walk the remaining components */
    const char *rest = full + lstrlenA(cur->path);
    while (*rest == '\\')
        rest++;
    while (*rest) {
        char comp[MAX_PATH];
        int l = 0;
        while (rest[l] && rest[l] != '\\')
            l++;
        lstrcpynA(comp, rest, l + 1);
        toggle(b, cur, 1);
        NODE *c;
        for (c = cur->child; c; c = c->next)
            if (!StrCmpIA(c->name, comp))
                break;
        if (!c)
            break;
        cur = c;
        rest += l;
        while (*rest == '\\')
            rest++;
    }
    rebuild(b);
    select_node(b, cur, TRUE);
    return TRUE;
}

static HICON node_icon(BROWSE *b, NODE *n)
{
    switch (n->kind) {
    case K_DESKTOP:
        return b->ic_desktop;
    case K_COMPUTER:
        return b->ic_computer;
    case K_DRIVE: {
        UINT t = GetDriveTypeA(n->path);
        return t == DRIVE_CDROM ? b->ic_cd : t == DRIVE_REMOVABLE ? b->ic_floppy : b->ic_drive;
    }
    }
    return (n == b->sel || n->expanded) ? b->ic_open : b->ic_folder;
}

static void paint_tree(BROWSE *b, HDC dc)
{
    RECT cr;
    GetClientRect(b->tree, &cr);
    FillRect(dc, &cr, GetSysColorBrush(COLOR_WINDOW));
    SelectObject(dc, ui_font());
    SetBkMode(dc, TRANSPARENT);
    HPEN dots = CreatePen(PS_DOT, 1, GetSysColor(COLOR_GRAYTEXT));
    HGDIOBJ oldpen = SelectObject(dc, dots);
    int page = page_rows(b) + 1;
    for (int i = b->top; i < b->nvis && i < b->top + page; i++) {
        NODE *n = b->vis[i];
        int y = (i - b->top) * ROW_H;
        int x = 4 + n->depth * INDENT;
        int midy = y + ROW_H / 2;
        /* connecting lines */
        if (n->parent) {
            MoveToEx(dc, x - INDENT + 8, midy, NULL);
            LineTo(dc, x, midy);
            MoveToEx(dc, x - INDENT + 8, y, NULL);
            LineTo(dc, x - INDENT + 8, n->next ? y + ROW_H : midy);
        }
        for (NODE *a = n->parent; a && a->parent; a = a->parent)
            if (a->next) {
                int ax = 4 + a->depth * INDENT - INDENT + 8;
                MoveToEx(dc, ax, y, NULL);
                LineTo(dc, ax, y + ROW_H);
            }
        /* +/- box */
        if (n->has_children && n->parent) {
            RECT bx = { x - INDENT + 4, midy - 4, x - INDENT + 13, midy + 5 };
            FillRect(dc, &bx, GetSysColorBrush(COLOR_WINDOW));
            FrameRect(dc, &bx, GetSysColorBrush(COLOR_GRAYTEXT));
            HPEN black = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_WINDOWTEXT));
            HGDIOBJ o = SelectObject(dc, black);
            MoveToEx(dc, bx.left + 2, midy, NULL);
            LineTo(dc, bx.right - 2, midy);
            if (!n->expanded) {
                MoveToEx(dc, bx.left + 4, midy - 2, NULL);
                LineTo(dc, bx.left + 4, midy + 3);
            }
            SelectObject(dc, o);
            DeleteObject(black);
        }
        DrawIconEx(dc, x, y + 1, node_icon(b, n), 16, 16, 0, NULL, DI_NORMAL);
        SIZE sz;
        GetTextExtentPoint32A(dc, n->name, lstrlenA(n->name), &sz);
        RECT tr = { x + 19, y + 1, x + 19 + sz.cx + 4, y + ROW_H - 1 };
        if (n == b->sel) {
            BOOL focus = GetFocus() == b->tree;
            FillRect(dc, &tr, GetSysColorBrush(focus ? COLOR_HIGHLIGHT : COLOR_BTNFACE));
            SetTextColor(dc, GetSysColor(focus ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
            if (focus)
                DrawFocusRect(dc, &tr);
        } else
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        TextOutA(dc, x + 21, y + (ROW_H - sz.cy) / 2, n->name, lstrlenA(n->name));
    }
    SelectObject(dc, oldpen);
    DeleteObject(dots);
}

static LRESULT CALLBACK tree_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    BROWSE *b = (BROWSE *)GetWindowLongPtrA(h, GWLP_USERDATA);
    switch (m) {
    case WM_CREATE:
        SetWindowLongPtrA(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTA *)lp)->lpCreateParams);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (b)
            paint_tree(b, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        SetFocus(h);
        if (!b)
            return 0;
        int i = b->top + (short)HIWORD(lp) / ROW_H, x = (short)LOWORD(lp);
        if (i < 0 || i >= b->nvis)
            return 0;
        NODE *n = b->vis[i];
        int bx = 4 + n->depth * INDENT;
        if (x >= bx - INDENT && x < bx && n->parent)
            toggle(b, n, -1);
        else {
            if (b->sel != n)
                select_node(b, n, TRUE);
            if (m == WM_LBUTTONDBLCLK)
                toggle(b, n, -1);
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (b) {
            b->top -= ((short)HIWORD(wp) / WHEEL_DELTA) * 3;
            update_scroll(b);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_VSCROLL:
        if (b) {
            int page = page_rows(b);
            switch (LOWORD(wp)) {
            case SB_LINEUP: b->top--; break;
            case SB_LINEDOWN: b->top++; break;
            case SB_PAGEUP: b->top -= page; break;
            case SB_PAGEDOWN: b->top += page; break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION: b->top = HIWORD(wp); break;
            case SB_TOP: b->top = 0; break;
            case SB_BOTTOM: b->top = b->nvis; break;
            }
            update_scroll(b);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_SIZE:
        if (b)
            update_scroll(b);
        return 0;
    case WM_KEYDOWN:
        if (b && b->sel) {
            int i = vis_index(b, b->sel), page = page_rows(b);
            NODE *n = b->sel;
            switch (wp) {
            case VK_UP: if (i > 0) select_node(b, b->vis[i - 1], TRUE); break;
            case VK_DOWN: if (i + 1 < b->nvis) select_node(b, b->vis[i + 1], TRUE); break;
            case VK_PRIOR: select_node(b, b->vis[i - page > 0 ? i - page : 0], TRUE); break;
            case VK_NEXT: select_node(b, b->vis[i + page < b->nvis ? i + page : b->nvis - 1], TRUE); break;
            case VK_HOME: select_node(b, b->vis[0], TRUE); break;
            case VK_END: select_node(b, b->vis[b->nvis - 1], TRUE); break;
            case VK_LEFT:
                if (n->expanded)
                    toggle(b, n, 0);
                else if (n->parent)
                    select_node(b, n->parent, TRUE);
                break;
            case VK_RIGHT:
                if (!n->expanded)
                    toggle(b, n, 1);
                else if (n->child)
                    select_node(b, n->child, TRUE);
                break;
            case VK_ADD: toggle(b, n, 1); break;
            case VK_SUBTRACT: toggle(b, n, 0); break;
            }
        }
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static LRESULT CALLBACK browse_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    BROWSE *b = (BROWSE *)GetWindowLongPtrA(h, GWLP_USERDATA);
    switch (m) {
    case WM_CREATE:
        SetWindowLongPtrA(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTA *)lp)->lpCreateParams);
        return 0;
    case WM_COMMAND:
        if (!b)
            break;
        if (LOWORD(wp) == IDOK) {
            if (!IsWindowEnabled(b->ok))
                return 0;
            if (b->edit && b->sel) {
                char typed[MAX_PATH];
                GetWindowTextA(b->edit, typed, MAX_PATH);
                if (typed[0] && StrCmpIA(typed, b->sel->name)) {
                    char full[MAX_PATH];
                    if (b->sel->path[0])
                        PathCombineA(full, b->sel->path, typed);
                    else
                        lstrcpynA(full, typed, MAX_PATH);
                    if (PathIsDirectoryA(full))
                        select_path(b, full);
                    else if (b->bi->ulFlags & BIF_VALIDATE) {
                        LPARAM arg = (LPARAM)typed;
                        WCHAR w[MAX_PATH];
                        if (b->wide_cb) {
                            sh_a2w(typed, w, MAX_PATH);
                            arg = (LPARAM)w;
                        }
                        if (b->bi->lpfn &&
                            b->bi->lpfn(h, b->wide_cb ? BFFM_VALIDATEFAILEDW : BFFM_VALIDATEFAILEDA, arg,
                                        b->bi->lParam))
                            return 0;
                    }
                }
            }
            b->result = TRUE;
            b->done = TRUE;
            return 0;
        }
        if (LOWORD(wp) == IDCANCEL) {
            b->done = TRUE;
            return 0;
        }
        break;
    case WM_CLOSE:
        if (b)
            b->done = TRUE;
        return 0;
    case BFFM_ENABLEOK:
        if (b)
            EnableWindow(b->ok, (BOOL)lp);
        return 0;
    case BFFM_SETSTATUSTEXTA:
        if (b && b->status)
            SetWindowTextA(b->status, (LPCSTR)lp);
        return 0;
    case BFFM_SETSTATUSTEXTW:
        if (b && b->status) {
            char a[MAX_PATH];
            SetWindowTextA(b->status, sh_w2a((LPCWSTR)lp, a, MAX_PATH));
        }
        return 0;
    case BFFM_SETOKTEXT:
        if (b) {
            char a[64];
            SetWindowTextA(b->ok, sh_w2a((LPCWSTR)lp, a, sizeof a));
        }
        return 0;
    case BFFM_SETSELECTIONA:
    case BFFM_SETSELECTIONW:
    case BFFM_SETEXPANDED:
        if (b) {
            char path[MAX_PATH];
            if (wp) {
                if (m == BFFM_SETSELECTIONA)
                    lstrcpynA(path, (LPCSTR)lp, MAX_PATH);
                else
                    sh_w2a((LPCWSTR)lp, path, MAX_PATH);
            } else if (!pidl_to_path((LPCITEMIDLIST)lp, path)) {
                int k = pidl_virtual_kind((LPCITEMIDLIST)lp);
                if (k == CSIDL_DRIVES && b->root->kind == K_DESKTOP) {
                    node_load(b, b->root);
                    select_node(b, b->root->child, TRUE);
                } else if (k == CSIDL_DESKTOP)
                    select_node(b, b->root, TRUE);
                return 0;
            }
            BOOL ok = select_path(b, path);
            if (ok && m == BFFM_SETEXPANDED)
                toggle(b, b->sel, 1);
            return ok;
        }
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static BOOL browse_register(void)
{
    WNDCLASSA wc;
    if (GetClassInfoA(sh_inst, "InfShBrowse", &wc))
        return TRUE;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = browse_proc;
    wc.hInstance = sh_inst;
    wc.hbrBackground = (HBRUSH)(COLOR_3DFACE + 1);
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.lpszClassName = "InfShBrowse";
    if (!RegisterClassA(&wc))
        return FALSE;
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = tree_proc;
    wc.hbrBackground = NULL;
    wc.lpszClassName = "InfShBrowseTree";
    return RegisterClassA(&wc) != 0;
}

static LPITEMIDLIST browse(BROWSEINFOA *bi, BOOL wide)
{
    BROWSE b;
    memset(&b, 0, sizeof b);
    b.bi = bi;
    b.wide_cb = wide;
    if (!browse_register())
        return NULL;
    b.ic_folder = shell_icon(SI_FOLDER, 16);
    b.ic_open = shell_icon(SI_FOLDER_OPEN, 16);
    b.ic_drive = shell_icon(SI_DRIVE, 16);
    b.ic_cd = shell_icon(SI_CDROM, 16);
    b.ic_floppy = shell_icon(SI_FLOPPY, 16);
    b.ic_computer = shell_icon(SI_COMPUTER, 16);
    b.ic_desktop = shell_icon(SI_DESKTOP, 16);

    /* the root */
    char path[MAX_PATH];
    int k = bi->pidlRoot ? pidl_virtual_kind(bi->pidlRoot) : CSIDL_DESKTOP;
    if (k == CSIDL_DRIVES)
        b.root = node_new(NULL, K_COMPUTER, "My Computer", NULL);
    else if (bi->pidlRoot && k != CSIDL_DESKTOP && pidl_to_path(bi->pidlRoot, path))
        b.root = node_new(NULL, PathIsRootA(path) ? K_DRIVE : K_FOLDER, PathIsRootA(path) ? path : PathFindFileNameA(path),
                          path);
    else {
        folder_path(CSIDL_DESKTOPDIRECTORY, path, FALSE);
        b.root = node_new(NULL, K_DESKTOP, "Desktop", path);
    }
    if (!b.root)
        return NULL;
    toggle(&b, b.root, 1);
    if (b.root->kind == K_DESKTOP && b.root->child)
        toggle(&b, b.root->child, 1);
    rebuild(&b);

    BOOL status = (bi->ulFlags & BIF_STATUSTEXT) != 0, edit = (bi->ulFlags & BIF_EDITBOX) != 0;
    int W = 330, H = 360 + (status ? 20 : 0) + (edit ? 28 : 0);
    b.dlg = CreateWindowExA(WS_EX_DLGMODALFRAME, "InfShBrowse", "Browse for Folder", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                            0, 0, W, H, bi->hwndOwner, NULL, sh_inst, &b);
    if (!b.dlg) {
        node_free(b.root);
        return NULL;
    }
    RECT cr;
    GetClientRect(b.dlg, &cr);
    int y = 10;
    HWND t = CreateWindowExA(0, "Static", bi->lpszTitle ? bi->lpszTitle : "", WS_CHILD | WS_VISIBLE | SS_LEFT, 12, y,
                             cr.right - 24, 32, b.dlg, NULL, sh_inst, NULL);
    SendMessageA(t, WM_SETFONT, (WPARAM)ui_font(), 0);
    y += 36;
    if (status) {
        b.status = CreateWindowExA(0, "Static", "", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP, 12, y, cr.right - 24,
                                   16, b.dlg, NULL, sh_inst, NULL);
        SendMessageA(b.status, WM_SETFONT, (WPARAM)ui_font(), 0);
        y += 20;
    }
    int treeh = cr.bottom - y - 48 - (edit ? 28 : 0);
    b.tree = CreateWindowExA(WS_EX_CLIENTEDGE, "InfShBrowseTree", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP,
                             12, y, cr.right - 24, treeh, b.dlg, (HMENU)101, sh_inst, &b);
    y += treeh + 6;
    if (edit) {
        b.edit = CreateWindowExA(WS_EX_CLIENTEDGE, "Edit", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 12,
                                 y, cr.right - 24, 22, b.dlg, (HMENU)102, sh_inst, NULL);
        SendMessageA(b.edit, WM_SETFONT, (WPARAM)ui_font(), 0);
        y += 28;
    }
    b.ok = CreateWindowExA(0, "Button", "OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, cr.right - 184,
                           cr.bottom - 36, 80, 24, b.dlg, (HMENU)IDOK, sh_inst, NULL);
    HWND cancel = CreateWindowExA(0, "Button", "Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP, cr.right - 96,
                                  cr.bottom - 36, 80, 24, b.dlg, (HMENU)IDCANCEL, sh_inst, NULL);
    SendMessageA(b.ok, WM_SETFONT, (WPARAM)ui_font(), 0);
    SendMessageA(cancel, WM_SETFONT, (WPARAM)ui_font(), 0);
    ui_center(b.dlg, bi->hwndOwner);
    update_scroll(&b);
    select_node(&b, b.root->kind == K_DESKTOP && b.root->child ? b.root : b.root, FALSE);
    SetFocus(b.tree);
    call_back(&b, BFFM_INITIALIZED, 0);
    if (b.sel && bi->lpfn) {
        LPITEMIDLIST p = node_pidl(b.sel);
        call_back(&b, BFFM_SELCHANGED, (LPARAM)p);
        SHFree(p);
    }
    ui_modal_loop(b.dlg, bi->hwndOwner, &b.done);

    LPITEMIDLIST result = NULL;
    if (b.result && b.sel) {
        result = node_pidl(b.sel);
        if (bi->pszDisplayName)
            lstrcpynA(bi->pszDisplayName, b.sel->name, MAX_PATH);
        bi->iImage = b.sel->kind == K_FOLDER ? SI_FOLDER : b.sel->kind == K_DRIVE ? SI_DRIVE
                   : b.sel->kind == K_COMPUTER ? SI_COMPUTER : SI_DESKTOP;
    }
    if (IsWindow(b.dlg))
        DestroyWindow(b.dlg);
    node_free(b.root);
    sh_free(b.vis);
    return result;
}

LPITEMIDLIST WINAPI SHBrowseForFolderA(LPBROWSEINFOA bi)
{
    if (!bi)
        return NULL;
    return browse(bi, FALSE);
}

LPITEMIDLIST WINAPI SHBrowseForFolderW(LPBROWSEINFOW bi)
{
    char title[MAX_PATH], name[MAX_PATH];
    if (!bi)
        return NULL;
    BROWSEINFOA a;
    memset(&a, 0, sizeof a);
    a.hwndOwner = bi->hwndOwner;
    a.pidlRoot = bi->pidlRoot;
    a.pszDisplayName = bi->pszDisplayName ? name : NULL;
    a.lpszTitle = sh_w2a(bi->lpszTitle, title, sizeof title);
    a.ulFlags = bi->ulFlags;
    a.lpfn = bi->lpfn;
    a.lParam = bi->lParam;
    LPITEMIDLIST r = browse(&a, TRUE);
    if (r && bi->pszDisplayName)
        sh_a2w(name, bi->pszDisplayName, MAX_PATH);
    bi->iImage = a.iImage;
    return r;
}

