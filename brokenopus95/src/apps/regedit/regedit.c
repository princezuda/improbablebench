/* Registry Editor (REGEDIT.EXE).
 *
 * Key tree on the left, the selected key's values (name, type, data) on the
 * right. New keys and values (string, DWORD, binary), modify, delete,
 * rename (keys are copied then removed, as Windows 95 has no rename call),
 * find in key names, value names and data, and import / export of
 * REGEDIT4 files. ADVAPI32 is loaded at run time; without it the editor
 * says so.
 *
 * Command line: REGEDIT.EXE [file.reg]   (imports the file after asking)
 */
#include "../../win32/infimg/appkit/kit.h"

#define APP "Registry Editor"
enum { ID_TREE = 10, ID_LIST,
       CM_IMPORT = 100, CM_EXPORT, CM_EXIT,
       CM_NEWKEY = 120, CM_NEWSTR, CM_NEWDWORD, CM_NEWBIN, CM_DELETE, CM_RENAME, CM_FIND, CM_FINDNEXT, CM_MODIFY,
       CM_COPYNAME,
       CM_REFRESH = 140, CM_ABOUT };

static const kit_reg_api *R;
static HWND mainw, tree, list;
static HMENU menubar;
static int split = 220;
static BOOL splitting;
static char status[400];
static BOOL focus_list;

static const struct {
    HKEY key;
    const char *name;
} roots[] = { { HKEY_CLASSES_ROOT, "HKEY_CLASSES_ROOT" }, { HKEY_CURRENT_USER, "HKEY_CURRENT_USER" },
              { HKEY_LOCAL_MACHINE, "HKEY_LOCAL_MACHINE" }, { HKEY_USERS, "HKEY_USERS" },
              { HKEY_CURRENT_CONFIG, "HKEY_CURRENT_CONFIG" }, { HKEY_DYN_DATA, "HKEY_DYN_DATA" } };

typedef struct {
    HKEY root;
    char path[1];               /* subkey path, "" for a root */
} keyref;

static keyref *make_ref(HKEY root, const char *path)
{
    keyref *k = kit_alloc(sizeof(keyref) + lstrlenA(path) + 1);
    k->root = root;
    lstrcpyA(k->path, path);
    return k;
}

static const char *root_name(HKEY h)
{
    for (int i = 0; i < KIT_ARRAY(roots); i++)
        if (roots[i].key == h)
            return roots[i].name;
    return "?";
}

static HKEY root_by_name(const char *n, int len)
{
    static const struct {
        const char *a;
        HKEY k;
    } alias[] = { { "HKCR", HKEY_CLASSES_ROOT }, { "HKCU", HKEY_CURRENT_USER }, { "HKLM", HKEY_LOCAL_MACHINE },
                  { "HKU", HKEY_USERS }, { "HKCC", HKEY_CURRENT_CONFIG } };
    for (int i = 0; i < KIT_ARRAY(roots); i++)
        if (lstrlenA(roots[i].name) == len && !kit_strnicmp(roots[i].name, n, len))
            return roots[i].key;
    for (int i = 0; i < KIT_ARRAY(alias); i++)
        if (lstrlenA(alias[i].a) == len && !kit_strnicmp(alias[i].a, n, len))
            return alias[i].k;
    return NULL;
}

static void set_status(const char *s)
{
    lstrcpynA(status, s, sizeof status);
    RECT r;
    GetClientRect(mainw, &r);
    r.top = r.bottom - 20;
    InvalidateRect(mainw, &r, FALSE);
}

static void full_name(const keyref *k, char *out, int n)
{
    if (k->path[0])
        kit_fmt(out, n, "My Computer\\%s\\%s", root_name(k->root), k->path);
    else
        kit_fmt(out, n, "My Computer\\%s", root_name(k->root));
}

static HKEY open_key(const keyref *k, REGSAM sam)
{
    HKEY h = NULL;
    if (!k->path[0])
        return k->root;
    if (R->OpenKeyExA(k->root, k->path, 0, sam, &h))
        return NULL;
    return h;
}

static void close_key(const keyref *k, HKEY h)
{
    if (h && h != k->root)
        R->CloseKey(h);
}

