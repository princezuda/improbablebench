/* SHELL32 internal definitions. */
#ifndef SH_H
#define SH_H
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include "latereg.h"
#include "infshell.h"

extern HINSTANCE sh_inst;

/* the Str and Path helpers compiled from win32/shlwapi/shl_t.h (shlcore.c) */
LPSTR WINAPI PathFindFileNameA(LPCSTR p);
LPSTR WINAPI PathFindExtensionA(LPCSTR p);
BOOL WINAPI PathFileExistsA(LPCSTR p);
BOOL WINAPI PathIsDirectoryA(LPCSTR p);
BOOL WINAPI PathAppendA(LPSTR p, LPCSTR more);
LPSTR WINAPI PathCombineA(LPSTR out, LPCSTR dir, LPCSTR file);
BOOL WINAPI PathRemoveFileSpecA(LPSTR p);
LPSTR WINAPI PathAddBackslashA(LPSTR p);
LPSTR WINAPI PathRemoveBackslashA(LPSTR p);
BOOL WINAPI PathIsRootA(LPCSTR p);
BOOL WINAPI PathIsRelativeA(LPCSTR p);
BOOL WINAPI PathMatchSpecA(LPCSTR f, LPCSTR spec);
BOOL WINAPI PathCanonicalizeA(LPSTR out, LPCSTR in);
LPSTR WINAPI PathGetArgsA(LPCSTR p);
void WINAPI PathUnquoteSpacesA(LPSTR p);
void WINAPI PathQuoteSpacesA(LPSTR p);
BOOL WINAPI PathIsURLA(LPCSTR p);
LPSTR WINAPI StrChrA(LPCSTR s, UINT c);
LPSTR WINAPI StrRChrA(LPCSTR s, LPCSTR end, UINT c);
int WINAPI StrCmpIA(LPCSTR a, LPCSTR b);
int WINAPI StrCmpNIA(LPCSTR a, LPCSTR b, int n);
LPSTR WINAPI StrCpyNA(LPSTR d, LPCSTR s, int n);
LPSTR WINAPI StrStrIA(LPCSTR s, LPCSTR f);
int WINAPI wvnsprintfA(LPSTR out, int n, LPCSTR fmt, va_list ap);

/* main.c */
void sh_log(const char *fmt, ...);
int sh_fmt(char *out, int n, const char *fmt, ...);
char *sh_w2a(LPCWSTR w, char *buf, int n);          /* NULL in, NULL out */
void sh_a2w(LPCSTR a, LPWSTR w, int n);
char *sh_w2a_alloc(LPCWSTR w);
void sh_free(void *p);
void *sh_alloc(DWORD n);
void *sh_zalloc(DWORD n);
extern IMalloc sh_malloc;

/* pidl.c */
LPITEMIDLIST pidl_from_path(LPCSTR path);
BOOL pidl_to_path(LPCITEMIDLIST pidl, LPSTR out);
LPITEMIDLIST pidl_virtual(int csidl);
int pidl_virtual_kind(LPCITEMIDLIST pidl);           /* CSIDL of a virtual root item or -1 */
UINT pidl_size(LPCITEMIDLIST pidl);
HRESULT desktop_folder_create(LPCITEMIDLIST abs, REFIID riid, void **out);

/* folders.c */
BOOL folder_path(int csidl, LPSTR out, BOOL create);
BOOL sh_mkdir_tree(LPCSTR path);

/* exec.c */
BOOL assoc_command(LPCSTR file, LPCSTR verb, LPSTR cmd, int n, LPSTR progid, int np);
BOOL assoc_progid(LPCSTR ext, LPSTR progid, int n);
BOOL assoc_type_name(LPCSTR path, DWORD attrs, LPSTR out, int n);
BOOL is_exe_ext(LPCSTR ext);

/* icons.c */
HICON icon_from_file(LPCSTR file, int index, int size);
int icon_count_in_file(LPCSTR file);
BOOL icon_location_for(LPCSTR path, DWORD attrs, BOOL open, LPSTR file, int *index);
int sysimage_index(LPCSTR file, int index);
HIMAGELIST sysimage_list(BOOL small);
HICON shell_icon(int index, int size);                /* one of SHELL32's own icons */

/* the numbered SHELL32 icons (the order Windows 95 programs expect) */
enum {
    SI_DOC_UNKNOWN = 0, SI_DOC = 1, SI_APP = 2, SI_FOLDER = 3, SI_FOLDER_OPEN = 4, SI_FLOPPY525 = 5,
    SI_FLOPPY = 6, SI_REMOVABLE = 7, SI_DRIVE = 8, SI_NETDRIVE = 9, SI_NETDRIVE_OFF = 10, SI_CDROM = 11,
    SI_RAMDRIVE = 12, SI_NETWORK = 13, SI_GLOBE = 14, SI_COMPUTER = 15, SI_PRINTER = 16, SI_NETHOOD = 17,
    SI_WORKGROUP = 18, SI_PROGRAMS = 19, SI_RECENT = 20, SI_SETTINGS = 21, SI_FIND = 22, SI_HELP = 23,
    SI_RUN = 24, SI_SLEEP = 25, SI_EJECT = 26, SI_SHUTDOWN = 27, SI_SHARE = 28, SI_SHORTCUT = 29,
    SI_BLANK = 30, SI_RECYCLE_EMPTY = 31, SI_RECYCLE_FULL = 32, SI_DUN = 33, SI_DESKTOP = 34,
    SI_CONTROLS = 35, SI_GROUP = 36, SI_PRINTERS = 37, SI_FONTS = 38, SI_TASKBAR = 39, SI_COUNT = 40
};

/* link.c */
HRESULT shelllink_create(REFIID riid, void **out);
BOOL shelllink_write(LPCSTR lnk, LPCSTR target, LPCSTR args, LPCSTR dir, LPCSTR desc);

/* ui.c */
HFONT ui_font(void);
BOOL ui_modal_loop(HWND dlg, HWND owner, volatile BOOL *done);
void ui_center(HWND w, HWND owner);
void ui_draw_infinity(HDC dc, int x, int y, int w, int h);
double ui_sin(double x);
double ui_cos(double x);

/* names the headers map to A/W that SHELL32 also exports undecorated (ordinals) */
#undef ILCreateFromPath
#undef SHGetSpecialFolderPath
#undef IsLFNDrive
#undef SHCreateDirectory

#define SH_ARRAY(a) (sizeof(a) / sizeof((a)[0]))
#endif
