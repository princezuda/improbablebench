/* Registry API, wide entry points. Names convert through code page 1252 one
 * character to one byte; string data (REG_SZ, REG_EXPAND_SZ, REG_MULTI_SZ)
 * is stored in ANSI and converted on the way in and out, so a wide caller
 * sees sizes in bytes of UTF-16, as it would on Windows. */
#include "adv.h"

char *adv_w2a(const WCHAR *w)
{
    if (!w)
        return NULL;
    int n = adv_wcslen(w);
    char *a = adv_alloc(n + 1);
    if (!a)
        return NULL;
    if (n)
        WideCharToMultiByte(CP_ACP, 0, w, n, a, n, NULL, NULL);
    a[n] = 0;
    return a;
}

int adv_a2w_buf(const char *a, int alen, WCHAR *w, int wcap)
{
    if (alen <= 0)
        return 0;
    if (alen > wcap)
        alen = wcap;
    return MultiByteToWideChar(CP_ACP, 0, a, alen, w, alen);
}

int adv_w2a_buf(const WCHAR *w, int wlen, char *a, int acap)
{
    if (wlen <= 0)
        return 0;
    if (wlen > acap)
        wlen = acap;
    return WideCharToMultiByte(CP_ACP, 0, w, wlen, a, wlen, NULL, NULL);
}

static int is_str(DWORD t) { return t == REG_SZ || t == REG_EXPAND_SZ || t == REG_MULTI_SZ; }

#define WTOA(w, a)                                                                                                   \
    char *a = adv_w2a(w);                                                                                            \
    if ((w) && !a)                                                                                                   \
        return ERROR_NOT_ENOUGH_MEMORY

LONG WINAPI RegOpenKeyW(HKEY hKey, LPCWSTR lpSubKey, PHKEY phkResult)
{
    WTOA(lpSubKey, s);
    LONG rc = RegOpenKeyA(hKey, s, phkResult);
    adv_free(s);
    return rc;
}

LONG WINAPI RegOpenKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult)
{
    WTOA(lpSubKey, s);
    LONG rc = RegOpenKeyExA(hKey, s, ulOptions, samDesired, phkResult);
    adv_free(s);
    return rc;
}

LONG WINAPI RegCreateKeyW(HKEY hKey, LPCWSTR lpSubKey, PHKEY phkResult)
{
    WTOA(lpSubKey, s);
    LONG rc = RegCreateKeyA(hKey, s, phkResult);
    adv_free(s);
    return rc;
}

LONG WINAPI RegCreateKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD Reserved, LPWSTR lpClass, DWORD dwOptions,
                            REGSAM samDesired, LPSECURITY_ATTRIBUTES lpSecurityAttributes, PHKEY phkResult,
                            LPDWORD lpdwDisposition)
{
    WTOA(lpSubKey, s);
    LONG rc = RegCreateKeyExA(hKey, s, Reserved, NULL, dwOptions, samDesired, lpSecurityAttributes, phkResult,
                              lpdwDisposition);
    adv_free(s);
    return rc;
}

LONG WINAPI RegDeleteKeyW(HKEY hKey, LPCWSTR lpSubKey)
{
    WTOA(lpSubKey, s);
    LONG rc = RegDeleteKeyA(hKey, s);
    adv_free(s);
    return rc;
}

LONG WINAPI RegDeleteKeyExW(HKEY hKey, LPCWSTR lpSubKey, REGSAM samDesired, DWORD Reserved)
{
    return RegDeleteKeyW(hKey, lpSubKey);
}

LONG WINAPI RegDeleteTreeW(HKEY hKey, LPCWSTR lpSubKey)
{
    WTOA(lpSubKey, s);
    LONG rc = RegDeleteTreeA(hKey, s);
    adv_free(s);
    return rc;
}

LONG WINAPI RegDeleteValueW(HKEY hKey, LPCWSTR lpValueName)
{
    WTOA(lpValueName, n);
    LONG rc = RegDeleteValueA(hKey, n);
    adv_free(n);
    return rc;
}

