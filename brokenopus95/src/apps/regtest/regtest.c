/*
 * Registry boot test. Runs only when C:\INFINITY\REGTEST.CFG exists (the
 * kernel starts it from late_init). The file holds "phase=N"; each phase
 * advances it, so one image booted several times walks through:
 *
 *   1  the API tests (A and W), REG.EXE, persistence markers, then a clean
 *      power off through InitiateSystemShutdown (one marker is written just
 *      before, so only the shutdown flush can have saved it)
 *   2  checks the markers survived, then a flush storm: the host kills QEMU
 *      while hives are being written
 *   3  checks the registry came back after the kill, then truncates
 *      SYSTEM.DAT and waits to be killed
 *   4  checks the loader fell back to SYSTEM.DA0 and said so
 *
 * Every result goes to APP.LOG / the serial port as "regtest: ...".
 */
#include <windows.h>
#include <sddl.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
BOOLEAN WINAPI SystemFunction036(PVOID, ULONG);
LONG WINAPI RegDeleteTreeA(HKEY, LPCSTR);

#define CFG "C:\\INFINITY\\REGTEST.CFG"
#define T_KEY "Software\\RegTest"

static int failures, passes;

static void logf(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int rtl_vsnprintf(char *, size_t, const char *, va_list);
    rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    char line[540];
    rtl_snprintf(line, sizeof line, "regtest: %s", buf);
    OutputDebugStringA(line);
}

static void check(const char *what, int ok)
{
    logf("%-52s %s", what, ok ? "ok" : "FAILED");
    if (ok)
        passes++;
    else
        failures++;
}

static int seq(const char *a, const char *b) { return lstrcmpA(a, b) == 0; }

