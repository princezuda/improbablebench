/* Registry API, ANSI entry points. The kernel keeps names and string data
 * in ANSI, as Windows 95 does; the wide entry points in regw.c convert and
 * come through here. Registry functions return their error; they do not
 * set the thread's last error. */
#include "adv.h"

#define ERROR_UNSUPPORTED_TYPE_ 1630
#define ERROR_BAD_NETPATH_ 53

static HKEY overrides[INF_HKEY_LAST - INF_HKEY_FIRST + 1];

HKEY adv_map_key(HKEY h)
{
    if (adv_is_predef(h)) {
        HKEY o = overrides[(u32)h - INF_HKEY_FIRST];
        if (o)
            return o;
    }
    return h;
}

static LONG reg_open(HKEY parent, LPCSTR sub, u32 flags, REGSAM sam, PHKEY out, LPDWORD disp)
{
    u32 h = 0, d = 0;
    u32 r = SYSCALL(SYS_REG_OPEN, (u32)parent, (u32)sub, flags, (u32)&h, (u32)&d, sam);
    if (SYSERR(r)) {
        *out = NULL;
        return adv_rc(r);
    }
    *out = (HKEY)h;
    if (disp)
        *disp = d;
    return ERROR_SUCCESS;
}

LONG WINAPI RegOverridePredefKey(HKEY hKey, HKEY hNewHKey)
{
    if (!adv_is_predef(hKey) || hKey == HKEY_PERFORMANCE_DATA)
        return ERROR_INVALID_HANDLE;
    u32 i = (u32)hKey - INF_HKEY_FIRST;
    HKEY copy = NULL;
    if (hNewHKey) {
        /* keep our own handle: the caller may close theirs */
        LONG rc = reg_open(adv_map_key(hNewHKey), NULL, 0, 0, &copy, NULL);
        if (rc)
            return rc;
    }
    if (overrides[i])
        SYSCALL(SYS_REG_CLOSE, (u32)overrides[i]);
    overrides[i] = copy;
    return ERROR_SUCCESS;
}

LONG WINAPI RegDisablePredefinedCache(void) { return ERROR_SUCCESS; }

LONG WINAPI RegOpenCurrentUser(REGSAM samDesired, PHKEY phkResult)
{
    if (!phkResult)
        return ERROR_INVALID_PARAMETER;
    return reg_open(HKEY_USERS, ".DEFAULT", 0, samDesired, phkResult, NULL);
}

LONG WINAPI RegCloseKey(HKEY hKey)
{
    if (adv_is_predef(hKey))
        return ERROR_SUCCESS;
    return adv_rc(SYSCALL(SYS_REG_CLOSE, (u32)hKey));
}

LONG WINAPI RegOpenKeyExA(HKEY hKey, LPCSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult)
{
    if (!phkResult)
        return ERROR_INVALID_PARAMETER;
    return reg_open(adv_map_key(hKey), lpSubKey, 0, samDesired, phkResult, NULL);
}

LONG WINAPI RegOpenKeyA(HKEY hKey, LPCSTR lpSubKey, PHKEY phkResult)
{
    if (!phkResult)
        return ERROR_INVALID_PARAMETER;
    if (!lpSubKey || !*lpSubKey) {
        *phkResult = hKey;      /* documented: the same handle comes back */
        return ERROR_SUCCESS;
    }
    return reg_open(adv_map_key(hKey), lpSubKey, 0, KEY_ALL_ACCESS, phkResult, NULL);
}

LONG WINAPI RegCreateKeyExA(HKEY hKey, LPCSTR lpSubKey, DWORD Reserved, LPSTR lpClass, DWORD dwOptions,
                            REGSAM samDesired, LPSECURITY_ATTRIBUTES lpSecurityAttributes, PHKEY phkResult,
                            LPDWORD lpdwDisposition)
{
    if (!phkResult || !lpSubKey)
        return ERROR_INVALID_PARAMETER;
    u32 flags = INF_REG_CREATE | ((dwOptions & REG_OPTION_VOLATILE) ? INF_REG_VOLATILE : 0);
    return reg_open(adv_map_key(hKey), lpSubKey, flags, samDesired, phkResult, lpdwDisposition);
}

LONG WINAPI RegCreateKeyA(HKEY hKey, LPCSTR lpSubKey, PHKEY phkResult)
{
    if (!phkResult)
        return ERROR_INVALID_PARAMETER;
    if (!lpSubKey || !*lpSubKey) {
        *phkResult = hKey;
        return ERROR_SUCCESS;
    }
    return reg_open(adv_map_key(hKey), lpSubKey, INF_REG_CREATE, KEY_ALL_ACCESS, phkResult, NULL);
}

