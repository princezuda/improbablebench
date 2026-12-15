/* WINSPOOL.DRV: the print spooler with no printers installed. Enumerations
 * succeed and return nothing, opening a printer fails with
 * ERROR_INVALID_PRINTER_NAME and there is no default printer. */
/* the build defines _WINSPOOL_ for this directory, which is also the header guard */
#undef _WINSPOOL_
#include <windows.h>
#include <winspool.h>

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return TRUE; }

static BOOL empty(LPDWORD needed, LPDWORD returned)
{
    if (needed)
        *needed = 0;
    if (returned)
        *returned = 0;
    return TRUE;
}

BOOL WINAPI EnumPrintersA(DWORD flags, LPSTR name, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed, LPDWORD returned)
{
    return empty(needed, returned);
}
BOOL WINAPI EnumPrintersW(DWORD flags, LPWSTR name, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed, LPDWORD returned)
{
    return empty(needed, returned);
}
BOOL WINAPI EnumPrinterDriversA(LPSTR s, LPSTR env, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed, LPDWORD returned)
{
    return empty(needed, returned);
}
BOOL WINAPI EnumPrinterDriversW(LPWSTR s, LPWSTR env, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed,
                                LPDWORD returned)
{
    return empty(needed, returned);
}
BOOL WINAPI EnumPortsA(LPSTR s, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed, LPDWORD returned)
{
    return empty(needed, returned);
}
BOOL WINAPI EnumPortsW(LPWSTR s, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed, LPDWORD returned)
{
    return empty(needed, returned);
}
BOOL WINAPI EnumMonitorsA(LPSTR s, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed, LPDWORD returned)
{
    return empty(needed, returned);
}
BOOL WINAPI EnumMonitorsW(LPWSTR s, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed, LPDWORD returned)
{
    return empty(needed, returned);
}
BOOL WINAPI EnumPrintProcessorsA(LPSTR s, LPSTR env, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed,
                                 LPDWORD returned)
{
    return empty(needed, returned);
}

BOOL WINAPI OpenPrinterA(LPSTR name, LPHANDLE h, LPPRINTER_DEFAULTSA def)
{
    if (h)
        *h = NULL;
    SetLastError(ERROR_INVALID_PRINTER_NAME);
    return FALSE;
}
BOOL WINAPI OpenPrinterW(LPWSTR name, LPHANDLE h, LPPRINTER_DEFAULTSW def)
{
    if (h)
        *h = NULL;
    SetLastError(ERROR_INVALID_PRINTER_NAME);
    return FALSE;
}

#define BAD_HANDLE                                                                                                   \
    do {                                                                                                             \
        SetLastError(ERROR_INVALID_HANDLE);                                                                          \
        return FALSE;                                                                                                \
    } while (0)