static int write_cfg(int phase)
{
    HANDLE h = CreateFileA(CFG, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    char b[32];
    int n = rtl_snprintf(b, sizeof b, "phase=%d\r\n", phase);
    DWORD w;
    WriteFile(h, b, n, &w, NULL);
    FlushFileBuffers(h);
    CloseHandle(h);
    return 1;
}

static int read_phase(void)
{
    HANDLE h = CreateFileA(CFG, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    char b[64] = "";
    DWORD got = 0;
    ReadFile(h, b, sizeof b - 1, &got, NULL);
    CloseHandle(h);
    b[got] = 0;
    for (char *p = b; *p; p++)
        if (p[0] == '=' && p[1] >= '0' && p[1] <= '9')
            return p[1] - '0';
    return 1;
}

static int get_sz(HKEY root, const char *path, const char *name, char *out, DWORD n)
{
    HKEY k;
    out[0] = 0;
    if (RegOpenKeyExA(root, path, 0, KEY_READ, &k))
        return 0;
    DWORD t, sz = n;
    LONG rc = RegQueryValueExA(k, name, NULL, &t, (BYTE *)out, &sz);
    RegCloseKey(k);
    return rc == 0 && (t == REG_SZ || t == REG_EXPAND_SZ);
}

static int get_dw(HKEY root, const char *path, const char *name, DWORD *v)
{
    HKEY k;
    if (RegOpenKeyExA(root, path, 0, KEY_READ, &k))
        return 0;
    DWORD t, sz = 4;
    LONG rc = RegQueryValueExA(k, name, NULL, &t, (BYTE *)v, &sz);
    RegCloseKey(k);
    return rc == 0 && sz == 4;
}

static int set_sz(HKEY root, const char *path, const char *name, const char *v)
{
    HKEY k;
    if (RegCreateKeyExA(root, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL))
        return 0;
    LONG rc = RegSetValueExA(k, name, 0, REG_SZ, (const BYTE *)v, lstrlenA(v) + 1);
    RegCloseKey(k);
    return rc == 0;
}

static int set_dw(HKEY root, const char *path, const char *name, DWORD v)
{
    HKEY k;
    if (RegCreateKeyExA(root, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL))
        return 0;
    LONG rc = RegSetValueExA(k, name, 0, REG_DWORD, (const BYTE *)&v, 4);
    RegCloseKey(k);
    return rc == 0;
}

static int run(const char *cmd, DWORD *code)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    char buf[512];
    rtl_snprintf(buf, sizeof buf, "%s", cmd);
    if (!CreateProcessA(NULL, buf, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return 0;
    WaitForSingleObject(pi.hProcess, 20000);
    GetExitCodeProcess(pi.hProcess, code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 1;
}

static int wcseq(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* ------------------------------------------------------------------ phase 1: API tests */
static void test_basic(void)
{
    HKEY k, s;
    DWORD disp = 0, t, sz;
    char buf[1024];
    RegDeleteKeyA(HKEY_CURRENT_USER, T_KEY);
    check("RegCreateKeyExA creates (disposition 1)",
          RegCreateKeyExA(HKEY_CURRENT_USER, T_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, &disp) == 0 &&
              disp == REG_CREATED_NEW_KEY);
    RegCloseKey(k);
    check("RegCreateKeyExA opens existing (disposition 2)",
          RegCreateKeyExA(HKEY_CURRENT_USER, T_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, &disp) == 0 &&
              disp == REG_OPENED_EXISTING_KEY);

    static const BYTE multi[] = "a\0bc\0";   /* two strings and the final NUL: 6 bytes */
    DWORD dw = 0x12345678, be = 0x01020304;
    BYTE bin[300];
    for (int i = 0; i < 300; i++)
        bin[i] = (BYTE)(i * 7);
    int ok = RegSetValueExA(k, "Str", 0, REG_SZ, (const BYTE *)"Hello", 6) == 0 &&
             RegSetValueExA(k, "Dw", 0, REG_DWORD, (BYTE *)&dw, 4) == 0 &&
             RegSetValueExA(k, "Bin", 0, REG_BINARY, bin, sizeof bin) == 0 &&
             RegSetValueExA(k, "Multi", 0, REG_MULTI_SZ, multi, 6) == 0 &&
             RegSetValueExA(k, "Exp", 0, REG_EXPAND_SZ, (const BYTE *)"%TEMP%\\x", 9) == 0 &&
             RegSetValueExA(k, NULL, 0, REG_SZ, (const BYTE *)"Def", 4) == 0 &&
             RegSetValueExA(k, "Empty", 0, REG_SZ, NULL, 0) == 0 &&
             RegSetValueExA(k, "BE", 0, REG_DWORD_BIG_ENDIAN, (BYTE *)&be, 4) == 0 &&
             RegSetValueExA(k, "None", 0, REG_NONE, NULL, 0) == 0 &&
             RegSetValueExA(k, "Link", 0, REG_LINK, (const BYTE *)"L", 2) == 0;
    check("RegSetValueExA: SZ, DWORD, BINARY, MULTI_SZ, EXPAND_SZ, ...", ok);

    sz = sizeof buf;
    check("query REG_SZ exact", RegQueryValueExA(k, "Str", NULL, &t, (BYTE *)buf, &sz) == 0 && t == REG_SZ &&
                                    sz == 6 && seq(buf, "Hello"));
    sz = 3;
    check("query too small -> ERROR_MORE_DATA + size",
          RegQueryValueExA(k, "Str", NULL, &t, (BYTE *)buf, &sz) == ERROR_MORE_DATA && sz == 6);
    sz = 0;
    check("query NULL buffer -> size only", RegQueryValueExA(k, "Bin", NULL, &t, NULL, &sz) == 0 && sz == 300 &&
                                                t == REG_BINARY);
    sz = 6;
    check("query exactly-sized buffer", RegQueryValueExA(k, "Str", NULL, NULL, (BYTE *)buf, &sz) == 0);
    sz = sizeof buf;
    check("value names are case-insensitive", RegQueryValueExA(k, "sTR", NULL, &t, (BYTE *)buf, &sz) == 0);
    sz = sizeof buf;
    check("missing value -> ERROR_FILE_NOT_FOUND",
          RegQueryValueExA(k, "Nope", NULL, &t, (BYTE *)buf, &sz) == ERROR_FILE_NOT_FOUND);
    sz = sizeof buf;
    check("default value (NULL name)", RegQueryValueExA(k, NULL, NULL, &t, (BYTE *)buf, &sz) == 0 && seq(buf, "Def"));
    sz = sizeof buf;
    check("zero-length value", RegQueryValueExA(k, "Empty", NULL, &t, (BYTE *)buf, &sz) == 0 && sz == 0 && t == REG_SZ);
    sz = sizeof buf;
    check("REG_MULTI_SZ round trip", RegQueryValueExA(k, "Multi", NULL, &t, (BYTE *)buf, &sz) == 0 && sz == 6 &&
                                         !memcmp(buf, multi, 6));
    DWORD v = 0;
    sz = 4;
    check("REG_DWORD round trip", RegQueryValueExA(k, "Dw", NULL, &t, (BYTE *)&v, &sz) == 0 && v == 0x12345678);
    sz = sizeof buf;
    check("REG_BINARY round trip", RegQueryValueExA(k, "Bin", NULL, &t, (BYTE *)buf, &sz) == 0 && sz == 300 &&
                                       !memcmp(buf, bin, 300));

    /* enumeration: creation order, case preserved, stable */
    const char *order[] = { "Str", "Dw", "Bin", "Multi", "Exp", "", "Empty", "BE", "None", "Link" };
    int good = 1;
    for (int pass = 0; pass < 2; pass++)
        for (DWORD i = 0; i < 10; i++) {
            char nm[64];
            DWORD nl = sizeof nm;
            if (RegEnumValueA(k, i, nm, &nl, NULL, &t, NULL, NULL) || !seq(nm, order[i]) || nl != (DWORD)lstrlenA(order[i]))
                good = 0;
        }
    char nm[64];
    DWORD nl = sizeof nm;
    check("RegEnumValueA: creation order, case kept, stable", good);
    check("RegEnumValueA past the end -> ERROR_NO_MORE_ITEMS",
          RegEnumValueA(k, 10, nm, &nl, NULL, NULL, NULL, NULL) == ERROR_NO_MORE_ITEMS);
    nl = 2;
    check("RegEnumValueA small name buffer -> ERROR_MORE_DATA",
          RegEnumValueA(k, 0, nm, &nl, NULL, NULL, NULL, NULL) == ERROR_MORE_DATA);
    nl = sizeof nm;
    sz = 10;
    check("RegEnumValueA small data buffer -> ERROR_MORE_DATA + size",
          RegEnumValueA(k, 2, nm, &nl, NULL, &t, (BYTE *)buf, &sz) == ERROR_MORE_DATA && sz == 300);

    /* subkeys */
    RegCreateKeyA(k, "Sub1", &s);
    RegCloseKey(s);
    RegCreateKeyA(k, "sub2", &s);
    RegCloseKey(s);
    RegCreateKeyA(k, "Sub3\\Deep\\Deeper", &s);
    RegSetValueExA(s, "x", 0, REG_SZ, (const BYTE *)"y", 2);
    RegCloseKey(s);
    good = 1;
    const char *ko[] = { "Sub1", "sub2", "Sub3" };
    for (DWORD i = 0; i < 3; i++) {
        nl = sizeof nm;
        FILETIME ft;
        if (RegEnumKeyExA(k, i, nm, &nl, NULL, NULL, NULL, &ft) || !seq(nm, ko[i]) || !ft.dwHighDateTime)
            good = 0;
    }
    check("RegEnumKeyExA order and last-write time", good);
    check("RegEnumKeyA past the end -> ERROR_NO_MORE_ITEMS", RegEnumKeyA(k, 3, nm, sizeof nm) == ERROR_NO_MORE_ITEMS);
    check("RegEnumKeyA small buffer -> ERROR_MORE_DATA", RegEnumKeyA(k, 0, nm, 3) == ERROR_MORE_DATA);
    DWORD nsub, maxsub, nval, maxvn, maxv;
    check("RegQueryInfoKeyA counts",
          RegQueryInfoKeyA(k, NULL, NULL, NULL, &nsub, &maxsub, NULL, &nval, &maxvn, &maxv, NULL, NULL) == 0 &&
              nsub == 3 && maxsub == 4 && nval == 10 && maxvn == 5 && maxv == 300);
    check("open with path of different case", RegOpenKeyExA(HKEY_CURRENT_USER, "SOFTWARE\\regtest\\SUB3\\deep", 0,
                                                            KEY_READ, &s) == 0);
    RegCloseKey(s);

    /* the Windows 3.1 calls */
    check("RegSetValueA creates subkey default", RegSetValueA(k, "OldSub", REG_SZ, "olddata", 7) == 0);
    LONG lsz = sizeof buf;
    check("RegQueryValueA reads it", RegQueryValueA(k, "OldSub", buf, &lsz) == 0 && seq(buf, "olddata") && lsz == 8);
    lsz = sizeof buf;
    check("RegQueryValueA on key without default -> \"\"",
          RegQueryValueA(k, "Sub1", buf, &lsz) == 0 && buf[0] == 0 && lsz == 1);

    /* RegQueryMultipleValues, RegGetValue */
    VALENTA ve[3] = { { "Str" }, { "Dw" }, { "Bin" } };
    char mbuf[512];
    DWORD tot = 10;
    int mv = RegQueryMultipleValuesA(k, ve, 3, mbuf, &tot) == ERROR_MORE_DATA && tot == 310;
    tot = sizeof mbuf;
    mv = mv && RegQueryMultipleValuesA(k, ve, 3, mbuf, &tot) == 0 && ve[0].ve_valuelen == 6 &&
         seq((char *)ve[0].ve_valueptr, "Hello") && *(DWORD *)ve[1].ve_valueptr == 0x12345678 && ve[2].ve_type == REG_BINARY;
    check("RegQueryMultipleValuesA", mv);
    v = 0;
    sz = 4;
    check("RegGetValueA RRF_RT_REG_DWORD", RegGetValueA(k, NULL, "Dw", RRF_RT_REG_DWORD, &t, &v, &sz) == 0 && v == 0x12345678);
    sz = sizeof buf;
    check("RegGetValueA type mismatch -> ERROR_UNSUPPORTED_TYPE",
          RegGetValueA(k, NULL, "Dw", RRF_RT_REG_SZ, &t, buf, &sz) == 1630);

    /* limits */
    char longname[300];
    memset(longname, 'n', 255);
    longname[255] = 0;
    check("255-char value name accepted", RegSetValueExA(k, longname, 0, REG_SZ, (const BYTE *)"", 1) == 0);
    RegDeleteValueA(k, longname);
    longname[255] = 'n';
    longname[256] = 0;
    check("256-char value name rejected", RegSetValueExA(k, longname, 0, REG_SZ, (const BYTE *)"", 1) != 0);
    check("256-char key name rejected", RegCreateKeyA(k, longname, &s) != 0);
    BYTE *big = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 1024 * 1024 + 16);
    big[100000] = 0x5A;
    sz = 256 * 1024;
    check("256 KB value accepted", RegSetValueExA(k, "Big", 0, REG_BINARY, big, 256 * 1024) == 0 &&
                                       RegQueryValueExA(k, "Big", NULL, &t, big + 300000, &sz) == 0 && sz == 256 * 1024);
    check("value over 1 MB rejected", RegSetValueExA(k, "Huge", 0, REG_BINARY, big, 1024 * 1024 + 1) != 0);
    HeapFree(GetProcessHeap(), 0, big);
    RegDeleteValueA(k, "Big");
    check("RegDeleteValueA", RegDeleteValueA(k, "Link") == 0 && RegDeleteValueA(k, "Link") == ERROR_FILE_NOT_FOUND);

    /* recursive delete and deleted-key handles */
    check("RegDeleteKeyA removes a whole subtree", RegDeleteKeyA(k, "Sub3") == 0 &&
                                                       RegOpenKeyExA(k, "Sub3\\Deep", 0, KEY_READ, &s) == ERROR_FILE_NOT_FOUND);
    RegOpenKeyExA(k, "Sub1", 0, KEY_ALL_ACCESS, &s);
    RegDeleteKeyA(k, "Sub1");
    check("open handle to deleted key -> ERROR_KEY_DELETED",
          RegSetValueExA(s, "x", 0, REG_SZ, (const BYTE *)"y", 2) == ERROR_KEY_DELETED);
    check("closing a deleted key's handle", RegCloseKey(s) == 0);
    check("RegCloseKey on a bad handle fails", RegCloseKey((HKEY)0x1234) != 0);
    check("RegFlushKey", RegFlushKey(k) == 0);
    RegCloseKey(k);
}

static void test_wide(void)
{
    HKEY k, w;
    DWORD t, sz, disp;
    WCHAR wb[128];
    char ab[128];
    RegOpenKeyExA(HKEY_CURRENT_USER, T_KEY, 0, KEY_ALL_ACCESS, &k);
    check("RegCreateKeyExW", RegCreateKeyExW(k, L"WideKey", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &w, &disp) == 0 && disp == 1);
    static const WCHAR text[] = L"Wide \x00fc text";     /* u-umlaut is 0xFC in code page 1252 */
    check("RegSetValueExW REG_SZ", RegSetValueExW(w, L"WStr", 0, REG_SZ, (const BYTE *)text, sizeof text) == 0);
    sz = sizeof ab;
    check("A view of W string: ANSI bytes, half the size",
          RegQueryValueExA(w, "WSTR", NULL, &t, (BYTE *)ab, &sz) == 0 && sz == 12 && seq(ab, "Wide \xfc text"));
    sz = sizeof wb;
    check("RegQueryValueExW round trip", RegQueryValueExW(w, L"wstr", NULL, &t, (BYTE *)wb, &sz) == 0 && t == REG_SZ &&
                                             sz == sizeof text && wcseq(wb, text));
    sz = 4;
    check("RegQueryValueExW too small -> ERROR_MORE_DATA + wide size",
          RegQueryValueExW(w, L"WStr", NULL, &t, (BYTE *)wb, &sz) == ERROR_MORE_DATA && sz == sizeof text);
    DWORD dw = 7;
    RegSetValueExW(w, L"WDw", 0, REG_DWORD, (BYTE *)&dw, 4);
    DWORD nl = 64;
    sz = sizeof wb;
    check("RegEnumValueW", RegEnumValueW(w, 0, wb, &nl, NULL, &t, NULL, &sz) == 0 && wcseq(wb, L"WStr") && nl == 4 &&
                               sz == sizeof text);
    nl = 64;
    DWORD v = 0;
    sz = 4;
    check("RegEnumValueW DWORD data", RegEnumValueW(w, 1, wb, &nl, NULL, &t, (BYTE *)&v, &sz) == 0 && v == 7);
    RegCloseKey(w);
    nl = 64;
    int found = 0;
    for (DWORD i = 0;; i++) {
        nl = 64;
        if (RegEnumKeyExW(k, i, wb, &nl, NULL, NULL, NULL, NULL))
            break;
        if (wcseq(wb, L"WideKey"))
            found = 1;
    }
    check("RegEnumKeyExW finds WideKey", found);
    check("RegOpenKeyExW", RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\RegTest\\WIDEKEY", 0, KEY_READ, &w) == 0);
    DWORD nv = 0, mv = 0;
    check("RegQueryInfoKeyW", RegQueryInfoKeyW(w, NULL, NULL, NULL, NULL, NULL, NULL, &nv, NULL, &mv, NULL, NULL) == 0 &&
                                  nv == 2 && mv >= sizeof text);
    RegCloseKey(w);
    check("RegSetValueW / RegQueryValueW", RegSetValueW(k, L"WOld", REG_SZ, L"wold", 0) == 0 &&
                                               (sz = sizeof wb, RegQueryValueW(k, L"WOld", wb, (PLONG)&sz)) == 0 &&
                                               wcseq(wb, L"wold") && sz == 10);
    check("RegDeleteValueW", RegOpenKeyExW(k, L"WideKey", 0, KEY_ALL_ACCESS, &w) == 0 &&
                                 RegDeleteValueW(w, L"WDw") == 0);
    RegCloseKey(w);
    check("RegDeleteKeyW", RegDeleteKeyW(k, L"WideKey") == 0);
    RegCloseKey(k);
}

static void test_predefined(void)
{
    char buf[256];
    HKEY k;
    set_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\Classes\\.rtst", "", "rtstfile");
    check("HKCR is HKLM\\SOFTWARE\\Classes", get_sz(HKEY_CLASSES_ROOT, ".rtst", "", buf, sizeof buf) && seq(buf, "rtstfile"));
    RegDeleteKeyA(HKEY_CLASSES_ROOT, ".rtst");
    check("HKCU is HKU\\.DEFAULT", get_sz(HKEY_USERS, ".DEFAULT\\Software\\RegTest", "Str", buf, sizeof buf) &&
                                       seq(buf, "Hello"));
    HKEY t;
    RegOpenKeyExA(HKEY_CURRENT_USER, T_KEY, 0, KEY_ALL_ACCESS, &t);
    check("RegOverridePredefKey redirects HKCR", RegOverridePredefKey(HKEY_CLASSES_ROOT, t) == 0 &&
                                                     get_sz(HKEY_CLASSES_ROOT, "OldSub", "", buf, sizeof buf) &&
                                                     seq(buf, "olddata"));
    RegCloseKey(t);
    check("RegOverridePredefKey(NULL) restores", RegOverridePredefKey(HKEY_CLASSES_ROOT, NULL) == 0 &&
                                                     get_sz(HKEY_CLASSES_ROOT, ".txt", "", buf, sizeof buf));
    check("RegOpenCurrentUser", RegOpenCurrentUser(KEY_READ, &k) == 0 &&
                                    get_sz(k, "Software\\RegTest", "Str", buf, sizeof buf));
    RegCloseKey(k);
    check("RegConnectRegistryA local", RegConnectRegistryA(NULL, HKEY_LOCAL_MACHINE, &k) == 0 &&
                                           get_sz(k, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion", "ProductName", buf,
                                                  sizeof buf));
    RegCloseKey(k);
    check("RegConnectRegistryA remote -> ERROR_BAD_NETPATH",
          RegConnectRegistryA("\\\\ELSEWHERE", HKEY_LOCAL_MACHINE, &k) == 53);
}

static void test_defaults(void)
{
    char b[300];
    DWORD v;
    check("ProductName = Infinity 95", get_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion",
                                              "ProductName", b, sizeof b) && seq(b, "Infinity 95"));
    check("Version = 4.00.950", get_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion", "Version",
                                       b, sizeof b) && seq(b, "4.00.950"));
    check("ProgramFilesDir", get_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion",
                                    "ProgramFilesDir", b, sizeof b) && seq(b, "C:\\Program Files"));
    HKEY k;
    check("HKLM\\SOFTWARE\\Microsoft\\Windows NT absent",
          RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT", 0, KEY_READ, &k) == ERROR_FILE_NOT_FOUND);
    check("Shell Folders Desktop", get_sz(HKEY_CURRENT_USER,
                                          "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders",
                                          "Desktop", b, sizeof b) && seq(b, "C:\\INFINITY\\DESKTOP"));
    check(".txt -> txtfile -> JOTTER", get_sz(HKEY_CLASSES_ROOT, ".txt", "", b, sizeof b) && seq(b, "txtfile") &&
                                           get_sz(HKEY_CLASSES_ROOT, "txtfile\\shell\\open\\command", "", b, sizeof b) &&
                                           seq(b, "C:\\INFINITY\\JOTTER.EXE %1"));
    check(".bas opens the IDE, Run verb runs it",
          get_sz(HKEY_CLASSES_ROOT, "basfile\\shell\\open\\command", "", b, sizeof b) &&
              seq(b, "C:\\INFINITY\\QBASIC\\QBASIC.EXE %1") &&
              get_sz(HKEY_CLASSES_ROOT, "basfile\\shell\\run\\command", "", b, sizeof b) &&
              seq(b, "C:\\INFINITY\\QBASIC\\QBASIC.EXE /RUN %1"));
    check("exefile \"%1\" %*", get_sz(HKEY_CLASSES_ROOT, "exefile\\shell\\open\\command", "", b, sizeof b) &&
                                   seq(b, "\"%1\" %*"));
    check(".html -> WEB.EXE", get_sz(HKEY_CLASSES_ROOT, ".html", "", b, sizeof b) &&
                                  get_sz(HKEY_CLASSES_ROOT, "htmlfile\\shell\\open\\command", "", b, sizeof b) &&
                                  seq(b, "C:\\INFINITY\\WEB.EXE %1"));
    check("My Computer CLSID", get_sz(HKEY_CLASSES_ROOT, "CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}", "", b,
                                      sizeof b) && seq(b, "My Computer"));
    check("Colors Background 0 128 128", get_sz(HKEY_CURRENT_USER, "Control Panel\\Colors", "Background", b, sizeof b) &&
                                             seq(b, "0 128 128"));
    check("SystemStart sound", get_sz(HKEY_CURRENT_USER, "AppEvents\\Schemes\\Apps\\.Default\\SystemStart\\.Current", "",
                                      b, sizeof b) && seq(b, "C:\\INFINITY\\MEDIA\\START.WAV"));
    check("Infinity Shell Skin=Classic, ShowCharacter=0",
          get_sz(HKEY_CURRENT_USER, "Software\\Infinity\\Shell", "Skin", b, sizeof b) && seq(b, "Classic") &&
              get_dw(HKEY_CURRENT_USER, "Software\\Infinity\\Shell", "ShowCharacter", &v) && v == 0);
    check("HKCU Environment TEMP", get_sz(HKEY_CURRENT_USER, "Environment", "TEMP", b, sizeof b) &&
                                       seq(b, "C:\\INFINITY\\TEMP"));
    check("ComputerName", get_sz(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Control\\ComputerName\\ComputerName",
                                 "ComputerName", b, sizeof b) && seq(b, "INFINITY95"));
    check("Keyboard Layouts\\00000409", get_sz(HKEY_LOCAL_MACHINE,
                                               "System\\CurrentControlSet\\Control\\Keyboard Layouts\\00000409",
                                               "layout text", b, sizeof b));
    check("HKCC Display\\Settings", get_sz(HKEY_CURRENT_CONFIG, "Display\\Settings", "Resolution", b, sizeof b));
    logf("  display resolution recorded: %s", b);

    /* HKLM\Enum from the device list */
    int n = 0, pci = 0;
    char e1[64], e2[128], path[300];
    HKEY en;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Enum", 0, KEY_READ, &en) == 0) {
        for (DWORD i = 0; RegEnumKeyA(en, i, e1, sizeof e1) == 0; i++) {
            HKEY a;
            RegOpenKeyExA(en, e1, 0, KEY_READ, &a);
            for (DWORD j = 0; RegEnumKeyA(a, j, e2, sizeof e2) == 0; j++) {
                HKEY bk;
                RegOpenKeyExA(a, e2, 0, KEY_READ, &bk);
                char inst[64];
                for (DWORD m = 0; RegEnumKeyA(bk, m, inst, sizeof inst) == 0; m++) {
                    rtl_snprintf(path, sizeof path, "%s\\%s\\%s", e1, e2, inst);
                    char desc[128], cls[32];
                    if (get_sz(en, path, "DeviceDesc", desc, sizeof desc) && get_sz(en, path, "Class", cls, sizeof cls)) {
                        n++;
                        if (seq(e1, "PCI"))
                            pci++;
                        if (n <= 3)
                            logf("  Enum\\%s = %s [%s]", path, desc, cls);
                    }
                }
                RegCloseKey(bk);
            }
            RegCloseKey(a);
        }
        RegCloseKey(en);
    }
    logf("  HKLM\\Enum: %d devices (%d PCI)", n, pci);
    check("HKLM\\Enum lists the devices", n >= 10 && pci >= 1);

    BYTE cpu[4];
    DWORD sz = 4, t;
    check("HKDD PerfStats\\StatData KERNEL\\CPUUsage", RegOpenKeyExA(HKEY_DYN_DATA, "PerfStats\\StatData", 0, KEY_READ,
                                                                     &k) == 0 &&
                                                          RegQueryValueExA(k, "KERNEL\\CPUUsage", NULL, &t, cpu, &sz) == 0 &&
                                                          t == REG_BINARY && sz == 4);
    DWORD fr = 0;
    sz = 4;
    RegQueryValueExA(k, "VMM\\cpgFree", NULL, &t, (BYTE *)&fr, &sz);
    RegCloseKey(k);
    logf("  CPU usage %u%%, %u free pages", *(DWORD *)cpu, fr);
    check("HKDD Config Manager\\Enum populated", RegOpenKeyExA(HKEY_DYN_DATA, "Config Manager\\Enum", 0, KEY_READ, &k) == 0 &&
                                                     RegEnumKeyA(k, 0, e1, sizeof e1) == 0);
    RegCloseKey(k);
    check("HKLM\\Hardware CentralProcessor\\0", get_sz(HKEY_LOCAL_MACHINE,
                                                     "Hardware\\Description\\System\\CentralProcessor\\0",
                                                     "VendorIdentifier", b, sizeof b));
    check("volatile key refuses non-volatile child",
          RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Hardware\\RegTestChild", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL) == 1021);
}

static void test_notify(void)
{
    HKEY k;
    RegOpenKeyExA(HKEY_CURRENT_USER, T_KEY, 0, KEY_ALL_ACCESS, &k);
    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    int ok = RegNotifyChangeKeyValue(k, FALSE, REG_NOTIFY_CHANGE_LAST_SET, ev, TRUE) == 0;
    ok = ok && WaitForSingleObject(ev, 50) == WAIT_TIMEOUT;
    RegSetValueExA(k, "Notified", 0, REG_SZ, (const BYTE *)"1", 2);
    ok = ok && WaitForSingleObject(ev, 1000) == WAIT_OBJECT_0;
    check("RegNotifyChangeKeyValue (value set)", ok);
    ResetEvent(ev);
    ok = RegNotifyChangeKeyValue(HKEY_CURRENT_USER, TRUE, REG_NOTIFY_CHANGE_NAME, ev, TRUE) == 0;
    HKEY s;
    RegCreateKeyA(k, "NotifySub", &s);
    RegCloseKey(s);
    ok = ok && WaitForSingleObject(ev, 1000) == WAIT_OBJECT_0;
    check("RegNotifyChangeKeyValue (subtree, predefined key)", ok);
    CloseHandle(ev);
    RegCloseKey(k);
}

static void test_hives(void)
{
    HKEY k, r;
    char b[128];
    DeleteFileA("C:\\INFINITY\\TEMP\\RT.HIV");
    DeleteFileA("C:\\INFINITY\\TEMP\\RT.OLD");
    CreateDirectoryA("C:\\INFINITY\\TEMP", NULL);
    RegOpenKeyExA(HKEY_CURRENT_USER, T_KEY, 0, KEY_ALL_ACCESS, &k);
    check("RegSaveKeyA", RegSaveKeyA(k, "C:\\INFINITY\\TEMP\\RT.HIV", NULL) == 0);
    check("RegSaveKeyA refuses an existing file", RegSaveKeyA(k, "C:\\INFINITY\\TEMP\\RT.HIV", NULL) != 0);
    check("RegLoadKeyA HKU\\RtLoaded", RegLoadKeyA(HKEY_USERS, "RtLoaded", "C:\\INFINITY\\TEMP\\RT.HIV") == 0 &&
                                           get_sz(HKEY_USERS, "RtLoaded", "Str", b, sizeof b) && seq(b, "Hello"));
    set_sz(HKEY_USERS, "RtLoaded", "AddedWhileLoaded", "yes");
    check("RegUnLoadKeyA", RegUnLoadKeyA(HKEY_USERS, "RtLoaded") == 0 &&
                               RegOpenKeyExA(HKEY_USERS, "RtLoaded", 0, KEY_READ, &r) == ERROR_FILE_NOT_FOUND);
    check("loaded hive changes written back", RegLoadKeyA(HKEY_USERS, "RtLoaded", "C:\\INFINITY\\TEMP\\RT.HIV") == 0 &&
                                                  get_sz(HKEY_USERS, "RtLoaded", "AddedWhileLoaded", b, sizeof b) &&
                                                  RegUnLoadKeyA(HKEY_USERS, "RtLoaded") == 0);
    RegCreateKeyA(k, "Restored", &r);
    RegSetValueExA(r, "Gone", 0, REG_SZ, (const BYTE *)"x", 2);
    check("RegRestoreKeyA replaces contents", RegRestoreKeyA(r, "C:\\INFINITY\\TEMP\\RT.HIV", 0) == 0 &&
                                                  get_sz(r, "", "Str", b, sizeof b) && seq(b, "Hello") &&
                                                  !get_sz(r, "", "Gone", b, sizeof b));
    check("RegReplaceKeyA backs up and restores", RegReplaceKeyA(k, "Restored", "C:\\INFINITY\\TEMP\\RT.HIV",
                                                                 "C:\\INFINITY\\TEMP\\RT.OLD") == 0 &&
                                                      GetFileAttributesA("C:\\INFINITY\\TEMP\\RT.OLD") != INVALID_FILE_ATTRIBUTES);
    RegCloseKey(r);
    RegDeleteKeyA(k, "Restored");
    check("RegLoadKeyA of a non-hive file fails", RegLoadKeyA(HKEY_USERS, "Bad", "C:\\INFINITY\\REGTEST.CFG") != 0);
    RegCloseKey(k);
}

static void hex(const BYTE *d, int n, char *out)
{
    for (int i = 0; i < n; i++)
        rtl_snprintf(out + i * 2, 3, "%02x", d[i]);
}

static int hash_of(ALG_ID alg, const char *s, char *out)
{
    HCRYPTPROV p;
    HCRYPTHASH h;
    BYTE v[20];
    DWORD n = sizeof v;
    if (!CryptAcquireContextA(&p, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT))
        return 0;
    int ok = CryptCreateHash(p, alg, 0, 0, &h) && CryptHashData(h, (const BYTE *)s, lstrlenA(s), 0) &&
             CryptGetHashParam(h, HP_HASHVAL, v, &n, 0);
    if (ok)
        hex(v, n, out);
    CryptDestroyHash(h);
    CryptReleaseContext(p, 0);
    return ok;
}

static void test_security(void)
{
    char h[48], b[128], d[64];
    const char *fox = "The quick brown fox jumps over the lazy dog";
    check("MD5(\"\")", hash_of(CALG_MD5, "", h) && seq(h, "d41d8cd98f00b204e9800998ecf8427e"));
    check("MD5(\"abc\")", hash_of(CALG_MD5, "abc", h) && seq(h, "900150983cd24fb0d6963f7d28e17f72"));
    check("MD5(fox)", hash_of(CALG_MD5, fox, h) && seq(h, "9e107d9d372bb6826bd81d3542a419d6"));
    check("SHA-1(\"abc\")", hash_of(CALG_SHA1, "abc", h) && seq(h, "a9993e364706816aba3e25717850c26c9cd0d89d"));
    check("SHA-1(fox)", hash_of(CALG_SHA1, fox, h) && seq(h, "2fd4e1c67a2d28fced849ee1bb76e7391b93eb12"));
    HCRYPTPROV p;
    HCRYPTKEY key;
    BYTE r1[64], r2[64];
    memset(r1, 0, 64);
    memset(r2, 0, 64);
    int ok = CryptAcquireContextA(&p, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT) && CryptGenRandom(p, 64, r1) &&
             SystemFunction036(r2, 64) && memcmp(r1, r2, 64);
    check("CryptGenRandom / RtlGenRandom", ok);
    check("CryptDeriveKey -> NTE_BAD_ALGID", !CryptDeriveKey(p, CALG_RC4, 0, 0, &key) && GetLastError() == (DWORD)NTE_BAD_ALGID);
    CryptReleaseContext(p, 0);

    DWORD n = sizeof b;
    check("GetUserNameA", GetUserNameA(b, &n) && seq(b, "User") && n == 5);
    n = sizeof b;
    check("GetComputerNameA (KERNEL32)", GetComputerNameA(b, &n) && seq(b, "INFINITY95"));
    HANDLE tok;
    BYTE ti[256];
    DWORD len;
    ok = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok) &&
         GetTokenInformation(tok, TokenUser, ti, sizeof ti, &len) && IsValidSid(((TOKEN_USER *)ti)->User.Sid);
    DWORD nn = sizeof b, dn = sizeof d;
    SID_NAME_USE use;
    ok = ok && LookupAccountSidA(NULL, ((TOKEN_USER *)ti)->User.Sid, b, &nn, d, &dn, &use) && seq(b, "User") &&
         use == SidTypeUser;
    check("OpenProcessToken / TokenUser / LookupAccountSidA", ok);
    check("GetTokenInformation size query", !GetTokenInformation(tok, TokenGroups, NULL, 0, &len) &&
                                                GetLastError() == ERROR_INSUFFICIENT_BUFFER && len > 8);
    LUID l;
    TOKEN_PRIVILEGES tp;
    ok = LookupPrivilegeValueA(NULL, "SeShutdownPrivilege", &l) && l.LowPart == 19;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = l;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    ok = ok && AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS;
    check("LookupPrivilegeValueA / AdjustTokenPrivileges", ok);
    HANDLE tt;
    check("OpenThreadToken without impersonation -> ERROR_NO_TOKEN",
          !OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &tt) && GetLastError() == ERROR_NO_TOKEN);
    CloseHandle(tok);
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID admins;
    BOOL member = FALSE;
    ok = AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admins) &&
         CheckTokenMembership(NULL, admins, &member) && member;
    check("AllocateAndInitializeSid / CheckTokenMembership", ok);
    LPSTR str = NULL;
    PSID back = NULL;
    ok = ConvertSidToStringSidA(admins, &str) && seq(str, "S-1-5-32-544") && ConvertStringSidToSidA(str, &back) &&
         EqualSid(back, admins) && GetLengthSid(admins) == 16;
    check("ConvertSidToStringSid round trip", ok);
    nn = sizeof b;
    dn = sizeof d;
    check("LookupAccountSidA Administrators", LookupAccountSidA(NULL, admins, b, &nn, d, &dn, &use) &&
                                                  seq(b, "Administrators") && seq(d, "BUILTIN"));
    SECURITY_DESCRIPTOR sd;
    BYTE aclbuf[128];
    PACL acl = (PACL)aclbuf;
    ok = InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) && InitializeAcl(acl, sizeof aclbuf, ACL_REVISION) &&
         AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, admins) && IsValidAcl(acl) && acl->AceCount == 1 &&
         SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE) && SetSecurityDescriptorOwner(&sd, admins, FALSE) &&
         IsValidSecurityDescriptor(&sd);
    BYTE rel[256];
    DWORD rl = sizeof rel;
    BOOL present, def;
    PACL got;
    ok = ok && MakeSelfRelativeSD(&sd, rel, &rl) && GetSecurityDescriptorDacl(rel, &present, &got, &def) && present &&
         got->AceCount == 1 && GetSecurityDescriptorLength(rel) == rl;
    check("security descriptor / ACL helpers", ok);
    LocalFree(str);
    LocalFree(back);
    FreeSid(admins);
    check("ImpersonateSelf / RevertToSelf", ImpersonateSelf(SecurityImpersonation) && RevertToSelf());
    HANDLE es = RegisterEventSourceA(NULL, "RegTest");
    const char *msgs[2] = { "registry test", "event log line" };
    check("RegisterEventSource / ReportEvent", es && ReportEventA(es, EVENTLOG_INFORMATION_TYPE, 0, 1, NULL, 2, 0, msgs, NULL) &&
                                                   DeregisterEventSource(es));
    check("OpenEventLogA fails cleanly", !OpenEventLogA(NULL, "Application") && GetLastError() == ERROR_CALL_NOT_IMPLEMENTED);
    check("OpenSCManagerA -> ERROR_CALL_NOT_IMPLEMENTED",
          !OpenSCManagerA(NULL, NULL, SC_MANAGER_ALL_ACCESS) && GetLastError() == ERROR_CALL_NOT_IMPLEMENTED);
    HW_PROFILE_INFOA hw;
    check("GetCurrentHwProfileA", GetCurrentHwProfileA(&hw) && hw.szHwProfileGuid[0] == '{' &&
                                      seq(hw.szHwProfileName, "Original Configuration"));
    logf("  hardware profile %s", hw.szHwProfileGuid);
    int flags = IS_TEXT_UNICODE_UNICODE_MASK;
    check("IsTextUnicode", IsTextUnicode(L"Hello, wide world", 34, NULL) && !IsTextUnicode("Hello, narrow world", 19, &flags));
    check("AbortSystemShutdown with none pending", !AbortSystemShutdownA(NULL) && GetLastError() == 1116);
}