LONG WINAPI RegQueryValueExA(HKEY hKey, LPCSTR lpValueName, LPDWORD lpReserved, LPDWORD lpType, LPBYTE lpData,
                             LPDWORD lpcbData)
{
    if (lpData && !lpcbData)
        return ERROR_INVALID_PARAMETER;
    DWORD t = 0, size = lpcbData ? *lpcbData : 0;
    u32 r = SYSCALL(SYS_REG_QUERY, (u32)adv_map_key(hKey), (u32)lpValueName, (u32)&t, (u32)lpData,
                    lpcbData ? (u32)&size : 0);
    LONG rc = adv_rc(r);
    if (rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA) {
        if (lpType)
            *lpType = t;
        if (lpcbData)
            *lpcbData = size;
    }
    return rc;
}

LONG WINAPI RegSetValueExA(HKEY hKey, LPCSTR lpValueName, DWORD Reserved, DWORD dwType, CONST BYTE *lpData,
                           DWORD cbData)
{
    if (!lpData && cbData)
        return ERROR_INVALID_PARAMETER;
    return adv_rc(SYSCALL(SYS_REG_SET, (u32)adv_map_key(hKey), (u32)lpValueName, dwType, (u32)lpData, cbData));
}

/* the Windows 3.1 calls: the default value of a subkey, always a string */
LONG WINAPI RegQueryValueA(HKEY hKey, LPCSTR lpSubKey, LPSTR lpData, PLONG lpcbData)
{
    HKEY k = hKey;
    LONG rc;
    if (lpData && !lpcbData)
        return ERROR_INVALID_PARAMETER;
    if (lpSubKey && *lpSubKey) {
        rc = RegOpenKeyExA(hKey, lpSubKey, 0, KEY_QUERY_VALUE, &k);
        if (rc)
            return rc;
    }
    DWORD type = 0, size = lpcbData ? (DWORD)*lpcbData : 0;
    rc = RegQueryValueExA(k, NULL, NULL, &type, (LPBYTE)lpData, lpcbData ? &size : NULL);
    if (rc == ERROR_FILE_NOT_FOUND) {
        /* a key without a default value reads as an empty string */
        size = 1;
        if (lpData && lpcbData && *lpcbData >= 1) {
            lpData[0] = 0;
            rc = ERROR_SUCCESS;
        } else
            rc = lpData ? ERROR_MORE_DATA : ERROR_SUCCESS;
    } else if (rc == ERROR_SUCCESS && lpData && type == REG_SZ && size && size <= (DWORD)*lpcbData &&
               lpData[size - 1] != 0) {
        if (size < (DWORD)*lpcbData)
            lpData[size++] = 0;
    }
    if (lpcbData && (rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA))
        *lpcbData = size;
    if (k != hKey)
        RegCloseKey(k);
    return rc;
}

LONG WINAPI RegSetValueA(HKEY hKey, LPCSTR lpSubKey, DWORD dwType, LPCSTR lpData, DWORD cbData)
{
    if (dwType != REG_SZ || !lpData)
        return ERROR_INVALID_PARAMETER;
    HKEY k = hKey;
    LONG rc;
    if (lpSubKey && *lpSubKey) {
        rc = RegCreateKeyExA(hKey, lpSubKey, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL);
        if (rc)
            return rc;
    }
    rc = RegSetValueExA(k, NULL, 0, REG_SZ, (const BYTE *)lpData, adv_strlen(lpData) + 1);
    if (k != hKey)
        RegCloseKey(k);
    return rc;
}

LONG WINAPI RegDeleteKeyA(HKEY hKey, LPCSTR lpSubKey)
{
    if (!lpSubKey)
        return ERROR_INVALID_PARAMETER;
    return adv_rc(SYSCALL(SYS_REG_DELETE_KEY, (u32)adv_map_key(hKey), (u32)lpSubKey));
}

LONG WINAPI RegDeleteKeyExA(HKEY hKey, LPCSTR lpSubKey, REGSAM samDesired, DWORD Reserved)
{
    return RegDeleteKeyA(hKey, lpSubKey);
}

LONG WINAPI RegDeleteValueA(HKEY hKey, LPCSTR lpValueName)
{
    return adv_rc(SYSCALL(SYS_REG_DELETE_VALUE, (u32)adv_map_key(hKey), (u32)lpValueName));
}

