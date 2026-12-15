/* Infinity 95 shell contracts: what SHELL32.DLL (any process) sends to the
 * shell (Explorer-equivalent) process, and what it expects of it.
 *
 * TRAY ICONS (Shell_NotifyIconA/W)
 *   SHELL32 finds the tray window with FindWindowA(INFSHELL_TRAY_CLASS, NULL)
 *   and sends it
 *       SendMessageA(tray, WM_COPYDATA, (WPARAM)sender_hwnd_or_0, (LPARAM)&cds)
 *   where cds.dwData == INFSHELL_COPYDATA_TRAY ('INSI'), cds.cbData ==
 *   sizeof(INFTRAYDATA) and cds.lpData points to an INFTRAYDATA (USER32
 *   copies WM_COPYDATA payloads across processes). The tray replies TRUE
 *   when the operation succeeded; that becomes Shell_NotifyIcon's result.
 *   No tray window -> Shell_NotifyIcon returns FALSE, as on Windows with no
 *   Explorer running.
 *
 *   The tray owns the icon list keyed by (hWnd, uID). On mouse activity over
 *   an icon it posts uCallbackMessage to hWnd with wParam = uID and
 *   lParam = the mouse message (WM_LBUTTONDOWN, WM_RBUTTONUP, WM_MOUSEMOVE...),
 *   exactly the Windows 95 contract. When the owner window no longer exists
 *   (IsWindow fails) the tray drops its icons.
 *   hIcon is a USER32 icon handle; icons live in USER32's shared table, so the
 *   value is valid in the shell process. The tray should CopyIcon() it if it
 *   wants to keep it after the owner destroys the original.
 *
 * APPBARS (SHAppBarMessage)
 *   ABM_GETTASKBARPOS / ABM_GETSTATE / ABM_GETAUTOHIDEBAR are answered inside
 *   SHELL32 from the tray window's rectangle (bottom 28 px of the primary
 *   screen when there is no tray). Every other ABM_* message is forwarded
 *   with WM_COPYDATA, dwData == INFSHELL_COPYDATA_APPBAR ('INSB'), payload
 *   INFAPPBARDATA; the reply is the SHAppBarMessage return value. WM_COPYDATA
 *   is one-way (USER32 does not copy the payload back), so for ABM_QUERYPOS
 *   and ABM_SETPOS the shell only returns TRUE/FALSE and SHELL32 itself clips
 *   the caller's rectangle so it does not overlap the taskbar.
 *
 * DOCUMENT HANDLERS used by ShellExecute when the registry has no association
 *   .txt .log .ini .inf .diz        C:\INFINITY\JOTTER.EXE "<file>"
 *   .bmp .png .jpg .jpeg .gif .pcx  C:\INFINITY\DOODLE.EXE "<file>"
 *   .bas                            C:\INFINITY\QBASIC\QBASIC.EXE /RUN "<file>"
 *   .htm .html, http: https: ftp:   C:\INFINITY\WEB.EXE "<file or URL>"
 *   folders (open)                  C:\INFINITY\FILES.EXE "<folder>"
 *   folders (explore)               C:\INFINITY\FILES.EXE /E "<folder>"
 *   (paths are relative to the Windows directory, C:\INFINITY)
 *
 * DRAG AND DROP of files (WM_DROPFILES): the standard DROPFILES layout from
 *   <shlobj.h> in a GMEM_MOVEABLE|GMEM_SHARE global handle (pFiles = offset of
 *   the double-NUL-terminated list, fWide selects the character size); the
 *   shell posts WM_DROPFILES(hDrop) to windows with WS_EX_ACCEPTFILES and the
 *   receiver calls DragQueryFile/DragFinish.
 */
#ifndef INFSHELL_H
#define INFSHELL_H
#include <windows.h>

#define INFSHELL_TRAY_CLASS "Shell_TrayWnd"
/* INFSHELL.EXE's taskbar, tried when no Shell_TrayWnd exists */
#define INFSHELL_TRAY_CLASS_ALT "InfShellTaskbar"
#define INFSHELL_COPYDATA_TRAY 0x49534E49u   /* 'INSI' */
#define INFSHELL_COPYDATA_APPBAR 0x42534E49u /* 'INSB' */
#define INFSHELL_TASKBAR_HEIGHT 28

#pragma pack(push, 4)
typedef struct INFTRAYDATA {
    DWORD cbSize;           /* sizeof(INFTRAYDATA) */
    DWORD dwMessage;        /* NIM_ADD 0, NIM_MODIFY 1, NIM_DELETE 2, NIM_SETFOCUS 3, NIM_SETVERSION 4 */
    DWORD hWnd;             /* owner window that receives callbacks */
    DWORD uID;              /* owner-defined identifier */
    DWORD uFlags;           /* NIF_MESSAGE 1 | NIF_ICON 2 | NIF_TIP 4 | NIF_STATE 8 | NIF_INFO 0x10 */
    DWORD uCallbackMessage; /* valid with NIF_MESSAGE */
    DWORD hIcon;            /* valid with NIF_ICON; USER32 shared icon handle */
    DWORD dwState;          /* valid with NIF_STATE (NIS_HIDDEN 1, NIS_SHAREDICON 2) */
    DWORD dwStateMask;
    DWORD dwInfoFlags;      /* valid with NIF_INFO (balloon): NIIF_* */
    DWORD uTimeoutOrVersion;
    DWORD dwProcessId;      /* sender */
    WCHAR szTip[128];       /* valid with NIF_TIP; always Unicode and NUL-terminated */
    WCHAR szInfo[256];      /* balloon text (NIF_INFO) */
    WCHAR szInfoTitle[64];  /* balloon title (NIF_INFO) */
} INFTRAYDATA;

typedef struct INFAPPBARDATA {
    DWORD cbSize;           /* sizeof(INFAPPBARDATA) */
    DWORD dwMessage;        /* ABM_* */
    DWORD hWnd;
    DWORD uCallbackMessage;
    DWORD uEdge;            /* ABE_LEFT 0, ABE_TOP 1, ABE_RIGHT 2, ABE_BOTTOM 3 */
    RECT rc;
    LONG lParam;
    DWORD dwProcessId;
} INFAPPBARDATA;
#pragma pack(pop)

#endif