static void test_reg_exe(void)
{
    DWORD code = 99;
    char b[128];
    RegDeleteKeyA(HKEY_CURRENT_USER, "Software\\RegTool");
    check("REG ADD REG_SZ", run("C:\\INFINITY\\REG.EXE add HKCU\\Software\\RegTool /v Str /t REG_SZ /d \"a \\\"q\\\" b\" /log",
                                &code) && code == 0 && get_sz(HKEY_CURRENT_USER, "Software\\RegTool", "Str", b, sizeof b) &&
                                seq(b, "a \"q\" b"));
    check("REG ADD REG_DWORD", run("C:\\INFINITY\\REG.EXE add HKCU\\Software\\RegTool /v Num /t REG_DWORD /d 0x2a", &code) &&
                                   code == 0);
    check("REG ADD REG_BINARY", run("C:\\INFINITY\\REG.EXE add HKCU\\Software\\RegTool\\Sub /v Blob /t REG_BINARY /d 00ff10",
                                    &code) && code == 0);
    check("REG ADD REG_MULTI_SZ", run("C:\\INFINITY\\REG.EXE add HKCU\\Software\\RegTool /v Multi /t REG_MULTI_SZ /d one\\0two",
                                      &code) && code == 0);
    check("REG QUERY /v (exit 0)", run("C:\\INFINITY\\REG.EXE query HKCU\\Software\\RegTool /v Num /log", &code) && code == 0);
    check("REG QUERY missing value (exit 1)", run("C:\\INFINITY\\REG.EXE query HKCU\\Software\\RegTool /v Missing", &code) &&
                                                  code == 1);
    run("C:\\INFINITY\\REG.EXE query HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion /log", &code);
    DeleteFileA("C:\\INFINITY\\TEMP\\RT.REG");
    check("REG EXPORT", run("C:\\INFINITY\\REG.EXE export HKCU\\Software\\RegTool C:\\INFINITY\\TEMP\\RT.REG /log", &code) &&
                            code == 0);
    check("REG DELETE key", run("C:\\INFINITY\\REG.EXE delete HKCU\\Software\\RegTool /f", &code) && code == 0 &&
                                !get_sz(HKEY_CURRENT_USER, "Software\\RegTool", "Str", b, sizeof b));
    DWORD v = 0;
    HKEY k;
    BYTE blob[8];
    DWORD bs = sizeof blob, t;
    check("REG IMPORT restores everything",
          run("C:\\INFINITY\\REG.EXE import C:\\INFINITY\\TEMP\\RT.REG /log", &code) && code == 0 &&
              get_sz(HKEY_CURRENT_USER, "Software\\RegTool", "Str", b, sizeof b) && seq(b, "a \"q\" b") &&
              get_dw(HKEY_CURRENT_USER, "Software\\RegTool", "Num", &v) && v == 42 &&
              RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\RegTool\\Sub", 0, KEY_READ, &k) == 0 &&
              RegQueryValueExA(k, "Blob", NULL, &t, blob, &bs) == 0 && bs == 3 && blob[1] == 0xFF);
    RegCloseKey(k);
    char mb[32];
    bs = sizeof mb;
    RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\RegTool", 0, KEY_READ, &k);
    check("REG_MULTI_SZ survives export/import", RegQueryValueExA(k, "Multi", NULL, &t, (BYTE *)mb, &bs) == 0 &&
                                                     t == REG_MULTI_SZ && bs == 9 && !memcmp(mb, "one\0two\0", 9));
    RegCloseKey(k);
    check("REG DELETE /v", run("C:\\INFINITY\\REG.EXE delete HKCU\\Software\\RegTool /v Num /f", &code) && code == 0 &&
                               !get_dw(HKEY_CURRENT_USER, "Software\\RegTool", "Num", &v));
    check("REG with a bad root (exit 1)", run("C:\\INFINITY\\REG.EXE query HKXX\\Foo", &code) && code == 1);
    RegDeleteKeyA(HKEY_CURRENT_USER, "Software\\RegTool");
}

