/* Special folders (CSIDL_*): paths under the Windows directory (C:\INFINITY),
 * overridable per user through the registry's "Shell Folders" key exactly
 * like Windows 95, which programs also read directly. */
#include "sh.h"

#define SHELL_FOLDERS "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders"

typedef struct {
    int csidl;
    const char *base;    /* "W" Windows dir, "C" root of the Windows drive, "S" system dir */
    const char *sub;
    const char *regname; /* value under Shell Folders, or NULL */
    BOOL core;           /* exists on every installation: created on demand */
} FOLDERDEF;

static const FOLDERDEF defs[] = {
    { CSIDL_DESKTOP, "W", "DESKTOP", "Desktop", TRUE },
    { CSIDL_DESKTOPDIRECTORY, "W", "DESKTOP", "Desktop", TRUE },
    { CSIDL_COMMON_DESKTOPDIRECTORY, "W", "DESKTOP", "Common Desktop", TRUE },
    { CSIDL_PROGRAMS, "W", "START MENU\\PROGRAMS", "Programs", TRUE },
    { CSIDL_COMMON_PROGRAMS, "W", "START MENU\\PROGRAMS", "Common Programs", TRUE },
    { CSIDL_STARTMENU, "W", "START MENU", "Start Menu", TRUE },
    { CSIDL_COMMON_STARTMENU, "W", "START MENU", "Common Start Menu", TRUE },
    { CSIDL_STARTUP, "W", "START MENU\\PROGRAMS\\STARTUP", "Startup", TRUE },
    { CSIDL_COMMON_STARTUP, "W", "START MENU\\PROGRAMS\\STARTUP", "Common Startup", TRUE },
    { CSIDL_ALTSTARTUP, "W", "START MENU\\PROGRAMS\\STARTUP", NULL, TRUE },
    { CSIDL_COMMON_ALTSTARTUP, "W", "START MENU\\PROGRAMS\\STARTUP", NULL, TRUE },
    { CSIDL_PERSONAL, "C", "MY DOCUMENTS", "Personal", TRUE },
    { CSIDL_COMMON_DOCUMENTS, "C", "MY DOCUMENTS", "Common Documents", TRUE },
    { CSIDL_MYMUSIC, "C", "MY DOCUMENTS\\MY MUSIC", "My Music", FALSE },
    { CSIDL_MYVIDEO, "C", "MY DOCUMENTS\\MY VIDEOS", "My Video", FALSE },
    { CSIDL_MYPICTURES, "C", "MY DOCUMENTS\\MY PICTURES", "My Pictures", FALSE },
    { CSIDL_FAVORITES, "W", "FAVORITES", "Favorites", TRUE },
    { CSIDL_COMMON_FAVORITES, "W", "FAVORITES", "Common Favorites", TRUE },
    { CSIDL_RECENT, "W", "RECENT", "Recent", TRUE },
    { CSIDL_SENDTO, "W", "SENDTO", "SendTo", TRUE },
    { CSIDL_NETHOOD, "W", "NETHOOD", "NetHood", TRUE },
    { CSIDL_PRINTHOOD, "W", "PRINTHOOD", "PrintHood", FALSE },
    { CSIDL_FONTS, "W", "FONTS", "Fonts", TRUE },
    { CSIDL_TEMPLATES, "W", "SHELLNEW", "Templates", TRUE },
    { CSIDL_COMMON_TEMPLATES, "W", "SHELLNEW", "Common Templates", TRUE },
    { CSIDL_APPDATA, "W", "APPLICATION DATA", "AppData", TRUE },
    { CSIDL_LOCAL_APPDATA, "W", "LOCAL SETTINGS\\APPLICATION DATA", "Local AppData", FALSE },
    { CSIDL_COMMON_APPDATA, "W", "APPLICATION DATA", "Common AppData", TRUE },
    { CSIDL_INTERNET_CACHE, "W", "TEMPORARY INTERNET FILES", "Cache", FALSE },
    { CSIDL_COOKIES, "W", "COOKIES", "Cookies", FALSE },
    { CSIDL_HISTORY, "W", "HISTORY", "History", FALSE },
    { CSIDL_ADMINTOOLS, "W", "START MENU\\PROGRAMS\\ADMINISTRATIVE TOOLS", "Administrative Tools", FALSE },
    { CSIDL_COMMON_ADMINTOOLS, "W", "START MENU\\PROGRAMS\\ADMINISTRATIVE TOOLS", NULL, FALSE },
    { CSIDL_WINDOWS, "W", "", NULL, TRUE },
    { CSIDL_PROFILE, "W", "", NULL, TRUE },
    { CSIDL_SYSTEM, "S", "", NULL, TRUE },
    { CSIDL_SYSTEMX86, "S", "", NULL, TRUE },
    { CSIDL_PROGRAM_FILES, "C", "PROGRAM FILES", NULL, TRUE },
    { CSIDL_PROGRAM_FILESX86, "C", "PROGRAM FILES", NULL, TRUE },
    { CSIDL_PROGRAM_FILES_COMMON, "C", "PROGRAM FILES\\COMMON FILES", NULL, TRUE },
    { CSIDL_PROGRAM_FILES_COMMONX86, "C", "PROGRAM FILES\\COMMON FILES", NULL, TRUE },
};

