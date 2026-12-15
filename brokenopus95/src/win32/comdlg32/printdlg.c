/* Print and Page Setup.
 *
 * Infinity 95 has no print spooler and therefore no printers, so both dialogs
 * end the same way: after the structure has been checked the way the original
 * checks it, the user is told there is nothing to print to (unless the caller
 * asked for silence) and the call fails with PDERR_NODEFAULTPRN, which every
 * Win32 application already handles because a machine with no printer
 * installed was always possible. */
#include "cdlg.h"

static const char no_printers[] =
    "No printers are installed. To install a printer, open the Printers folder\n"
    "and double-click the Add Printer icon.";

static void tell(HWND owner, const char *title)
{
    MessageBoxA(cd_owner_ok(owner) ? owner : NULL, no_printers, title, MB_OK | MB_ICONEXCLAMATION);
}

/* the checks PrintDlg makes before it looks for a printer */
static BOOL print_checks(DWORD size, DWORD want, DWORD flags, HWND owner, HGLOBAL devmode, HGLOBAL devnames,
                         void *print_hook, void *setup_hook)
{
    if (size != want) {
        cd_set_error(CDERR_STRUCTSIZE);
        return FALSE;
    }
    if (!cd_owner_ok(owner)) {
        cd_set_error(CDERR_DIALOGFAILURE);
        return FALSE;
    }
    if ((flags & PD_ENABLEPRINTHOOK) && !print_hook) {
        cd_set_error(CDERR_NOHOOK);
        return FALSE;
    }
    if ((flags & PD_ENABLESETUPHOOK) && !setup_hook) {
        cd_set_error(CDERR_NOHOOK);
        return FALSE;
    }
    /* "return the default" is only meaningful when nothing was handed in */
    if ((flags & PD_RETURNDEFAULT) && (devmode || devnames)) {
        cd_set_error(PDERR_RETDEFFAILURE);
        return FALSE;
    }
    return TRUE;
}

static BOOL no_printer(DWORD flags, HWND owner, const char *title)
{
    if (!(flags & (PD_RETURNDEFAULT | PD_NOWARNING)))
        tell(owner, title);
    cd_set_error(PDERR_NODEFAULTPRN);
    return FALSE;
}

BOOL WINAPI PrintDlgA(LPPRINTDLGA pd)
{
    cd_set_error(0);
    if (!pd) {
        cd_set_error(CDERR_INITIALIZATION);
        return FALSE;
    }
    if (!print_checks(pd->lStructSize, sizeof(PRINTDLGA), pd->Flags, pd->hwndOwner, pd->hDevMode, pd->hDevNames,
                      (void *)pd->lpfnPrintHook, (void *)pd->lpfnSetupHook))
        return FALSE;
    pd->hDC = NULL;
    return no_printer(pd->Flags, pd->hwndOwner, (pd->Flags & PD_PRINTSETUP) ? "Print Setup" : "Print");
}

BOOL WINAPI PrintDlgW(LPPRINTDLGW pd)
{
    cd_set_error(0);
    if (!pd) {
        cd_set_error(CDERR_INITIALIZATION);
        return FALSE;
    }
    if (!print_checks(pd->lStructSize, sizeof(PRINTDLGW), pd->Flags, pd->hwndOwner, pd->hDevMode, pd->hDevNames,
                      (void *)pd->lpfnPrintHook, (void *)pd->lpfnSetupHook))
        return FALSE;
    pd->hDC = NULL;
    return no_printer(pd->Flags, pd->hwndOwner, (pd->Flags & PD_PRINTSETUP) ? "Print Setup" : "Print");
}

static BOOL setup_checks(DWORD size, DWORD want, DWORD flags, HWND owner, HGLOBAL devmode, HGLOBAL devnames,
                         void *hook, void *paint_hook)
{
    if (size != want) {
        cd_set_error(CDERR_STRUCTSIZE);
        return FALSE;
    }
    if (!cd_owner_ok(owner)) {
        cd_set_error(CDERR_DIALOGFAILURE);
        return FALSE;
    }
    if (((flags & PSD_ENABLEPAGESETUPHOOK) && !hook) || ((flags & PSD_ENABLEPAGEPAINTHOOK) && !paint_hook)) {
        cd_set_error(CDERR_NOHOOK);
        return FALSE;
    }
    if ((flags & PSD_RETURNDEFAULT) && (devmode || devnames)) {
        cd_set_error(PDERR_RETDEFFAILURE);
        return FALSE;
    }
    return TRUE;
}

static BOOL no_setup_printer(DWORD flags, HWND owner)
{
    if (!(flags & (PSD_RETURNDEFAULT | PSD_NOWARNING)))
        tell(owner, "Page Setup");
    cd_set_error(PDERR_NODEFAULTPRN);
    return FALSE;
}

BOOL WINAPI PageSetupDlgA(LPPAGESETUPDLGA ps)
{
    cd_set_error(0);
    if (!ps) {
        cd_set_error(CDERR_INITIALIZATION);
        return FALSE;
    }
    if (!setup_checks(ps->lStructSize, sizeof(PAGESETUPDLGA), ps->Flags, ps->hwndOwner, ps->hDevMode, ps->hDevNames,
                      (void *)ps->lpfnPageSetupHook, (void *)ps->lpfnPagePaintHook))
        return FALSE;
    return no_setup_printer(ps->Flags, ps->hwndOwner);
}

BOOL WINAPI PageSetupDlgW(LPPAGESETUPDLGW ps)
{
    cd_set_error(0);
    if (!ps) {
        cd_set_error(CDERR_INITIALIZATION);
        return FALSE;
    }
    if (!setup_checks(ps->lStructSize, sizeof(PAGESETUPDLGW), ps->Flags, ps->hwndOwner, ps->hDevMode, ps->hDevNames,
                      (void *)ps->lpfnPageSetupHook, (void *)ps->lpfnPagePaintHook))
        return FALSE;
    return no_setup_printer(ps->Flags, ps->hwndOwner);
}
