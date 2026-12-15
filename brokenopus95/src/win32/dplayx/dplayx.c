/* DPLAYX.DLL: DirectPlay without any service provider. Enumeration finds no
 * providers and creation reports DirectPlay as unavailable, which games treat
 * as "no multiplayer" rather than as a fatal error. */
#include <windows.h>

#define DPERR_UNAVAILABLE ((HRESULT)0x88770000 + 540)
#define DPERR_INVALIDPARAMS E_INVALIDARG

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) { return TRUE; }

HRESULT WINAPI DirectPlayCreate(GUID *sp, void **out, IUnknown *outer)
{
    if (!out)
        return DPERR_INVALIDPARAMS;
    *out = NULL;
    return DPERR_UNAVAILABLE;
}

HRESULT WINAPI DirectPlayEnumerateA(void *cb, void *ctx) { return cb ? S_OK : DPERR_INVALIDPARAMS; }
HRESULT WINAPI DirectPlayEnumerateW(void *cb, void *ctx) { return cb ? S_OK : DPERR_INVALIDPARAMS; }

HRESULT WINAPI DirectPlayLobbyCreateA(GUID *sp, void **out, IUnknown *outer, void *data, DWORD size)
{
    if (!out)
        return DPERR_INVALIDPARAMS;
    *out = NULL;
    return DPERR_UNAVAILABLE;
}

HRESULT WINAPI DirectPlayLobbyCreateW(GUID *sp, void **out, IUnknown *outer, void *data, DWORD size)
{
    return DirectPlayLobbyCreateA(sp, out, outer, data, size);
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (out)
        *out = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void) { return S_OK; }