LONG WINAPI RegDeleteKeyValueW(HKEY hKey, LPCWSTR lpSubKey, LPCWSTR lpValueName)
{
    WTOA(lpSubKey, s);
    char *n = adv_w2a(lpValueName);
    LONG rc = RegDeleteKeyValueA(hKey, s, n);
    adv_free(s);
    adv_free(n);
    return rc;
}

LONG WINAPI RegSetValueExW(HKEY hKey, LPCWSTR lpValueName, DWORD Reserved, DWORD dwType, CONST BYTE *lpData,
                           DWORD cbData)
{
    if (!lpData && cbData)
        return ERROR_INVALID_PARAMETER;
    WTOA(lpValueName, n);
    LONG rc;
    if (is_str(dwType) && lpData) {
        DWORD na = cbData / 2;
        char *tmp = adv_alloc(na);
        if (!tmp) {
            adv_free(n);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        adv_w2a_buf((const WCHAR *)lpData, na, tmp, na);
        rc = RegSetValueExA(hKey, n, 0, dwType, (const BYTE *)tmp, na);
        adv_free(tmp);
    } else {
        rc = RegSetValueExA(hKey, n, 0, dwType, lpData, cbData);
    }
    adv_free(n);
    return rc;
}

LONG WINAPI RegSetKeyValueW(HKEY hKey, LPCWSTR lpSubKey, LPCWSTR lpValueName, DWORD dwType, LPCVOID lpData,
                            DWORD cbData)
{
    HKEY k = hKey;
    LONG rc;
    if (lpSubKey && *lpSubKey &&
        (rc = RegCreateKeyExW(hKey, lpSubKey, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)))
        return rc;
    rc = RegSetValueExW(k, lpValueName, 0, dwType, lpData, cbData);
    if (k != hKey)
        RegCloseKey(k);
    return rc;
}

/* query an ANSI-stored value and hand it over in the wide form */
static LONG query_w(HKEY hKey, const char *name, LPDWORD lpType, LPBYTE lpData, LPDWORD lpcbData)
{
    DWORD t = 0, sizeA = 0;
    LONG rc = RegQueryValueExA(hKey, name, NULL, &t, NULL, &sizeA);
    if (rc)
        return rc;
    if (!is_str(t)) {
        DWORD s = lpcbData ? *lpcbData : 0;
        rc = RegQueryValueExA(hKey, name, NULL, &t, lpData, lpcbData ? &s : NULL);
        if (lpcbData && (rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA))
            *lpcbData = s;
    } else {
        for (int tries = 0;; tries++) {
            DWORD need = sizeA * 2;
            if (!lpData) {
                if (lpcbData)
                    *lpcbData = need;
                break;
            }
            if (*lpcbData < need) {
                *lpcbData = need;
                rc = ERROR_MORE_DATA;
                break;
            }
            char *tmp = adv_alloc(sizeA);
            if (!tmp)
                return ERROR_NOT_ENOUGH_MEMORY;
            DWORD s2 = sizeA;
            rc = RegQueryValueExA(hKey, name, NULL, &t, (LPBYTE)tmp, &s2);
            if (rc == ERROR_MORE_DATA && tries < 4) {
                adv_free(tmp);
                sizeA = s2;
                continue;
            }
            if (rc == ERROR_SUCCESS) {
                adv_a2w_buf(tmp, s2, (WCHAR *)lpData, s2);
                *lpcbData = s2 * 2;
            }
            adv_free(tmp);
            break;
        }
    }
    if (lpType && (rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA))
        *lpType = t;
    return rc;
}

LONG WINAPI RegQueryValueExW(HKEY hKey, LPCWSTR lpValueName, LPDWORD lpReserved, LPDWORD lpType, LPBYTE lpData,
                             LPDWORD lpcbData)
{
    if (lpData && !lpcbData)
        return ERROR_INVALID_PARAMETER;
    WTOA(lpValueName, n);
    LONG rc = query_w(hKey, n, lpType, lpData, lpcbData);
    adv_free(n);
    return rc;
}

LONG WINAPI RegQueryValueW(HKEY hKey, LPCWSTR lpSubKey, LPWSTR lpData, PLONG lpcbData)
{
    if (lpData && !lpcbData)
        return ERROR_INVALID_PARAMETER;
    WTOA(lpSubKey, s);
    LONG sizeA = 0;
    LONG rc = RegQueryValueA(hKey, s, NULL, &sizeA);
    if (rc == ERROR_SUCCESS) {
        if (!lpData) {
            if (lpcbData)
                *lpcbData = sizeA * 2;
        } else if (*lpcbData < sizeA * 2) {
            *lpcbData = sizeA * 2;
            rc = ERROR_MORE_DATA;
        } else {
            char *tmp = adv_alloc(sizeA);
            LONG s2 = sizeA;
            rc = tmp ? RegQueryValueA(hKey, s, tmp, &s2) : ERROR_NOT_ENOUGH_MEMORY;
            if (rc == ERROR_SUCCESS) {
                adv_a2w_buf(tmp, s2, lpData, s2);
                *lpcbData = s2 * 2;
            }
            adv_free(tmp);
        }
    }
    adv_free(s);
    return rc;
}

LONG WINAPI RegSetValueW(HKEY hKey, LPCWSTR lpSubKey, DWORD dwType, LPCWSTR lpData, DWORD cbData)
{
    if (dwType != REG_SZ || !lpData)
        return ERROR_INVALID_PARAMETER;
    WTOA(lpSubKey, s);
    char *d = adv_w2a(lpData);
    LONG rc = d ? RegSetValueA(hKey, s, REG_SZ, d, 0) : ERROR_NOT_ENOUGH_MEMORY;
    adv_free(d);
    adv_free(s);
    return rc;
}

LONG WINAPI RegEnumKeyExW(HKEY hKey, DWORD dwIndex, LPWSTR lpName, LPDWORD lpcchName, LPDWORD lpReserved,
                          LPWSTR lpClass, LPDWORD lpcchClass, PFILETIME lpftLastWriteTime)
{
    if (!lpName || !lpcchName)
        return ERROR_INVALID_PARAMETER;
    char name[MAX_PATH];
    DWORD nl = sizeof name;
    LONG rc = RegEnumKeyExA(hKey, dwIndex, name, &nl, NULL, NULL, NULL, lpftLastWriteTime);
    if (rc)
        return rc;
    if (nl + 1 > *lpcchName)
        return ERROR_MORE_DATA;
    adv_a2w_buf(name, nl + 1, lpName, *lpcchName);
    *lpcchName = nl;
    if (lpClass && lpcchClass && *lpcchClass)
        lpClass[0] = 0;
    if (lpcchClass)
        *lpcchClass = 0;
    return ERROR_SUCCESS;
}

LONG WINAPI RegEnumKeyW(HKEY hKey, DWORD dwIndex, LPWSTR lpName, DWORD cchName)
{
    DWORD n = cchName;
    return RegEnumKeyExW(hKey, dwIndex, lpName, &n, NULL, NULL, NULL, NULL);
}

LONG WINAPI RegEnumValueW(HKEY hKey, DWORD dwIndex, LPWSTR lpValueName, LPDWORD lpcchValueName, LPDWORD lpReserved,
                          LPDWORD lpType, LPBYTE lpData, LPDWORD lpcbData)
{
    if (!lpValueName || !lpcchValueName || (lpData && !lpcbData))
        return ERROR_INVALID_PARAMETER;
    char name[MAX_PATH];
    DWORD nl = sizeof name, t = 0, sizeA = 0;
    LONG rc = RegEnumValueA(hKey, dwIndex, name, &nl, NULL, &t, NULL, &sizeA);
    if (rc)
        return rc;
    if (nl + 1 > *lpcchValueName)
        return ERROR_MORE_DATA;
    adv_a2w_buf(name, nl + 1, lpValueName, *lpcchValueName);
    *lpcchValueName = nl;
    if (lpType)
        *lpType = t;
    if (!lpcbData)
        return ERROR_SUCCESS;
    DWORD need = is_str(t) ? sizeA * 2 : sizeA;
    if (!lpData) {
        *lpcbData = need;
        return ERROR_SUCCESS;
    }
    if (*lpcbData < need) {
        *lpcbData = need;
        return ERROR_MORE_DATA;
    }
    char n2[MAX_PATH];
    DWORD nl2 = sizeof n2;
    if (!is_str(t)) {
        DWORD s2 = *lpcbData;
        rc = RegEnumValueA(hKey, dwIndex, n2, &nl2, NULL, &t, lpData, &s2);
        *lpcbData = s2;
        return rc;
    }
    char *tmp = adv_alloc(sizeA);
    if (!tmp)
        return ERROR_NOT_ENOUGH_MEMORY;
    DWORD s2 = sizeA;
    rc = RegEnumValueA(hKey, dwIndex, n2, &nl2, NULL, &t, (LPBYTE)tmp, &s2);
    if (rc == ERROR_SUCCESS) {
        adv_a2w_buf(tmp, s2, (WCHAR *)lpData, s2);
        *lpcbData = s2 * 2;
    }
    adv_free(tmp);
    return rc;
}

LONG WINAPI RegQueryInfoKeyW(HKEY hKey, LPWSTR lpClass, LPDWORD lpcchClass, LPDWORD lpReserved, LPDWORD lpcSubKeys,
                             LPDWORD lpcbMaxSubKeyLen, LPDWORD lpcbMaxClassLen, LPDWORD lpcValues,
                             LPDWORD lpcbMaxValueNameLen, LPDWORD lpcbMaxValueLen, LPDWORD lpcbSecurityDescriptor,
                             PFILETIME lpftLastWriteTime)
{
    DWORD maxv = 0;
    LONG rc = RegQueryInfoKeyA(hKey, NULL, NULL, NULL, lpcSubKeys, lpcbMaxSubKeyLen, lpcbMaxClassLen, lpcValues,
                               lpcbMaxValueNameLen, &maxv, lpcbSecurityDescriptor, lpftLastWriteTime);
    if (rc)
        return rc;
    if (lpClass && lpcchClass && *lpcchClass)
        lpClass[0] = 0;
    if (lpcchClass)
        *lpcchClass = 0;
    if (lpcbMaxValueLen)
        *lpcbMaxValueLen = maxv * 2;    /* a string value doubles in UTF-16 */
    return ERROR_SUCCESS;
}

LONG WINAPI RegQueryMultipleValuesW(HKEY hKey, PVALENTW val_list, DWORD num_vals, LPWSTR lpValueBuf,
                                    LPDWORD ldwTotsize)
{
    if (!val_list || !ldwTotsize)
        return ERROR_INVALID_PARAMETER;
    DWORD need = 0;
    for (DWORD i = 0; i < num_vals; i++) {
        DWORD t = 0, sz = 0;
        LONG rc = RegQueryValueExW(hKey, val_list[i].ve_valuename, NULL, &t, NULL, &sz);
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
    BYTE *buf = (BYTE *)lpValueBuf;
    for (DWORD i = 0; i < num_vals; i++) {
        DWORD sz = need - off;
        LONG rc = RegQueryValueExW(hKey, val_list[i].ve_valuename, NULL, &val_list[i].ve_type, buf + off, &sz);
        if (rc == ERROR_MORE_DATA) {
            *ldwTotsize = need + sz;
            return ERROR_MORE_DATA;
        }
        if (rc)
            return rc == ERROR_FILE_NOT_FOUND ? ERROR_CANTREAD : rc;
        val_list[i].ve_valuelen = sz;
        val_list[i].ve_valueptr = (DWORD_PTR)(buf + off);
        off += sz;
    }
    *ldwTotsize = off;
    return ERROR_SUCCESS;
}

LONG WINAPI RegGetValueW(HKEY hkey, LPCWSTR lpSubKey, LPCWSTR lpValue, DWORD dwFlags, LPDWORD pdwType, PVOID pvData,
                         LPDWORD pcbData)
{
    if (pvData && !pcbData)
        return ERROR_INVALID_PARAMETER;
    WTOA(lpSubKey, s);
    char *v = adv_w2a(lpValue);
    DWORD cap = pcbData ? *pcbData : 0, t = 0, sizeA = 0;
    LONG rc = RegGetValueA(hkey, s, v, dwFlags & ~0x20000000u, &t, NULL, &sizeA);
    if (rc == ERROR_SUCCESS) {
        DWORD need = is_str(t) ? sizeA * 2 : sizeA;
        if (!pvData) {
            if (pcbData)
                *pcbData = need;
        } else if (cap < need) {
            *pcbData = need;
            rc = ERROR_MORE_DATA;
        } else {
            BYTE *tmp = adv_alloc(sizeA);
            DWORD s2 = sizeA;
            rc = tmp ? RegGetValueA(hkey, s, v, dwFlags & ~0x20000000u, &t, tmp, &s2) : ERROR_NOT_ENOUGH_MEMORY;
            if (rc == ERROR_SUCCESS) {
                if (is_str(t)) {
                    adv_a2w_buf((char *)tmp, s2, pvData, s2);
                    *pcbData = s2 * 2;
                } else {
                    memcpy(pvData, tmp, s2);
                    *pcbData = s2;
                }
            }
            adv_free(tmp);
        }
    } else if (rc == ERROR_MORE_DATA && pcbData) {
        *pcbData = is_str(t) ? sizeA * 2 : sizeA;
    }
    if (pdwType && (rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA))
        *pdwType = t;
    if (rc && rc != ERROR_MORE_DATA && (dwFlags & 0x20000000) && pvData && cap)
        memset(pvData, 0, cap);
    adv_free(v);
    adv_free(s);
    return rc;
}

LONG WINAPI RegConnectRegistryW(LPCWSTR lpMachineName, HKEY hKey, PHKEY phkResult)
{
    WTOA(lpMachineName, m);
    LONG rc = RegConnectRegistryA(m, hKey, phkResult);
    adv_free(m);
    return rc;
}

LONG WINAPI RegConnectRegistryExW(LPCWSTR lpMachineName, HKEY hKey, ULONG Flags, PHKEY phkResult)
{
    return RegConnectRegistryW(lpMachineName, hKey, phkResult);
}

LONG WINAPI RegSaveKeyW(HKEY hKey, LPCWSTR lpFile, LPSECURITY_ATTRIBUTES lpSecurityAttributes)
{
    WTOA(lpFile, f);
    LONG rc = RegSaveKeyA(hKey, f, lpSecurityAttributes);
    adv_free(f);
    return rc;
}

LONG WINAPI RegSaveKeyExW(HKEY hKey, LPCWSTR lpFile, LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD Flags)
{
    return RegSaveKeyW(hKey, lpFile, lpSecurityAttributes);
}

LONG WINAPI RegLoadKeyW(HKEY hKey, LPCWSTR lpSubKey, LPCWSTR lpFile)
{
    WTOA(lpSubKey, s);
    char *f = adv_w2a(lpFile);
    LONG rc = RegLoadKeyA(hKey, s, f);
    adv_free(f);
    adv_free(s);
    return rc;
}

LONG WINAPI RegUnLoadKeyW(HKEY hKey, LPCWSTR lpSubKey)
{
    WTOA(lpSubKey, s);
    LONG rc = RegUnLoadKeyA(hKey, s);
    adv_free(s);
    return rc;
}

LONG WINAPI RegRestoreKeyW(HKEY hKey, LPCWSTR lpFile, DWORD dwFlags)
{
    WTOA(lpFile, f);
    LONG rc = RegRestoreKeyA(hKey, f, dwFlags);
    adv_free(f);
    return rc;
}

LONG WINAPI RegReplaceKeyW(HKEY hKey, LPCWSTR lpSubKey, LPCWSTR lpNewFile, LPCWSTR lpOldFile)
{
    WTOA(lpSubKey, s);
    char *nf = adv_w2a(lpNewFile), *of = adv_w2a(lpOldFile);
    LONG rc = RegReplaceKeyA(hKey, s, nf, of);
    adv_free(nf);
    adv_free(of);
    adv_free(s);
    return rc;
}
