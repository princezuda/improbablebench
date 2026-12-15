/* CTL3D32.DLL: the Windows 3.1 "3-D controls" library. Infinity 95 draws
 * every control in 3-D already, so registration and subclassing succeed
 * without changing anything and the colour hooks leave painting to USER. */
#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return TRUE; }

BOOL WINAPI Ctl3dRegister(HINSTANCE inst) { return TRUE; }
BOOL WINAPI Ctl3dUnregister(HINSTANCE inst) { return TRUE; }
BOOL WINAPI Ctl3dAutoSubclass(HINSTANCE inst) { return TRUE; }
BOOL WINAPI Ctl3dAutoSubclassEx(HINSTANCE inst, DWORD flags) { return TRUE; }
BOOL WINAPI Ctl3dUnAutoSubclass(void) { return TRUE; }
BOOL WINAPI Ctl3dIsAutoSubclass(void) { return TRUE; }
BOOL WINAPI Ctl3dSubclassDlg(HWND dlg, WORD flags) { return TRUE; }
BOOL WINAPI Ctl3dSubclassDlgEx(HWND dlg, DWORD flags) { return TRUE; }
BOOL WINAPI Ctl3dSubclassCtl(HWND ctl) { return TRUE; }
BOOL WINAPI Ctl3dSubclassCtlEx(HWND ctl, int type) { return TRUE; }
BOOL WINAPI Ctl3dUnsubclassCtl(HWND ctl) { return TRUE; }
BOOL WINAPI Ctl3dEnabled(void) { return TRUE; }
BOOL WINAPI Ctl3dColorChange(void) { return TRUE; }
BOOL WINAPI Ctl3dSetStyle(HANDLE inst, LPSTR name, WORD style) { return TRUE; }
WORD WINAPI Ctl3dGetVer(void) { return 0x0231; }
void WINAPI Ctl3dWinIniChange(void) {}
BOOL WINAPI Ctl3dRegisterCallbacks(HINSTANCE inst, void *cb) { return TRUE; }

/* returning NULL lets the dialog take USER's default colours */
HBRUSH WINAPI Ctl3dCtlColor(HDC dc, LONG h) { return NULL; }
HBRUSH WINAPI Ctl3dCtlColorEx(UINT msg, WPARAM wp, LPARAM lp) { return NULL; }
LONG WINAPI Ctl3dDlgFramePaint(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcA(h, msg, wp, lp); }
LONG WINAPI ComboWndProc3d(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcA(h, msg, wp, lp); }
LONG WINAPI BtnWndProc3d(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcA(h, msg, wp, lp); }
LONG WINAPI StaticWndProc3d(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcA(h, msg, wp, lp); }
LONG WINAPI EditWndProc3d(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcA(h, msg, wp, lp); }
LONG WINAPI ListWndProc3d(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcA(h, msg, wp, lp); }
LONG WINAPI Ctl3dDlgProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcA(h, msg, wp, lp); }