BOOL sh_mkdir_tree(LPCSTR path)
{
    char buf[MAX_PATH];
    lstrcpynA(buf, path, MAX_PATH);
    int n = lstrlenA(buf);
    if (n && buf[n - 1] == '\\')
        buf[--n] = 0;
    if (!n)
        return FALSE;
    DWORD a = GetFileAttributesA(buf);
    if (a != INVALID_FILE_ATTRIBUTES)
        return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    for (int i = 3; i < n; i++)
        if (buf[i] == '\\') {
            buf[i] = 0;
            if (GetFileAttributesA(buf) == INVALID_FILE_ATTRIBUTES)
                CreateDirectoryA(buf, NULL);
            buf[i] = '\\';
        }
    return CreateDirectoryA(buf, NULL) || GetFileAttributesA(buf) != INVALID_FILE_ATTRIBUTES;
}

static const FOLDERDEF *find_def(int csidl)
{
    for (unsigned i = 0; i < SH_ARRAY(defs); i++)
        if (defs[i].csidl == csidl)
            return &defs[i];
    return NULL;
}

static void default_path(const FOLDERDEF *d, char *out)
{
    char base[MAX_PATH];
    if (d->base[0] == 'S')
        GetSystemDirectoryA(base, MAX_PATH);
    else {
        GetWindowsDirectoryA(base, MAX_PATH);
        if (d->base[0] == 'C')
            base[3] = 0;
    }
    lstrcpyA(out, base);
    if (d->sub[0])
        PathAppendA(out, d->sub);
}

/* the path of a special folder; FALSE for virtual folders */
BOOL folder_path(int csidl, LPSTR out, BOOL create)
{
    csidl &= 0xFF;
    const FOLDERDEF *d = find_def(csidl);
    out[0] = 0;
    if (!d)
        return FALSE;
    char path[MAX_PATH] = "";
    if (d->regname) {
        char reg[MAX_PATH];
        HKEY root = (d->regname[0] == 'C' && d->regname[1] == 'o' && d->regname[2] == 'm') ? HKEY_LOCAL_MACHINE
                                                                                         : HKEY_CURRENT_USER;
        if (lr_get_string(root, SHELL_FOLDERS, d->regname, reg, sizeof reg) && reg[0] && reg[1] == ':')
            lstrcpyA(path, reg);
    }
    if (!path[0]) {
        default_path(d, path);
        /* publish the value like Explorer does, for programs that read the key */
        if (d->regname) {
            HKEY root = (d->regname[0] == 'C' && d->regname[1] == 'o' && d->regname[2] == 'm') ? HKEY_LOCAL_MACHINE
                                                                                             : HKEY_CURRENT_USER;
            lr_set_string(root, SHELL_FOLDERS, d->regname, path);
        }
    }
    if ((create || d->core) && GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES)
        sh_mkdir_tree(path);
    lstrcpyA(out, path);
    return TRUE;
}

