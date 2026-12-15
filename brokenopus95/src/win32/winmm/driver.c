/*
 * Installable drivers: DLLs exporting DriverProc. OpenDriver finds the file
 * from the registry (HKLM\Software\Microsoft\Windows NT\CurrentVersion\
 * Drivers32, then the [drivers32]/[drivers] sections of SYSTEM.INI, or the
 * section the caller names) or takes the name as a file, and walks it
 * through DRV_LOAD, DRV_ENABLE and DRV_OPEN; CloseDriver walks it back.
 * MCI uses the same machinery for device types it does not handle itself.
 */
#include "winmm.h"

#define DRV_MAGIC 0x56524457u   /* "WDRV" */

typedef struct WDRV {
    DWORD magic;
    struct WDRV *next;
    HMODULE mod;
    DRIVERPROC proc;
    DWORD_PTR id;               /* what DRV_OPEN returned */
} WDRV;

static WDRV *drivers;

static WDRV *drv_get(HDRVR h)
{
    mm_lock();
    WDRV *d = drivers;
    while (d && (HDRVR)d != h)
        d = d->next;
    mm_unlock();
    return d && d->magic == DRV_MAGIC ? d : NULL;
}

typedef LONG(WINAPI *REGOPEN)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
typedef LONG(WINAPI *REGQUERY)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG(WINAPI *REGCLOSE)(HKEY);

/* a string value from the registry, when ADVAPI32 is there */
BOOL mm_reg_string(HKEY root, const char *key, const char *value, char *out, DWORD n)
{
    HMODULE adv = GetModuleHandleA("ADVAPI32.DLL");
    if (!adv)
        adv = LoadLibraryA("ADVAPI32.DLL");
    if (!adv)
        return FALSE;
    REGOPEN ro = (REGOPEN)GetProcAddress(adv, "RegOpenKeyExA");
    REGQUERY rq = (REGQUERY)GetProcAddress(adv, "RegQueryValueExA");
    REGCLOSE rc = (REGCLOSE)GetProcAddress(adv, "RegCloseKey");
    HKEY k;
    if (!ro || !rq || !rc || ro(root, key, 0, KEY_READ, &k))
        return FALSE;
    DWORD type = 0, len = n;
    LONG r = rq(k, value, NULL, &type, (LPBYTE)out, &len);
    rc(k);
    return !r && (type == REG_SZ || type == REG_EXPAND_SZ) && len > 1 && out[0];
}

HDRVR mm_open_driver_file(const char *file, LPCWSTR params, LPARAM lp2)
{
    HMODULE mod = LoadLibraryA(file);
    if (!mod)
        return NULL;
    DRIVERPROC proc = (DRIVERPROC)GetProcAddress(mod, "DriverProc");
    if (!proc) {
        FreeLibrary(mod);
        return NULL;
    }
    WDRV *d = mm_alloc(sizeof *d);
    if (!d) {
        FreeLibrary(mod);
        return NULL;
    }
    d->magic = DRV_MAGIC;
    d->mod = mod;
    d->proc = proc;
    HDRVR h = (HDRVR)d;
    /* the driver sees its handle from DRV_LOAD on */
    mm_lock();
    d->next = drivers;
    drivers = d;
    mm_unlock();
    if (!proc(0, h, DRV_LOAD, 0, 0)) {
        mm_close_driver(h, 0, 0);
        return NULL;
    }
    proc(0, h, DRV_ENABLE, 0, 0);
    d->id = (DWORD_PTR)proc(0, h, DRV_OPEN, (LPARAM)params, lp2);
    if (!d->id) {
        proc(0, h, DRV_DISABLE, 0, 0);
        proc(0, h, DRV_FREE, 0, 0);
        d->proc = NULL;
        mm_close_driver(h, 0, 0);
        return NULL;
    }
    return h;
}

LRESULT mm_driver_message(HDRVR h, UINT msg, LPARAM p1, LPARAM p2)
{
    WDRV *d = drv_get(h);
    return d && d->proc ? d->proc(d->id, h, msg, p1, p2) : 0;
}

void mm_close_driver(HDRVR h, LPARAM p1, LPARAM p2)
{
    WDRV *d = drv_get(h);
    if (!d)
        return;
    if (d->proc && d->id) {
        d->proc(d->id, h, DRV_CLOSE, p1, p2);
        d->proc(d->id, h, DRV_DISABLE, 0, 0);
        d->proc(d->id, h, DRV_FREE, 0, 0);
    }
    mm_lock();
    for (WDRV **pp = &drivers; *pp; pp = &(*pp)->next)
        if (*pp == d) {
            *pp = d->next;
            break;
        }
    mm_unlock();
    FreeLibrary(d->mod);
    d->magic = 0;
    mm_free(d);
}

HDRVR WINAPI OpenDriver(LPCWSTR name, LPCWSTR section, LPARAM lp2)
{
    char n[MAX_PATH], sec[64], file[MAX_PATH];
    if (!name)
        return NULL;
    mm_w2a(name, n, sizeof n);
    mm_w2a(section, sec, sizeof sec);
    file[0] = 0;
    if (!section) {
        if (!mm_reg_string(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\Windows NT\\CurrentVersion\\Drivers32", n, file,
                           sizeof file))
            GetPrivateProfileStringA("drivers32", n, "", file, sizeof file, "system.ini");
        if (!file[0])
            GetPrivateProfileStringA("drivers", n, "", file, sizeof file, "system.ini");
    } else {
        GetPrivateProfileStringA(sec, n, "", file, sizeof file, "system.ini");
    }
    /* "file.drv arguments": the rest of the line goes to DRV_OPEN */
    WCHAR args[MAX_PATH] = { 0 };
    for (char *p = file; *p; p++)
        if (*p == ' ') {
            *p = 0;
            mm_a2w(p + 1, args, MAX_PATH);
            break;
        }
    HDRVR h = file[0] ? mm_open_driver_file(file, args, lp2) : NULL;
    return h ? h : mm_open_driver_file(n, NULL, lp2);
}

LRESULT WINAPI SendDriverMessage(HDRVR h, UINT msg, LPARAM p1, LPARAM p2) { return mm_driver_message(h, msg, p1, p2); }

LRESULT WINAPI CloseDriver(HDRVR h, LPARAM p1, LPARAM p2)
{
    if (!drv_get(h))
        return FALSE;
    mm_close_driver(h, p1, p2);
    return TRUE;
}

HMODULE WINAPI DrvGetModuleHandle(HDRVR h)
{
    WDRV *d = drv_get(h);
    return d ? d->mod : NULL;
}

HMODULE WINAPI GetDriverModuleHandle(HDRVR h) { return DrvGetModuleHandle(h); }