/* Vista's name for a subtree delete; with no subkey only the contents go */
LONG WINAPI RegDeleteTreeA(HKEY hKey, LPCSTR lpSubKey)
{
    if (lpSubKey && *lpSubKey)
        return RegDeleteKeyA(hKey, lpSubKey);
    char name[MAX_PATH];
    LONG rc;
    while ((rc = RegEnumKeyA(hKey, 0, name, sizeof name)) == ERROR_SUCCESS) {
        rc = RegDeleteKeyA(hKey, name);
        if (rc)
            return rc;
    }
    for (;;) {
        DWORD nl = sizeof name;
        rc = RegEnumValueA(hKey, 0, name, &nl, NULL, NULL, NULL, NULL);
        if (rc != ERROR_SUCCESS)
            break;
        rc = RegDeleteValueA(hKey, name);
        if (rc)
            return rc;
    }
    return rc == ERROR_NO_MORE_ITEMS ? ERROR_SUCCESS : rc;
}

LONG WINAPI RegDeleteKeyValueA(HKEY hKey, LPCSTR lpSubKey, LPCSTR lpValueName)
{
    HKEY k = hKey;
    LONG rc;
    if (lpSubKey && *lpSubKey && (rc = RegOpenKeyExA(hKey, lpSubKey, 0, KEY_SET_VALUE, &k)))
        return rc;
    rc = RegDeleteValueA(k, lpValueName);
    if (k != hKey)
        RegCloseKey(k);
    return rc;
}

LONG WINAPI RegSetKeyValueA(HKEY hKey, LPCSTR lpSubKey, LPCSTR lpValueName, DWORD dwType, LPCVOID lpData,
                            DWORD cbData)
{
    HKEY k = hKey;
    LONG rc;
    if (lpSubKey && *lpSubKey && (rc = RegCreateKeyExA(hKey, lpSubKey, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)))
        return rc;
    rc = RegSetValueExA(k, lpValueName, 0, dwType, lpData, cbData);
    if (k != hKey)
        RegCloseKey(k);
    return rc;
}

LONG WINAPI RegEnumKeyExA(HKEY hKey, DWORD dwIndex, LPSTR lpName, LPDWORD lpcchName, LPDWORD lpReserved,
                          LPSTR lpClass, LPDWORD lpcchClass, PFILETIME lpftLastWriteTime)
{
    if (!lpName || !lpcchName)
        return ERROR_INVALID_PARAMETER;
    DWORD len = 0;
    FILETIME ft = { 0, 0 };
    LONG rc = adv_rc(SYSCALL(SYS_REG_ENUM_KEY, (u32)adv_map_key(hKey), dwIndex, (u32)lpName, *lpcchName, (u32)&len,
                             (u32)&ft));
    if (rc)
        return rc;
    *lpcchName = len;
    if (lpClass && lpcchClass && *lpcchClass)
        lpClass[0] = 0;
    if (lpcchClass)
        *lpcchClass = 0;
    if (lpftLastWriteTime)
        *lpftLastWriteTime = ft;
    return ERROR_SUCCESS;
}

LONG WINAPI RegEnumKeyA(HKEY hKey, DWORD dwIndex, LPSTR lpName, DWORD cchName)
{
    DWORD n = cchName;
    return RegEnumKeyExA(hKey, dwIndex, lpName, &n, NULL, NULL, NULL, NULL);
}

LONG WINAPI RegEnumValueA(HKEY hKey, DWORD dwIndex, LPSTR lpValueName, LPDWORD lpcchValueName, LPDWORD lpReserved,
                          LPDWORD lpType, LPBYTE lpData, LPDWORD lpcbData)
{
    if (!lpValueName || !lpcchValueName || (lpData && !lpcbData))
        return ERROR_INVALID_PARAMETER;
    DWORD cap = *lpcchValueName, nl = cap, t = 0, size = lpcbData ? *lpcbData : 0;
    LONG rc = adv_rc(SYSCALL(SYS_REG_ENUM_VALUE, (u32)adv_map_key(hKey), dwIndex, (u32)lpValueName, (u32)&nl, (u32)&t,
                             (u32)lpData, lpcbData ? (u32)&size : 0));
    if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA)
        return rc;
    if (nl + 1 <= cap)
        *lpcchValueName = nl;   /* the name fitted; any shortfall was the data */
    if (lpType)
        *lpType = t;
    if (lpcbData)
        *lpcbData = size;
    return rc;
}