static void phase1(void)
{
    logf("phase 1: API tests");
    test_basic();
    test_wide();
    test_predefined();
    test_defaults();
    test_notify();
    test_hives();
    test_security();
    test_reg_exe();
    RegDeleteKeyA(HKEY_CURRENT_USER, T_KEY);

    /* markers for the next boot */
    set_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist", "Boot1", "written in phase 1");
    set_dw(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist", "Counter", 1);
    set_sz(HKEY_CURRENT_USER, "Software\\RegTestPersist", "UserValue", "HKCU survives");
    check("RegFlushKey before shutdown", RegFlushKey(HKEY_LOCAL_MACHINE) == 0);
    logf("phase 1 finished: %d passed, %d failed", passes, failures);
    write_cfg(2);
    /* written after the last flush: only the shutdown flush can save it */
    set_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist", "ShutdownMarker", "saved by the shutdown flush");
    logf("powering off through InitiateSystemShutdownA");
    InitiateSystemShutdownA(NULL, "registry test phase 1 done", 0, TRUE, FALSE);
}

static void source(const char *hive, char *out, int n)
{
    if (!get_sz(HKEY_DYN_DATA, hive[0] == 'S' ? "Registry\\SYSTEM" : "Registry\\USER", "Source", out, n))
        rtl_snprintf(out, n, "?");
}

static void phase2(void)
{
    char b[128];
    DWORD v = 0;
    logf("phase 2: persistence after a clean shutdown");
    check("HKLM value from boot 1", get_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist", "Boot1", b, sizeof b) &&
                                        seq(b, "written in phase 1"));
    check("HKLM DWORD from boot 1", get_dw(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist", "Counter", &v) && v == 1);
    check("value written just before shutdown", get_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist",
                                                       "ShutdownMarker", b, sizeof b));
    check("HKCU value from boot 1 (USER.DAT)", get_sz(HKEY_CURRENT_USER, "Software\\RegTestPersist", "UserValue", b,
                                                      sizeof b) && seq(b, "HKCU survives"));
    source("SYSTEM", b, sizeof b);
    logf("  HKLM source: %s", b);
    check("HKLM loaded from SYSTEM.DAT", b[0] == 'S' && b[7] == 'D');
    logf("phase 2 checks: %d passed, %d failed", passes, failures);
    write_cfg(3);
    logf("flush storm running (kill QEMU now)");
    BYTE blob[4096];
    for (DWORD i = 1; i < 100000; i++) {
        for (int j = 0; j < (int)sizeof blob; j++)
            blob[j] = (BYTE)(i + j);
        HKEY k;
        RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Storm", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL);
        RegSetValueExA(k, "Iteration", 0, REG_DWORD, (BYTE *)&i, 4);
        char nm[16];
        rtl_snprintf(nm, sizeof nm, "Blob%u", i % 8);
        RegSetValueExA(k, nm, 0, REG_BINARY, blob, sizeof blob);
        RegCloseKey(k);
        RegFlushKey(HKEY_LOCAL_MACHINE);
        if (i % 20 == 0)
            logf("  storm iteration %u", i);
    }
}

static void phase3(void)
{
    char b[160];
    DWORD v = 0;
    logf("phase 3: after QEMU was killed during a flush");
    source("SYSTEM", b, sizeof b);
    logf("  HKLM source: %s", b);
    check("registry loaded (not the defaults)", b[0] == 'S');
    check("boot 1 value still there", get_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist", "Boot1", b, sizeof b));
    check("storm counter present", get_dw(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Storm", "Iteration", &v) && v >= 1);
    logf("  storm reached iteration %u on disk", v);
    set_dw(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist", "Phase3Iteration", v);
    check("RegFlushKey (nothing left dirty)", RegFlushKey(HKEY_LOCAL_MACHINE) == 0);
    logf("phase 3 checks: %d passed, %d failed", passes, failures);
    write_cfg(4);
    /* now damage SYSTEM.DAT the way a torn write would: cut it in half */
    HANDLE h = CreateFileA("C:\\INFINITY\\SYSTEM.DAT", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    DWORD size = h != INVALID_HANDLE_VALUE ? GetFileSize(h, NULL) : 0;
    int ok = h != INVALID_HANDLE_VALUE && SetFilePointer(h, size / 2, NULL, FILE_BEGIN) == size / 2 && SetEndOfFile(h) &&
             FlushFileBuffers(h);
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    check("SYSTEM.DAT truncated", ok);
    logf("  SYSTEM.DAT cut from %u to %u bytes", size, size / 2);
    Sleep(3000);
    logf("SYSTEM.DAT truncated, kill QEMU now");
    for (;;)
        Sleep(1000);
}

static void phase4(void)
{
    char b[160];
    DWORD v = 0;
    logf("phase 4: after SYSTEM.DAT was damaged");
    source("SYSTEM", b, sizeof b);
    logf("  HKLM source: %s", b);
    int i = 0;
    while (b[i] && !(b[i] == 'D' && b[i + 1] == 'A' && b[i + 2] == '0'))
        i++;
    check("HKLM restored from SYSTEM.DA0", b[i] != 0);
    check("boot 1 value recovered from the backup", get_sz(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist", "Boot1", b,
                                                           sizeof b));
    /* the backup is the copy before the last save, so phase 3's final write is not in it */
    check("backup is the previous save (phase 3's last write absent)",
          !get_dw(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Persist", "Phase3Iteration", &v));
    check("storm data from before the kill recovered", get_dw(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest\\Storm",
                                                              "Iteration", &v) && v >= 1);
    check("damaged file kept as SYSTEM.BAD", GetFileAttributesA("C:\\INFINITY\\SYSTEM.BAD") != INVALID_FILE_ATTRIBUTES);
    check("a fresh SYSTEM.DAT was written", GetFileAttributesA("C:\\INFINITY\\SYSTEM.DAT") != INVALID_FILE_ATTRIBUTES);
    /* the lazy flusher: no RegFlushKey, the change must reach the disk by itself */
    DWORD saves0 = 0, saves1 = 0, dirty = 1;
    get_dw(HKEY_DYN_DATA, "Registry\\SYSTEM", "Saves", &saves0);
    RegDeleteKeyA(HKEY_LOCAL_MACHINE, "SOFTWARE\\RegTest");
    RegDeleteKeyA(HKEY_CURRENT_USER, "Software\\RegTestPersist");
    get_dw(HKEY_DYN_DATA, "Registry\\SYSTEM", "Dirty", &dirty);
    int was_dirty = dirty == 1;
    Sleep(5000);
    get_dw(HKEY_DYN_DATA, "Registry\\SYSTEM", "Saves", &saves1);
    get_dw(HKEY_DYN_DATA, "Registry\\SYSTEM", "Dirty", &dirty);
    check("lazy flush writes a change within a few seconds", was_dirty && dirty == 0 && saves1 == saves0 + 1);
    write_cfg(5);
    logf("phase 4 checks: %d passed, %d failed", passes, failures);
    logf("all phases complete");
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    int phase = read_phase();
    switch (phase) {
    case 1: phase1(); break;
    case 2: phase2(); break;
    case 3: phase3(); break;
    case 4: phase4(); break;
    default: logf("nothing to do (phase %d)", phase); break;
    }
    return failures;
}
