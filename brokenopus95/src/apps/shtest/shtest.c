/* SHTEST: self test of the shell-side DLLs (SHELL32, SHLWAPI, OLE32,
 * OLEAUT32, VERSION, LZ32, MPR, WINSPOOL, IMM32, CTL3D32). Every check logs
 * "SHTEST: PASS <name>" or "SHTEST: FAIL <name> (<detail>)" through
 * OutputDebugString; the run ends with "SHTEST DONE pass=N fail=M".
 * Started at boot when C:\INFINITY\SHTEST.CFG exists. */
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <objbase.h>
#include <oleauto.h>
#include <winver.h>
#include <lzexpand.h>
#include <winnetwk.h>
#include <winspool.h>
#include <imm.h>

/* no uuid library is linked; take the shell DLLs' own identifier table */
#include "../../win32/shell32/iids.inc"

BOOL WINAPI Ctl3dRegister(HINSTANCE);
BOOL WINAPI Ctl3dAutoSubclass(HINSTANCE);
BOOL WINAPI Ctl3dUnregister(HINSTANCE);
WORD WINAPI Ctl3dGetVer(void);

static int passes, fails;
static char self_path[MAX_PATH];

static void logf(const char *fmt, ...)
{
    char b[600];
    va_list ap;
    va_start(ap, fmt);
    wvnsprintfA(b, sizeof b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

static void check(const char *name, BOOL ok, const char *fmt, ...)
{
    char d[400] = "";
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        wvnsprintfA(d, sizeof d, fmt, ap);
        va_end(ap);
    }
    if (ok) {
        passes++;
        logf("SHTEST: PASS %s%s%s", name, d[0] ? " - " : "", d);
    } else {
        fails++;
        logf("SHTEST: FAIL %s (%s)", name, d);
    }
}

static BOOL exists(const char *p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

static void write_file(const char *path, const char *text)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD w;
    if (h != INVALID_HANDLE_VALUE) {
        WriteFile(h, text, lstrlenA(text), &w, NULL);
        CloseHandle(h);
    }
}

static const void *resource(int id, DWORD *size)
{
    HRSRC r = FindResourceA(NULL, MAKEINTRESOURCEA(id), (LPCSTR)RT_RCDATA);
    if (!r)
        return NULL;
    *size = SizeofResource(NULL, r);
    return LockResource(LoadResource(NULL, r));
}

/* ================================================================== special folders */
static void test_folders(void)
{
    static const struct {
        int csidl;
        const char *expect;
    } f[] = {
        { CSIDL_DESKTOP, "C:\\INFINITY\\DESKTOP" },
        { CSIDL_DESKTOPDIRECTORY, "C:\\INFINITY\\DESKTOP" },
        { CSIDL_PROGRAMS, "C:\\INFINITY\\START MENU\\PROGRAMS" },
        { CSIDL_STARTMENU, "C:\\INFINITY\\START MENU" },
        { CSIDL_STARTUP, "C:\\INFINITY\\START MENU\\PROGRAMS\\STARTUP" },
        { CSIDL_PERSONAL, "C:\\MY DOCUMENTS" },
        { CSIDL_FONTS, "C:\\INFINITY\\FONTS" },
        { CSIDL_WINDOWS, "C:\\INFINITY" },
        { CSIDL_SYSTEM, "C:\\INFINITY\\SYSTEM" },
        { CSIDL_PROGRAM_FILES, "C:\\PROGRAM FILES" },
        { CSIDL_APPDATA, "C:\\INFINITY\\APPLICATION DATA" },
        { CSIDL_TEMPLATES, "C:\\INFINITY\\SHELLNEW" },
        { CSIDL_RECENT, "C:\\INFINITY\\RECENT" },
        { CSIDL_SENDTO, "C:\\INFINITY\\SENDTO" },
        { CSIDL_FAVORITES, "C:\\INFINITY\\FAVORITES" },
    };
    char p[MAX_PATH], name[64];
    for (unsigned i = 0; i < sizeof f / sizeof f[0]; i++) {
        p[0] = 0;
        BOOL ok = SHGetSpecialFolderPathA(NULL, p, f[i].csidl, TRUE);
        wnsprintfA(name, sizeof name, "SHGetSpecialFolderPath(0x%02x)", f[i].csidl);
        check(name, ok && !lstrcmpiA(p, f[i].expect), "%s", p);
    }
    HRESULT hr = SHGetFolderPathA(NULL, CSIDL_PERSONAL | CSIDL_FLAG_CREATE, NULL, 0, p);
    check("SHGetFolderPathA(PERSONAL)", hr == S_OK && !lstrcmpiA(p, "C:\\MY DOCUMENTS"), "hr=%08x %s", hr, p);
    check("SHGetSpecialFolderPath(DRIVES) fails", !SHGetSpecialFolderPathA(NULL, p, CSIDL_DRIVES, FALSE), NULL);
    LPITEMIDLIST pidl = NULL;
    hr = SHGetSpecialFolderLocation(NULL, CSIDL_PROGRAMS, &pidl);
    p[0] = 0;
    BOOL ok = SUCCEEDED(hr) && SHGetPathFromIDListA(pidl, p);
    check("SpecialFolderLocation->PathFromIDList", ok && !lstrcmpiA(p, "C:\\INFINITY\\START MENU\\PROGRAMS"), "%s", p);
    CoTaskMemFree(pidl);
    pidl = NULL;
    hr = SHGetSpecialFolderLocation(NULL, CSIDL_DESKTOP, &pidl);
    check("desktop PIDL is empty", SUCCEEDED(hr) && pidl && ILGetSize(pidl) == 2, "size=%u", pidl ? ILGetSize(pidl) : 0);
    ok = SHGetPathFromIDListA(pidl, p);
    check("desktop PIDL path", ok && !lstrcmpiA(p, "C:\\INFINITY\\DESKTOP"), "%s", p);
    ILFree(pidl);
}

/* ================================================================== path and string helpers */
static void test_paths(void)
{
    static const char *canon[][2] = {
        { "C:\\a\\b\\..\\c", "C:\\a\\c" },       { "C:\\a\\..\\..\\", "C:\\" },
        { "C:\\a\\.\\b", "C:\\a\\b" },           { "C:\\a\\b\\..\\..\\c\\", "C:\\c\\" },
        { "\\a\\..\\b", "\\b" },                 { "C:\\a\\b\\.", "C:\\a\\b" },
        { "C:\\..", "C:\\" },                     { "C:\\a\\b\\c\\..\\..\\d.txt", "C:\\a\\d.txt" },
    };
    char out[MAX_PATH], name[80];
    for (unsigned i = 0; i < sizeof canon / sizeof canon[0]; i++) {
        out[0] = 0;
        BOOL ok = PathCanonicalizeA(out, canon[i][0]);
        wnsprintfA(name, sizeof name, "PathCanonicalize(\"%s\")", canon[i][0]);
        check(name, ok && !lstrcmpA(out, canon[i][1]), "got \"%s\" want \"%s\"", out, canon[i][1]);
    }
    PathCombineA(out, "C:\\dir", "..\\file.txt");
    check("PathCombine", !lstrcmpA(out, "C:\\file.txt"), "%s", out);
    lstrcpyA(out, "C:\\dir");
    PathAppendA(out, "sub\\x.y");
    check("PathAppend", !lstrcmpA(out, "C:\\dir\\sub\\x.y"), "%s", out);
    lstrcpyA(out, "C:\\dir\\file.txt");
    PathRemoveFileSpecA(out);
    check("PathRemoveFileSpec", !lstrcmpA(out, "C:\\dir"), "%s", out);
    lstrcpyA(out, "C:\\file.txt");
    PathRemoveFileSpecA(out);
    check("PathRemoveFileSpec root", !lstrcmpA(out, "C:\\"), "%s", out);
    check("PathFindExtension", !lstrcmpA(PathFindExtensionA("C:\\a.b\\c.txt"), ".txt"), NULL);
    check("PathFindExtension none", !*PathFindExtensionA("C:\\a.b\\c"), NULL);
    check("PathFindFileName", !lstrcmpA(PathFindFileNameA("C:\\a\\b.txt"), "b.txt"), NULL);
    lstrcpyA(out, "C:\\x");
    PathAddBackslashA(out);
    check("PathAddBackslash", !lstrcmpA(out, "C:\\x\\"), "%s", out);
    PathRemoveBackslashA(out);
    check("PathRemoveBackslash", !lstrcmpA(out, "C:\\x"), "%s", out);
    lstrcpyA(out, "C:\\");
    PathRemoveBackslashA(out);
    check("PathRemoveBackslash keeps root", !lstrcmpA(out, "C:\\"), "%s", out);
    check("PathIsRelative", PathIsRelativeA("a\\b") && !PathIsRelativeA("C:\\a") && !PathIsRelativeA("\\a"), NULL);
    check("PathIsRoot", PathIsRootA("C:\\") && PathIsRootA("\\") && !PathIsRootA("C:\\a"), NULL);
    check("PathMatchSpec", PathMatchSpecA("readme.TXT", "*.txt") && PathMatchSpecA("a.b", "*.*") &&
                               !PathMatchSpecA("a.doc", "*.txt;*.ini") && PathMatchSpecA("x.ini", "*.txt;*.ini") &&
                               PathMatchSpecA("file", "f?le"),
          NULL);
    lstrcpyA(out, "C:\\Program Files\\x.exe");
    PathQuoteSpacesA(out);
    check("PathQuoteSpaces", !lstrcmpA(out, "\"C:\\Program Files\\x.exe\""), "%s", out);
    PathUnquoteSpacesA(out);
    check("PathUnquoteSpaces", !lstrcmpA(out, "C:\\Program Files\\x.exe"), "%s", out);
    lstrcpyA(out, "C:\\a\\b.txt");
    PathRenameExtensionA(out, ".doc");
    check("PathRenameExtension", !lstrcmpA(out, "C:\\a\\b.doc"), "%s", out);
    check("PathGetArgs", !lstrcmpA(PathGetArgsA("\"C:\\a b\\x.exe\" -y /z"), "-y /z"), NULL);
    check("PathSkipRoot", !lstrcmpA(PathSkipRootA("C:\\a\\b"), "a\\b"), NULL);
    lstrcpyA(out, "C:\\a\\b.txt");
    PathStripPathA(out);
    check("PathStripPath", !lstrcmpA(out, "b.txt"), "%s", out);
    check("PathFileExists", PathFileExistsA("C:\\INFINITY") && !PathFileExistsA("C:\\NO\\SUCH\\FILE"), NULL);
    check("PathIsDirectory", PathIsDirectoryA("C:\\INFINITY") && !PathIsDirectoryA(self_path), NULL);

    check("StrStrIA", StrStrIA("Hello World", "WORLD") != NULL && !StrStrIA("abc", "x"), NULL);
    check("StrChrA/StrRChrA", StrChrA("a.b.c", '.') - (LPSTR)0 != 0 && !lstrcmpA(StrRChrA("a.b.c", NULL, '.'), ".c"),
          NULL);
    check("StrCmpNIA", !StrCmpNIA("ABCdef", "abcXYZ", 3) && StrCmpNIA("abd", "abc", 3) > 0, NULL);
    int v = 0;
    check("StrToIntExA hex", StrToIntExA("0x1F", STIF_SUPPORT_HEX, &v) && v == 31, "%d", v);
    check("StrToIntA", StrToIntA(" -42abc") == -42, NULL);
    lstrcpyA(out, "  padded  ");
    StrTrimA(out, " ");
    check("StrTrimA", !lstrcmpA(out, "padded"), "[%s]", out);
    /* sizes are cut to three significant digits, never rounded up */
    StrFormatByteSizeA(1340, out, sizeof out);
    check("StrFormatByteSizeA(1340)", !lstrcmpA(out, "1.30 KB"), "%s", out);
    StrFormatByteSizeA(23506, out, sizeof out);
    check("StrFormatByteSizeA(23506)", !lstrcmpA(out, "22.9 KB"), "%s", out);
    StrFormatByteSizeA(532, out, sizeof out);
    check("StrFormatByteSizeA(532)", !lstrcmpA(out, "532 bytes"), "%s", out);
    StrFormatByteSizeA(1340000, out, sizeof out);
    check("StrFormatByteSizeA(1340000)", !lstrcmpA(out, "1.27 MB"), "%s", out);
    wnsprintfA(out, 12, "%s-%d-%x", "abc", 12, 255);
    check("wnsprintfA", !lstrcmpA(out, "abc-12-ff"), "%s", out);
    wnsprintfA(out, 5, "%s", "truncated");
    check("wnsprintfA truncates", !lstrcmpA(out, "trun"), "%s", out);
    char *dup = StrDupA("dup");
    check("StrDupA", dup && !lstrcmpA(dup, "dup"), NULL);
    LocalFree(dup);
    DWORD n = sizeof out;
    HRESULT hr = UrlCreateFromPathA("C:\\a b\\c.txt", out, &n, 0);
    check("UrlCreateFromPathA", hr == S_OK && !lstrcmpA(out, "file:///C:/a%20b/c.txt"), "%s", out);
    n = sizeof out;
    hr = PathCreateFromUrlA("file:///C:/a%20b/c.txt", out, &n, 0);
    check("PathCreateFromUrlA", hr == S_OK && !lstrcmpA(out, "C:\\a b\\c.txt"), "%s", out);
}

/* ================================================================== SHLWAPI registry */
static void test_registry(void)
{
    DWORD val = 0x12345678, got = 0, type = 0, cb = sizeof got;
    DWORD r = SHSetValueA(HKEY_CURRENT_USER, "Software\\InfinityShTest\\Sub", "Number", REG_DWORD, &val, 4);
    check("SHSetValueA", r == ERROR_SUCCESS, "%u", r);
    r = SHGetValueA(HKEY_CURRENT_USER, "Software\\InfinityShTest\\Sub", "Number", &type, &got, &cb);
    check("SHGetValueA", r == ERROR_SUCCESS && type == REG_DWORD && got == val, "r=%u type=%u v=%x", r, type, got);
    r = SHDeleteKeyA(HKEY_CURRENT_USER, "Software\\InfinityShTest");
    check("SHDeleteKeyA (recursive)", r == ERROR_SUCCESS, "%u", r);
    cb = sizeof got;
    r = SHGetValueA(HKEY_CURRENT_USER, "Software\\InfinityShTest\\Sub", "Number", &type, &got, &cb);
    check("SHGetValueA after delete", r != ERROR_SUCCESS, "%u", r);
}

/* ================================================================== ShellExecute */
static void test_exec(void)
{
    CreateDirectoryA("C:\\SHTEST", NULL);
    write_file("C:\\SHTEST\\README.TXT", "hello from shtest\r\n");
    write_file("C:\\SHTEST\\DATA.XYZ", "no association\r\n");
    BOOL jotter = exists("C:\\INFINITY\\JOTTER.EXE");
    UINT_PTR r = (UINT_PTR)ShellExecuteA(NULL, "open", "C:\\SHTEST\\README.TXT", NULL, NULL, SW_SHOWNORMAL);
    if (jotter)
        check("ShellExecute .txt (Jotter present)", r > 32, "%u", (unsigned)r);
    else
        check("ShellExecute .txt, Jotter absent -> SE_ERR_FNF", r == SE_ERR_FNF, "%u", (unsigned)r);
    r = (UINT_PTR)ShellExecuteA(NULL, NULL, "C:\\SHTEST\\MISSING.TXT", NULL, NULL, SW_SHOWNORMAL);
    check("ShellExecute missing file -> SE_ERR_FNF", r == SE_ERR_FNF, "%u", (unsigned)r);
    r = (UINT_PTR)ShellExecuteA(NULL, NULL, "C:\\NODIR\\MISSING.TXT", NULL, NULL, SW_SHOWNORMAL);
    check("ShellExecute missing dir -> SE_ERR_PNF", r == SE_ERR_PNF, "%u", (unsigned)r);
    r = (UINT_PTR)ShellExecuteA(NULL, "open", "C:\\SHTEST\\DATA.XYZ", NULL, NULL, SW_SHOWNORMAL);
    check("ShellExecute unknown type -> SE_ERR_NOASSOC", r == SE_ERR_NOASSOC, "%u", (unsigned)r);
    r = (UINT_PTR)ShellExecuteA(NULL, "frobnicate", "C:\\SHTEST\\README.TXT", NULL, NULL, SW_SHOWNORMAL);
    check("ShellExecute unknown verb -> SE_ERR_NOASSOC", r == SE_ERR_NOASSOC, "%u", (unsigned)r);

    /* an executable, with the process handle back */
    SHELLEXECUTEINFOA sei;
    memset(&sei, 0, sizeof sei);
    sei.cbSize = sizeof sei;
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpFile = self_path;
    sei.lpParameters = "/child 7";
    sei.nShow = SW_SHOWNORMAL;
    BOOL ok = ShellExecuteExA(&sei);
    DWORD code = 0;
    if (ok && sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 10000);
        GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
    }
    check("ShellExecuteEx exe + SEE_MASK_NOCLOSEPROCESS", ok && (UINT_PTR)sei.hInstApp > 32 && code == 7,
          "ok=%d inst=%u exit=%u", ok, (unsigned)(UINT_PTR)sei.hInstApp, code);

    char exe[MAX_PATH] = "";
    r = (UINT_PTR)FindExecutableA("C:\\SHTEST\\README.TXT", NULL, exe);
    check("FindExecutable .txt", r > 32 && StrStrIA(exe, "JOTTER.EXE"), "%u %s", (unsigned)r, exe);
    r = (UINT_PTR)FindExecutableA("C:\\SHTEST\\DATA.XYZ", NULL, exe);
    check("FindExecutable unknown -> SE_ERR_NOASSOC", r == SE_ERR_NOASSOC, "%u", (unsigned)r);
    r = (UINT_PTR)FindExecutableA(self_path, NULL, exe);
    check("FindExecutable exe", r > 32 && !lstrcmpiA(exe, self_path), "%s", exe);
}