LONG WINAPI RegQueryInfoKeyA(HKEY hKey, LPSTR lpClass, LPDWORD lpcchClass, LPDWORD lpReserved, LPDWORD lpcSubKeys,
                             LPDWORD lpcbMaxSubKeyLen, LPDWORD lpcbMaxClassLen, LPDWORD lpcValues,
                             LPDWORD lpcbMaxValueNameLen, LPDWORD lpcbMaxValueLen, LPDWORD lpcbSecurityDescriptor,
                             PFILETIME lpftLastWriteTime)
{
    struct inf_reginfo ri;
    LONG rc = adv_rc(SYSCALL(SYS_REG_INFO, (u32)adv_map_key(hKey), (u32)&ri));
    if (rc)
        return rc;
    if (lpClass && lpcchClass && *lpcchClass)
        lpClass[0] = 0;
    if (lpcchClass)
        *lpcchClass = 0;
    if (lpcSubKeys) *lpcSubKeys = ri.subkeys;
    if (lpcbMaxSubKeyLen) *lpcbMaxSubKeyLen = ri.max_subkey_len;
    if (lpcbMaxClassLen) *lpcbMaxClassLen = 0;
    if (lpcValues) *lpcValues = ri.values;
    if (lpcbMaxValueNameLen) *lpcbMaxValueNameLen = ri.max_value_name_len;
    if (lpcbMaxValueLen) *lpcbMaxValueLen = ri.max_value_len;
    if (lpcbSecurityDescriptor) *lpcbSecurityDescriptor = 20;
    if (lpftLastWriteTime) {
        lpftLastWriteTime->dwLowDateTime = ri.last_write_lo;
        lpftLastWriteTime->dwHighDateTime = ri.last_write_hi;
    }
    return ERROR_SUCCESS;
}

LONG WINAPI RegQueryMultipleValuesA(HKEY hKey, PVALENTA val_list, DWORD num_vals, LPSTR lpValueBuf,
                                    LPDWORD ldwTotsize)
{
    if (!val_list || !ldwTotsize)
        return ERROR_INVALID_PARAMETER;
    DWORD need = 0;
    for (DWORD i = 0; i < num_vals; i++) {
        DWORD t = 0, sz = 0;
        LONG rc = RegQueryValueExA(hKey, val_list[i].ve_valuename, NULL, &t, NULL, &sz);
        if (rc)
            return rc == ERROR_FILE_NOT_FOUND ? ERROR_CANTREAD : rc;
        val_list[i].ve_valuelen = sz;
        val_list[i].ve_type = t;
        val_list[i].ve_valueptr = 0;
        need += sz;
    }
    if (!lpValueBuf || *ldwTotsize < need) {
        *ldwTotsize = need;
        return ERROR_MORE_DATA;
    }
    DWORD off = 0;
    for (DWORD i = 0; i < num_vals; i++) {
        DWORD sz = need - off;
        LONG rc = RegQueryValueExA(hKey, val_list[i].ve_valuename, NULL, &val_list[i].ve_type,
                                   (LPBYTE)lpValueBuf + off, &sz);
        if (rc == ERROR_MORE_DATA) {
            /* it grew between the two passes */
            *ldwTotsize = need + sz;
            return ERROR_MORE_DATA;
        }
        if (rc)
            return rc == ERROR_FILE_NOT_FOUND ? ERROR_CANTREAD : rc;
        val_list[i].ve_valuelen = sz;
        val_list[i].ve_valueptr = (DWORD_PTR)(lpValueBuf + off);
        off += sz;
    }
    *ldwTotsize = off;
    return ERROR_SUCCESS;
}

static DWORD type_bit(DWORD t)
{
    switch (t) {
    case REG_NONE: return 0x01;
    case REG_SZ: return 0x02;
    case REG_EXPAND_SZ: return 0x04;
    case REG_BINARY: return 0x08;
    case REG_DWORD: return 0x10;
    case REG_MULTI_SZ: return 0x20;
    case 11 /* REG_QWORD */: return 0x40;
    default: return 0;
    }
}

