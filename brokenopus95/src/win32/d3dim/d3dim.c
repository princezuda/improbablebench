/* D3DIM.DLL: Direct3D immediate mode is not available. DirectDraw answers
 * QueryInterface(IID_IDirect3D...) with E_NOINTERFACE, so applications take
 * their software paths; this DLL only has to load. */
#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) { return TRUE; }

HRESULT WINAPI Direct3DCreate(void *dd, void **out, IUnknown *outer)
{
    if (out)
        *out = NULL;
    return E_NOINTERFACE;
}

LPVOID WINAPI D3DMalloc(DWORD n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
BOOL WINAPI D3DFree(LPVOID p) { return p ? HeapFree(GetProcessHeap(), 0, p) : TRUE; }
LPVOID WINAPI D3DRealloc(LPVOID p, DWORD n)
{
    return p ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, p, n) : D3DMalloc(n);
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (out)
        *out = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void) { return S_OK; }
