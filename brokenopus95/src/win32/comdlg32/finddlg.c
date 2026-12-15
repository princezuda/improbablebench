/* Find and Replace: modeless dialogs that report to their owner.
 *
 * The dialog never searches anything itself. Each button press copies the
 * dialog's state into the caller's FINDREPLACE (which must stay alive while
 * the dialog is up) and sends the registered FINDMSGSTRING message to
 * hwndOwner with a pointer to it; the owner does the finding. The owner's
 * message loop has to route keyboard input through IsDialogMessage, exactly
 * as with the original. */
#include "cdlg.h"

typedef struct {
    FINDREPLACEA *a;       /* exactly one of these is the caller's structure */
    FINDREPLACEW *w;
    BOOL replace;
    UINT msg;
    LPFRHOOKPROC hook;
    HWND dlg;
} FR;

static const char frprop[] = "CD32FindReplace";

static DWORD *flags_of(FR *f) { return f->w ? &f->w->Flags : &f->a->Flags; }
static HWND owner_of(FR *f) { return f->w ? f->w->hwndOwner : f->a->hwndOwner; }
static LPARAM struct_of(FR *f) { return f->w ? (LPARAM)f->w : (LPARAM)f->a; }

static BOOL text_empty(HWND dlg, int id) { return GetWindowTextLengthA(GetDlgItem(dlg, id)) == 0; }

static void enable_buttons(FR *f)
{
    BOOL any = !text_empty(f->dlg, edt1);
    EnableWindow(GetDlgItem(f->dlg, IDOK), any);
    if (f->replace) {
        EnableWindow(GetDlgItem(f->dlg, psh1), any);
        EnableWindow(GetDlgItem(f->dlg, psh2), any);
    }
}

/* copy the dialog's state into the caller's structure and tell the owner */
static void report(FR *f, DWORD what)
{
    HWND dlg = f->dlg;
    DWORD *fl = flags_of(f);
    *fl &= ~(FR_FINDNEXT | FR_REPLACE | FR_REPLACEALL | FR_DIALOGTERM | FR_WHOLEWORD | FR_MATCHCASE | FR_DOWN);
    if (what != FR_DIALOGTERM) {
        if (IsDlgButtonChecked(dlg, chx1) == BST_CHECKED)
            *fl |= FR_WHOLEWORD;
        if (IsDlgButtonChecked(dlg, chx2) == BST_CHECKED)
            *fl |= FR_MATCHCASE;
        /* Replace has no direction and always searches down */
        if (f->replace || !GetDlgItem(dlg, rad1) || IsDlgButtonChecked(dlg, rad1) != BST_CHECKED)
            *fl |= FR_DOWN;
        if (f->w) {
            if (f->w->lpstrFindWhat && f->w->wFindWhatLen)
                GetDlgItemTextW(dlg, edt1, f->w->lpstrFindWhat, f->w->wFindWhatLen);
            if (f->replace && f->w->lpstrReplaceWith && f->w->wReplaceWithLen)
                GetDlgItemTextW(dlg, edt2, f->w->lpstrReplaceWith, f->w->wReplaceWithLen);
        } else {
            if (f->a->lpstrFindWhat && f->a->wFindWhatLen)
                GetDlgItemTextA(dlg, edt1, f->a->lpstrFindWhat, f->a->wFindWhatLen);
            if (f->replace && f->a->lpstrReplaceWith && f->a->wReplaceWithLen)
                GetDlgItemTextA(dlg, edt2, f->a->lpstrReplaceWith, f->a->wReplaceWithLen);
        }
    }
    *fl |= what;
    HWND owner = owner_of(f);
    if (IsWindow(owner))
        SendMessageA(owner, f->msg, 0, struct_of(f));
}

static void hide_or_disable(HWND dlg, int id, DWORD fl, DWORD hide, DWORD no)
{
    HWND c = GetDlgItem(dlg, id);
    if (!c)
        return;
    if (fl & hide)
        ShowWindow(c, SW_HIDE);
    else if (fl & no)
        EnableWindow(c, FALSE);
}

