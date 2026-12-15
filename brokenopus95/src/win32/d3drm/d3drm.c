/* D3DRM.DLL: Direct3D retained mode is not available (there is no Direct3D);
 * the DLL exists so that programs linking to it load and can fall back. */
#include <windows.h>

#define D3DRMERR_NOTFOUND ((HRESULT)0x88760000 + 785)

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) { return TRUE; }

HRESULT WINAPI Direct3DRMCreate(void **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (out)
        *out = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void) { return S_OK; }
