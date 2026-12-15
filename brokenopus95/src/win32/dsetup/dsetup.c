/* DSETUP.DLL: DirectX setup for installers. DirectX 5 is part of the system,
 * so "installing" it always succeeds and the version reported is 4.05.00.0155
 * (DirectX 5). */
#include <windows.h>

#define DSETUPERR_SUCCESS 0
#define DX5_VERSION_MS 0x00040005
#define DX5_REVISION_LS 0x0000009B

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) { return TRUE; }

INT WINAPI DirectXSetupA(HWND owner, LPSTR root, DWORD flags) { return DSETUPERR_SUCCESS; }
INT WINAPI DirectXSetupW(HWND owner, LPWSTR root, DWORD flags) { return DSETUPERR_SUCCESS; }
INT WINAPI DirectXDeviceDriverSetupA(HWND owner, LPSTR driver, LPSTR dir, DWORD flags) { return DSETUPERR_SUCCESS; }
INT WINAPI DirectXDeviceDriverSetupW(HWND owner, LPWSTR driver, LPWSTR dir, DWORD flags) { return DSETUPERR_SUCCESS; }
INT WINAPI DirectXRegisterApplicationA(HWND owner, LPVOID desc) { return DSETUPERR_SUCCESS; }
INT WINAPI DirectXRegisterApplicationW(HWND owner, LPVOID desc) { return DSETUPERR_SUCCESS; }
INT WINAPI DirectXUnRegisterApplication(HWND owner, LPGUID guid) { return DSETUPERR_SUCCESS; }
INT WINAPI DirectXSetupSetCallback(LPVOID cb) { return DSETUPERR_SUCCESS; }

INT WINAPI DirectXSetupGetVersion(DWORD *version, DWORD *revision)
{
    if (version)
        *version = DX5_VERSION_MS;
    if (revision)
        *revision = DX5_REVISION_LS;
    return 1;
}

UINT WINAPI DirectXSetupShowEULA(HWND owner) { return IDOK; }
