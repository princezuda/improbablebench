/* Late binding shared by the shell-side DLLs (SHELL32, SHLWAPI, OLE32).
 *
 * ADVAPI32 (the registry) and COMCTL32 are written separately and may be
 * absent from a given build, so these DLLs never import them statically:
 * the entry points are looked up with LoadLibrary/GetProcAddress on first
 * use and every wrapper fails cleanly (ERROR_CALL_NOT_IMPLEMENTED) when the
 * DLL is missing. USER32 functions that may not exist yet (MessageBoxA) go
 * through lr_user().
 *
 * One .c file per DLL defines LATEREG_IMPLEMENT before including this. */
#ifndef INF_LATEREG_H
#define INF_LATEREG_H
#include <windows.h>

LONG lr_RegOpenKeyExA(HKEY k, LPCSTR sub, DWORD opt, REGSAM sam, PHKEY out);
LONG lr_RegCreateKeyExA(HKEY k, LPCSTR sub, PHKEY out);
LONG lr_RegCloseKey(HKEY k);
LONG lr_RegQueryValueExA(HKEY k, LPCSTR name, LPDWORD type, LPBYTE data, LPDWORD cb);
LONG lr_RegSetValueExA(HKEY k, LPCSTR name, DWORD type, const BYTE *data, DWORD cb);
LONG lr_RegDeleteValueA(HKEY k, LPCSTR name);
LONG lr_RegDeleteKeyA(HKEY k, LPCSTR sub);
LONG lr_RegEnumKeyExA(HKEY k, DWORD i, LPSTR name, LPDWORD cch);
LONG lr_RegEnumValueA(HKEY k, DWORD i, LPSTR name, LPDWORD cch, LPDWORD type, LPBYTE data, LPDWORD cb);
/* read a string value (REG_SZ/REG_EXPAND_SZ, expanded) of key\sub; TRUE when found */
BOOL lr_get_string(HKEY root, LPCSTR sub, LPCSTR value, char *out, DWORD n);
BOOL lr_set_string(HKEY root, LPCSTR sub, LPCSTR value, LPCSTR data);
FARPROC lr_user(const char *name);
FARPROC lr_proc(const char *dll, const char *name);
int lr_msgbox(HWND owner, LPCSTR text, LPCSTR caption, UINT type);

#ifdef LATEREG_IMPLEMENT
static HMODULE lr_adv;
static BOOL lr_adv_tried;

FARPROC lr_proc(const char *dll, const char *name)
{
    HMODULE m = GetModuleHandleA(dll);
    if (!m)
        m = LoadLibraryA(dll);
    return m ? GetProcAddress(m, name) : NULL;
}

static FARPROC lr_adv_proc(const char *name)
{
    if (!lr_adv_tried) {
        lr_adv_tried = TRUE;
        lr_adv = GetModuleHandleA("ADVAPI32.DLL");
        if (!lr_adv)
            lr_adv = LoadLibraryA("ADVAPI32.DLL");
    }
    return lr_adv ? GetProcAddress(lr_adv, name) : NULL;
}