BOOL WINAPI ClosePrinter(HANDLE h) { BAD_HANDLE; }
BOOL WINAPI GetPrinterA(HANDLE h, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed) { BAD_HANDLE; }
BOOL WINAPI GetPrinterW(HANDLE h, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed) { BAD_HANDLE; }
BOOL WINAPI SetPrinterA(HANDLE h, DWORD level, LPBYTE buf, DWORD cmd) { BAD_HANDLE; }
BOOL WINAPI SetPrinterW(HANDLE h, DWORD level, LPBYTE buf, DWORD cmd) { BAD_HANDLE; }
BOOL WINAPI GetPrinterDriverA(HANDLE h, LPSTR env, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed) { BAD_HANDLE; }
BOOL WINAPI GetPrinterDriverW(HANDLE h, LPWSTR env, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed) { BAD_HANDLE; }
BOOL WINAPI EnumJobsA(HANDLE h, DWORD first, DWORD n, DWORD level, LPBYTE buf, DWORD cb, LPDWORD needed,
                      LPDWORD returned)
{
    BAD_HANDLE;
}
BOOL WINAPI EnumJobsW(HANDLE h, DWORD first, DWORD n, DWORD level, LPBYTE buf, DWORD cb, LPDWORD needed,
                      LPDWORD returned)
{
    BAD_HANDLE;
}
DWORD WINAPI StartDocPrinterA(HANDLE h, DWORD level, LPBYTE info)
{
    SetLastError(ERROR_INVALID_HANDLE);
    return 0;
}
DWORD WINAPI StartDocPrinterW(HANDLE h, DWORD level, LPBYTE info)
{
    SetLastError(ERROR_INVALID_HANDLE);
    return 0;
}
BOOL WINAPI EndDocPrinter(HANDLE h) { BAD_HANDLE; }
BOOL WINAPI StartPagePrinter(HANDLE h) { BAD_HANDLE; }
BOOL WINAPI EndPagePrinter(HANDLE h) { BAD_HANDLE; }
BOOL WINAPI AbortPrinter(HANDLE h) { BAD_HANDLE; }
BOOL WINAPI WritePrinter(HANDLE h, LPVOID buf, DWORD n, LPDWORD written)
{
    if (written)
        *written = 0;
    BAD_HANDLE;
}
BOOL WINAPI ReadPrinter(HANDLE h, LPVOID buf, DWORD n, LPDWORD got)
{
    if (got)
        *got = 0;
    BAD_HANDLE;
}
BOOL WINAPI AddJobA(HANDLE h, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed) { BAD_HANDLE; }
BOOL WINAPI ScheduleJob(HANDLE h, DWORD job) { BAD_HANDLE; }
BOOL WINAPI DeletePrinter(HANDLE h) { BAD_HANDLE; }
BOOL WINAPI SetJobA(HANDLE h, DWORD job, DWORD level, LPBYTE buf, DWORD cmd) { BAD_HANDLE; }
BOOL WINAPI GetJobA(HANDLE h, DWORD job, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed) { BAD_HANDLE; }
DWORD WINAPI GetPrinterDataA(HANDLE h, LPSTR name, LPDWORD type, LPBYTE buf, DWORD n, LPDWORD needed)
{
    return ERROR_INVALID_HANDLE;
}
DWORD WINAPI SetPrinterDataA(HANDLE h, LPSTR name, DWORD type, LPBYTE buf, DWORD n) { return ERROR_INVALID_HANDLE; }
BOOL WINAPI EnumFormsA(HANDLE h, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed, LPDWORD returned) { BAD_HANDLE; }
BOOL WINAPI EnumFormsW(HANDLE h, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed, LPDWORD returned) { BAD_HANDLE; }
HANDLE WINAPI AddPrinterA(LPSTR s, DWORD level, LPBYTE buf)
{
    SetLastError(ERROR_NOT_SUPPORTED);
    return NULL;
}
HANDLE WINAPI AddPrinterW(LPWSTR s, DWORD level, LPBYTE buf)
{
    SetLastError(ERROR_NOT_SUPPORTED);
    return NULL;
}
BOOL WINAPI AddPrinterDriverA(LPSTR s, DWORD level, LPBYTE buf)
{
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}
BOOL WINAPI AddPortA(LPSTR s, HWND h, LPSTR mon)
{
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}
BOOL WINAPI AddMonitorA(LPSTR s, DWORD level, LPBYTE buf)
{
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

LONG WINAPI DocumentPropertiesA(HWND h, HANDLE p, LPSTR name, PDEVMODEA out, PDEVMODEA in, DWORD mode)
{
    SetLastError(ERROR_INVALID_PRINTER_NAME);
    return -1;
}
LONG WINAPI DocumentPropertiesW(HWND h, HANDLE p, LPWSTR name, PDEVMODEW out, PDEVMODEW in, DWORD mode)
{
    SetLastError(ERROR_INVALID_PRINTER_NAME);
    return -1;
}
LONG WINAPI AdvancedDocumentPropertiesA(HWND h, HANDLE p, LPSTR name, PDEVMODEA out, PDEVMODEA in) { return -1; }
BOOL WINAPI PrinterProperties(HWND h, HANDLE p) { BAD_HANDLE; }
HANDLE WINAPI ConnectToPrinterDlg(HWND h, DWORD flags) { return NULL; }

int WINAPI DeviceCapabilitiesA(LPCSTR dev, LPCSTR port, WORD cap, LPSTR out, const DEVMODEA *dm)
{
    SetLastError(ERROR_INVALID_PRINTER_NAME);
    return -1;
}
int WINAPI DeviceCapabilitiesW(LPCWSTR dev, LPCWSTR port, WORD cap, LPWSTR out, const DEVMODEW *dm)
{
    SetLastError(ERROR_INVALID_PRINTER_NAME);
    return -1;
}

BOOL WINAPI GetDefaultPrinterA(LPSTR buf, LPDWORD n)
{
    if (n && buf && *n)
        buf[0] = 0;
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
}
BOOL WINAPI GetDefaultPrinterW(LPWSTR buf, LPDWORD n)
{
    if (n && buf && *n)
        buf[0] = 0;
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
}
BOOL WINAPI SetDefaultPrinterA(LPCSTR name)
{
    SetLastError(ERROR_INVALID_PRINTER_NAME);
    return FALSE;
}
BOOL WINAPI SetDefaultPrinterW(LPCWSTR name)
{
    SetLastError(ERROR_INVALID_PRINTER_NAME);
    return FALSE;
}

static BOOL dir_answer(const char *sub, LPBYTE buf, DWORD n, LPDWORD needed, BOOL wide)
{
    char d[MAX_PATH];
    GetSystemDirectoryA(d, MAX_PATH);
    lstrcatA(d, sub);
    DWORD need = (lstrlenA(d) + 1) * (wide ? 2 : 1);
    if (needed)
        *needed = need;
    if (!buf || n < need) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    if (wide)
        MultiByteToWideChar(CP_ACP, 0, d, -1, (LPWSTR)buf, n / 2);
    else
        lstrcpyA((LPSTR)buf, d);
    return TRUE;
}
BOOL WINAPI GetPrinterDriverDirectoryA(LPSTR s, LPSTR env, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed)
{
    return dir_answer("\\SPOOL\\DRIVERS\\W32X86", buf, n, needed, FALSE);
}
BOOL WINAPI GetPrinterDriverDirectoryW(LPWSTR s, LPWSTR env, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed)
{
    return dir_answer("\\SPOOL\\DRIVERS\\W32X86", buf, n, needed, TRUE);
}
BOOL WINAPI GetPrintProcessorDirectoryA(LPSTR s, LPSTR env, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed)
{
    return dir_answer("\\SPOOL\\PRTPROCS\\W32X86", buf, n, needed, FALSE);
}
BOOL WINAPI GetPrintProcessorDirectoryW(LPWSTR s, LPWSTR env, DWORD level, LPBYTE buf, DWORD n, LPDWORD needed)
{
    return dir_answer("\\SPOOL\\PRTPROCS\\W32X86", buf, n, needed, TRUE);
}