/* ------------------------------------------------------------------ tree */
static BOOL key_has_subkeys(HKEY root, const char *path)
{
    keyref *k = make_ref(root, path);
    HKEY h = open_key(k, KEY_READ);
    BOOL any = FALSE;
    if (h) {
        char name[256];
        DWORD n = sizeof name;
        any = R->EnumKeyExA(h, 0, name, &n, NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
        close_key(k, h);
    }
    kit_free(k);
    return any;
}

static void load_children(kt_node *n)
{
    keyref *k = (keyref *)n->data;
    if (!k)
        return;
    HKEY h = open_key(k, KEY_READ);
    if (!h)
        return;
    for (DWORD i = 0;; i++) {
        char name[256];
        DWORD len = sizeof name;
        if (R->EnumKeyExA(h, i, name, &len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        char sub[1024];
        if (k->path[0])
            kit_fmt(sub, sizeof sub, "%s\\%s", k->path, name);
        else
            lstrcpynA(sub, name, sizeof sub);
        kittree_add(tree, n, name, KI_FOLDER, KI_FOLDER_OPEN, (LPARAM)make_ref(k->root, sub),
                    key_has_subkeys(k->root, sub));
        if (i > 20000)
            break;
    }
    close_key(k, h);
    kittree_sort_children(tree, n);
}

static void free_refs(kt_node *n)
{
    for (kt_node *c = n->child; c; c = c->next) {
        free_refs(c);
        kit_free((void *)c->data);
        c->data = 0;
    }
}

static kt_node *comp;

static void build_tree(void)
{
    free_refs(kittree_root(tree));
    kittree_clear(tree);
    comp = kittree_add(tree, NULL, "My Computer", KI_COMPUTER, KI_COMPUTER, 0, TRUE);
    comp->loaded = 1;
    for (int i = 0; i < KIT_ARRAY(roots); i++)
        kittree_add(tree, comp, roots[i].name, KI_FOLDER, KI_FOLDER_OPEN, (LPARAM)make_ref(roots[i].key, ""),
                    key_has_subkeys(roots[i].key, ""));
    kittree_expand(tree, comp, TRUE);
}

static keyref *current_key(void)
{
    kt_node *n = kittree_selected(tree);
    return n ? (keyref *)n->data : NULL;
}

/* ------------------------------------------------------------------ values */
typedef struct {
    char name[256];
    DWORD type;
} valref;

static void format_data(DWORD type, const BYTE *d, DWORD n, char *out, int on)
{
    out[0] = 0;
    switch (type) {
    case REG_SZ:
    case REG_EXPAND_SZ: {
        char t[512];
        int l = (int)n;
        if (l > (int)sizeof t - 1)
            l = sizeof t - 1;
        memcpy(t, d, l);
        t[l] = 0;
        kit_fmt(out, on, "\"%s\"", t);
        break;
    }
    case REG_DWORD: {
        DWORD v = n >= 4 ? *(const DWORD *)d : 0;
        kit_fmt(out, on, "0x%08x (%u)", v, v);
        break;
    }
    case REG_MULTI_SZ: {
        int o = 0;
        for (DWORD i = 0; i < n && o < on - 4; i++)
            out[o++] = d[i] ? (char)d[i] : (i + 1 < n && d[i + 1] ? ' ' : 0);
        out[o] = 0;
        break;
    }
    default: {
        int o = 0;
        for (DWORD i = 0; i < n && o < on - 4; i++) {
            static const char hx[] = "0123456789abcdef";
            out[o++] = hx[d[i] >> 4];
            out[o++] = hx[d[i] & 15];
            out[o++] = ' ';
        }
        out[o] = 0;
        if (!n)
            lstrcpynA(out, "(zero-length binary value)", on);
        break;
    }
    }
}

static const char *type_name(DWORD t)
{
    switch (t) {
    case REG_SZ: return "REG_SZ";
    case REG_EXPAND_SZ: return "REG_EXPAND_SZ";
    case REG_DWORD: return "REG_DWORD";
    case REG_BINARY: return "REG_BINARY";
    case REG_MULTI_SZ: return "REG_MULTI_SZ";
    case REG_NONE: return "REG_NONE";
    default: return "REG_UNKNOWN";
    }
}

static void clear_list(void)
{
    int n = kitlist_count(list);
    for (int i = 0; i < n; i++)
        kit_free((void *)kitlist_item(list, i)->data);
    kitlist_clear(list);
}

static void fill_values(void)
{
    clear_list();
    keyref *k = current_key();
    if (!k) {
        kitlist_set_empty_text(list, "");
        kitlist_redraw(list);
        set_status("My Computer");
        return;
    }
    HKEY h = open_key(k, KEY_READ);
    BOOL have_default = FALSE;
    if (h) {
        for (DWORD i = 0; i < 100000; i++) {
            char name[256];
            DWORD nl = sizeof name, type = 0, dl = 0;
            static BYTE data[16384];
            dl = sizeof data;
            LONG e = R->EnumValueA(h, i, name, &nl, NULL, &type, data, &dl);
            if (e == ERROR_MORE_DATA)
                dl = sizeof data;
            else if (e != ERROR_SUCCESS)
                break;
            valref *v = kit_alloc(sizeof *v);
            lstrcpynA(v->name, name, sizeof v->name);
            v->type = type;
            if (!name[0])
                have_default = TRUE;
            int idx = kitlist_add(list, name[0] ? name : "(Default)",
                                  type == REG_SZ || type == REG_EXPAND_SZ || type == REG_MULTI_SZ ? KI_VALUE_STR : KI_VALUE_BIN,
                                  (LPARAM)v);
            char t[600];
            format_data(type, data, dl, t, sizeof t);
            kitlist_set_text(list, idx, 1, type_name(type));
            kitlist_set_text(list, idx, 2, t);
        }
        close_key(k, h);
    } else
        kitlist_set_empty_text(list, "This key cannot be opened.");
    if (!have_default) {
        valref *v = kit_alloc(sizeof *v);
        v->type = REG_SZ;
        int idx = kitlist_add(list, "(Default)", KI_VALUE_STR, (LPARAM)v);
        kitlist_set_text(list, idx, 1, "REG_SZ");
        kitlist_set_text(list, idx, 2, "(value not set)");
        /* the default always sorts first */
        if (idx) {
            kl_item tmp = *kitlist_item(list, idx);
            memmove(kitlist_item(list, 1), kitlist_item(list, 0), sizeof(kl_item) * idx);
            *kitlist_item(list, 0) = tmp;
        }
    }
    kitlist_redraw(list);
    char fn[1200];
    full_name(k, fn, sizeof fn);
    set_status(fn);
}

/* ------------------------------------------------------------------ editing values */
typedef struct {
    char name[256];
    DWORD type;
    BYTE data[4096];
    DWORD len;
    BOOL hex;
} vedit;

static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static INT_PTR vedit_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *c)
{
    vedit *v = c;
    if (m == WM_INITDIALOG) {
        kit_dlg_settext(d, 101, v->name[0] ? v->name : "(Default)");
        char t[8192];
        if (v->type == REG_DWORD) {
            kit_fmt(t, sizeof t, "%x", v->len >= 4 ? *(DWORD *)v->data : 0);
            kit_dlg_check(d, 103, TRUE);
            v->hex = TRUE;
        } else if (v->type == REG_SZ || v->type == REG_EXPAND_SZ) {
            int n = (int)v->len;
            if (n > (int)sizeof t - 1)
                n = sizeof t - 1;
            memcpy(t, v->data, n);
            t[n] = 0;
        } else {
            int o = 0;
            for (DWORD i = 0; i < v->len && o < (int)sizeof t - 4; i++) {
                static const char hx[] = "0123456789ABCDEF";
                t[o++] = hx[v->data[i] >> 4];
                t[o++] = hx[v->data[i] & 15];
                t[o++] = ' ';
            }
            t[o] = 0;
        }
        kit_dlg_settext(d, 102, t);
        return TRUE;
    }
    if (m == WM_COMMAND && (LOWORD(w) == 103 || LOWORD(w) == 104) && v->type == REG_DWORD) {
        BOOL hex = LOWORD(w) == 103;
        if (hex != v->hex) {
            char t[32];
            kit_dlg_gettext(d, 102, t, sizeof t);
            DWORD val = 0;
            for (char *p = t; *p; p++)
                val = v->hex ? val * 16 + (hexval(*p) >= 0 ? hexval(*p) : 0) : val * 10 + (*p >= '0' && *p <= '9' ? *p - '0' : 0);
            kit_fmt(t, sizeof t, hex ? "%x" : "%u", val);
            kit_dlg_settext(d, 102, t);
            v->hex = hex;
        }
        return TRUE;
    }
    if (m == WM_COMMAND && LOWORD(w) == IDOK) {
        char t[8192];
        kit_dlg_gettext(d, 102, t, sizeof t);
        if (v->type == REG_DWORD) {
            DWORD val = 0;
            BOOL ok = t[0] != 0;
            for (char *p = t; *p; p++) {
                int dv = v->hex ? hexval(*p) : (*p >= '0' && *p <= '9' ? *p - '0' : -1);
                if (dv < 0) {
                    ok = FALSE;
                    break;
                }
                val = val * (v->hex ? 16 : 10) + dv;
            }
            if (!ok) {
                kit_msgbox(d, v->hex ? "Type a hexadecimal number (0-9, A-F)." : "Type a decimal number.", "Edit DWORD Value",
                           MB_OK | MB_ICONEXCLAMATION);
                return TRUE;
            }
            *(DWORD *)v->data = val;
            v->len = 4;
        } else if (v->type == REG_SZ || v->type == REG_EXPAND_SZ) {
            int n = lstrlenA(t);
            if (n > (int)sizeof v->data - 1)
                n = sizeof v->data - 1;
            memcpy(v->data, t, n);
            v->data[n] = 0;
            v->len = n + 1;
        } else {
            DWORD n = 0;
            int hi = -1;
            for (char *p = t; *p; p++) {
                int h = hexval(*p);
                if (h < 0) {
                    if (*p != ' ' && *p != ',' && *p != '\r' && *p != '\n') {
                        kit_msgbox(d, "Type the bytes as hexadecimal pairs, for example 01 A0 FF.", "Edit Binary Value",
                                   MB_OK | MB_ICONEXCLAMATION);
                        return TRUE;
                    }
                    continue;
                }
                if (hi < 0)
                    hi = h;
                else {
                    if (n < sizeof v->data)
                        v->data[n++] = (BYTE)(hi << 4 | h);
                    hi = -1;
                }
            }
            if (hi >= 0 && n < sizeof v->data)
                v->data[n++] = (BYTE)hi;
            v->len = n;
        }
        kit_dlg_end(d, IDOK);
        return TRUE;
    }
    return FALSE;
}

static BOOL edit_value_dialog(vedit *v)
{
    BOOL dw = v->type == REG_DWORD, bin = !dw && v->type != REG_SZ && v->type != REG_EXPAND_SZ;
    HWND d = kit_dlg_begin(mainw, dw ? "Edit DWORD Value" : bin ? "Edit Binary Value" : "Edit String", 360, bin ? 200 : 150);
    kit_dlg_item(d, "Static", "Value &name:", WS_VISIBLE, 10, 10, 200, 16, 0);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL | ES_READONLY, 10, 28, 340, 22, 101);
    kit_dlg_item(d, "Static", "Value &data:", WS_VISIBLE, 10, 58, 200, 16, 0);
    if (bin)
        kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | ES_UPPERCASE, 10, 76, 340, 80, 102);
    else
        kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL, 10, 76, dw ? 160 : 340, 22, 102);
    if (dw) {
        kit_dlg_item(d, "Button", "Base", WS_VISIBLE | BS_GROUPBOX, 190, 56, 160, 50, 0);
        kit_dlg_item(d, "Button", "&Hexadecimal", WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON | WS_GROUP, 200, 72, 100, 16, 103);
        kit_dlg_item(d, "Button", "&Decimal", WS_VISIBLE | BS_AUTORADIOBUTTON, 200, 88, 100, 16, 104);
    }
    int by = bin ? 166 : 116;
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 194, by, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 275, by, 75, 23, IDCANCEL);
    SetPropA(d, "kit.focus", GetDlgItem(d, 102));
    return kit_dlg_run(d, vedit_proc, v) == IDOK;
}