BOOL WINAPI SHGetSpecialFolderPathA(HWND owner, LPSTR out, int csidl, BOOL create)
{
    if (!out)
        return FALSE;
    if (!folder_path(csidl, out, create))
        return FALSE;
    return GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES;
}
BOOL WINAPI SHGetSpecialFolderPathW(HWND owner, LPWSTR out, int csidl, BOOL create)
{
    char a[MAX_PATH];
    if (!out)
        return FALSE;
    out[0] = 0;
    if (!SHGetSpecialFolderPathA(owner, a, csidl, create))
        return FALSE;
    sh_a2w(a, out, MAX_PATH);
    return TRUE;
}
BOOL WINAPI SHGetSpecialFolderPath(HWND owner, LPSTR out, int csidl, BOOL create)
{
    return SHGetSpecialFolderPathA(owner, out, csidl, create);
}

HRESULT WINAPI SHGetFolderPathA(HWND owner, int csidl, HANDLE token, DWORD flags, LPSTR out)
{
    if (!out)
        return E_INVALIDARG;
    out[0] = 0;
    if (!folder_path(csidl & 0xFF, out, (csidl & CSIDL_FLAG_CREATE) != 0))
        return E_INVALIDARG;
    if (GetFileAttributesA(out) == INVALID_FILE_ATTRIBUTES)
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    return S_OK;
}
HRESULT WINAPI SHGetFolderPathW(HWND owner, int csidl, HANDLE token, DWORD flags, LPWSTR out)
{
    char a[MAX_PATH];
    if (!out)
        return E_INVALIDARG;
    HRESULT hr = SHGetFolderPathA(owner, csidl, token, flags, a);
    sh_a2w(a, out, MAX_PATH);
    return hr;
}

HRESULT WINAPI SHGetSpecialFolderLocation(HWND owner, int csidl, LPITEMIDLIST *out)
{
    char path[MAX_PATH];
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    csidl &= 0xFF;
    if (csidl == CSIDL_DESKTOP || !find_def(csidl))
        *out = pidl_virtual(csidl);
    else if (folder_path(csidl, path, FALSE))
        *out = pidl_from_path(path);
    return *out ? S_OK : E_INVALIDARG;
}
HRESULT WINAPI SHGetFolderLocation(HWND owner, int csidl, HANDLE token, DWORD res, LPITEMIDLIST *out)
{
    return SHGetSpecialFolderLocation(owner, csidl, out);
}
LPITEMIDLIST WINAPI SHCloneSpecialIDList(HWND owner, int csidl, BOOL create)
{
    LPITEMIDLIST p = NULL;
    char path[MAX_PATH];
    if (create)
        folder_path(csidl, path, TRUE);
    SHGetSpecialFolderLocation(owner, csidl, &p);
    return p;
}

/* SHCreateDirectory(Ex): the whole chain, 0 or a Win32 error */
int WINAPI SHCreateDirectoryExA(HWND owner, LPCSTR path, const SECURITY_ATTRIBUTES *sa)
{
    if (!path || !*path)
        return ERROR_BAD_PATHNAME;
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
        return ERROR_ALREADY_EXISTS;
    if (!sh_mkdir_tree(path))
        return GetLastError() ? GetLastError() : ERROR_PATH_NOT_FOUND;
    SHChangeNotify(SHCNE_MKDIR, SHCNF_PATHA, path, NULL);
    return ERROR_SUCCESS;
}
int WINAPI SHCreateDirectoryExW(HWND owner, LPCWSTR path, const SECURITY_ATTRIBUTES *sa)
{
    char a[MAX_PATH];
    return SHCreateDirectoryExA(owner, sh_w2a(path, a, MAX_PATH), sa);
}
int WINAPI SHCreateDirectory(HWND owner, PCWSTR path)
{
    /* ANSI on Windows 95, Unicode on NT: a wide string is recognised by its second byte */
    const BYTE *b = (const BYTE *)path;
    if (b && b[0] && !b[1])
        return SHCreateDirectoryExW(owner, path, NULL);
    return SHCreateDirectoryExA(owner, (LPCSTR)path, NULL);
}
