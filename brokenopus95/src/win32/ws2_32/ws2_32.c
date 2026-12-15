/* WS2_32.DLL: Winsock 2. The implementation is shared with WSOCK32.DLL;
 * every export of this DLL is a forwarder into it (see ws2_32.exports), so
 * both DLLs see the same per-process Winsock state.
 *
 * Forwarders alone do not put WSOCK32 into this DLL's import table, and the
 * loader initialises DLLs by walking import tables, so a program importing
 * only WS2_32 would get a WSOCK32 whose DllMain never ran. The reference
 * below is a real import and makes the loader initialise WSOCK32 first. */
#include <winsock2.h>
#include <windows.h>

static int(WINAPI *volatile wsock32_link)(void) = WSAGetLastError;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)wsock32_link;
    return TRUE;
}