static void modify_value(int idx)
{
    keyref *k = current_key();
    kl_item *it = kitlist_item(list, idx);
    if (!k || !it)
        return;
    valref *vr = (valref *)it->data;
    vedit v;
    memset(&v, 0, sizeof v);
    lstrcpynA(v.name, vr->name, sizeof v.name);
    HKEY h = open_key(k, KEY_ALL_ACCESS);
    if (!h) {
        kit_msgbox(mainw, "Cannot open this key for editing.", APP, MB_OK | MB_ICONEXCLAMATION);
        return;
    }
    DWORD type = REG_SZ, len = sizeof v.data;
    if (R->QueryValueExA(h, v.name[0] ? v.name : NULL, NULL, &type, v.data, &len) != ERROR_SUCCESS) {
        type = vr->type;
        len = 0;
    }
    v.type = type;
    v.len = len;
    if (edit_value_dialog(&v)) {
        LONG e = R->SetValueExA(h, v.name[0] ? v.name : NULL, 0, v.type, v.data, v.len);
        if (e) {
            SetLastError(e);
            kit_error(mainw, APP, "Cannot edit %s.", v.name[0] ? v.name : "(Default)");
        }
    }
    close_key(k, h);
    fill_values();
}

static void new_value(DWORD type)
{
    keyref *k = current_key();
    if (!k) {
        MessageBeep(0);
        return;
    }
    HKEY h = open_key(k, KEY_ALL_ACCESS);
    if (!h) {
        kit_msgbox(mainw, "Cannot add a value to this key.", APP, MB_OK | MB_ICONEXCLAMATION);
        return;
    }
    char name[64];
    for (int i = 1; i < 1000; i++) {
        kit_fmt(name, sizeof name, "New Value #%d", i);
        DWORD t, sz = 0;
        if (R->QueryValueExA(h, name, NULL, &t, NULL, &sz) != ERROR_SUCCESS)
            break;
    }
    BYTE zero[8] = { 0 };
    R->SetValueExA(h, name, 0, type, zero, type == REG_DWORD ? 4 : type == REG_SZ ? 1 : 0);
    close_key(k, h);
    fill_values();
    int n = kitlist_count(list);
    for (int i = 0; i < n; i++)
        if (!lstrcmpA(((valref *)kitlist_item(list, i)->data)->name, name)) {
            kitlist_set_focus(list, i);
            SetFocus(list);
            kitlist_edit_label(list, i);
            break;
        }
}

