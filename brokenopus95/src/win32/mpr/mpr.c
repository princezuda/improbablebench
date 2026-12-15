/* MPR.DLL: the network provider router. There is no network redirector,
 * so connection calls report ERROR_NO_NETWORK / WN_NOT_SUPPORTED the way
 * Windows 95 does without a network client, and enumeration is empty. */
#include <windows.h>
#include <winnetwk.h>

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return TRUE; }

static DWORD last_error = WN_SUCCESS;

static DWORD fail(DWORD e)
{
    last_error = e;
    SetLastError(e);
    return e;
}

DWORD WINAPI WNetAddConnectionA(LPCSTR remote, LPCSTR pw, LPCSTR local) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetAddConnectionW(LPCWSTR remote, LPCWSTR pw, LPCWSTR local) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetAddConnection2A(LPNETRESOURCEA nr, LPCSTR pw, LPCSTR user, DWORD flags) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetAddConnection2W(LPNETRESOURCEW nr, LPCWSTR pw, LPCWSTR user, DWORD flags) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetAddConnection3A(HWND h, LPNETRESOURCEA nr, LPCSTR pw, LPCSTR user, DWORD flags)
{
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI WNetAddConnection3W(HWND h, LPNETRESOURCEW nr, LPCWSTR pw, LPCWSTR user, DWORD flags)
{
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI WNetUseConnectionA(HWND h, LPNETRESOURCEA nr, LPCSTR pw, LPCSTR user, DWORD flags, LPSTR access,
                                LPDWORD size, LPDWORD result)
{
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI WNetUseConnectionW(HWND h, LPNETRESOURCEW nr, LPCWSTR pw, LPCWSTR user, DWORD flags, LPWSTR access,
                                LPDWORD size, LPDWORD result)
{
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI WNetCancelConnectionA(LPCSTR name, BOOL force) { return fail(ERROR_NOT_CONNECTED); }
DWORD WINAPI WNetCancelConnectionW(LPCWSTR name, BOOL force) { return fail(ERROR_NOT_CONNECTED); }
DWORD WINAPI WNetCancelConnection2A(LPCSTR name, DWORD flags, BOOL force) { return fail(ERROR_NOT_CONNECTED); }
DWORD WINAPI WNetCancelConnection2W(LPCWSTR name, DWORD flags, BOOL force) { return fail(ERROR_NOT_CONNECTED); }

/* local drives are not connections */
DWORD WINAPI WNetGetConnectionA(LPCSTR local, LPSTR remote, LPDWORD len)
{
    if (!local || !len)
        return fail(ERROR_INVALID_PARAMETER);
    if (local[0] && local[1] == ':') {
        char root[4] = { local[0], ':', '\\', 0 };
        if (GetDriveTypeA(root) != DRIVE_NO_ROOT_DIR)
            return fail(ERROR_NOT_CONNECTED);
        return fail(ERROR_BAD_DEVICE);
    }
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI WNetGetConnectionW(LPCWSTR local, LPWSTR remote, LPDWORD len)
{
    char a[8] = "";
    if (!local || !len)
        return fail(ERROR_INVALID_PARAMETER);
    WideCharToMultiByte(CP_ACP, 0, local, -1, a, sizeof a, NULL, NULL);
    return WNetGetConnectionA(a, NULL, len);
}

DWORD WINAPI WNetOpenEnumA(DWORD scope, DWORD type, DWORD usage, LPNETRESOURCEA nr, LPHANDLE h)
{
    if (!h)
        return fail(ERROR_INVALID_PARAMETER);
    if (scope == RESOURCE_CONNECTED || scope == RESOURCE_REMEMBERED) {
        *h = (HANDLE)(ULONG_PTR)0x4E455400; /* an empty list */
        return WN_SUCCESS;
    }
    *h = NULL;
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI WNetOpenEnumW(DWORD scope, DWORD type, DWORD usage, LPNETRESOURCEW nr, LPHANDLE h)
{
    return WNetOpenEnumA(scope, type, usage, NULL, h);
}
DWORD WINAPI WNetEnumResourceA(HANDLE h, LPDWORD count, LPVOID buf, LPDWORD size)
{
    if (count)
        *count = 0;
    return h ? ERROR_NO_MORE_ITEMS : fail(ERROR_INVALID_HANDLE);
}
DWORD WINAPI WNetEnumResourceW(HANDLE h, LPDWORD count, LPVOID buf, LPDWORD size)
{
    return WNetEnumResourceA(h, count, buf, size);
}
DWORD WINAPI WNetCloseEnum(HANDLE h) { return h ? WN_SUCCESS : fail(ERROR_INVALID_HANDLE); }

static void user_name(char *out, DWORD n)
{
    typedef BOOL(WINAPI * GUN)(LPSTR, LPDWORD);
    HMODULE adv = LoadLibraryA("ADVAPI32.DLL");
    GUN f = adv ? (GUN)GetProcAddress(adv, "GetUserNameA") : NULL;
    DWORD k = n;
    if (!f || !f(out, &k) || !out[0])
        lstrcpynA(out, "User", n);
}

DWORD WINAPI WNetGetUserA(LPCSTR name, LPSTR user, LPDWORD len)
{
    char u[256];
    if (!len)
        return fail(ERROR_INVALID_PARAMETER);
    user_name(u, sizeof u);
    DWORD need = lstrlenA(u) + 1;
    if (!user || *len < need) {
        *len = need;
        return fail(ERROR_MORE_DATA);
    }
    lstrcpyA(user, u);
    return WN_SUCCESS;
}
DWORD WINAPI WNetGetUserW(LPCWSTR name, LPWSTR user, LPDWORD len)
{
    char u[256];
    if (!len)
        return fail(ERROR_INVALID_PARAMETER);
    user_name(u, sizeof u);
    DWORD need = MultiByteToWideChar(CP_ACP, 0, u, -1, NULL, 0);
    if (!user || *len < need) {
        *len = need;
        return fail(ERROR_MORE_DATA);
    }
    MultiByteToWideChar(CP_ACP, 0, u, -1, user, *len);
    return WN_SUCCESS;
}

DWORD WINAPI WNetGetLastErrorA(LPDWORD err, LPSTR buf, DWORD n, LPSTR prov, DWORD pn)
{
    if (err)
        *err = last_error;
    if (buf && n)
        lstrcpynA(buf, last_error == ERROR_NO_NETWORK ? "The network is not present." : "", n);
    if (prov && pn)
        prov[0] = 0;
    return WN_SUCCESS;
}
DWORD WINAPI WNetGetLastErrorW(LPDWORD err, LPWSTR buf, DWORD n, LPWSTR prov, DWORD pn)
{
    if (err)
        *err = last_error;
    if (buf && n)
        buf[0] = 0;
    if (prov && pn)
        prov[0] = 0;
    return WN_SUCCESS;
}

DWORD WINAPI WNetConnectionDialog(HWND h, DWORD type) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetDisconnectDialog(HWND h, DWORD type) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetConnectionDialog1A(LPCONNECTDLGSTRUCTA c) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetConnectionDialog1W(LPCONNECTDLGSTRUCTW c) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetDisconnectDialog1A(LPDISCDLGSTRUCTA d) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetDisconnectDialog1W(LPDISCDLGSTRUCTW d) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetGetUniversalNameA(LPCSTR local, DWORD level, LPVOID buf, LPDWORD size)
{
    return fail(ERROR_NOT_CONNECTED);
}
DWORD WINAPI WNetGetUniversalNameW(LPCWSTR local, DWORD level, LPVOID buf, LPDWORD size)
{
    return fail(ERROR_NOT_CONNECTED);
}
DWORD WINAPI WNetGetProviderNameA(DWORD type, LPSTR buf, LPDWORD n) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetGetProviderNameW(DWORD type, LPWSTR buf, LPDWORD n) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetGetNetworkInformationA(LPCSTR prov, LPNETINFOSTRUCT info) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetGetNetworkInformationW(LPCWSTR prov, LPNETINFOSTRUCT info) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetGetResourceInformationA(LPNETRESOURCEA nr, LPVOID buf, LPDWORD size, LPSTR *system)
{
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI WNetGetResourceInformationW(LPNETRESOURCEW nr, LPVOID buf, LPDWORD size, LPWSTR *system)
{
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI WNetGetResourceParentA(LPNETRESOURCEA nr, LPVOID buf, LPDWORD size) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI WNetGetResourceParentW(LPNETRESOURCEW nr, LPVOID buf, LPDWORD size) { return fail(ERROR_NO_NETWORK); }
DWORD WINAPI MultinetGetConnectionPerformanceA(LPNETRESOURCEA nr, LPNETCONNECTINFOSTRUCT info)
{
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI MultinetGetConnectionPerformanceW(LPNETRESOURCEW nr, LPNETCONNECTINFOSTRUCT info)
{
    return fail(ERROR_NO_NETWORK);
}
DWORD WINAPI WNetRestoreConnectionA(HWND h, LPCSTR dev) { return WN_SUCCESS; }
DWORD WINAPI WNetRestoreConnectionW(HWND h, LPCWSTR dev) { return WN_SUCCESS; }

/* Windows 95 password cache: nothing is cached */
DWORD WINAPI WNetCachePassword(LPSTR res, WORD rlen, LPSTR pw, WORD plen, BYTE type, WORD flags) { return WN_SUCCESS; }
DWORD WINAPI WNetGetCachedPassword(LPSTR res, WORD rlen, LPSTR pw, LPWORD plen, BYTE type)
{
    return fail(ERROR_NOT_SUPPORTED);
}
DWORD WINAPI WNetRemoveCachedPassword(LPSTR res, WORD rlen, BYTE type) { return WN_SUCCESS; }
DWORD WINAPI WNetEnumCachedPasswords(LPSTR prefix, WORD len, BYTE type, void *cb, DWORD param) { return WN_SUCCESS; }
DWORD WINAPI WNetLogonA(LPCSTR prov, HWND owner) { return WN_SUCCESS; }
DWORD WINAPI WNetLogoffA(LPCSTR prov, HWND owner) { return WN_SUCCESS; }