#define LR_CALL(name, proto, args)                                                                                     \
    static proto p_##name;                                                                                           \
    if (!p_##name)                                                                                                   \
        p_##name = (proto)lr_adv_proc(#name);                                                                        \
    if (!p_##name)                                                                                                   \
        return ERROR_CALL_NOT_IMPLEMENTED;                                                                           \
    return p_##name args;

LONG lr_RegOpenKeyExA(HKEY k, LPCSTR sub, DWORD opt, REGSAM sam, PHKEY out)
{
    typedef LONG(WINAPI * P)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
    *out = NULL;
    LR_CALL(RegOpenKeyExA, P, (k, sub, opt, sam, out))
}
LONG lr_RegCreateKeyExA(HKEY k, LPCSTR sub, PHKEY out)
{
    typedef LONG(WINAPI * P)(HKEY, LPCSTR, DWORD, LPSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
    *out = NULL;
    LR_CALL(RegCreateKeyExA, P, (k, sub, 0, NULL, 0, KEY_ALL_ACCESS, NULL, out, NULL))
}
LONG lr_RegCloseKey(HKEY k)
{
    typedef LONG(WINAPI * P)(HKEY);
    LR_CALL(RegCloseKey, P, (k))
}
LONG lr_RegQueryValueExA(HKEY k, LPCSTR name, LPDWORD type, LPBYTE data, LPDWORD cb)
{
    typedef LONG(WINAPI * P)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
    LR_CALL(RegQueryValueExA, P, (k, name, NULL, type, data, cb))
}
LONG lr_RegSetValueExA(HKEY k, LPCSTR name, DWORD type, const BYTE *data, DWORD cb)
{
    typedef LONG(WINAPI * P)(HKEY, LPCSTR, DWORD, DWORD, const BYTE *, DWORD);
    LR_CALL(RegSetValueExA, P, (k, name, 0, type, data, cb))
}
LONG lr_RegDeleteValueA(HKEY k, LPCSTR name)
{
    typedef LONG(WINAPI * P)(HKEY, LPCSTR);
    LR_CALL(RegDeleteValueA, P, (k, name))
}
LONG lr_RegDeleteKeyA(HKEY k, LPCSTR sub)
{
    typedef LONG(WINAPI * P)(HKEY, LPCSTR);
    LR_CALL(RegDeleteKeyA, P, (k, sub))
}
LONG lr_RegEnumKeyExA(HKEY k, DWORD i, LPSTR name, LPDWORD cch)
{
    typedef LONG(WINAPI * P)(HKEY, DWORD, LPSTR, LPDWORD, LPDWORD, LPSTR, LPDWORD, PFILETIME);
    LR_CALL(RegEnumKeyExA, P, (k, i, name, cch, NULL, NULL, NULL, NULL))
}
LONG lr_RegEnumValueA(HKEY k, DWORD i, LPSTR name, LPDWORD cch, LPDWORD type, LPBYTE data, LPDWORD cb)
{
    typedef LONG(WINAPI * P)(HKEY, DWORD, LPSTR, LPDWORD, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
    LR_CALL(RegEnumValueA, P, (k, i, name, cch, NULL, type, data, cb))
}

BOOL lr_get_string(HKEY root, LPCSTR sub, LPCSTR value, char *out, DWORD n)
{
    HKEY k;
    if (!n)
        return FALSE;
    out[0] = 0;
    if (sub && *sub) {
        if (lr_RegOpenKeyExA(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS)
            return FALSE;
    } else
        k = root;
    char tmp[1024];
    DWORD type = 0, cb = sizeof tmp - 1;
    LONG r = lr_RegQueryValueExA(k, value, &type, (LPBYTE)tmp, &cb);
    if (k != root)
        lr_RegCloseKey(k);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
        return FALSE;
    tmp[cb < sizeof tmp ? cb : sizeof tmp - 1] = 0;
    if (type == REG_EXPAND_SZ) {
        if (!ExpandEnvironmentStringsA(tmp, out, n))
            lstrcpynA(out, tmp, n);
    } else
        lstrcpynA(out, tmp, n);
    return TRUE;
}

BOOL lr_set_string(HKEY root, LPCSTR sub, LPCSTR value, LPCSTR data)
{
    HKEY k;
    if (lr_RegCreateKeyExA(root, sub, &k) != ERROR_SUCCESS)
        return FALSE;
    LONG r = lr_RegSetValueExA(k, value, REG_SZ, (const BYTE *)data, lstrlenA(data) + 1);
    lr_RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

FARPROC lr_user(const char *name) { return lr_proc("USER32.DLL", name); }

int lr_msgbox(HWND owner, LPCSTR text, LPCSTR caption, UINT type)
{
    typedef int(WINAPI * P)(HWND, LPCSTR, LPCSTR, UINT);
    static P p;
    if (!p)
        p = (P)lr_user("MessageBoxA");
    if (p)
        return p(owner, text, caption, type);
    /* no message box yet: answer as the default button would */
    OutputDebugStringA(text);
    switch (type & 0xF) {
    case MB_YESNO:
    case MB_YESNOCANCEL:
        return IDYES;
    case MB_RETRYCANCEL:
        return IDCANCEL;
    case MB_ABORTRETRYIGNORE:
        return IDIGNORE;
    }
    return IDOK;
}
#endif
#endif