LONG WINAPI RegGetValueA(HKEY hkey, LPCSTR lpSubKey, LPCSTR lpValue, DWORD dwFlags, LPDWORD pdwType, PVOID pvData,
                         LPDWORD pcbData)
{
    if ((pvData && !pcbData) || !(dwFlags & 0xFFFF))
        return ERROR_INVALID_PARAMETER;
    HKEY k = hkey;
    LONG rc;
    if (lpSubKey && *lpSubKey && (rc = RegOpenKeyExA(hkey, lpSubKey, 0, KEY_QUERY_VALUE, &k)))
        return rc;
    DWORD cap = pcbData ? *pcbData : 0, t = 0, size = 0;
    rc = RegQueryValueExA(k, lpValue, NULL, &t, NULL, &size);
    BYTE *raw = NULL;
    if (rc == ERROR_SUCCESS) {
        raw = adv_alloc(size + 2);
        DWORD s2 = size;
        rc = raw ? RegQueryValueExA(k, lpValue, NULL, &t, raw, &s2) : ERROR_NOT_ENOUGH_MEMORY;
        size = s2;
    }
    if (rc == ERROR_SUCCESS) {
        BYTE *out = raw;
        char *expanded = NULL;
        if (t == REG_EXPAND_SZ && !(dwFlags & 0x10000000 /* RRF_NOEXPAND */)) {
            raw[size] = 0;
            DWORD need = ExpandEnvironmentStringsA((char *)raw, NULL, 0);
            expanded = adv_alloc(need + 1);
            if (expanded) {
                ExpandEnvironmentStringsA((char *)raw, expanded, need + 1);
                out = (BYTE *)expanded;
                size = adv_strlen(expanded) + 1;
                t = REG_SZ;
            }
        }
        DWORD allowed = dwFlags & 0xFFFF;
        if (!(type_bit(t) & allowed) && !(t == REG_SZ && expanded && (allowed & 0x04)))
            rc = ERROR_UNSUPPORTED_TYPE_;
        else if (pvData && size > cap)
            rc = ERROR_MORE_DATA;
        else if (pvData)
            memcpy(pvData, out, size);
        adv_free(expanded);
    }
    if (pdwType && (rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA))
        *pdwType = t;
    if (pcbData && (rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA))
        *pcbData = size;
    if (rc && rc != ERROR_MORE_DATA && (dwFlags & 0x20000000 /* RRF_ZEROONFAILURE */) && pvData && cap)
        memset(pvData, 0, cap);
    adv_free(raw);
    if (k != hkey)
        RegCloseKey(k);
    return rc;
}

LONG WINAPI RegFlushKey(HKEY hKey)
{
    return adv_rc(SYSCALL(SYS_REG_FLUSH, (u32)adv_map_key(hKey)));
}

LONG WINAPI RegNotifyChangeKeyValue(HKEY hKey, BOOL bWatchSubtree, DWORD dwNotifyFilter, HANDLE hEvent,
                                    BOOL fAsynchronous)
{
    u32 key = (u32)adv_map_key(hKey);
    if (fAsynchronous) {
        if (!hEvent)
            return ERROR_INVALID_PARAMETER;
        return adv_rc(SYSCALL(SYS_REG_NOTIFY, key, (u32)hEvent, bWatchSubtree, dwNotifyFilter));
    }
    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ev)
        return GetLastError();
    LONG rc = adv_rc(SYSCALL(SYS_REG_NOTIFY, key, (u32)ev, bWatchSubtree, dwNotifyFilter));
    if (rc == ERROR_SUCCESS)
        WaitForSingleObject(ev, INFINITE);
    CloseHandle(ev);
    return rc;
}

LONG WINAPI RegConnectRegistryA(LPCSTR lpMachineName, HKEY hKey, PHKEY phkResult)
{
    if (!phkResult)
        return ERROR_INVALID_PARAMETER;
    if (lpMachineName && *lpMachineName) {
        while (*lpMachineName == '\\')
            lpMachineName++;
        char me[MAX_COMPUTERNAME_LENGTH + 1];
        DWORD n = sizeof me;
        if (!GetComputerNameA(me, &n) || adv_stricmp(me, lpMachineName))
            return ERROR_BAD_NETPATH_;
    }
    if (hKey != HKEY_LOCAL_MACHINE && hKey != HKEY_USERS && hKey != HKEY_DYN_DATA)
        return ERROR_INVALID_HANDLE;
    return reg_open(hKey, NULL, 0, KEY_ALL_ACCESS, phkResult, NULL);
}

LONG WINAPI RegConnectRegistryExA(LPCSTR lpMachineName, HKEY hKey, ULONG Flags, PHKEY phkResult)
{
    return RegConnectRegistryA(lpMachineName, hKey, phkResult);
}

/* ------------------------------------------------------------------ hive files */
static int full_path(LPCSTR in, char *out)
{
    if (!in || !*in)
        return 0;
    DWORD n = GetFullPathNameA(in, MAX_PATH, out, NULL);
    return n > 0 && n < MAX_PATH;
}