static void init_dialog(FR *f)
{
    HWND dlg = f->dlg;
    DWORD fl = *flags_of(f);
    if (f->w) {
        if (f->w->lpstrFindWhat)
            SetDlgItemTextW(dlg, edt1, f->w->lpstrFindWhat);
        SendDlgItemMessageA(dlg, edt1, EM_LIMITTEXT, f->w->wFindWhatLen ? f->w->wFindWhatLen - 1 : 0, 0);
        if (f->replace) {
            if (f->w->lpstrReplaceWith)
                SetDlgItemTextW(dlg, edt2, f->w->lpstrReplaceWith);
            SendDlgItemMessageA(dlg, edt2, EM_LIMITTEXT, f->w->wReplaceWithLen ? f->w->wReplaceWithLen - 1 : 0, 0);
        }
    } else {
        if (f->a->lpstrFindWhat)
            SetDlgItemTextA(dlg, edt1, f->a->lpstrFindWhat);
        SendDlgItemMessageA(dlg, edt1, EM_LIMITTEXT, f->a->wFindWhatLen ? f->a->wFindWhatLen - 1 : 0, 0);
        if (f->replace) {
            if (f->a->lpstrReplaceWith)
                SetDlgItemTextA(dlg, edt2, f->a->lpstrReplaceWith);
            SendDlgItemMessageA(dlg, edt2, EM_LIMITTEXT, f->a->wReplaceWithLen ? f->a->wReplaceWithLen - 1 : 0, 0);
        }
    }
    CheckDlgButton(dlg, chx1, (fl & FR_WHOLEWORD) ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dlg, chx2, (fl & FR_MATCHCASE) ? BST_CHECKED : BST_UNCHECKED);
    hide_or_disable(dlg, chx1, fl, FR_HIDEWHOLEWORD, FR_NOWHOLEWORD);
    hide_or_disable(dlg, chx2, fl, FR_HIDEMATCHCASE, FR_NOMATCHCASE);
    if (!f->replace) {
        CheckRadioButton(dlg, rad1, rad2, (fl & FR_DOWN) ? rad2 : rad1);
        hide_or_disable(dlg, grp1, fl, FR_HIDEUPDOWN, FR_NOUPDOWN);
        hide_or_disable(dlg, rad1, fl, FR_HIDEUPDOWN, FR_NOUPDOWN);
        hide_or_disable(dlg, rad2, fl, FR_HIDEUPDOWN, FR_NOUPDOWN);
    }
    if (!(fl & FR_SHOWHELP) && GetDlgItem(dlg, pshHelp))
        ShowWindow(GetDlgItem(dlg, pshHelp), SW_HIDE);
    enable_buttons(f);
    SendDlgItemMessageA(dlg, edt1, EM_SETSEL, 0, -1);
}

static INT_PTR CALLBACK find_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    FR *f = GetPropA(dlg, frprop);
    if (msg == WM_INITDIALOG) {
        f = (FR *)lp;
        f->dlg = dlg;
        SetPropA(dlg, frprop, f);
        init_dialog(f);
        cd_center(dlg, owner_of(f));
        if (f->hook)
            return f->hook(dlg, msg, wp, struct_of(f));
        SetFocus(GetDlgItem(dlg, edt1));
        return FALSE;
    }
    if (!f)
        return FALSE;
    if (f->hook && msg != WM_NCDESTROY) {
        INT_PTR r = f->hook(dlg, msg, wp, lp);
        if (r)
            return r;
    }
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDOK:
            if (!text_empty(dlg, edt1))
                report(f, FR_FINDNEXT);
            return TRUE;
        case psh1:
            if (f->replace && !text_empty(dlg, edt1))
                report(f, FR_REPLACE);
            return TRUE;
        case psh2:
            if (f->replace && !text_empty(dlg, edt1))
                report(f, FR_REPLACEALL);
            return TRUE;
        case IDCANCEL:
            report(f, FR_DIALOGTERM);
            DestroyWindow(dlg);
            return TRUE;
        case pshHelp: {
            HWND owner = owner_of(f);
            if (IsWindow(owner))
                SendMessageA(owner, RegisterWindowMessageA(HELPMSGSTRINGA), (WPARAM)dlg, struct_of(f));
            return TRUE;
        }
        case edt1:
            if (HIWORD(wp) == EN_CHANGE)
                enable_buttons(f);
            return TRUE;
        }
        break;
    case WM_CLOSE:
        SendMessageA(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), (LPARAM)GetDlgItem(dlg, IDCANCEL));
        return TRUE;
    case WM_NCDESTROY:
        RemovePropA(dlg, frprop);
        CD_FREE(f);
        return FALSE;
    }
    return FALSE;
}