/* ================================================================== SHFileOperation */
static int fileop(UINT func, const char *from, const char *to, FILEOP_FLAGS flags)
{
    char f[MAX_PATH * 2], t[MAX_PATH * 2];
    SHFILEOPSTRUCTA op;
    memset(f, 0, sizeof f);
    memset(t, 0, sizeof t);
    /* '|' separates entries of a list */
    for (int i = 0; from[i]; i++)
        f[i] = from[i] == '|' ? 0 : from[i];
    if (to)
        for (int i = 0; to[i]; i++)
            t[i] = to[i] == '|' ? 0 : to[i];
    memset(&op, 0, sizeof op);
    op.wFunc = func;
    op.pFrom = f;
    op.pTo = to ? t : NULL;
    op.fFlags = flags | FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI;
    return SHFileOperationA(&op);
}

static void test_fileop(void)
{
    const FILEOP_FLAGS q = FOF_NOCONFIRMMKDIR;
    fileop(FO_DELETE, "C:\\SHTEST\\SRC|C:\\SHTEST\\DST|C:\\SHTEST\\WILD|C:\\SHTEST\\MOVED", NULL, 0);
    CreateDirectoryA("C:\\SHTEST\\SRC", NULL);
    CreateDirectoryA("C:\\SHTEST\\SRC\\SUB", NULL);
    write_file("C:\\SHTEST\\SRC\\A.TXT", "a");
    write_file("C:\\SHTEST\\SRC\\B.DAT", "bb");
    write_file("C:\\SHTEST\\SRC\\SUB\\C.TXT", "ccc");
    int r = fileop(FO_COPY, "C:\\SHTEST\\SRC", "C:\\SHTEST\\DST", q);
    check("FO_COPY tree", !r && exists("C:\\SHTEST\\DST\\A.TXT") && exists("C:\\SHTEST\\DST\\SUB\\C.TXT") &&
                              exists("C:\\SHTEST\\SRC\\SUB\\C.TXT"),
          "r=%d", r);
    r = fileop(FO_COPY, "C:\\SHTEST\\SRC\\*.TXT", "C:\\SHTEST\\WILD", q);
    check("FO_COPY wildcard to new folder", !r && exists("C:\\SHTEST\\WILD\\A.TXT") && !exists("C:\\SHTEST\\WILD\\B.DAT"),
          "r=%d", r);
    r = fileop(FO_COPY, "C:\\SHTEST\\SRC\\A.TXT|C:\\SHTEST\\SRC\\B.DAT", "C:\\SHTEST\\WILD", q);
    check("FO_COPY two files into folder", !r && exists("C:\\SHTEST\\WILD\\B.DAT"), "r=%d", r);
    r = fileop(FO_COPY, "C:\\SHTEST\\WILD\\A.TXT", "C:\\SHTEST\\WILD", q | FOF_RENAMEONCOLLISION);
    check("FO_COPY RENAMEONCOLLISION", !r && exists("C:\\SHTEST\\WILD\\Copy of A.TXT"), "r=%d", r);
    r = fileop(FO_MOVE, "C:\\SHTEST\\DST", "C:\\SHTEST\\MOVED", q);
    check("FO_MOVE tree", !r && exists("C:\\SHTEST\\MOVED\\SUB\\C.TXT") && !exists("C:\\SHTEST\\DST"), "r=%d", r);
    r = fileop(FO_RENAME, "C:\\SHTEST\\MOVED\\A.TXT", "RENAMED.TXT", 0);
    check("FO_RENAME", !r && exists("C:\\SHTEST\\MOVED\\RENAMED.TXT") && !exists("C:\\SHTEST\\MOVED\\A.TXT"), "r=%d", r);
    r = fileop(FO_DELETE, "C:\\SHTEST\\MOVED\\*.TXT", NULL, FOF_FILESONLY);
    check("FO_DELETE wildcard FILESONLY", !r && !exists("C:\\SHTEST\\MOVED\\RENAMED.TXT") &&
                                              exists("C:\\SHTEST\\MOVED\\SUB\\C.TXT"),
          "r=%d", r);
    r = fileop(FO_DELETE, "C:\\SHTEST\\MOVED|C:\\SHTEST\\WILD", NULL, FOF_ALLOWUNDO);
    check("FO_DELETE trees (ALLOWUNDO)", !r && !exists("C:\\SHTEST\\MOVED") && !exists("C:\\SHTEST\\WILD"), "r=%d", r);
    r = fileop(FO_DELETE, "C:\\SHTEST\\NOT_THERE", NULL, 0);
    check("FO_DELETE missing source fails", r != 0, "r=%d", r);
    r = fileop(FO_COPY, "C:\\SHTEST\\SRC", "C:\\SHTEST\\SRC\\SUB\\INSIDE", q);
    check("FO_COPY into own subtree refused", r != 0 && !exists("C:\\SHTEST\\SRC\\SUB\\INSIDE\\SUB"), "r=%d", r);
}