LONG WINAPI RegSaveKeyA(HKEY hKey, LPCSTR lpFile, LPSECURITY_ATTRIBUTES lpSecurityAttributes)
{
    char path[MAX_PATH];
    if (!full_path(lpFile, path))
        return ERROR_INVALID_PARAMETER;
    return adv_rc(SYSCALL(SYS_REG_SAVE, (u32)adv_map_key(hKey), (u32)path));
}

LONG WINAPI RegSaveKeyExA(HKEY hKey, LPCSTR lpFile, LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD Flags)
{
    return RegSaveKeyA(hKey, lpFile, lpSecurityAttributes);
}

LONG WINAPI RegLoadKeyA(HKEY hKey, LPCSTR lpSubKey, LPCSTR lpFile)
{
    char path[MAX_PATH];
    if (!lpSubKey || !*lpSubKey || !full_path(lpFile, path))
        return ERROR_INVALID_PARAMETER;
    return adv_rc(SYSCALL(SYS_REG_LOAD, (u32)hKey, (u32)lpSubKey, (u32)path));
}

LONG WINAPI RegUnLoadKeyA(HKEY hKey, LPCSTR lpSubKey)
{
    if (!lpSubKey || !*lpSubKey)
        return ERROR_INVALID_PARAMETER;
    return adv_rc(SYSCALL(SYS_REG_UNLOAD, (u32)hKey, (u32)lpSubKey));
}

LONG WINAPI RegRestoreKeyA(HKEY hKey, LPCSTR lpFile, DWORD dwFlags)
{
    char path[MAX_PATH];
    if (!full_path(lpFile, path))
        return ERROR_INVALID_PARAMETER;
    return adv_rc(SYSCALL(SYS_REG_RESTORE, (u32)adv_map_key(hKey), (u32)path, dwFlags));
}

LONG WINAPI RegReplaceKeyA(HKEY hKey, LPCSTR lpSubKey, LPCSTR lpNewFile, LPCSTR lpOldFile)
{
    char nf[MAX_PATH], of[MAX_PATH];
    if (!full_path(lpNewFile, nf) || !full_path(lpOldFile, of))
        return ERROR_INVALID_PARAMETER;
    return adv_rc(SYSCALL(SYS_REG_REPLACE, (u32)adv_map_key(hKey), (u32)lpSubKey, (u32)nf, (u32)of));
}

/* ------------------------------------------------------------------ key security */
/* Windows 95 keeps no security on keys: hand back an empty self-relative
 * descriptor (no DACL: everyone has access) and accept any change */
LONG WINAPI RegGetKeySecurity(HKEY hKey, SECURITY_INFORMATION SecurityInformation,
                              PSECURITY_DESCRIPTOR pSecurityDescriptor, LPDWORD lpcbSecurityDescriptor)
{
    struct inf_reginfo ri;
    LONG rc = adv_rc(SYSCALL(SYS_REG_INFO, (u32)adv_map_key(hKey), (u32)&ri));
    if (rc)
        return rc;
    if (!lpcbSecurityDescriptor)
        return ERROR_INVALID_PARAMETER;
    if (*lpcbSecurityDescriptor < 20 || !pSecurityDescriptor) {
        *lpcbSecurityDescriptor = 20;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    BYTE *sd = pSecurityDescriptor;
    memset(sd, 0, 20);
    sd[0] = SECURITY_DESCRIPTOR_REVISION;
    *(WORD *)(sd + 2) = SE_SELF_RELATIVE;
    *lpcbSecurityDescriptor = 20;
    return ERROR_SUCCESS;
}

LONG WINAPI RegSetKeySecurity(HKEY hKey, SECURITY_INFORMATION SecurityInformation,
                              PSECURITY_DESCRIPTOR pSecurityDescriptor)
{
    struct inf_reginfo ri;
    return adv_rc(SYSCALL(SYS_REG_INFO, (u32)adv_map_key(hKey), (u32)&ri));
}

/* the full path of an open key ("HKEY_LOCAL_MACHINE\SOFTWARE\...") */
LONG WINAPI InfRegKeyName(HKEY hKey, LPSTR buf, DWORD n)
{
    u32 r = SYSCALL(SYS_REG_KEY_NAME, (u32)adv_map_key(hKey), (u32)buf, n);
    return SYSERR(r) ? adv_rc(r) : ERROR_SUCCESS;
}