static const DLGTEMPLATE *build_find(DLGT *t)
{
    dt_begin(t, WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_3DLOOK, 236, 62, "Find");
    dt_item(t, WS_VISIBLE, 0, 4, 8, 42, 8, stc1, DT_STATIC, "Fi&nd what:");
    dt_item(t, WS_VISIBLE | WS_BORDER | WS_TABSTOP | WS_GROUP | ES_AUTOHSCROLL, 0, 47, 7, 128, 12, edt1, DT_EDIT, "");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_GROUP | BS_AUTOCHECKBOX, 0, 4, 26, 100, 12, chx1, DT_BUTTON,
            "Match &whole word only");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 4, 42, 64, 12, chx2, DT_BUTTON, "Match &case");
    dt_item(t, WS_VISIBLE | BS_GROUPBOX | WS_GROUP, 0, 107, 26, 68, 28, grp1, DT_BUTTON, "Direction");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_GROUP | BS_AUTORADIOBUTTON, 0, 111, 38, 25, 12, rad1, DT_BUTTON, "&Up");
    dt_item(t, WS_VISIBLE | BS_AUTORADIOBUTTON, 0, 138, 38, 35, 12, rad2, DT_BUTTON, "&Down");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_GROUP | BS_DEFPUSHBUTTON, 0, 182, 5, 50, 14, IDOK, DT_BUTTON, "&Find Next");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 182, 23, 50, 14, IDCANCEL, DT_BUTTON, "Cancel");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 182, 45, 50, 14, pshHelp, DT_BUTTON, "&Help");
    return dt_get(t);
}

static const DLGTEMPLATE *build_replace(DLGT *t)
{
    dt_begin(t, WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_3DLOOK, 230, 94, "Replace");
    dt_item(t, WS_VISIBLE, 0, 4, 9, 48, 8, stc1, DT_STATIC, "Fi&nd what:");
    dt_item(t, WS_VISIBLE | WS_BORDER | WS_TABSTOP | WS_GROUP | ES_AUTOHSCROLL, 0, 54, 7, 114, 12, edt1, DT_EDIT, "");
    dt_item(t, WS_VISIBLE, 0, 4, 26, 48, 8, stc2, DT_STATIC, "Re&place with:");
    dt_item(t, WS_VISIBLE | WS_BORDER | WS_TABSTOP | WS_GROUP | ES_AUTOHSCROLL, 0, 54, 24, 114, 12, edt2, DT_EDIT, "");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_GROUP | BS_AUTOCHECKBOX, 0, 5, 46, 104, 12, chx1, DT_BUTTON,
            "Match &whole word only");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 5, 62, 59, 12, chx2, DT_BUTTON, "Match &case");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_GROUP | BS_DEFPUSHBUTTON, 0, 174, 4, 50, 14, IDOK, DT_BUTTON, "&Find Next");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 174, 21, 50, 14, psh1, DT_BUTTON, "&Replace");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 174, 38, 50, 14, psh2, DT_BUTTON, "Replace &All");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 174, 55, 50, 14, IDCANCEL, DT_BUTTON, "Cancel");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 174, 75, 50, 14, pshHelp, DT_BUTTON, "&Help");
    return dt_get(t);
}

/* the fields both structures share, read through whichever the caller passed */
typedef struct {
    DWORD size, flags;
    HWND owner;
    HINSTANCE inst;
    const void *find, *repl;
    WORD find_len, repl_len;
    LPFRHOOKPROC hook;
    LPCSTR tmpl;
} FRARGS;