/* ================================================================== VERSION */
static void test_version(void)
{
    DWORD h = 1, size = GetFileVersionInfoSizeA(self_path, &h);
    check("GetFileVersionInfoSizeA", size > 0 && h == 0, "size=%u", size);
    BYTE *buf = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size + 16);
    BOOL ok = buf && GetFileVersionInfoA(self_path, 0, size, buf);
    check("GetFileVersionInfoA", ok, NULL);
    VS_FIXEDFILEINFO *ffi = NULL;
    UINT len = 0;
    ok = ok && VerQueryValueA(buf, "\\", (void **)&ffi, &len);
    check("VerQueryValue \\ fixed info", ok && ffi && len >= sizeof *ffi && ffi->dwSignature == VS_FFI_SIGNATURE &&
                                             ffi->dwFileVersionMS == 0x00010002 && ffi->dwFileVersionLS == 0x00030004,
          "len=%u ms=%08x ls=%08x", len, ffi ? ffi->dwFileVersionMS : 0, ffi ? ffi->dwFileVersionLS : 0);
    WORD *tr = NULL;
    ok = VerQueryValueA(buf, "\\VarFileInfo\\Translation", (void **)&tr, &len);
    check("VerQueryValue Translation", ok && len == 4 && tr[0] == 0x0409 && tr[1] == 1252, "len=%u %04x %u", len,
          tr ? tr[0] : 0, tr ? tr[1] : 0);
    char *s = NULL;
    ok = VerQueryValueA(buf, "\\StringFileInfo\\040904E4\\ProductName", (void **)&s, &len);
    check("VerQueryValueA ProductName", ok && s && !lstrcmpA(s, "Infinity 95 Shell Test"), "%s", ok && s ? s : "");
    ok = VerQueryValueA(buf, "\\StringFileInfo\\040904e4\\FileVersion", (void **)&s, &len);
    check("VerQueryValueA FileVersion (case-insensitive key)", ok && s && !lstrcmpA(s, "1.2.3.4"), "%s",
          ok && s ? s : "");
    WCHAR *w = NULL;
    ok = VerQueryValueW(buf, L"\\StringFileInfo\\040904E4\\InternalName", (void **)&w, &len);
    check("VerQueryValueW InternalName", ok && w && !lstrcmpW(w, L"SHTEST"), NULL);
    ok = VerQueryValueA(buf, "\\StringFileInfo\\040904E4\\NoSuchKey", (void **)&s, &len);
    check("VerQueryValue missing key", !ok, NULL);
    HeapFree(GetProcessHeap(), 0, buf);

    char shell[MAX_PATH];
    GetSystemDirectoryA(shell, MAX_PATH);
    lstrcatA(shell, "\\SHELL32.DLL");
    size = GetFileVersionInfoSizeA(shell, &h);
    buf = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size + 16);
    ok = size && GetFileVersionInfoA(shell, 0, size, buf) && VerQueryValueA(buf, "\\", (void **)&ffi, &len);
    check("SHELL32.DLL version 4.0.0.950", ok && ffi->dwFileVersionMS == 0x00040000 && ffi->dwFileVersionLS == 950,
          "%08x.%08x", ok ? ffi->dwFileVersionMS : 0, ok ? ffi->dwFileVersionLS : 0);
    HeapFree(GetProcessHeap(), 0, buf);
    check("GetFileVersionInfoSize on text file = 0", GetFileVersionInfoSizeA("C:\\SHTEST\\README.TXT", &h) == 0, NULL);
    char lang[64];
    VerLanguageNameA(0x0409, lang, sizeof lang);
    check("VerLanguageNameA(0x409)", !lstrcmpA(lang, "English (United States)"), "%s", lang);

    /* VerFindFile / VerInstallFile: install the (compressed) test file */
    char cur[MAX_PATH], dest[MAX_PATH];
    UINT cl = MAX_PATH, dl = MAX_PATH;
    DWORD f = VerFindFileA(0, "NOTTHERE.DLL", NULL, "C:\\SHTEST", cur, &cl, dest, &dl);
    check("VerFindFile new file", !(f & VFF_BUFFTOOSMALL) && !cur[0] && !lstrcmpiA(dest, "C:\\SHTEST"), "f=%x cur=%s dest=%s",
          f, cur, dest);
    char tmp[MAX_PATH] = "";
    UINT tl = MAX_PATH;
    DeleteFileA("C:\\SHTEST\\INSTALLED.TXT");
    f = VerInstallFileA(0, "LZTEST.TX_", "INSTALLED.TXT", "C:\\SHTEST", "C:\\SHTEST", "", tmp, &tl);
    DWORD fsize = 0;
    HANDLE fh = CreateFileA("C:\\SHTEST\\INSTALLED.TXT", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (fh != INVALID_HANDLE_VALUE) {
        fsize = GetFileSize(fh, NULL);
        CloseHandle(fh);
    }
    DWORD plain = 0;
    resource(101, &plain);
    check("VerInstallFile expands the compressed source", f == 0 && fsize == plain, "flags=%x size=%u want %u", f, fsize,
          plain);
}

