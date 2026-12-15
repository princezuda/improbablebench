/* Registration of the built-in window classes. */
#include "user.h"

ATOM user_register_system_class(const char *name, UINT style, WNDPROC proc, int cbwnd, HCURSOR cur, HBRUSH bg);
LRESULT WINAPI SwitchWndProcA(HWND, UINT, WPARAM, LPARAM);

void controls_register(void)
{
    HCURSOR arrow = LoadCursorA(NULL, (LPCSTR)IDC_ARROW), ibeam = LoadCursorA(NULL, (LPCSTR)IDC_IBEAM);
    user_register_system_class("Button", CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, ButtonWndProcA, CTL_EXTRA, arrow, NULL);
    user_register_system_class("Static", CS_DBLCLKS, StaticWndProcA, CTL_EXTRA, arrow, NULL);
    user_register_system_class("Edit", CS_DBLCLKS, EditWndProcA, CTL_EXTRA, ibeam, NULL);
    user_register_system_class("ListBox", CS_DBLCLKS, ListBoxWndProcA, CTL_EXTRA, arrow, NULL);
    user_register_system_class("ComboBox", CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, ComboBoxWndProcA, CTL_EXTRA, arrow,
                               NULL);
    user_register_system_class("ComboLBox", CS_DBLCLKS | CS_SAVEBITS, ComboLBoxWndProcA, CTL_EXTRA, arrow, NULL);
    user_register_system_class("ScrollBar", CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, ScrollBarWndProcA, CTL_EXTRA, arrow,
                               NULL);
    user_register_system_class("MDIClient", 0, MDIClientWndProcA, CTL_EXTRA, arrow, (HBRUSH)(COLOR_APPWORKSPACE + 1));
    user_register_system_class("#32768", CS_DBLCLKS | CS_SAVEBITS, MenuWndProcA, CTL_EXTRA, arrow, NULL);
    user_register_system_class("#32770", CS_DBLCLKS | CS_SAVEBITS, DialogWndProcA, DLGWINDOWEXTRA, arrow, NULL);
    user_register_system_class("#32771", CS_SAVEBITS, SwitchWndProcA, CTL_EXTRA, arrow, NULL);
}