static HWND find_replace(FINDREPLACEA *a, FINDREPLACEW *w, BOOL replace)
{
    cd_set_error(0);
    FRARGS x;
    if (!a && !w) {
        cd_set_error(CDERR_INITIALIZATION);
        return NULL;
    }
    if (w) {
        x.size = w->lStructSize;
        x.flags = w->Flags;
        x.owner = w->hwndOwner;
        x.inst = w->hInstance;
        x.find = w->lpstrFindWhat;
        x.repl = w->lpstrReplaceWith;
        x.find_len = w->wFindWhatLen;
        x.repl_len = w->wReplaceWithLen;
        x.hook = w->lpfnHook;
        x.tmpl = (LPCSTR)w->lpTemplateName;
    } else {
        x.size = a->lStructSize;
        x.flags = a->Flags;
        x.owner = a->hwndOwner;
        x.inst = a->hInstance;
        x.find = a->lpstrFindWhat;
        x.repl = a->lpstrReplaceWith;
        x.find_len = a->wFindWhatLen;
        x.repl_len = a->wReplaceWithLen;
        x.hook = a->lpfnHook;
        x.tmpl = a->lpTemplateName;
    }
    if (x.size != (w ? sizeof(FINDREPLACEW) : sizeof(FINDREPLACEA))) {
        cd_set_error(CDERR_STRUCTSIZE);
        return NULL;
    }
    /* the owner receives every report, so it must exist */
    if (!x.owner || !IsWindow(x.owner)) {
        cd_set_error(CDERR_DIALOGFAILURE);
        return NULL;
    }
    if (!x.find || (replace && !x.repl)) {
        cd_set_error(CDERR_INITIALIZATION);
        return NULL;
    }
    if (x.find_len < 1 || (replace && x.repl_len < 1)) {
        cd_set_error(FRERR_BUFFERLENGTHZERO);
        return NULL;
    }
    if ((x.flags & FR_ENABLEHOOK) && !x.hook) {
        cd_set_error(CDERR_NOHOOK);
        return NULL;
    }
    FR *f = CD_ALLOC(sizeof *f);
    if (!f) {
        cd_set_error(CDERR_MEMALLOCFAILURE);
        return NULL;
    }
    f->a = w ? NULL : a;
    f->w = w;
    f->replace = replace;
    f->msg = RegisterWindowMessageA(FINDMSGSTRINGA);
    f->hook = (x.flags & FR_ENABLEHOOK) ? x.hook : NULL;
    DLGT t;
    memset(&t, 0, sizeof t);
    const DLGTEMPLATE *tmpl;
    HINSTANCE ti = cd_inst;
    if (x.flags & (FR_ENABLETEMPLATE | FR_ENABLETEMPLATEHANDLE)) {
        tmpl = cd_app_template(x.inst, x.tmpl, (x.flags & FR_ENABLETEMPLATEHANDLE) != 0, w != NULL);
        ti = x.inst;
    } else
        tmpl = replace ? build_replace(&t) : build_find(&t);
    HWND dlg = tmpl ? CreateDialogIndirectParamA(ti, tmpl, x.owner, find_proc, (LPARAM)f) : NULL;
    dt_free(&t);
    if (!dlg) {
        /* WM_NCDESTROY frees the state once the window existed at all */
        if (!CommDlgExtendedError())
            cd_set_error(CDERR_DIALOGFAILURE);
        return NULL;
    }
    ShowWindow(dlg, SW_SHOW);
    return dlg;
}

HWND WINAPI FindTextA(LPFINDREPLACEA fr) { return find_replace(fr, NULL, FALSE); }
HWND WINAPI FindTextW(LPFINDREPLACEW fr) { return find_replace(NULL, fr, FALSE); }
HWND WINAPI ReplaceTextA(LPFINDREPLACEA fr) { return find_replace(fr, NULL, TRUE); }
HWND WINAPI ReplaceTextW(LPFINDREPLACEW fr) { return find_replace(NULL, fr, TRUE); }