/* ================================================================== LZ32 */
static void test_lz(void)
{
    DWORD csize = 0, psize = 0, ksize = 0;
    const BYTE *comp = resource(100, &csize), *plain = resource(101, &psize), *kwaj = resource(102, &ksize);
    if (!comp || !plain || !kwaj) {
        check("LZ test data present", FALSE, NULL);
        return;
    }
    HANDLE h = CreateFileA("C:\\SHTEST\\LZTEST.TX_", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    WriteFile(h, comp, csize, &w, NULL);
    CloseHandle(h);
    h = CreateFileA("C:\\SHTEST\\LZKWAJ.TX_", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    WriteFile(h, kwaj, ksize, &w, NULL);
    CloseHandle(h);

    OFSTRUCT of;
    char *buf = HeapAlloc(GetProcessHeap(), 0, psize + 64);
    INT lz = LZOpenFileA("C:\\SHTEST\\LZTEST.TX_", &of, OF_READ);
    check("LZOpenFileA SZDD", lz >= 0, "%d", lz);
    INT n = LZRead(lz, buf, psize + 64);
    check("LZRead SZDD expands", n == (INT)psize && !memcmp(buf, plain, psize), "n=%d want %u", n, psize);
    LONG pos = LZSeek(lz, 100, 0);
    n = LZRead(lz, buf, 50);
    check("LZSeek back + LZRead", pos == 100 && n == 50 && !memcmp(buf, plain + 100, 50), "pos=%d n=%d", pos, n);
    pos = LZSeek(lz, 0, 2);
    check("LZSeek to end = length", pos == (LONG)psize, "%d", pos);
    LZClose(lz);

    char name[MAX_PATH];
    INT r = GetExpandedNameA("C:\\SHTEST\\LZTEST.TX_", name);
    check("GetExpandedNameA SZDD", r == 1 && !lstrcmpA(name, "C:\\SHTEST\\LZTEST.TXT"), "%s", name);
    r = GetExpandedNameA("C:\\SHTEST\\LZKWAJ.TX_", name);
    check("GetExpandedNameA KWAJ (stored name)", r == 1 && !lstrcmpA(name, "C:\\SHTEST\\LZKWAJ.TXT"), "%s", name);

    /* LZOpenFile falls back to the compressed name */
    DeleteFileA("C:\\SHTEST\\LZTEST.TXT");
    lz = LZOpenFileA("C:\\SHTEST\\LZTEST.TXT", &of, OF_READ);
    n = lz >= 0 ? LZRead(lz, buf, psize + 64) : -1;
    check("LZOpenFileA finds NAME.TX_ for NAME.TXT", n == (INT)psize, "lz=%d n=%d", lz, n);
    if (lz >= 0)
        LZClose(lz);

    /* LZCopy of the KWAJ file */
    INT src = LZOpenFileA("C:\\SHTEST\\LZKWAJ.TX_", &of, OF_READ);
    INT dst = LZOpenFileA("C:\\SHTEST\\LZKWAJ.OUT", &of, OF_CREATE);
    LONG copied = LZCopy(src, dst);
    LZClose(src);
    LZClose(dst);
    h = CreateFileA("C:\\SHTEST\\LZKWAJ.OUT", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD got = 0;
    ReadFile(h, buf, psize + 64, &got, NULL);
    CloseHandle(h);
    check("LZCopy KWAJ", copied == (LONG)psize && got == psize && !memcmp(buf, plain, psize), "copied=%d got=%u",
          copied, got);

    /* an uncompressed file reads through LZ unchanged */
    lz = LZOpenFileA("C:\\SHTEST\\README.TXT", &of, OF_READ);
    n = LZRead(lz, buf, 100);
    check("LZRead plain file", n == 19 && !memcmp(buf, "hello from shtest\r\n", 19), "n=%d", n);
    LZClose(lz);
    HeapFree(GetProcessHeap(), 0, buf);
}

/* ================================================================== OLEAUT32 */
static BOOL bstr_is(BSTR b, const char *s)
{
    int n = lstrlenA(s);
    if (!b || (int)SysStringLen(b) != n)
        return FALSE;
    for (int i = 0; i < n; i++)
        if (b[i] != (WCHAR)(BYTE)s[i])
            return FALSE;
    return b[n] == 0;
}

static void bstr_a(BSTR b, char *out, int n)
{
    int k = 0;
    for (; b && b[k] && k < n - 1; k++)
        out[k] = (char)b[k];
    out[k] = 0;
}

static HRESULT change(VARIANT *out, VARTYPE from_vt, void *val, USHORT flags, VARTYPE to)
{
    VARIANT in;
    VariantInit(&in);
    VariantInit(out);
    V_VT(&in) = from_vt;
    switch (from_vt) {
    case VT_I2: V_I2(&in) = *(SHORT *)val; break;
    case VT_I4: V_I4(&in) = *(LONG *)val; break;
    case VT_R8: V_R8(&in) = *(double *)val; break;
    case VT_BOOL: V_BOOL(&in) = *(VARIANT_BOOL *)val; break;
    case VT_BSTR: V_BSTR(&in) = SysAllocString(val); break;
    case VT_DATE: V_DATE(&in) = *(double *)val; break;
    }
    HRESULT hr = VariantChangeType(out, &in, flags, to);
    VariantClear(&in);
    return hr;
}

static void test_oleaut(void)
{
    char a[128];
    BSTR b = SysAllocString(L"Hello");
    check("SysAllocString/Len/ByteLen", b && SysStringLen(b) == 5 && SysStringByteLen(b) == 10 && ((DWORD *)b)[-1] == 10 &&
                                            b[5] == 0,
          NULL);
    SysReAllocString(&b, L"Hi there");
    check("SysReAllocString", bstr_is(b, "Hi there"), NULL);
    SysReAllocStringLen(&b, b + 3, 5); /* overlapping source */
    check("SysReAllocStringLen overlapping", bstr_is(b, "there"), NULL);
    SysFreeString(b);
    b = SysAllocStringByteLen("abc", 3);
    check("SysAllocStringByteLen", b && SysStringByteLen(b) == 3 && !memcmp(b, "abc", 3) && ((BYTE *)b)[3] == 0, NULL);
    SysFreeString(b);
    SysFreeString(NULL);
    check("SysStringLen(NULL)", SysStringLen(NULL) == 0, NULL);

    VARIANT v;
    LONG i4 = 123;
    HRESULT hr = change(&v, VT_I4, &i4, 0, VT_BSTR);
    check("VariantChangeType I4->BSTR", hr == S_OK && V_VT(&v) == VT_BSTR && bstr_is(V_BSTR(&v), "123"), "hr=%08x", hr);
    VariantClear(&v);
    double d = 2.5;
    hr = change(&v, VT_R8, &d, 0, VT_I4);
    check("R8 2.5 -> I4 = 2 (banker's)", hr == S_OK && V_I4(&v) == 2, "%d", V_I4(&v));
    d = 3.5;
    hr = change(&v, VT_R8, &d, 0, VT_I4);
    check("R8 3.5 -> I4 = 4", hr == S_OK && V_I4(&v) == 4, "%d", V_I4(&v));
    d = -2.5;
    hr = change(&v, VT_R8, &d, 0, VT_I2);
    check("R8 -2.5 -> I2 = -2", hr == S_OK && V_I2(&v) == -2, "%d", V_I2(&v));
    hr = change(&v, VT_BSTR, L" 1,234.5 ", 0, VT_R8);
    check("BSTR \"1,234.5\" -> R8", hr == S_OK && V_R8(&v) == 1234.5, "hr=%08x", hr);
    hr = change(&v, VT_BSTR, L"&HFF", 0, VT_I4);
    check("BSTR \"&HFF\" -> I4", hr == S_OK && V_I4(&v) == 255, "%d", V_I4(&v));
    hr = change(&v, VT_BSTR, L"abc", 0, VT_I4);
    check("BSTR \"abc\" -> I4 = DISP_E_TYPEMISMATCH", hr == DISP_E_TYPEMISMATCH, "hr=%08x", hr);
    i4 = 70000;
    hr = change(&v, VT_I4, &i4, 0, VT_I2);
    check("I4 70000 -> I2 = DISP_E_OVERFLOW", hr == DISP_E_OVERFLOW, "hr=%08x", hr);
    i4 = -1;
    hr = change(&v, VT_I4, &i4, 0, VT_UI1);
    check("I4 -1 -> UI1 = DISP_E_OVERFLOW", hr == DISP_E_OVERFLOW, "hr=%08x", hr);
    VARIANT_BOOL t = VARIANT_TRUE;
    hr = change(&v, VT_BOOL, &t, 0, VT_BSTR);
    check("BOOL -> BSTR = \"-1\"", hr == S_OK && bstr_is(V_BSTR(&v), "-1"), NULL);
    VariantClear(&v);
    hr = change(&v, VT_BOOL, &t, VARIANT_ALPHABOOL, VT_BSTR);
    check("BOOL -> BSTR ALPHABOOL = \"True\"", hr == S_OK && bstr_is(V_BSTR(&v), "True"), NULL);
    VariantClear(&v);
    hr = change(&v, VT_BSTR, L"false", 0, VT_BOOL);
    check("BSTR \"false\" -> BOOL", hr == S_OK && V_BOOL(&v) == VARIANT_FALSE, NULL);
    static const struct {
        double v;
        const char *s;
    } reals[] = { { 0.1, "0.1" },         { 1e20, "1E+20" },       { 123456789012345.0, "123456789012345" },
                  { -0.000012, "-1.2E-05" }, { 3.14159265358979, "3.14159265358979" }, { 1.0 / 3, "0.333333333333333" },
                  { 100, "100" },         { 0.5, "0.5" } };
    for (unsigned k = 0; k < sizeof reals / sizeof reals[0]; k++) {
        char name[64];
        d = reals[k].v;
        hr = change(&v, VT_R8, &d, 0, VT_BSTR);
        bstr_a(V_BSTR(&v), a, sizeof a);
        wnsprintfA(name, sizeof name, "R8 -> BSTR \"%s\"", reals[k].s);
        check(name, hr == S_OK && !lstrcmpA(a, reals[k].s), "got \"%s\"", a);
        VariantClear(&v);
    }
    d = 1.23456;
    hr = change(&v, VT_R8, &d, 0, VT_CY);
    check("R8 1.23456 -> CY 12346", hr == S_OK && V_CY(&v).int64 == 12346, "%d", (int)V_CY(&v).int64);
    VARIANT s;
    VariantInit(&s);
    hr = VariantChangeType(&s, &v, 0, VT_BSTR);
    bstr_a(V_BSTR(&s), a, sizeof a);
    check("CY -> BSTR \"1.2346\"", hr == S_OK && !lstrcmpA(a, "1.2346"), "%s", a);
    VariantClear(&s);

    /* dates */
    SYSTEMTIME st = { 1998, 1, 0, 2, 15, 4, 5, 0 }, back;
    double dt = 0;
    BOOL ok = SystemTimeToVariantTime(&st, &dt);
    check("SystemTimeToVariantTime 2 Jan 1998", ok && dt > 35797.627 && dt < 35797.628, "ok=%d", ok);
    ok = VariantTimeToSystemTime(dt, &back);
    check("VariantTimeToSystemTime round trip", ok && back.wYear == 1998 && back.wMonth == 1 && back.wDay == 2 &&
                                                    back.wHour == 15 && back.wMinute == 4 && back.wSecond == 5 &&
                                                    back.wDayOfWeek == 5,
          "%u-%u-%u %u:%u:%u dow %u", back.wYear, back.wMonth, back.wDay, back.wHour, back.wMinute, back.wSecond,
          back.wDayOfWeek);
    hr = change(&v, VT_DATE, &dt, 0, VT_BSTR);
    bstr_a(V_BSTR(&v), a, sizeof a);
    check("DATE -> BSTR", hr == S_OK && !lstrcmpA(a, "1/2/1998 3:04:05 PM"), "%s", a);
    VariantClear(&v);
    DATE dd = 0;
    hr = VarDateFromStr(L"1/2/1998", LOCALE_USER_DEFAULT, 0, &dd);
    check("VarDateFromStr 1/2/1998 = 35797", hr == S_OK && dd == 35797.0, "hr=%08x", hr);
    hr = VarDateFromStr(L"January 2, 1998 3:04:05 PM", LOCALE_USER_DEFAULT, 0, &dd);
    check("VarDateFromStr long form", hr == S_OK && dd > 35797.627 && dd < 35797.628, "hr=%08x", hr);
    ok = VariantTimeToSystemTime(-1.25, &back);
    check("negative DATE is 29 Dec 1899 06:00", ok && back.wYear == 1899 && back.wMonth == 12 && back.wDay == 29 &&
                                                   back.wHour == 6,
          "%u-%u-%u %u", back.wYear, back.wMonth, back.wDay, back.wHour);
    USHORT dosd = 0, dost = 0;
    ok = VariantTimeToDosDateTime(dt, &dosd, &dost);
    double dt2 = 0;
    BOOL ok2 = DosDateTimeToVariantTime(dosd, dost, &dt2);
    check("DOS date/time round trip", ok && ok2 && dt2 > 35797.627 && dt2 < 35797.628, "%x %x", dosd, dost);

    /* copies */
    VARIANT x, y;
    VariantInit(&x);
    VariantInit(&y);
    V_VT(&x) = VT_BSTR;
    V_BSTR(&x) = SysAllocString(L"copy me");
    hr = VariantCopy(&y, &x);
    check("VariantCopy deep-copies BSTR", hr == S_OK && V_BSTR(&y) != V_BSTR(&x) && bstr_is(V_BSTR(&y), "copy me"), NULL);
    VariantClear(&x);
    VariantClear(&y);
    check("VariantClear -> VT_EMPTY", V_VT(&x) == VT_EMPTY && V_VT(&y) == VT_EMPTY, NULL);
    LONG ref = 42;
    V_VT(&x) = VT_I4 | VT_BYREF;
    V_I4REF(&x) = &ref;
    hr = VariantCopyInd(&y, &x);
    check("VariantCopyInd", hr == S_OK && V_VT(&y) == VT_I4 && V_I4(&y) == 42, NULL);
    V_VT(&x) = 0x7FF;
    check("VariantClear bad type", VariantClear(&x) == DISP_E_BADVARTYPE, NULL);

    /* arithmetic */
    VARIANT l, r, o;
    V_VT(&l) = VT_I2;
    V_I2(&l) = 30000;
    V_VT(&r) = VT_I2;
    V_I2(&r) = 30000;
    hr = VarAdd(&l, &r, &o);
    check("VarAdd I2 overflow promotes to I4", hr == S_OK && V_VT(&o) == VT_I4 && V_I4(&o) == 60000, "vt=%d", V_VT(&o));
    V_VT(&l) = VT_BSTR;
    V_BSTR(&l) = SysAllocString(L"ab");
    V_VT(&r) = VT_I4;
    V_I4(&r) = 7;
    hr = VarCat(&l, &r, &o);
    check("VarCat BSTR & I4", hr == S_OK && bstr_is(V_BSTR(&o), "ab7"), NULL);
    VariantClear(&l);
    VariantClear(&o);

    /* SAFEARRAYs */
    SAFEARRAYBOUND bnd = { 5, 1 };
    SAFEARRAY *sa = SafeArrayCreate(VT_I4, 1, &bnd);
    LONG lb = 0, ub = 0;
    SafeArrayGetLBound(sa, 1, &lb);
    SafeArrayGetUBound(sa, 1, &ub);
    check("SafeArrayCreate 1-D bounds", sa && lb == 1 && ub == 5 && SafeArrayGetDim(sa) == 1 &&
                                            SafeArrayGetElemsize(sa) == 4,
          "lb=%d ub=%d", lb, ub);
    for (LONG k = 1; k <= 5; k++) {
        LONG val = k * k;
        SafeArrayPutElement(sa, &k, &val);
    }
    LONG idx = 4, got = 0;
    hr = SafeArrayGetElement(sa, &idx, &got);
    check("SafeArray Put/GetElement", hr == S_OK && got == 16, "%d", got);
    idx = 6;
    check("SafeArrayGetElement out of range", SafeArrayGetElement(sa, &idx, &got) == DISP_E_BADINDEX, NULL);
    LONG *data = NULL;
    hr = SafeArrayAccessData(sa, (void **)&data);
    check("SafeArrayAccessData", hr == S_OK && data && data[0] == 1 && data[4] == 25, NULL);
    check("SafeArrayDestroy while locked", SafeArrayDestroy(sa) == DISP_E_ARRAYISLOCKED, NULL);
    SafeArrayUnaccessData(sa);
    SAFEARRAYBOUND nb = { 8, 1 };
    hr = SafeArrayRedim(sa, &nb);
    idx = 5;
    SafeArrayGetElement(sa, &idx, &got);
    SafeArrayGetUBound(sa, 1, &ub);
    check("SafeArrayRedim keeps data", hr == S_OK && got == 25 && ub == 8, "got=%d ub=%d", got, ub);
    SAFEARRAY *cp = NULL;
    hr = SafeArrayCopy(sa, &cp);
    idx = 3;
    got = 0;
    SafeArrayGetElement(cp, &idx, &got);
    check("SafeArrayCopy", hr == S_OK && got == 9, NULL);
    VARTYPE vt = 0;
    SafeArrayGetVartype(cp, &vt);
    check("SafeArrayGetVartype", vt == VT_I4, "%d", vt);
    SafeArrayDestroy(cp);
    check("SafeArrayDestroy", SafeArrayDestroy(sa) == S_OK, NULL);

    SAFEARRAYBOUND b2[2] = { { 3, 0 }, { 4, 10 } };
    sa = SafeArrayCreate(VT_BSTR, 2, b2);
    LONG ix[2] = { 2, 13 };
    BSTR put = SysAllocString(L"cell");
    hr = SafeArrayPutElement(sa, ix, put);
    SysFreeString(put);
    BSTR out = NULL;
    hr = SafeArrayGetElement(sa, ix, &out);
    SafeArrayGetLBound(sa, 2, &lb);
    SafeArrayGetUBound(sa, 2, &ub);
    BSTR *cells = sa->pvData;
    check("SafeArray 2-D BSTR (column-major, bounds by dimension)",
          hr == S_OK && bstr_is(out, "cell") && lb == 10 && ub == 13 && bstr_is(cells[2 + 3 * 3], "cell"),
          "lb=%d ub=%d", lb, ub);
    SysFreeString(out);
    SafeArrayDestroy(sa);
    sa = SafeArrayCreateVector(VT_UI1, 0, 3);
    check("SafeArrayCreateVector", sa && sa->cDims == 1 && sa->rgsabound[0].cElements == 3, NULL);
    SafeArrayDestroy(sa);

    /* error objects (OLEAUT32 forwards these to OLE32) */
    ICreateErrorInfo *cei = NULL;
    hr = CreateErrorInfo(&cei);
    IErrorInfo *ei = NULL, *back_ei = NULL;
    if (SUCCEEDED(hr)) {
        ICreateErrorInfo_SetDescription(cei, L"broken");
        ICreateErrorInfo_QueryInterface(cei, &IID_IErrorInfo, (void **)&ei);
        SetErrorInfo(0, ei);
        IErrorInfo_Release(ei);
        ICreateErrorInfo_Release(cei);
    }
    BSTR desc = NULL;
    HRESULT hr2 = GetErrorInfo(0, &back_ei);
    if (hr2 == S_OK) {
        IErrorInfo_GetDescription(back_ei, &desc);
        IErrorInfo_Release(back_ei);
    }
    check("Create/Set/GetErrorInfo", hr == S_OK && hr2 == S_OK && bstr_is(desc, "broken"), "hr=%08x/%08x", hr, hr2);
    SysFreeString(desc);
    check("GetErrorInfo empty afterwards", GetErrorInfo(0, &back_ei) == S_FALSE, NULL);
    ITypeLib *tl = (ITypeLib *)1;
    hr = LoadTypeLib(L"C:\\NOPE.TLB", &tl);
    check("LoadTypeLib -> TYPE_E_CANTLOADLIBRARY", hr == TYPE_E_CANTLOADLIBRARY && !tl, "hr=%08x", hr);
}

/* ================================================================== OLE32 */
static const GUID clsid_unknown = { 0x12345678, 0x1234, 0x5678, { 0x9A, 0xBC, 0xDE, 0xF0, 0x12, 0x34, 0x56, 0x78 } };
static const GUID clsid_shelllink_ = { 0x00021401, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID iid_shelllinka_ = { 0x000214EE, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID iid_persistfile_ = { 0x0000010B, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID iid_unknown_ = { 0, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID iid_classfactory_ = { 1, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

static HRESULT WINAPI tcf_qi(IClassFactory *f, REFIID r, void **o)
{
    *o = f;
    return S_OK;
}
static ULONG WINAPI tcf_addref(IClassFactory *f) { return 2; }
static ULONG WINAPI tcf_release(IClassFactory *f) { return 1; }
static HRESULT WINAPI tcf_create(IClassFactory *f, IUnknown *o, REFIID r, void **out)
{
    *out = (void *)0x1234;
    return S_OK;
}
static HRESULT WINAPI tcf_lock(IClassFactory *f, BOOL l) { return S_OK; }
static IClassFactoryVtbl tcf_vtbl = { tcf_qi, tcf_addref, tcf_release, tcf_create, tcf_lock };
static IClassFactory test_factory = { &tcf_vtbl };

static void test_ole32(void)
{
    void *obj = (void *)1;
    HRESULT hr = CoCreateInstance(&clsid_unknown, NULL, CLSCTX_INPROC_SERVER, &iid_unknown_, &obj);
    check("CoCreateInstance before CoInitialize -> CO_E_NOTINITIALIZED", hr == CO_E_NOTINITIALIZED && !obj, "hr=%08x", hr);
    hr = CoInitialize(NULL);
    check("CoInitialize -> S_OK", hr == S_OK, "hr=%08x", hr);
    HRESULT hr2 = CoInitialize(NULL);
    check("second CoInitialize -> S_FALSE", hr2 == S_FALSE, "hr=%08x", hr2);
    CoUninitialize();
    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    check("CoInitializeEx other model -> RPC_E_CHANGED_MODE", hr == RPC_E_CHANGED_MODE, "hr=%08x", hr);
    hr = CoCreateInstance(&clsid_unknown, NULL, CLSCTX_ALL, &iid_unknown_, &obj);
    check("CoCreateInstance unregistered -> REGDB_E_CLASSNOTREG", hr == REGDB_E_CLASSNOTREG && !obj, "hr=%08x", hr);

    DWORD cookie = 0;
    hr = CoRegisterClassObject(&clsid_unknown, (IUnknown *)&test_factory, CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE,
                               &cookie);
    hr2 = CoCreateInstance(&clsid_unknown, NULL, CLSCTX_INPROC_SERVER, &iid_unknown_, &obj);
    check("CoRegisterClassObject + CoCreateInstance", hr == S_OK && hr2 == S_OK && obj == (void *)0x1234,
          "hr=%08x/%08x", hr, hr2);
    CoRevokeClassObject(cookie);
    hr = CoCreateInstance(&clsid_unknown, NULL, CLSCTX_INPROC_SERVER, &iid_unknown_, &obj);
    check("after CoRevokeClassObject", hr == REGDB_E_CLASSNOTREG, "hr=%08x", hr);

    WCHAR s[40];
    GUID g, g2;
    int n = StringFromGUID2(&clsid_unknown, s, 40);
    hr = CLSIDFromString(s, &g);
    char a[40];
    for (int i = 0; i < 39; i++)
        a[i] = (char)s[i];
    check("StringFromGUID2 / CLSIDFromString", n == 39 && hr == S_OK && IsEqualGUID(&g, &clsid_unknown) &&
                                                   !lstrcmpA(a, "{12345678-1234-5678-9ABC-DEF012345678}"),
          "%s", a);
    hr = CLSIDFromString(L"{not a guid}", &g);
    check("CLSIDFromString garbage -> CO_E_CLASSSTRING", hr == CO_E_CLASSSTRING, "hr=%08x", hr);
    hr = IIDFromString(L"{bad", &g);
    check("IIDFromString bad -> error", FAILED(hr), "hr=%08x", hr);
    CoCreateGuid(&g);
    CoCreateGuid(&g2);
    check("CoCreateGuid v4 and unique", (g.Data3 >> 12) == 4 && (g.Data4[0] & 0xC0) == 0x80 && !IsEqualGUID(&g, &g2),
          NULL);
    LPOLESTR ps = NULL;
    hr = StringFromCLSID(&clsid_unknown, &ps);
    check("StringFromCLSID", hr == S_OK && ps && ps[0] == '{' && lstrlenW(ps) == 38, NULL);
    CoTaskMemFree(ps);

    IMalloc *m = NULL;
    CoGetMalloc(1, &m);
    void *p = CoTaskMemAlloc(100);
    check("CoTaskMemAlloc / IMalloc::GetSize", p && m && IMalloc_GetSize(m, p) >= 100, NULL);
    p = CoTaskMemRealloc(p, 5000);
    check("CoTaskMemRealloc", p != NULL, NULL);
    CoTaskMemFree(p);

    IStream *st = NULL;
    hr = CreateStreamOnHGlobal(NULL, TRUE, &st);
    ULONG w = 0, rd = 0;
    char buf[32] = "";
    LARGE_INTEGER zero = { { 0, 0 } };
    ULARGE_INTEGER pos;
    if (st) {
        IStream_Write(st, "stream data", 11, &w);
        IStream_Seek(st, zero, STREAM_SEEK_SET, &pos);
        IStream_Read(st, buf, sizeof buf, &rd);
    }
    HGLOBAL hg = NULL;
    GetHGlobalFromStream(st, &hg);
    STATSTG ss;
    memset(&ss, 0, sizeof ss);
    if (st)
        IStream_Stat(st, &ss, STATFLAG_NONAME);
    check("CreateStreamOnHGlobal write/seek/read/stat", hr == S_OK && w == 11 && rd == 11 && !memcmp(buf, "stream data", 11) &&
                                                          hg && ss.cbSize.QuadPart == 11,
          "w=%u rd=%u", w, rd);
    if (st)
        IStream_Release(st);
    ILockBytes *lb = NULL;
    hr = CreateILockBytesOnHGlobal(NULL, TRUE, &lb);
    ULARGE_INTEGER off = { { 100, 0 } };
    if (lb) {
        ILockBytes_WriteAt(lb, off, "xy", 2, &w);
        ILockBytes_ReadAt(lb, off, buf, 2, &rd);
        ILockBytes_Release(lb);
    }
    check("CreateILockBytesOnHGlobal", hr == S_OK && rd == 2 && !memcmp(buf, "xy", 2), NULL);
    IStorage *stg = (IStorage *)1;
    hr = StgOpenStorage(L"C:\\NO_SUCH.DOC", NULL, STGM_READ, NULL, 0, &stg);
    check("StgOpenStorage missing -> STG_E_FILENOTFOUND", hr == STG_E_FILENOTFOUND && !stg, "hr=%08x", hr);
    hr = StgCreateDocfile(L"C:\\SHTEST\\NEW.DOC", STGM_CREATE, 0, &stg);
    check("StgCreateDocfile -> STG_E_INVALIDFUNCTION", hr == STG_E_INVALIDFUNCTION, "hr=%08x", hr);
    DWORD eff = 99;
    hr = DoDragDrop((IDataObject *)1, (IDropSource *)1, DROPEFFECT_COPY, &eff);
    check("DoDragDrop -> DRAGDROP_S_CANCEL", hr == DRAGDROP_S_CANCEL && eff == DROPEFFECT_NONE, "hr=%08x", hr);

    /* shell links through COM */
    IShellLinkA *sl = NULL;
    hr = CoCreateInstance(&clsid_shelllink_, NULL, CLSCTX_INPROC_SERVER, &iid_shelllinka_, (void **)&sl);
    check("CoCreateInstance(CLSID_ShellLink)", hr == S_OK && sl, "hr=%08x", hr);
    if (sl) {
        IPersistFile *pf = NULL;
        IShellLinkA_SetPath(sl, "C:\\SHTEST\\README.TXT");
        IShellLinkA_SetDescription(sl, "Read me");
        IShellLinkA_SetArguments(sl, "/x");
        IShellLinkA_SetWorkingDirectory(sl, "C:\\SHTEST");
        hr = IShellLinkA_QueryInterface(sl, &iid_persistfile_, (void **)&pf);
        if (pf) {
            hr = IPersistFile_Save(pf, L"C:\\SHTEST\\README.LNK", TRUE);
            IPersistFile_Release(pf);
        }
        IShellLinkA_Release(sl);
        check("IPersistFile::Save shortcut", hr == S_OK && exists("C:\\SHTEST\\README.LNK"), "hr=%08x", hr);
        sl = NULL;
        CoCreateInstance(&clsid_shelllink_, NULL, CLSCTX_INPROC_SERVER, &iid_shelllinka_, (void **)&sl);
        char path[MAX_PATH] = "", desc[64] = "", args[64] = "";
        if (sl) {
            IShellLinkA_QueryInterface(sl, &iid_persistfile_, (void **)&pf);
            hr = pf ? IPersistFile_Load(pf, L"C:\\SHTEST\\README.LNK", STGM_READ) : E_FAIL;
            if (pf)
                IPersistFile_Release(pf);
            IShellLinkA_GetPath(sl, path, MAX_PATH, NULL, 0);
            IShellLinkA_GetDescription(sl, desc, sizeof desc);
            IShellLinkA_GetArguments(sl, args, sizeof args);
            IShellLinkA_Release(sl);
        }
        check("IPersistFile::Load shortcut", hr == S_OK && !lstrcmpiA(path, "C:\\SHTEST\\README.TXT") &&
                                                 !lstrcmpA(desc, "Read me") && !lstrcmpA(args, "/x"),
              "hr=%08x %s|%s|%s", hr, path, desc, args);
    }
    IClassFactory *cf = NULL;
    hr = CoGetClassObject(&clsid_shelllink_, CLSCTX_INPROC_SERVER, NULL, &iid_classfactory_, (void **)&cf);
    check("CoGetClassObject(ShellLink) via SHELL32 DllGetClassObject", hr == S_OK && cf, "hr=%08x", hr);
    if (cf)
        IClassFactory_Release(cf);
    hr = OleInitialize(NULL);
    check("OleInitialize", SUCCEEDED(hr), "hr=%08x", hr);
    hr = OleSetClipboard(NULL);
    check("OleSetClipboard(NULL)", hr == S_OK, "hr=%08x", hr);
    OleUninitialize();
}

/* ================================================================== SHELL32 odds and ends */
static void test_shell_misc(void)
{
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(L"\"C:\\Pro gram\\app.exe\" one \"two words\" a\\\\\\\"b \"c\\\\\" d\"\"e", &argc);
    char a[6][64];
    for (int i = 0; i < 6 && argv && i < argc; i++) {
        int k = 0;
        for (; argv[i][k] && k < 63; k++)
            a[i][k] = (char)argv[i][k];
        a[i][k] = 0;
    }
    check("CommandLineToArgvW", argv && argc == 6 && !lstrcmpA(a[0], "C:\\Pro gram\\app.exe") && !lstrcmpA(a[1], "one") &&
                                    !lstrcmpA(a[2], "two words") && !lstrcmpA(a[3], "a\\\"b") && !lstrcmpA(a[4], "c\\") &&
                                    !lstrcmpA(a[5], "de"),
          "argc=%d [%s][%s][%s][%s][%s]", argc, argc > 1 ? a[1] : "", argc > 2 ? a[2] : "", argc > 3 ? a[3] : "",
          argc > 4 ? a[4] : "", argc > 5 ? a[5] : "");
    LocalFree(argv);

    SHFILEINFOA fi;
    memset(&fi, 0, sizeof fi);
    DWORD_PTR r = SHGetFileInfoA("C:\\SHTEST\\README.TXT", 0, &fi, sizeof fi, SHGFI_TYPENAME | SHGFI_DISPLAYNAME | SHGFI_ICON | SHGFI_ATTRIBUTES);
    check("SHGetFileInfo .txt", r && !lstrcmpA(fi.szTypeName, "Text Document") && !lstrcmpA(fi.szDisplayName, "README.TXT") &&
                                    fi.hIcon && (fi.dwAttributes & SFGAO_FILESYSTEM),
          "type=%s name=%s icon=%p", fi.szTypeName, fi.szDisplayName, fi.hIcon);
    if (fi.hIcon)
        DestroyIcon(fi.hIcon);
    memset(&fi, 0, sizeof fi);
    r = SHGetFileInfoA("C:\\INFINITY", 0, &fi, sizeof fi, SHGFI_TYPENAME | SHGFI_ATTRIBUTES | SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
    check("SHGetFileInfo folder", !lstrcmpA(fi.szTypeName, "File Folder") && (fi.dwAttributes & SFGAO_FOLDER) &&
                                      fi.iIcon == 3,
          "type=%s icon=%d", fi.szTypeName, fi.iIcon);
    memset(&fi, 0, sizeof fi);
    r = SHGetFileInfoA("anything.bmp", FILE_ATTRIBUTE_NORMAL, &fi, sizeof fi, SHGFI_USEFILEATTRIBUTES | SHGFI_TYPENAME);
    check("SHGetFileInfo USEFILEATTRIBUTES", r && fi.szTypeName[0], "%s", fi.szTypeName);
    r = SHGetFileInfoA(self_path, 0, NULL, 0, SHGFI_EXETYPE);
    check("SHGetFileInfo EXETYPE (PE GUI 4.0)", LOWORD(r) == 0x4550 && HIWORD(r) == 0x0400, "%08x", (unsigned)r);

    char shell[MAX_PATH];
    GetSystemDirectoryA(shell, MAX_PATH);
    lstrcatA(shell, "\\SHELL32.DLL");
    UINT count = (UINT)(UINT_PTR)ExtractIconA(NULL, shell, (UINT)-1);
    check("ExtractIcon(SHELL32, -1) count", count >= 40, "%u", count);
    HICON ic = ExtractIconA(NULL, shell, 3);
    check("ExtractIcon(SHELL32, 3)", ic != NULL && ic != (HICON)1, "%p", ic);
    if (ic)
        DestroyIcon(ic);
    ic = ExtractIconA(NULL, self_path, 0);
    ICONINFO ii;
    BOOL ok = ic && GetIconInfo(ic, &ii);
    check("ExtractIcon(SHTEST.EXE, 0) from RT_GROUP_ICON", ok, "%p", ic);
    if (ok) {
        if (ii.hbmColor)
            DeleteObject(ii.hbmColor);
        if (ii.hbmMask)
            DeleteObject(ii.hbmMask);
    }
    if (ic)
        DestroyIcon(ic);
    HICON large = NULL, small = NULL;
    UINT got = ExtractIconExA(self_path, 0, &large, &small, 1);
    check("ExtractIconEx large+small", got == 1 && large && small, "%u", got);
    check("ExtractIcon on a text file = 1", ExtractIconA(NULL, "C:\\SHTEST\\README.TXT", 0) == (HICON)1, NULL);
    WORD idx = 0;
    char p[MAX_PATH];
    lstrcpyA(p, "C:\\SHTEST\\README.TXT");
    ic = ExtractAssociatedIconA(NULL, p, &idx);
    check("ExtractAssociatedIcon", ic != NULL, NULL);

    LPITEMIDLIST pidl = ILCreateFromPathA("C:\\INFINITY\\SYSTEM");
    LPITEMIDLIST cl = ILClone(pidl);
    ok = SHGetPathFromIDListA(cl, p);
    check("ILCreateFromPath/ILClone/SHGetPathFromIDList", pidl && ILIsEqual(pidl, cl) && ok &&
                                                              !lstrcmpiA(p, "C:\\INFINITY\\SYSTEM") && ILGetSize(pidl) > 2,
          "%s", p);
    LPITEMIDLIST parent = ILClone(pidl);
    ILRemoveLastID(parent);
    SHGetPathFromIDListA(parent, p);
    check("ILRemoveLastID / ILIsParent", !lstrcmpiA(p, "C:\\INFINITY") && ILIsParent(parent, pidl, TRUE), "%s", p);
    LPITEMIDLIST last = ILClone(ILFindLastID(pidl));
    LPITEMIDLIST comb = ILCombine(parent, last);
    check("ILCombine", ILIsEqual(comb, pidl), NULL);
    ILFree(comb);
    ILFree(last);
    ILFree(parent);
    ILFree(cl);
    ILFree(pidl);

    IShellFolder *desk = NULL;
    HRESULT hr = SHGetDesktopFolder(&desk);
    int items = 0;
    if (desk) {
        LPITEMIDLIST folder = NULL;
        ULONG eaten;
        hr = IShellFolder_ParseDisplayName(desk, NULL, NULL, L"C:\\SHTEST", &eaten, &folder, NULL);
        IShellFolder *sub = NULL;
        if (SUCCEEDED(hr))
            hr = IShellFolder_BindToObject(desk, folder, NULL, &IID_IShellFolder, (void **)&sub);
        if (sub) {
            IEnumIDList *en = NULL;
            IShellFolder_EnumObjects(sub, NULL, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &en);
            LPITEMIDLIST it;
            ULONG n;
            while (en && IEnumIDList_Next(en, 1, &it, &n) == S_OK) {
                items++;
                CoTaskMemFree(it);
            }
            if (en)
                IEnumIDList_Release(en);
            IShellFolder_Release(sub);
        }
        CoTaskMemFree(folder);
        IShellFolder_Release(desk);
    }
    check("SHGetDesktopFolder parse/bind/enum", desk && SUCCEEDED(hr) && items >= 3, "hr=%08x items=%d", hr, items);

    /* WM_DROPFILES payload */
    HGLOBAL hd = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + 64);
    DROPFILES *df = GlobalLock(hd);
    df->pFiles = sizeof(DROPFILES);
    df->pt.x = 10;
    df->pt.y = 20;
    lstrcpyA((char *)(df + 1), "C:\\A.TXT");
    lstrcpyA((char *)(df + 1) + 9, "C:\\B.TXT");
    GlobalUnlock(hd);
    char f1[MAX_PATH];
    UINT nf = DragQueryFileA((HDROP)hd, 0xFFFFFFFF, NULL, 0);
    UINT l1 = DragQueryFileA((HDROP)hd, 1, NULL, 0);
    DragQueryFileA((HDROP)hd, 1, f1, MAX_PATH);
    POINT pt;
    BOOL client = DragQueryPoint((HDROP)hd, &pt);
    check("DragQueryFile/Point", nf == 2 && l1 == 8 && !lstrcmpA(f1, "C:\\B.TXT") && client && pt.x == 10 && pt.y == 20,
          "n=%u len=%u %s", nf, l1, f1);
    DragFinish((HDROP)hd);

    SHAddToRecentDocs(SHARD_PATHA, "C:\\SHTEST\\README.TXT");
    check("SHAddToRecentDocs writes a shortcut", exists("C:\\INFINITY\\RECENT\\README.TXT.lnk"), NULL);
    APPBARDATA abd;
    memset(&abd, 0, sizeof abd);
    abd.cbSize = sizeof abd;
    r = SHAppBarMessage(ABM_GETTASKBARPOS, &abd);
    check("SHAppBarMessage(ABM_GETTASKBARPOS)", r && abd.rc.bottom > abd.rc.top && abd.uEdge == ABE_BOTTOM,
          "%d,%d-%d,%d", abd.rc.left, abd.rc.top, abd.rc.right, abd.rc.bottom);
    SHQUERYRBINFO rb;
    rb.cbSize = sizeof rb;
    rb.i64NumItems = 99;
    hr = SHQueryRecycleBinA("C:\\", &rb);
    check("SHQueryRecycleBin empty", hr == S_OK && rb.i64NumItems == 0, NULL);
    NOTIFYICONDATAA nid;
    memset(&nid, 0, sizeof nid);
    nid.cbSize = 88;
    nid.uFlags = NIF_TIP;
    lstrcpyA(nid.szTip, "shtest");
    HWND owner = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 1, 1, NULL, NULL, NULL, NULL);
    nid.hWnd = owner;
    nid.uID = 1;
    BOOL tray = Shell_NotifyIconA(NIM_ADD, &nid);
    if (tray)
        Shell_NotifyIconA(NIM_DELETE, &nid);
    DestroyWindow(owner);
    check("Shell_NotifyIcon answers (FALSE without a tray)", tray == (FindWindowA("Shell_TrayWnd", NULL) != NULL), "%d",
          tray);
    if (tray)
        Shell_NotifyIconA(NIM_DELETE, &nid);
    IMalloc *m = NULL;
    SHGetMalloc(&m);
    void *mp = m ? IMalloc_Alloc(m, 32) : NULL;
    check("SHGetMalloc", mp != NULL, NULL);
    CoTaskMemFree(mp); /* the shell allocator and the task allocator agree */
}

/* ================================================================== the small DLLs */
static void test_small(void)
{
    char user[64];
    DWORD n = sizeof user;
    DWORD r = WNetGetUserA(NULL, user, &n);
    check("WNetGetUserA", r == WN_SUCCESS && user[0], "%u %s", r, user);
    NETRESOURCEA nr;
    memset(&nr, 0, sizeof nr);
    nr.dwType = RESOURCETYPE_DISK;
    nr.lpRemoteName = "\\\\SERVER\\SHARE";
    r = WNetAddConnection2A(&nr, NULL, NULL, 0);
    check("WNetAddConnection2A -> ERROR_NO_NETWORK", r == ERROR_NO_NETWORK, "%u", r);
    char remote[64];
    n = sizeof remote;
    r = WNetGetConnectionA("C:", remote, &n);
    check("WNetGetConnectionA local drive -> ERROR_NOT_CONNECTED", r == ERROR_NOT_CONNECTED, "%u", r);

    DWORD need = 5, ret = 5;
    BOOL ok = EnumPrintersA(PRINTER_ENUM_LOCAL, NULL, 2, NULL, 0, &need, &ret);
    check("EnumPrinters: none", ok && need == 0 && ret == 0, NULL);
    HANDLE ph = (HANDLE)1;
    ok = OpenPrinterA("Printer", &ph, NULL);
    check("OpenPrinter fails", !ok && !ph && GetLastError() == ERROR_INVALID_PRINTER_NAME, "%u", GetLastError());
    char pn[64];
    n = sizeof pn;
    check("GetDefaultPrinter fails", !GetDefaultPrinterA(pn, &n), NULL);

    check("ImmGetContext NULL / ImmIsIME FALSE", !ImmGetContext(GetDesktopWindow()) && !ImmIsIME(GetKeyboardLayout(0)), NULL);
    check("ImmAssociateContext", ImmAssociateContext(GetDesktopWindow(), NULL) == NULL, NULL);

    HINSTANCE inst = GetModuleHandleA(NULL);
    check("Ctl3dRegister/AutoSubclass", Ctl3dRegister(inst) && Ctl3dAutoSubclass(inst) && Ctl3dGetVer() >= 0x200, NULL);
    Ctl3dUnregister(inst);
}

/* ================================================================== the windows */
static DWORD WINAPI closer(LPVOID title)
{
    for (int i = 0; i < 60; i++) {
        Sleep(100);
        HWND h = FindWindowA(NULL, (LPCSTR)title);
        if (h) {
            Sleep(2500); /* long enough for a screenshot */
            PostMessageA(h, WM_COMMAND, IDOK, 0);
            return 1;
        }
    }
    return 0;
}

static int CALLBACK browse_cb(HWND h, UINT msg, LPARAM lp, LPARAM data)
{
    if (msg == BFFM_INITIALIZED)
        SendMessageA(h, BFFM_SETSELECTIONA, TRUE, (LPARAM) "C:\\INFINITY\\SYSTEM");
    return 0;
}

static void test_windows(void)
{
    HANDLE t = CreateThread(NULL, 0, closer, "About Shell Test", 0, NULL);
    ShellAboutA(NULL, "Shell Test#Infinity 95 shell components", "SHTEST.EXE self test", NULL);
    check("ShellAbout shows and closes", WaitForSingleObject(t, 5000) == WAIT_OBJECT_0, NULL);
    CloseHandle(t);

    char disp[MAX_PATH] = "", path[MAX_PATH] = "";
    BROWSEINFOA bi;
    memset(&bi, 0, sizeof bi);
    bi.pszDisplayName = disp;
    bi.lpszTitle = "Choose the folder for SHTEST:";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_STATUSTEXT;
    bi.lpfn = browse_cb;
    t = CreateThread(NULL, 0, closer, "Browse for Folder", 0, NULL);
    LPITEMIDLIST pidl = SHBrowseForFolderA(&bi);
    BOOL ok = pidl && SHGetPathFromIDListA(pidl, path);
    check("SHBrowseForFolder with BFFM_SETSELECTION", ok && !lstrcmpiA(path, "C:\\INFINITY\\SYSTEM") &&
                                                          !lstrcmpiA(disp, "SYSTEM"),
          "%s / %s", path, disp);
    CoTaskMemFree(pidl);
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    if (cmd && StrStrIA(cmd, "/child")) {
        int code = 0;
        StrToIntExA(PathGetArgsA(StrStrIA(cmd, "/child")), 0, &code);
        return code;
    }
    GetModuleFileNameA(NULL, self_path, MAX_PATH);
    logf("SHTEST: start (%s)", self_path);
    test_folders();
    test_paths();
    test_registry();
    test_exec();
    test_fileop();
    test_lz(); /* writes the compressed file test_version installs */
    test_version();
    test_oleaut();
    test_ole32();
    test_shell_misc();
    test_small();
    logf("SHTEST: non-interactive checks pass=%d fail=%d", passes, fails);
    test_windows();
    logf("SHTEST DONE pass=%d fail=%d", passes, fails);
    return fails;
}