/* ------------------------------------------------------------------ keys */
static BOOL delete_tree_key(HKEY parent, const char *name)
{
    HKEY h;
    if (R->OpenKeyExA(parent, name, 0, KEY_ALL_ACCESS, &h))
        return FALSE;
    for (;;) {
        char sub[256];
        DWORD n = sizeof sub;
        if (R->EnumKeyExA(h, 0, sub, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (!delete_tree_key(h, sub))
            break;
    }
    R->CloseKey(h);
    return R->DeleteKeyA(parent, name) == ERROR_SUCCESS;
}

static BOOL copy_tree_key(HKEY src, HKEY dst)
{
    static BYTE data[65536];
    for (DWORD i = 0;; i++) {
        char name[256];
        DWORD nl = sizeof name, t, dl = sizeof data;
        if (R->EnumValueA(src, i, name, &nl, NULL, &t, data, &dl) != ERROR_SUCCESS)
            break;
        R->SetValueExA(dst, name[0] ? name : NULL, 0, t, data, dl);
    }
    for (DWORD i = 0;; i++) {
        char name[256];
        DWORD nl = sizeof name;
        if (R->EnumKeyExA(src, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        HKEY s2, d2;
        DWORD disp;
        if (R->OpenKeyExA(src, name, 0, KEY_READ, &s2))
            continue;
        if (!R->CreateKeyExA(dst, name, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &d2, &disp)) {
            copy_tree_key(s2, d2);
            R->CloseKey(d2);
        }
        R->CloseKey(s2);
    }
    return TRUE;
}

static void split_path(const char *p, char *parent, int pn, char *leaf, int ln)
{
    int l = lstrlenA(p), cut = -1;
    for (int i = l - 1; i >= 0; i--)
        if (p[i] == '\\') {
            cut = i;
            break;
        }
    if (cut < 0) {
        parent[0] = 0;
        lstrcpynA(leaf, p, ln);
    } else {
        lstrcpynA(parent, p, cut + 1 < pn ? cut + 1 : pn);
        lstrcpynA(leaf, p + cut + 1, ln);
    }
}

static void refresh_node(kt_node *n)
{
    if (!n)
        return;
    BOOL exp = n->expanded;
    free_refs(n);
    kittree_delete_children(tree, n);
    keyref *k = (keyref *)n->data;
    n->has_children = k ? key_has_subkeys(k->root, k->path) : 1;
    if (exp || n->has_children)
        kittree_expand(tree, n, exp);
    kittree_redraw(tree);
}

static void new_key(void)
{
    kt_node *n = kittree_selected(tree);
    keyref *k = n ? (keyref *)n->data : NULL;
    if (!k) {
        MessageBeep(0);
        return;
    }
    HKEY h = open_key(k, KEY_ALL_ACCESS);
    if (!h)
        return;
    char name[64];
    for (int i = 1; i < 1000; i++) {
        kit_fmt(name, sizeof name, "New Key #%d", i);
        HKEY t;
        if (R->OpenKeyExA(h, name, 0, KEY_READ, &t)) {
            break;
        }
        R->CloseKey(t);
    }
    char nn[64];
    lstrcpyA(nn, name);
    if (!kit_input(mainw, "New Key", "Name of the new key:", nn, sizeof nn) || !nn[0]) {
        close_key(k, h);
        return;
    }
    for (char *p = nn; *p; p++)
        if (*p == '\\') {
            kit_msgbox(mainw, "A key name cannot contain a backslash.", APP, MB_OK | MB_ICONEXCLAMATION);
            close_key(k, h);
            return;
        }
    HKEY nk;
    DWORD disp;
    LONG e = R->CreateKeyExA(h, nn, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &nk, &disp);
    close_key(k, h);
    if (e) {
        SetLastError(e);
        kit_error(mainw, APP, "Cannot create the key %s.", nn);
        return;
    }
    R->CloseKey(nk);
    refresh_node(n);
    kittree_expand(tree, n, TRUE);
    for (kt_node *c = n->child; c; c = c->next)
        if (!kit_stricmp(c->text, nn)) {
            kittree_select(tree, c);
            break;
        }
}

static void delete_key(void)
{
    kt_node *n = kittree_selected(tree);
    keyref *k = n ? (keyref *)n->data : NULL;
    if (!k || !k->path[0]) {
        kit_msgbox(mainw, "The root keys cannot be deleted.", APP, MB_OK | MB_ICONEXCLAMATION);
        return;
    }
    char m[1200];
    kit_fmt(m, sizeof m, "Are you sure you want to delete this key and all of its subkeys?\n\n%s\\%s", root_name(k->root),
            k->path);
    if (kit_msgbox(mainw, m, "Confirm Key Delete", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    char parent[1024], leaf[256];
    split_path(k->path, parent, sizeof parent, leaf, sizeof leaf);
    keyref *pr = make_ref(k->root, parent);
    HKEY ph = open_key(pr, KEY_ALL_ACCESS);
    BOOL ok = ph && delete_tree_key(ph, leaf);
    close_key(pr, ph);
    kit_free(pr);
    if (!ok) {
        kit_msgbox(mainw, "Unable to delete all specified keys.", "Error Deleting Key", MB_OK | MB_ICONEXCLAMATION);
        return;
    }
    kt_node *p = n->parent;
    kit_free((void *)n->data);
    free_refs(n);
    n->data = 0;
    kittree_delete(tree, n);
    kittree_select(tree, p);
    fill_values();
}

static void rename_key(void)
{
    kt_node *n = kittree_selected(tree);
    keyref *k = n ? (keyref *)n->data : NULL;
    if (!k || !k->path[0]) {
        MessageBeep(0);
        return;
    }
    char parent[1024], leaf[256], nn[256];
    split_path(k->path, parent, sizeof parent, leaf, sizeof leaf);
    lstrcpyA(nn, leaf);
    if (!kit_input(mainw, "Rename Key", "New name:", nn, sizeof nn) || !nn[0] || !lstrcmpA(nn, leaf))
        return;
    keyref *pr = make_ref(k->root, parent);
    HKEY ph = open_key(pr, KEY_ALL_ACCESS);
    HKEY src = NULL, dst = NULL, t = NULL;
    DWORD disp;
    BOOL ok = FALSE;
    if (ph && !R->OpenKeyExA(ph, nn, 0, KEY_READ, &t)) {
        R->CloseKey(t);
        kit_msgbox(mainw, "A key with that name already exists.", "Error Renaming Key", MB_OK | MB_ICONEXCLAMATION);
    } else if (ph && !R->OpenKeyExA(ph, leaf, 0, KEY_READ, &src) &&
               !R->CreateKeyExA(ph, nn, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &dst, &disp)) {
        copy_tree_key(src, dst);
        R->CloseKey(src);
        R->CloseKey(dst);
        src = dst = NULL;
        ok = delete_tree_key(ph, leaf);
    }
    if (src)
        R->CloseKey(src);
    close_key(pr, ph);
    kit_free(pr);
    if (ok) {
        kt_node *p = n->parent;
        refresh_node(p);
        kittree_expand(tree, p, TRUE);
        for (kt_node *c = p->child; c; c = c->next)
            if (!kit_stricmp(c->text, nn))
                kittree_select(tree, c);
    }
}

static void delete_values(void)
{
    keyref *k = current_key();
    int n = kitlist_sel_count(list);
    if (!k || !n)
        return;
    if (kit_msgbox(mainw, n == 1 ? "Are you sure you want to delete this value?" : "Are you sure you want to delete these values?",
                   "Confirm Value Delete", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    HKEY h = open_key(k, KEY_ALL_ACCESS);
    if (!h)
        return;
    for (int i = kitlist_next_sel(list, -1); i >= 0; i = kitlist_next_sel(list, i)) {
        valref *v = (valref *)kitlist_item(list, i)->data;
        LONG e = R->DeleteValueA(h, v->name[0] ? v->name : NULL);
        if (e && v->name[0]) {
            SetLastError(e);
            kit_error(mainw, APP, "Unable to delete the value %s.", v->name);
        }
    }
    close_key(k, h);
    fill_values();
}

static void rename_value_done(int i, const char *text)
{
    keyref *k = current_key();
    kl_item *it = kitlist_item(list, i);
    if (!k || !it || !text || !text[0])
        return;
    valref *v = (valref *)it->data;
    if (!lstrcmpA(text, v->name) || !v->name[0])
        return;
    HKEY h = open_key(k, KEY_ALL_ACCESS);
    if (!h)
        return;
    static BYTE data[65536];
    DWORD t, len = sizeof data;
    DWORD tt, sz = 0;
    if (R->QueryValueExA(h, text, NULL, &tt, NULL, &sz) == ERROR_SUCCESS) {
        kit_msgbox(mainw, "A value with that name already exists.", "Error Renaming Value", MB_OK | MB_ICONEXCLAMATION);
    } else if (R->QueryValueExA(h, v->name, NULL, &t, data, &len) == ERROR_SUCCESS &&
               R->SetValueExA(h, text, 0, t, data, len) == ERROR_SUCCESS)
        R->DeleteValueA(h, v->name);
    close_key(k, h);
    fill_values();
}

/* ------------------------------------------------------------------ find */
static char find_what[256];
static BOOL find_keys = TRUE, find_values = TRUE, find_data = TRUE;
static BOOL find_cancel;

static INT_PTR findproc(HWND d, UINT m, WPARAM w, LPARAM l, void *c)
{
    if (m == WM_INITDIALOG) {
        kit_dlg_settext(d, 101, find_what);
        kit_dlg_check(d, 102, find_keys);
        kit_dlg_check(d, 103, find_values);
        kit_dlg_check(d, 104, find_data);
        return TRUE;
    }
    if (m == WM_COMMAND && LOWORD(w) == IDOK) {
        kit_dlg_gettext(d, 101, find_what, sizeof find_what);
        find_keys = kit_dlg_checked(d, 102);
        find_values = kit_dlg_checked(d, 103);
        find_data = kit_dlg_checked(d, 104);
        kit_dlg_end(d, IDOK);
        return TRUE;
    }
    return FALSE;
}

/* depth-first walk starting after the current position; keeps the window alive */
static int visited;

static BOOL pump(void)
{
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) {
            find_cancel = TRUE;
            continue;
        }
        if (m.message == WM_QUIT) {
            PostQuitMessage((int)m.wParam);
            find_cancel = TRUE;
            break;
        }
        if (m.message == WM_LBUTTONDOWN || m.message == WM_KEYDOWN || m.message == WM_CHAR)
            continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return !find_cancel;
}

/* search key (root, path); on a hit fills out_path and out_value */
static BOOL search_key(HKEY root, const char *path, BOOL check_self, char *out_path, int on, char *out_value, int ov)
{
    if (++visited % 64 == 0) {
        char s[300];
        kit_fmt(s, sizeof s, "Searching %s\\%s ... (Esc stops)", root_name(root), path);
        set_status(s);
        UpdateWindow(mainw);
        if (!pump())
            return FALSE;
    }
    keyref tmp;
    (void)tmp;
    keyref *k = make_ref(root, path);
    HKEY h = open_key(k, KEY_READ);
    if (!h) {
        kit_free(k);
        return FALSE;
    }
    BOOL found = FALSE;
    const char *leaf = kit_path_name(path);
    if (check_self && find_keys && path[0] && kit_stristr(leaf, find_what)) {
        lstrcpynA(out_path, path, on);
        out_value[0] = 0;
        found = TRUE;
    }
    if (!found && check_self && (find_values || find_data))
        for (DWORD i = 0;; i++) {
            char name[256];
            static BYTE data[16384];
            DWORD nl = sizeof name, t, dl = sizeof data - 1;
            LONG e = R->EnumValueA(h, i, name, &nl, NULL, &t, data, &dl);
            if (e != ERROR_SUCCESS && e != ERROR_MORE_DATA)
                break;
            BOOL hit = find_values && name[0] && kit_stristr(name, find_what);
            if (!hit && find_data && e == ERROR_SUCCESS && (t == REG_SZ || t == REG_EXPAND_SZ)) {
                data[dl] = 0;
                hit = kit_stristr((char *)data, find_what) != NULL;
            }
            if (hit) {
                lstrcpynA(out_path, path, on);
                lstrcpynA(out_value, name[0] ? name : "(Default)", ov);
                found = TRUE;
                break;
            }
        }
    for (DWORD i = 0; !found && !find_cancel; i++) {
        char name[256];
        DWORD nl = sizeof name;
        if (R->EnumKeyExA(h, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        char sub[1024];
        if (path[0])
            kit_fmt(sub, sizeof sub, "%s\\%s", path, name);
        else
            lstrcpynA(sub, name, sizeof sub);
        found = search_key(root, sub, TRUE, out_path, on, out_value, ov);
    }
    close_key(k, h);
    kit_free(k);
    return found;
}

static void goto_key(HKEY root, const char *path)
{
    kt_node *n = NULL;
    for (kt_node *c = comp->child; c; c = c->next)
        if (((keyref *)c->data)->root == root)
            n = c;
    const char *p = path;
    while (n && *p) {
        char part[256];
        int l = 0;
        while (*p && *p != '\\' && l < 255)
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
    if (n)
        kittree_select(tree, n);
}

static void find_next(void)
{
    if (!find_what[0])
        return;
    keyref *k = current_key();
    HKEY root = k ? k->root : HKEY_CLASSES_ROOT;
    char start[1024];
    lstrcpynA(start, k ? k->path : "", sizeof start);
    find_cancel = FALSE;
    visited = 0;
    char hit[1024], val[256];
    HCURSOR old = SetCursor(LoadCursorA(NULL, IDC_WAIT));
    /* below the current key first, then the following siblings of each ancestor, then later roots */
    BOOL found = search_key(root, start, FALSE, hit, sizeof hit, val, sizeof val);
    char cur[1024];
    lstrcpynA(cur, start, sizeof cur);
    while (!found && !find_cancel && cur[0]) {
        char parent[1024], leaf[256];
        split_path(cur, parent, sizeof parent, leaf, sizeof leaf);
        keyref *pr = make_ref(root, parent);
        HKEY ph = open_key(pr, KEY_READ);
        BOOL after = FALSE;
        for (DWORD i = 0; ph && !found && !find_cancel; i++) {
            char name[256];
            DWORD nl = sizeof name;
            if (R->EnumKeyExA(ph, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
                break;
            if (after) {
                char sub[1024];
                if (parent[0])
                    kit_fmt(sub, sizeof sub, "%s\\%s", parent, name);
                else
                    lstrcpynA(sub, name, sizeof sub);
                found = search_key(root, sub, TRUE, hit, sizeof hit, val, sizeof val);
            } else if (!kit_stricmp(name, leaf))
                after = TRUE;
        }
        close_key(pr, ph);
        kit_free(pr);
        lstrcpynA(cur, parent, sizeof cur);
    }
    int ri = 0;
    for (int i = 0; i < KIT_ARRAY(roots); i++)
        if (roots[i].key == root)
            ri = i;
    for (int i = ri + 1; !found && !find_cancel && i < KIT_ARRAY(roots); i++) {
        root = roots[i].key;
        found = search_key(root, "", TRUE, hit, sizeof hit, val, sizeof val);
    }
    SetCursor(old);
    if (found) {
        goto_key(root, hit);
        if (val[0]) {
            int n = kitlist_count(list);
            for (int i = 0; i < n; i++)
                if (!lstrcmpiA(kitlist_item(list, i)->text[0], val)) {
                    kitlist_set_focus(list, i);
                    SetFocus(list);
                    break;
                }
        }
    } else if (find_cancel)
        set_status("Search stopped.");
    else {
        kit_msgbox(mainw, "Finished searching through the registry.", APP, MB_OK | MB_ICONINFORMATION);
        fill_values();
    }
}

static void find_dialog(void)
{
    HWND d = kit_dlg_begin(mainw, "Find", 340, 130);
    kit_dlg_item(d, "Static", "Fi&nd what:", WS_VISIBLE, 10, 14, 70, 16, 0);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL, 80, 10, 170, 22, 101);
    kit_dlg_item(d, "Button", "Look at", WS_VISIBLE | BS_GROUPBOX, 10, 40, 240, 80, 0);
    kit_dlg_item(d, "Button", "&Keys", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 20, 56, 100, 18, 102);
    kit_dlg_item(d, "Button", "&Values", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 20, 76, 100, 18, 103);
    kit_dlg_item(d, "Button", "&Data", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 20, 96, 100, 18, 104);
    kit_dlg_item(d, "Button", "&Find Next", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 258, 10, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 258, 38, 75, 23, IDCANCEL);
    if (kit_dlg_run(d, findproc, NULL) == IDOK && find_what[0])
        find_next();
}

/* ------------------------------------------------------------------ REGEDIT4 */
typedef struct {
    HANDLE f;
    char buf[8192];
    int n;
    BOOL fail;
} wbuf;

static void wflush(wbuf *w)
{
    DWORD put;
    if (w->n && (!WriteFile(w->f, w->buf, w->n, &put, NULL) || (int)put != w->n))
        w->fail = TRUE;
    w->n = 0;
}

static void wputs(wbuf *w, const char *s)
{
    while (*s) {
        if (w->n == (int)sizeof w->buf)
            wflush(w);
        w->buf[w->n++] = *s++;
    }
}

static void export_key(wbuf *w, HKEY root, const char *path)
{
    keyref *k = make_ref(root, path);
    HKEY h = open_key(k, KEY_READ);
    if (!h) {
        kit_free(k);
        return;
    }
    char line[1200];
    if (path[0])
        kit_fmt(line, sizeof line, "\r\n[%s\\%s]\r\n", root_name(root), path);
    else
        kit_fmt(line, sizeof line, "\r\n[%s]\r\n", root_name(root));
    wputs(w, line);
    for (DWORD i = 0;; i++) {
        char name[256];
        static BYTE data[65536];
        DWORD nl = sizeof name, t, dl = sizeof data;
        if (R->EnumValueA(h, i, name, &nl, NULL, &t, data, &dl) != ERROR_SUCCESS)
            break;
        if (name[0]) {
            wputs(w, "\"");
            for (char *p = name; *p; p++) {
                char e[3] = { *p, 0, 0 };
                if (*p == '\\' || *p == '"') {
                    e[0] = '\\';
                    e[1] = *p;
                }
                wputs(w, e);
            }
            wputs(w, "\"=");
        } else
            wputs(w, "@=");
        if (t == REG_SZ) {
            wputs(w, "\"");
            for (DWORD j = 0; j < dl && data[j]; j++) {
                char e[3] = { (char)data[j], 0, 0 };
                if (data[j] == '\\' || data[j] == '"') {
                    e[0] = '\\';
                    e[1] = (char)data[j];
                }
                wputs(w, e);
            }
            wputs(w, "\"\r\n");
        } else if (t == REG_DWORD && dl >= 4) {
            kit_fmt(line, sizeof line, "dword:%08x\r\n", *(DWORD *)data);
            wputs(w, line);
        } else {
            if (t == REG_BINARY)
                wputs(w, "hex:");
            else {
                kit_fmt(line, sizeof line, "hex(%x):", t);
                wputs(w, line);
            }
            int col = 10;
            for (DWORD j = 0; j < dl; j++) {
                kit_fmt(line, sizeof line, "%02x%s", data[j], j + 1 < dl ? "," : "");
                wputs(w, line);
                col += 3;
                if (col > 74 && j + 1 < dl) {
                    wputs(w, "\\\r\n  ");
                    col = 2;
                }
            }
            wputs(w, "\r\n");
        }
    }
    for (DWORD i = 0;; i++) {
        char name[256];
        DWORD nl = sizeof name;
        if (R->EnumKeyExA(h, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        char sub[1024];
        if (path[0])
            kit_fmt(sub, sizeof sub, "%s\\%s", path, name);
        else
            lstrcpynA(sub, name, sizeof sub);
        export_key(w, root, sub);
    }
    close_key(k, h);
    kit_free(k);
}

static void do_export(void)
{
    keyref *k = current_key();
    char p[MAX_PATH] = "C:\\export.reg";
    if (!kit_file_dialog(mainw, TRUE, k ? "Export Registry File (selected branch)" : "Export Registry File",
                         "Registration Files (*.reg)|*.reg|All Files (*.*)|*.*", "reg", p, sizeof p))
        return;
    wbuf *w = kit_alloc(sizeof *w);
    w->f = CreateFileA(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (w->f == INVALID_HANDLE_VALUE) {
        kit_error(mainw, APP, "Cannot create %s.", p);
        kit_free(w);
        return;
    }
    HCURSOR old = SetCursor(LoadCursorA(NULL, IDC_WAIT));
    wputs(w, "REGEDIT4\r\n");
    if (k)
        export_key(w, k->root, k->path);
    else
        for (int i = 0; i < 3; i++)
            export_key(w, roots[i].key, "");
    wputs(w, "\r\n");
    wflush(w);
    CloseHandle(w->f);
    SetCursor(old);
    if (w->fail)
        kit_error(mainw, APP, "Cannot write %s.", p);
    else {
        char s[MAX_PATH + 40];
        kit_fmt(s, sizeof s, "Exported to %s", p);
        set_status(s);
    }
    kit_free(w);
}

/* parse "..." with \\ and \" escapes; returns chars consumed or -1 */
static int parse_quoted(const char *s, char *out, int on)
{
    if (*s != '"')
        return -1;
    int i = 1, o = 0;
    while (s[i] && s[i] != '"') {
        char c = s[i];
        if (c == '\\' && s[i + 1]) {
            i++;
            c = s[i];
        }
        if (o < on - 1)
            out[o++] = c;
        i++;
    }
    out[o] = 0;
    return s[i] == '"' ? i + 1 : -1;
}

static int import_file(const char *p, char *err, int en)
{
    HANDLE f = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        kit_fmt(err, en, "Cannot open %s.", p);
        return -1;
    }
    DWORD size = GetFileSize(f, NULL), got = 0;
    char *t = kit_alloc(size + 2);
    ReadFile(f, t, size, &got, NULL);
    CloseHandle(f);
    t[got] = 0;
    if (kit_strnicmp(t, "REGEDIT4", 8) && kit_strnicmp(t, "Windows Registry Editor", 23)) {
        kit_fmt(err, en, "%s is not a registry script. You can only import binary registry files from within the "
                         "registry editor.", p);
        kit_free(t);
        return -1;
    }
    HKEY cur = NULL;
    int keys = 0, values = 0, lineno = 0;
    char *s = t;
    while (*s) {
        /* one logical line, joining "\" continuations */
        static char line[65536 * 3];
        int l = 0;
        for (;;) {
            while (*s && *s != '\r' && *s != '\n') {
                if (l < (int)sizeof line - 1)
                    line[l++] = *s;
                s++;
            }
            while (*s == '\r' || *s == '\n') {
                if (*s == '\n')
                    lineno++;
                s++;
            }
            while (l && (line[l - 1] == ' ' || line[l - 1] == '\t'))
                l--;
            if (l && line[l - 1] == '\\' && *s) {
                l--;
                while (*s == ' ' || *s == '\t')
                    s++;
                continue;
            }
            break;
        }
        line[l] = 0;
        char *q = line;
        while (*q == ' ' || *q == '\t')
            q++;
        if (!*q || *q == ';' || !kit_strnicmp(q, "REGEDIT4", 8) || !kit_strnicmp(q, "Windows Registry", 16))
            continue;
        if (*q == '[') {
            if (cur) {
                R->CloseKey(cur);
                cur = NULL;
            }
            BOOL del = q[1] == '-';
            char *name = q + (del ? 2 : 1);
            char *e = name + lstrlenA(name);
            while (e > name && e[-1] != ']')
                e--;
            if (e > name)
                e[-1] = 0;
            char *bs = name;
            while (*bs && *bs != '\\')
                bs++;
            HKEY root = root_by_name(name, (int)(bs - name));
            if (!root)
                continue;
            const char *sub = *bs ? bs + 1 : "";
            if (del) {
                char parent[1024], leaf[256];
                split_path(sub, parent, sizeof parent, leaf, sizeof leaf);
                keyref *pr = make_ref(root, parent);
                HKEY ph = open_key(pr, KEY_ALL_ACCESS);
                if (ph && leaf[0])
                    delete_tree_key(ph, leaf);
                close_key(pr, ph);
                kit_free(pr);
                continue;
            }
            DWORD disp;
            if (!sub[0])
                cur = NULL, R->OpenKeyExA(root, NULL, 0, KEY_ALL_ACCESS, &cur);
            else if (R->CreateKeyExA(root, sub, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &cur, &disp))
                cur = NULL;
            if (!cur && !sub[0])
                cur = NULL;
            keys++;
            continue;
        }
        if (!cur)
            continue;
        char name[256];
        int used;
        if (*q == '@') {
            name[0] = 0;
            used = 1;
        } else {
            used = parse_quoted(q, name, sizeof name);
            if (used < 0)
                continue;
        }
        q += used;
        while (*q == ' ')
            q++;
        if (*q != '=')
            continue;
        q++;
        while (*q == ' ')
            q++;
        const char *vn = name[0] ? name : NULL;
        if (*q == '-') {
            R->DeleteValueA(cur, vn);
            continue;
        }
        if (*q == '"') {
            static char v[65536];
            if (parse_quoted(q, v, sizeof v) < 0)
                continue;
            R->SetValueExA(cur, vn, 0, REG_SZ, (BYTE *)v, lstrlenA(v) + 1);
            values++;
        } else if (!kit_strnicmp(q, "dword:", 6)) {
            DWORD d = 0;
            for (q += 6; hexval(*q) >= 0; q++)
                d = d * 16 + hexval(*q);
            R->SetValueExA(cur, vn, 0, REG_DWORD, (BYTE *)&d, 4);
            values++;
        } else if (!kit_strnicmp(q, "hex", 3)) {
            DWORD type = REG_BINARY;
            q += 3;
            if (*q == '(') {
                type = 0;
                for (q++; hexval(*q) >= 0; q++)
                    type = type * 16 + hexval(*q);
                if (*q == ')')
                    q++;
            }
            if (*q == ':')
                q++;
            static BYTE b[65536];
            DWORD n = 0;
            while (*q && n < sizeof b) {
                while (*q == ',' || *q == ' ')
                    q++;
                if (hexval(q[0]) < 0)
                    break;
                int v = hexval(q[0]);
                if (hexval(q[1]) >= 0) {
                    v = v * 16 + hexval(q[1]);
                    q++;
                }
                q++;
                b[n++] = (BYTE)v;
            }
            R->SetValueExA(cur, vn, 0, type, b, n);
            values++;
        }
    }
    if (cur)
        R->CloseKey(cur);
    kit_free(t);
    if (R->FlushKey)
        R->FlushKey(HKEY_LOCAL_MACHINE);
    kit_log("imported %s: %d keys, %d values", p, keys, values);
    return values + keys;
}

static void do_import(const char *given)
{
    char p[MAX_PATH] = "C:\\";
    if (given)
        lstrcpynA(p, given, sizeof p);
    else if (!kit_file_dialog(mainw, FALSE, "Import Registry File", "Registration Files (*.reg)|*.reg|All Files (*.*)|*.*",
                              "reg", p, sizeof p))
        return;
    char err[MAX_PATH + 200];
    int r = import_file(p, err, sizeof err);
    if (r < 0) {
        kit_msgbox(mainw, err, APP, MB_OK | MB_ICONEXCLAMATION);
        return;
    }
    char m[MAX_PATH + 100];
    kit_fmt(m, sizeof m, "Information in %s has been successfully entered into the registry.", p);
    kit_msgbox(mainw, m, APP, MB_OK | MB_ICONINFORMATION);
    kt_node *sel = kittree_selected(tree);
    refresh_node(sel && sel != comp ? sel : NULL);
    fill_values();
}

/* ------------------------------------------------------------------ window */
static void update_menus(void)
{
    keyref *k = current_key();
    int ns = kitlist_sel_count(list);
    BOOL onval = focus_list && ns > 0;
    kit_menu_enable(menubar, CM_NEWKEY, k != NULL);
    kit_menu_enable(menubar, CM_NEWSTR, k != NULL);
    kit_menu_enable(menubar, CM_NEWDWORD, k != NULL);
    kit_menu_enable(menubar, CM_NEWBIN, k != NULL);
    kit_menu_enable(menubar, CM_DELETE, onval || (k && k->path[0]));
    kit_menu_enable(menubar, CM_RENAME, (onval && ns == 1) || (!focus_list && k && k->path[0]));
    kit_menu_enable(menubar, CM_MODIFY, onval && ns == 1);
    kit_menu_enable(menubar, CM_FINDNEXT, find_what[0] != 0);
}

static void command(int id)
{
    switch (id) {
    case CM_IMPORT: do_import(NULL); break;
    case CM_EXPORT: do_export(); break;
    case CM_EXIT: DestroyWindow(mainw); break;
    case CM_NEWKEY: new_key(); break;
    case CM_NEWSTR: new_value(REG_SZ); break;
    case CM_NEWDWORD: new_value(REG_DWORD); break;
    case CM_NEWBIN: new_value(REG_BINARY); break;
    case CM_DELETE:
        if (focus_list && kitlist_sel_count(list))
            delete_values();
        else
            delete_key();
        break;
    case CM_RENAME:
        if (focus_list && kitlist_sel_count(list) == 1) {
            int i = kitlist_next_sel(list, -1);
            if (((valref *)kitlist_item(list, i)->data)->name[0])
                kitlist_edit_label(list, i);
        } else
            rename_key();
        break;
    case CM_MODIFY: {
        int i = kitlist_next_sel(list, -1);
        if (i >= 0)
            modify_value(i);
        break;
    }
    case CM_FIND: find_dialog(); break;
    case CM_FINDNEXT: find_next(); break;
    case CM_COPYNAME: {
        keyref *k = current_key();
        if (!k)
            break;
        char fn[1200];
        if (k->path[0])
            kit_fmt(fn, sizeof fn, "%s\\%s", root_name(k->root), k->path);
        else
            lstrcpynA(fn, root_name(k->root), sizeof fn);
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, lstrlenA(fn) + 1);
        if (g && OpenClipboard(mainw)) {
            lstrcpyA(GlobalLock(g), fn);
            GlobalUnlock(g);
            EmptyClipboard();
            SetClipboardData(CF_TEXT, g);
            CloseClipboard();
        }
        break;
    }
    case CM_REFRESH: {
        kt_node *s = kittree_selected(tree);
        keyref *k = current_key();
        HKEY root = k ? k->root : NULL;
        char path[1024] = "";
        if (k)
            lstrcpynA(path, k->path, sizeof path);
        build_tree();
        if (root)
            goto_key(root, path);
        (void)s;
        fill_values();
        break;
    }
    case CM_ABOUT:
        kit_msgbox(mainw, "Registry Editor\nFor the Infinity 95 registry.", "About Registry Editor", MB_OK | MB_ICONINFORMATION);
        break;
    }
}

static void layout(void)
{
    RECT r;
    kit_client_rect(mainw, &r);
    int h = r.bottom - r.top - 20;
    if (split < 80) split = 80;
    if (split > r.right - 80) split = r.right - 80;
    MoveWindow(tree, 0, r.top, split, h, TRUE);
    MoveWindow(list, split + 4, r.top, r.right - split - 4, h, TRUE);
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE:
        if (list)
            layout();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        RECT st = { 0, r.bottom - 20, r.right, r.bottom };
        FillRect(dc, &st, GetSysColorBrush(COLOR_BTNFACE));
        RECT pane = { 2, st.top + 2, r.right - 2, st.bottom - 1 };
        DrawEdge(dc, &pane, BDR_SUNKENOUTER, BF_RECT);
        RECT sp;
        kit_client_rect(h, &sp);
        sp.left = split;
        sp.right = split + 4;
        sp.bottom = r.bottom - 20;
        FillRect(dc, &sp, GetSysColorBrush(COLOR_BTNFACE));
        HGDIOBJ of = SelectObject(dc, kit_font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
        RECT tx = { pane.left + 4, pane.top, pane.right - 4, pane.bottom };
        DrawTextA(dc, status, -1, &tx, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_PATH_ELLIPSIS);
        SelectObject(dc, of);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
        if ((short)LOWORD(l) >= split && (short)LOWORD(l) < split + 4) {
            splitting = TRUE;
            SetCapture(h);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (splitting) {
            split = (short)LOWORD(l);
            layout();
            InvalidateRect(h, NULL, FALSE);
        }
        if (splitting || ((short)LOWORD(l) >= split && (short)LOWORD(l) < split + 4))
            SetCursor(LoadCursorA(NULL, IDC_SIZEWE));
        return 0;
    case WM_LBUTTONUP:
        if (splitting) {
            splitting = FALSE;
            ReleaseCapture();
        }
        return 0;
    case WM_INITMENUPOPUP:
        update_menus();
        return 0;
    case WM_SETFOCUS:
        SetFocus(focus_list ? list : tree);
        return 0;
    case WM_COMMAND:
        command(LOWORD(w));
        return 0;
    case WM_NOTIFY: {
        NMHDR *nh = (NMHDR *)l;
        if (nh->idFrom == ID_TREE) {
            kt_notify *n = (kt_notify *)l;
            focus_list = FALSE;
            switch (nh->code) {
            case KTN_EXPANDING:
                if (n->node != comp)
                    load_children(n->node);
                break;
            case KTN_SELCHANGE:
                fill_values();
                break;
            case KTN_KEYDOWN:
                if (n->key == VK_DELETE)
                    delete_key();
                else if (n->key == VK_F2)
                    rename_key();
                else if (n->key == VK_F3)
                    find_next();
                else if (n->key == VK_F5)
                    command(CM_REFRESH);
                else if (n->key == VK_TAB)
                    SetFocus(list);
                break;
            case KTN_RCLICK: {
                kittree_select(tree, n->node);
                HMENU pm = kit_menu_popup(), nw = kit_menu_popup();
                kit_menu_add(nw, CM_NEWKEY, "&Key");
                kit_menu_sep(nw);
                kit_menu_add(nw, CM_NEWSTR, "&String Value");
                kit_menu_add(nw, CM_NEWBIN, "&Binary Value");
                kit_menu_add(nw, CM_NEWDWORD, "&DWORD Value");
                kit_menu_sub(pm, nw, "&New");
                kit_menu_add(pm, CM_FIND, "&Find...");
                kit_menu_sep(pm);
                kit_menu_add(pm, CM_DELETE, "&Delete");
                kit_menu_add(pm, CM_RENAME, "&Rename");
                kit_menu_sep(pm);
                kit_menu_add(pm, CM_EXPORT, "&Export...");
                kit_menu_add(pm, CM_COPYNAME, "&Copy Key Name");
                UINT id = kit_menu_track(pm, h, n->pt.x, n->pt.y);
                if (id)
                    command(id);
                break;
            }
            }
        } else if (nh->idFrom == ID_LIST) {
            kl_notify *n = (kl_notify *)l;
            focus_list = TRUE;
            switch (nh->code) {
            case KLN_ACTIVATE: modify_value(n->item); break;
            case KLN_ENDEDIT: rename_value_done(n->item, n->text); break;
            case KLN_KEYDOWN:
                if (n->key == VK_DELETE)
                    delete_values();
                else if (n->key == VK_F2)
                    command(CM_RENAME);
                else if (n->key == VK_TAB)
                    SetFocus(tree);
                else if (n->key == VK_F3)
                    find_next();
                break;
            case KLN_RCLICK:
            case KLN_BGRCLICK: {
                HMENU pm = kit_menu_popup();
                if (nh->code == KLN_RCLICK) {
                    kit_menu_add(pm, CM_MODIFY, "&Modify");
                    kit_menu_sep(pm);
                    kit_menu_add(pm, CM_DELETE, "&Delete");
                    kit_menu_add(pm, CM_RENAME, "&Rename");
                } else {
                    HMENU nw = kit_menu_popup();
                    kit_menu_add(nw, CM_NEWKEY, "&Key");
                    kit_menu_sep(nw);
                    kit_menu_add(nw, CM_NEWSTR, "&String Value");
                    kit_menu_add(nw, CM_NEWBIN, "&Binary Value");
                    kit_menu_add(nw, CM_NEWDWORD, "&DWORD Value");
                    kit_menu_sub(pm, nw, "&New");
                }
                UINT id = kit_menu_track(pm, h, n->pt.x, n->pt.y);
                if (id)
                    command(id);
                break;
            }
            }
        }
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

static const kit_accel accels[] = { { 0, 0, 0, VK_F5, CM_REFRESH }, { 0, 0, 0, VK_F3, CM_FINDNEXT }, { 1, 0, 0, 'F', CM_FIND } };

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    kit_init(inst);
    R = kit_reg();
    if (!R) {
        kit_msgbox(NULL, "The registry is not available: ADVAPI32.DLL could not be loaded.\n\nRegistry Editor cannot run.",
                   APP, MB_OK | MB_ICONHAND);
        return 1;
    }
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    if (!wc.hIcon)
        wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "InfRegEdit";
    RegisterClassA(&wc);
    mainw = CreateWindowExA(0, "InfRegEdit", APP, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 70, 50, 700, 480, NULL, NULL, inst,
                            NULL);
    if (!mainw)
        return 1;
    tree = kittree_create(mainw, ID_TREE, 0);
    list = kitlist_create(mainw, ID_LIST, 0);
    kitlist_add_column(list, "Name", 170, FALSE);
    kitlist_add_column(list, "Type", 100, FALSE);
    kitlist_add_column(list, "Data", 600, FALSE);
    kitlist_set_view(list, KL_DETAILS);
    menubar = kit_menu_bar();
    HMENU rg = kit_menu_popup(), e = kit_menu_popup(), nw = kit_menu_popup(), v = kit_menu_popup(), hp = kit_menu_popup();
    kit_menu_add(rg, CM_IMPORT, "&Import Registry File...");
    kit_menu_add(rg, CM_EXPORT, "&Export Registry File...");
    kit_menu_sep(rg);
    kit_menu_add(rg, CM_EXIT, "E&xit");
    kit_menu_add(nw, CM_NEWKEY, "&Key");
    kit_menu_sep(nw);
    kit_menu_add(nw, CM_NEWSTR, "&String Value");
    kit_menu_add(nw, CM_NEWBIN, "&Binary Value");
    kit_menu_add(nw, CM_NEWDWORD, "&DWORD Value");
    kit_menu_add(e, CM_MODIFY, "&Modify\tEnter");
    kit_menu_sep(e);
    kit_menu_sub(e, nw, "&New");
    kit_menu_sep(e);
    kit_menu_add(e, CM_DELETE, "&Delete\tDel");
    kit_menu_add(e, CM_RENAME, "&Rename\tF2");
    kit_menu_sep(e);
    kit_menu_add(e, CM_COPYNAME, "&Copy Key Name");
    kit_menu_sep(e);
    kit_menu_add(e, CM_FIND, "&Find...\tCtrl+F");
    kit_menu_add(e, CM_FINDNEXT, "Find Ne&xt\tF3");
    kit_menu_add(v, CM_REFRESH, "&Refresh\tF5");
    kit_menu_add(hp, CM_ABOUT, "&About Registry Editor");
    kit_menu_sub(menubar, rg, "&Registry");
    kit_menu_sub(menubar, e, "&Edit");
    kit_menu_sub(menubar, v, "&View");
    kit_menu_sub(menubar, hp, "&Help");
    kit_menu_set(mainw, menubar);
    layout();
    build_tree();
    ShowWindow(mainw, show);
    UpdateWindow(mainw);
    SetFocus(tree);
    fill_values();
    char p[MAX_PATH];
    const char *c = cmd;
    while (*c == ' ')
        c++;
    int k = 0;
    BOOL silent = FALSE;
    if ((c[0] == '/' || c[0] == '-') && (c[1] == 's' || c[1] == 'S') && c[2] == ' ') {
        silent = TRUE;
        c += 3;
        while (*c == ' ')
            c++;
    }
    if (*c == '"') {
        c++;
        while (*c && *c != '"' && k < MAX_PATH - 1)
            p[k++] = *c++;
    } else
        while (*c && k < MAX_PATH - 1)
            p[k++] = *c++;
    p[k] = 0;
    while (k && p[k - 1] == ' ')
        p[--k] = 0;
    if (p[0]) {
        char m[MAX_PATH + 100];
        kit_fmt(m, sizeof m, "Are you sure you want to add the information in %s to the registry?", p);
        if (silent || kit_msgbox(mainw, m, APP, MB_YESNO | MB_ICONQUESTION) == IDYES)
            do_import(p);
    }
    return kit_run(mainw, accels, KIT_ARRAY(accels));
}
