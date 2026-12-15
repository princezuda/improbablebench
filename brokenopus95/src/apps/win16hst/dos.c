/* DOS services for 16-bit Windows programs: INT 21h (reached through
 * DOS3Call or a trapped INT instruction), a DPMI subset on INT 31h, the
 * Windows INT 2Fh queries and the BIOS clock on INT 1Ah. File handles are
 * DOS-style small integers shared with _lopen/_lread/OpenFile. */
#include "w16.h"

#define NFD 256
static HANDLE fds[NFD];
static int last_err;

#define R_AX(r) (*(u16 *)&(r)->eax)
#define R_BX(r) (*(u16 *)&(r)->ebx)
#define R_CX(r) (*(u16 *)&(r)->ecx)
#define R_DX(r) (*(u16 *)&(r)->edx)
#define R_SI(r) (*(u16 *)&(r)->esi)
#define R_DI(r) (*(u16 *)&(r)->edi)
#define R_AL(r) (*(u8 *)&(r)->eax)
#define R_AH(r) (*((u8 *)&(r)->eax + 1))
#define R_BL(r) (*(u8 *)&(r)->ebx)
#define R_BH(r) (*((u8 *)&(r)->ebx + 1))
#define R_CL(r) (*(u8 *)&(r)->ecx)
#define R_CH(r) (*((u8 *)&(r)->ecx + 1))
#define R_DL(r) (*(u8 *)&(r)->edx)
#define R_DH(r) (*((u8 *)&(r)->edx + 1))

void dos_init(void)
{
    fds[0] = GetStdHandle(STD_INPUT_HANDLE);
    fds[1] = GetStdHandle(STD_OUTPUT_HANDLE);
    fds[2] = GetStdHandle(STD_ERROR_HANDLE);
    if (!fds[0])
        fds[0] = (HANDLE)-2;
    if (!fds[1])
        fds[1] = (HANDLE)-2;
    if (!fds[2])
        fds[2] = (HANDLE)-2;
    fds[3] = (HANDLE)-2;
    fds[4] = (HANDLE)-2;
}

static int map_err(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND: return 2;
    case ERROR_PATH_NOT_FOUND: return 3;
    case ERROR_TOO_MANY_OPEN_FILES: return 4;
    case ERROR_ACCESS_DENIED: return 5;
    case ERROR_INVALID_HANDLE: return 6;
    case ERROR_NOT_ENOUGH_MEMORY: return 8;
    case ERROR_INVALID_DRIVE: return 15;
    case ERROR_NO_MORE_FILES: return 18;
    case ERROR_SHARING_VIOLATION: return 32;
    case ERROR_LOCK_VIOLATION: return 33;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS: return 80;
    case ERROR_DISK_FULL: return 39;
    }
    return e && e < 90 ? (int)e : 5;
}

int dos_errno(void) { return last_err; }

HANDLE dos_handle(int fd)
{
    if (fd < 0 || fd >= NFD || !fds[fd])
        return NULL;
    return fds[fd];
}

int dos_new_handle(HANDLE h)
{
    for (int i = 5; i < NFD; i++)
        if (!fds[i]) {
            fds[i] = h;
            return i;
        }
    return -1;
}

void dos_close(int fd)
{
    if (fd < 5 || fd >= NFD || !fds[fd])
        return;
    if (fds[fd] != (HANDLE)-2)
        CloseHandle(fds[fd]);
    fds[fd] = NULL;
}

void dos_path(const char *in, char *out)
{
    w16_strncpy(out, in, MAX_PATH);
    /* trailing spaces and dots from fixed-size DOS names */
    int l = (int)strlen(out);
    while (l && out[l - 1] == ' ')
        out[--l] = 0;
}

int dos_open(const char *path, int mode, bool create, int attr)
{
    char p[MAX_PATH];
    dos_path(path, p);
    if (!w16_stricmp(p, "NUL") || !w16_stricmp(p, "CON") || !w16_stricmp(p, "PRN") || !w16_stricmp(p, "AUX"))
        return dos_new_handle((HANDLE)-2);
    DWORD access = (mode & 3) == 0 ? GENERIC_READ : (mode & 3) == 1 ? GENERIC_WRITE : GENERIC_READ | GENERIC_WRITE;
    DWORD share;
    switch ((mode >> 4) & 7) {
    case 1: share = 0; break;
    case 2: share = FILE_SHARE_READ; break;
    case 3: share = FILE_SHARE_WRITE; break;
    default: share = FILE_SHARE_READ | FILE_SHARE_WRITE; break;
    }
    if (create)
        access = GENERIC_READ | GENERIC_WRITE;
    HANDLE h = CreateFileA(p, access, share, NULL, create ? CREATE_ALWAYS : OPEN_EXISTING,
                           (attr & 7) ? (attr & 7) : FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        last_err = map_err(GetLastError());
        return -1;
    }
    int fd = dos_new_handle(h);
    if (fd < 0) {
        CloseHandle(h);
        last_err = 4;
    }
    return fd;
}

/* ------------------------------------------------------------------ helpers */
static void *rp(u16 sel, u32 off) { return MapSL(MAKESEG(sel, (u16)off)); }
static void fail(struct dosregs *r, int err)
{
    last_err = err;
    R_AX(r) = (u16)err;
    r->flags |= DR_CF;
}
static void ok(struct dosregs *r) { r->flags &= ~DR_CF; }

static void dos_datetime(const FILETIME *ft, u16 *date, u16 *time)
{
    FILETIME lt;
    FileTimeToLocalFileTime(ft, &lt);
    WORD d = 0, t = 0;
    FileTimeToDosDateTime(&lt, &d, &t);
    *date = d;
    *time = t;
}

/* find first/next: the DTA's reserved bytes carry our search slot */
struct search { HANDLE h; u8 attr; bool used; };
static struct search searches[32];

static bool match_attr(DWORD a, u8 want)
{
    if ((a & FILE_ATTRIBUTE_DIRECTORY) && !(want & 0x10))
        return false;
    if ((a & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) && !(want & 0x06))
        return false;
    return true;
}

static void fill_dta(u8 *dta, const WIN32_FIND_DATAA *fd)
{
    dta[0x15] = (u8)(fd->dwFileAttributes & 0x3F);
    u16 d, t;
    dos_datetime(&fd->ftLastWriteTime, &d, &t);
    *(u16 *)(dta + 0x16) = t;
    *(u16 *)(dta + 0x18) = d;
    *(u32 *)(dta + 0x1A) = fd->nFileSizeLow;
    const char *n = fd->cAlternateFileName[0] ? fd->cAlternateFileName : fd->cFileName;
    char up[14];
    w16_strncpy(up, n, sizeof up);
    CharUpperA(up);
    memset(dta + 0x1E, 0, 13);
    w16_strncpy((char *)dta + 0x1E, up, 13);
}

static bool find_next_slot(int slot, u8 *dta)
{
    struct search *s = &searches[slot];
    WIN32_FIND_DATAA fd;
    while (FindNextFileA(s->h, &fd)) {
        if (match_attr(fd.dwFileAttributes, s->attr)) {
            fill_dta(dta, &fd);
            return true;
        }
    }
    FindClose(s->h);
    s->used = false;
    return false;
}

static u8 *dta_ptr(void) { return rp(task.dta_sel, task.dta_off); }

/* ------------------------------------------------------------------ INT 21h */
void int21(struct dosregs *r)
{
    u8 ah = R_AH(r);
    ok(r);
    switch (ah) {
    case 0x00:
        task_exit(0);
    case 0x4C:
        task_exit(R_AL(r));
    case 0x01:
    case 0x07:
    case 0x08:
        R_AL(r) = 0x0D;
        break;
    case 0x06:
        if (R_DL(r) == 0xFF) {
            R_AL(r) = 0;
            r->flags |= 0x40;           /* ZF: no character */
        }
        break;
    case 0x02:
    case 0x05:
        break;
    case 0x09: {
        const char *s = rp(r->ds, r->edx);
        char b[256];
        int i = 0;
        for (; s && i < 255 && s[i] && s[i] != '$'; i++)
            b[i] = s[i];
        b[i] = 0;
        w16_log("[16] %s", b);
        break;
    }
    case 0x0B:
        R_AL(r) = 0;
        break;
    case 0x0D:
        break;
    case 0x0E: {
        char d[3] = { (char)('A' + R_DL(r)), ':', 0 };
        SetCurrentDirectoryA(d);
        R_AL(r) = 26;
        break;
    }
    case 0x19: {
        char cur[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, cur);
        R_AL(r) = (u8)((cur[0] & ~0x20) - 'A');
        break;
    }
    case 0x1A:
        task.dta_sel = r->ds;
        task.dta_off = R_DX(r);
        break;
    case 0x2F:
        r->es = task.dta_sel;
        R_BX(r) = task.dta_off;
        break;
    case 0x25:
        break;
    case 0x35:
        r->es = 0;
        R_BX(r) = 0;
        break;
    case 0x2A: {
        SYSTEMTIME t;
        GetLocalTime(&t);
        R_CX(r) = t.wYear;
        R_DH(r) = (u8)t.wMonth;
        R_DL(r) = (u8)t.wDay;
        R_AL(r) = (u8)t.wDayOfWeek;
        break;
    }
    case 0x2B:
    case 0x2D:
        R_AL(r) = 0;
        break;
    case 0x2C: {
        SYSTEMTIME t;
        GetLocalTime(&t);
        R_CH(r) = (u8)t.wHour;
        R_CL(r) = (u8)t.wMinute;
        R_DH(r) = (u8)t.wSecond;
        R_DL(r) = (u8)(t.wMilliseconds / 10);
        break;
    }
    case 0x30:
        R_AX(r) = 0x0007;               /* DOS 7.0 */
        R_BX(r) = 0xFF00;
        R_CX(r) = 0;
        break;
    case 0x33:
        if (R_AL(r) == 0)
            R_DL(r) = 0;
        else if (R_AL(r) == 5)
            R_DL(r) = 3;                /* boot drive C: */
        else if (R_AL(r) == 6) {
            R_BX(r) = 0x0007;
            R_DX(r) = 0;
        }
        break;
    case 0x36: {
        char root[4] = { 0, ':', '\\', 0 };
        char cur[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, cur);
        root[0] = R_DL(r) ? (char)('A' + R_DL(r) - 1) : cur[0];
        DWORD spc, bps, fc, tc;
        if (!GetDiskFreeSpaceA(root, &spc, &bps, &fc, &tc)) {
            R_AX(r) = 0xFFFF;
            break;
        }
        while ((fc > 0xFFFF || tc > 0xFFFF) && spc < 0x4000) {
            spc *= 2;
            fc /= 2;
            tc /= 2;
        }
        R_AX(r) = (u16)spc;
        R_BX(r) = fc > 0xFFFF ? 0xFFFF : (u16)fc;
        R_CX(r) = (u16)bps;
        R_DX(r) = tc > 0xFFFF ? 0xFFFF : (u16)tc;
        break;
    }
    case 0x38: {
        u8 *b = rp(r->ds, r->edx);
        if (b && R_AL(r) == 0) {
            memset(b, 0, 34);
            b[2] = '$';
            b[7] = ',';
            b[9] = '.';
            b[11] = '/';
            b[13] = ':';
            b[17] = 0;                  /* 12 hour */
            b[22] = ',';
        }
        R_BX(r) = 1;
        break;
    }
    case 0x39:
    case 0x3A:
    case 0x3B: {
        const char *p = rp(r->ds, r->edx);
        char q[MAX_PATH];
        if (!p) {
            fail(r, 3);
            break;
        }
        dos_path(p, q);
        BOOL b = ah == 0x39 ? CreateDirectoryA(q, NULL) : ah == 0x3A ? RemoveDirectoryA(q) : SetCurrentDirectoryA(q);
        if (!b)
            fail(r, ah == 0x3B ? 3 : map_err(GetLastError()));
        break;
    }
    case 0x3C:
    case 0x5B:
    case 0x5A:
    case 0x3D:
    case 0x6C: {
        const char *p = rp(r->ds, ah == 0x6C ? r->esi : r->edx);
        if (!p) {
            fail(r, 3);
            break;
        }
        char tmp[MAX_PATH];
        if (ah == 0x5A) {
            /* create a unique file in the directory at DS:DX */
            char *d = (char *)p;
            int l = (int)strlen(d);
            rtl_snprintf(tmp, sizeof tmp, "%s%s%04X.TMP", d, (l && d[l - 1] != '\\') ? "\\" : "",
                         (unsigned)(GetTickCount() & 0xFFFF));
            w16_strcpy(d + l, tmp + l);
            p = tmp;
        }
        int fd;
        if (ah == 0x3D)
            fd = dos_open(p, R_AL(r), false, 0);
        else if (ah == 0x6C) {
            u16 action = R_DX(r), mode = R_BX(r);
            bool exists = GetFileAttributesA(p) != 0xFFFFFFFF;
            if (exists && (action & 0x0F) == 0) {
                fail(r, 80);
                break;
            }
            if (!exists && !(action & 0x10)) {
                fail(r, 2);
                break;
            }
            bool create = !exists || (action & 0x0F) == 2;
            fd = dos_open(p, mode & 0x7F, create, R_CX(r));
            R_CX(r) = !exists ? 2 : create ? 3 : 1;
        } else {
            if (ah == 0x5B && GetFileAttributesA(p) != 0xFFFFFFFF) {
                fail(r, 80);
                break;
            }
            fd = dos_open(p, 2, true, R_CX(r));
        }
        if (fd < 0)
            fail(r, last_err ? last_err : 2);
        else
            R_AX(r) = (u16)fd;
        break;
    }
    case 0x3E:
        if (!dos_handle(R_BX(r))) {
            fail(r, 6);
            break;
        }
        dos_close(R_BX(r));
        break;
    case 0x3F:
    case 0x40: {
        HANDLE h = dos_handle(R_BX(r));
        u8 *buf = rp(r->ds, r->edx);
        u16 n = R_CX(r);
        if (!h) {
            fail(r, 6);
            break;
        }
        if (h == (HANDLE)-2) {
            R_AX(r) = ah == 0x40 ? n : 0;
            break;
        }
        DWORD got = 0;
        BOOL b;
        if (ah == 0x40 && n == 0)
            b = SetEndOfFile(h);
        else if (!buf)
            b = FALSE;
        else
            b = ah == 0x3F ? ReadFile(h, buf, n, &got, NULL) : WriteFile(h, buf, n, &got, NULL);
        if (!b)
            fail(r, map_err(GetLastError()));
        else
            R_AX(r) = (u16)got;
        break;
    }
    case 0x41: {
        const char *p = rp(r->ds, r->edx);
        if (!p || !DeleteFileA(p))
            fail(r, p ? map_err(GetLastError()) : 3);
        break;
    }
    case 0x42: {
        HANDLE h = dos_handle(R_BX(r));
        if (!h) {
            fail(r, 6);
            break;
        }
        LONG off = (LONG)(((u32)R_CX(r) << 16) | R_DX(r));
        DWORD m = R_AL(r) == 1 ? FILE_CURRENT : R_AL(r) == 2 ? FILE_END : FILE_BEGIN;
        DWORD p = h == (HANDLE)-2 ? 0 : SetFilePointer(h, off, NULL, m);
        if (p == 0xFFFFFFFF) {
            fail(r, 25);
            break;
        }
        R_AX(r) = (u16)p;
        R_DX(r) = (u16)(p >> 16);
        break;
    }
    case 0x43: {
        const char *p = rp(r->ds, r->edx);
        if (!p) {
            fail(r, 3);
            break;
        }
        if (R_AL(r) == 0) {
            DWORD a = GetFileAttributesA(p);
            if (a == 0xFFFFFFFF)
                fail(r, 2);
            else
                R_CX(r) = (u16)(a & 0x3F);
        } else if (!SetFileAttributesA(p, R_CX(r) ? R_CX(r) : FILE_ATTRIBUTE_NORMAL))
            fail(r, map_err(GetLastError()));
        break;
    }
    case 0x44:
        switch (R_AL(r)) {
        case 0: {
            u16 fd = R_BX(r);
            if (!dos_handle(fd)) {
                fail(r, 6);
                break;
            }
            R_DX(r) = (fd < 5 || dos_handle(fd) == (HANDLE)-2) ? (fd == 0 ? 0x81 : fd == 1 ? 0x82 : 0x80) : 0x0002;
            R_AX(r) = R_DX(r);
            break;
        }
        case 1:
            break;
        case 7:
            R_AL(r) = 0xFF;
            break;
        case 8:
            R_AX(r) = 1;                /* not removable */
            break;
        case 9:
            R_DX(r) = 0;
            break;
        case 0x0E:
            R_AL(r) = 0;
            break;
        default:
            fail(r, 1);
        }
        break;
    case 0x45: {
        HANDLE h = dos_handle(R_BX(r)), d = NULL;
        if (!h) {
            fail(r, 6);
            break;
        }
        if (h == (HANDLE)-2)
            d = h;
        else if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            fail(r, 4);
            break;
        }
        int fd = dos_new_handle(d);
        if (fd < 0)
            fail(r, 4);
        else
            R_AX(r) = (u16)fd;
        break;
    }
    case 0x46: {
        HANDLE h = dos_handle(R_BX(r)), d = NULL;
        u16 to = R_CX(r);
        if (!h || to >= NFD) {
            fail(r, 6);
            break;
        }
        dos_close(to);
        if (h != (HANDLE)-2 &&
            !DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            fail(r, 4);
            break;
        }
        fds[to] = h == (HANDLE)-2 ? h : d;
        break;
    }
    case 0x47: {
        char *out = rp(r->ds, r->esi);
        char cur[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, cur);
        if (!out) {
            fail(r, 15);
            break;
        }
        const char *p = cur;
        if (p[0] && p[1] == ':')
            p += 2;
        if (*p == '\\')
            p++;
        w16_strncpy(out, p, 64);
        CharUpperA(out);
        R_AX(r) = 0x0100;
        break;
    }
    case 0x48: {
        u32 bytes = (u32)R_BX(r) << 4;
        u16 h = GlobalAlloc16(GM_FIXED, bytes ? bytes : 16, task.hinst);
        if (!h) {
            fail(r, 8);
            R_BX(r) = 0x1000;
        } else
            R_AX(r) = h;
        break;
    }
    case 0x49:
        if (GlobalFree16(r->es))
            fail(r, 9);
        break;
    case 0x4A:
        if (!GlobalReAlloc16(r->es, (u32)R_BX(r) << 4, 0))
            fail(r, 8);
        break;
    case 0x4B: {
        const char *p = rp(r->ds, r->edx);
        if (!p) {
            fail(r, 2);
            break;
        }
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        char cmd[MAX_PATH];
        w16_strncpy(cmd, p, sizeof cmd);
        if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
            fail(r, 2);
        else {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        break;
    }
    case 0x4D:
        R_AX(r) = 0;
        break;
    case 0x4E: {
        const char *p = rp(r->ds, r->edx);
        u8 *dta = dta_ptr();
        if (!p || !dta) {
            fail(r, 3);
            break;
        }
        int slot = -1;
        for (int i = 0; i < 32; i++)
            if (!searches[i].used) {
                slot = i;
                break;
            }
        if (slot < 0) {
            /* recycle: programs rarely finish their searches */
            FindClose(searches[0].h);
            searches[0].used = false;
            slot = 0;
        }
        WIN32_FIND_DATAA fd;
        char q[MAX_PATH];
        dos_path(p, q);
        HANDLE h = FindFirstFileA(q, &fd);
        if (h == INVALID_HANDLE_VALUE) {
            fail(r, 18);
            break;
        }
        searches[slot].h = h;
        searches[slot].attr = R_CL(r);
        searches[slot].used = true;
        memset(dta, 0, 0x15);
        dta[0] = 0xA5;
        dta[1] = (u8)slot;
        if (match_attr(fd.dwFileAttributes, R_CL(r)))
            fill_dta(dta, &fd);
        else if (!find_next_slot(slot, dta)) {
            fail(r, 18);
            break;
        }
        break;
    }
    case 0x4F: {
        u8 *dta = dta_ptr();
        if (!dta || dta[0] != 0xA5 || dta[1] >= 32 || !searches[dta[1]].used) {
            fail(r, 18);
            break;
        }
        if (!find_next_slot(dta[1], dta))
            fail(r, 18);
        break;
    }
    case 0x50:
        break;
    case 0x51:
    case 0x62:
        R_BX(r) = task.psp;
        break;
    case 0x54:
        R_AL(r) = 0;
        break;
    case 0x56: {
        const char *a = rp(r->ds, r->edx), *b = rp(r->es, r->edi);
        if (!a || !b || !MoveFileA(a, b))
            fail(r, a && b ? map_err(GetLastError()) : 3);
        break;
    }
    case 0x57: {
        HANDLE h = dos_handle(R_BX(r));
        if (!h || h == (HANDLE)-2) {
            fail(r, 6);
            break;
        }
        FILETIME ft;
        if (R_AL(r) == 0) {
            if (!GetFileTime(h, NULL, NULL, &ft)) {
                fail(r, 6);
                break;
            }
            u16 d, t;
            dos_datetime(&ft, &d, &t);
            R_CX(r) = t;
            R_DX(r) = d;
        } else if (R_AL(r) == 1) {
            FILETIME lt;
            DosDateTimeToFileTime(R_DX(r), R_CX(r), &lt);
            LocalFileTimeToFileTime(&lt, &ft);
            SetFileTime(h, NULL, NULL, &ft);
        }
        break;
    }
    case 0x58:
        R_AX(r) = 0;
        break;
    case 0x59:
        R_AX(r) = (u16)last_err;
        R_BH(r) = 1;
        R_BL(r) = 1;
        R_CH(r) = 1;
        break;
    case 0x5C:
        break;
    case 0x60: {
        const char *in = rp(r->ds, r->esi);
        char *out = rp(r->es, r->edi);
        char full[MAX_PATH];
        if (!in || !out || !GetFullPathNameA(in, MAX_PATH, full, NULL)) {
            fail(r, 3);
            break;
        }
        CharUpperA(full);
        w16_strncpy(out, full, 128);
        break;
    }
    case 0x63:
        fail(r, 1);
        break;
    case 0x65:
        if (R_AL(r) == 1) {
            u8 *b = rp(r->es, r->edi);
            if (b && R_CX(r) >= 7) {
                memset(b, 0, R_CX(r) < 41 ? R_CX(r) : 41);
                b[0] = 1;
                *(u16 *)(b + 1) = R_CX(r) < 41 ? R_CX(r) - 3 : 38;
                *(u16 *)(b + 3) = 1;
                *(u16 *)(b + 5) = 437;
            }
        } else if (R_AL(r) >= 0x20 && R_AL(r) <= 0x22) {
            if (R_AL(r) == 0x20)
                R_DL(r) = (u8)(u32)CharUpperA((LPSTR)(u32)R_DL(r));
        } else
            fail(r, 1);
        break;
    case 0x66:
        R_BX(r) = 437;
        R_DX(r) = 437;
        break;
    case 0x67:
    case 0x68:
    case 0x6A:
        break;
    case 0x71:
        /* long file name API: not here, the program falls back to 8.3 */
        R_AX(r) = 0x7100;
        r->flags |= DR_CF;
        break;
    default: {
        static u8 seen[256];
        if (!seen[ah]++)
            w16_log("WIN16: unimplemented INT 21h AH=%02Xh (AX=%04x)", ah, R_AX(r));
        fail(r, 1);
        break;
    }
    }
}

/* ------------------------------------------------------------------ INT 31h (DPMI) */
void int31(struct dosregs *r)
{
    u16 ax = R_AX(r);
    ok(r);
    switch (ax) {
    case 0x0000: {
        u16 s = sel_alloc(R_CX(r) ? R_CX(r) : 1);
        if (!s)
            fail(r, 0x8011);
        else
            R_AX(r) = s;
        break;
    }
    case 0x0001:
        sel_free(R_BX(r), 1);
        break;
    case 0x0002: {
        /* real-mode segment -> selector: only the BIOS data area means anything */
        extern u8 *bios_data_area(void);
        u32 dummy_a[1] = { 0 };
        (void)dummy_a;
        u16 seg = R_BX(r);
        u16 s = sel_alloc(1);
        if (!s) {
            fail(r, 0x8011);
            break;
        }
        u8 *bda = bios_data_area();
        if (seg == 0x40 && bda)
            sel_set(s, (u32)bda, 0xFFFF, 0);
        else {
            u16 b = alloc_segment(0x10000, false, 0);
            sel_set(s, (u32)sel_lin(b), 0xFFFF, 0);
        }
        R_AX(r) = s;
        break;
    }
    case 0x0003:
        R_AX(r) = 8;
        break;
    case 0x0006:
        if (!sel_valid(R_BX(r))) {
            fail(r, 0x8022);
            break;
        }
        R_CX(r) = (u16)(w16_selbase[R_BX(r) >> 3] >> 16);
        R_DX(r) = (u16)w16_selbase[R_BX(r) >> 3];
        break;
    case 0x0007:
        if (!sel_set_base(R_BX(r), ((u32)R_CX(r) << 16) | R_DX(r)))
            fail(r, 0x8025);
        break;
    case 0x0008:
        if (!sel_set_limit(R_BX(r), ((u32)R_CX(r) << 16) | R_DX(r)))
            fail(r, 0x8025);
        break;
    case 0x0009: {
        u16 s = R_BX(r);
        if (!sel_valid(s)) {
            fail(r, 0x8022);
            break;
        }
        u16 acc = R_CX(r);
        u32 fl = ((acc & 0x08) ? LDT_F_CODE : 0) | ((acc & 0x4000) ? LDT_F_32BIT : 0) |
                 (!(acc & 0x08) && (acc & 0x04) ? LDT_F_EXPDOWN : 0) | (!(acc & 0x80) ? LDT_F_NOTPRESENT : 0);
        if (!sel_set(s, w16_selbase[s >> 3], w16_sellimit[s >> 3], fl))
            fail(r, 0x8021);
        break;
    }
    case 0x000A: {
        u16 n = sel_alias(R_BX(r), false);
        if (!n)
            fail(r, 0x8011);
        else
            R_AX(r) = n;
        break;
    }
    case 0x000B: {
        u8 *d = rp(r->es, r->edi);
        u16 s = R_BX(r);
        if (!d || !sel_valid(s)) {
            fail(r, 0x8022);
            break;
        }
        u32 b = w16_selbase[s >> 3], l = w16_sellimit[s >> 3];
        bool g = l > 0xFFFFF;
        u32 l20 = g ? l >> 12 : l;
        d[0] = (u8)l20;
        d[1] = (u8)(l20 >> 8);
        d[2] = (u8)b;
        d[3] = (u8)(b >> 8);
        d[4] = (u8)(b >> 16);
        d[5] = (w16_selflags[s >> 3] & SF_CODE) ? 0xFA : 0xF2;
        d[6] = (u8)(((l20 >> 16) & 0xF) | (g ? 0x80 : 0) | ((w16_selflags[s >> 3] & SF_32) ? 0x40 : 0));
        d[7] = (u8)(b >> 24);
        break;
    }
    case 0x000C: {
        u8 *d = rp(r->es, r->edi);
        u16 s = R_BX(r);
        if (!d || !sel_valid(s)) {
            fail(r, 0x8022);
            break;
        }
        u32 b = d[2] | (d[3] << 8) | (d[4] << 16) | ((u32)d[7] << 24);
        u32 l = d[0] | (d[1] << 8) | ((d[6] & 0xF) << 16);
        if (d[6] & 0x80)
            l = (l << 12) | 0xFFF;
        u8 acc = d[5];
        if (!(acc & 0x10) || ((acc >> 5) & 3) != 3) {
            fail(r, 0x8021);
            break;
        }
        u32 fl = ((acc & 0x08) ? LDT_F_CODE : 0) | ((d[6] & 0x40) ? LDT_F_32BIT : 0) |
                 (!(acc & 0x08) && (acc & 0x04) ? LDT_F_EXPDOWN : 0) | (!(acc & 0x80) ? LDT_F_NOTPRESENT : 0) |
                 (!(acc & 0x02) && !(acc & 0x08) ? LDT_F_RDONLY : 0);
        if (!sel_set(s, b, l, fl))
            fail(r, 0x8025);
        break;
    }
    case 0x0100:
        fail(r, 0x8014);
        R_BX(r) = 0;
        break;
    case 0x0200:
    case 0x0204:
        R_CX(r) = 0;
        R_DX(r) = 0;
        break;
    case 0x0201:
    case 0x0205:
        break;
    case 0x0300:
    case 0x0301:
    case 0x0302:
        fail(r, 0x8001);
        break;
    case 0x0400:
        R_AX(r) = 0x005A;               /* DPMI 0.90 */
        R_BX(r) = 0x0005;
        R_CL(r) = 4;
        R_DX(r) = 0x0870;
        break;
    case 0x0500: {
        u8 *b = rp(r->es, r->edi);
        if (b) {
            memset(b, 0xFF, 0x30);
            u32 f = global_free_space();
            *(u32 *)b = f;
            *(u32 *)(b + 4) = f / 4096;
            *(u32 *)(b + 8) = f / 4096;
        }
        break;
    }
    case 0x0501: {
        u32 size = ((u32)R_BX(r) << 16) | R_CX(r);
        void *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p) {
            fail(r, 0x8012);
            break;
        }
        R_BX(r) = (u16)((u32)p >> 16);
        R_CX(r) = (u16)(u32)p;
        R_SI(r) = R_BX(r);
        R_DI(r) = R_CX(r);
        break;
    }
    case 0x0502:
        VirtualFree((void *)(((u32)R_SI(r) << 16) | R_DI(r)), 0, MEM_RELEASE);
        break;
    case 0x0600:
    case 0x0601:
    case 0x0702:
    case 0x0703:
        break;
    case 0x0604:
        R_BX(r) = 0;
        R_CX(r) = 4096;
        break;
    case 0x0800:
        fail(r, 0x8021);
        break;
    case 0x0900:
    case 0x0901:
    case 0x0902:
        R_AL(r) = 1;
        break;
    default: {
        static int n;
        if (n++ < 16)
            w16_log("WIN16: unimplemented DPMI function %04Xh", ax);
        fail(r, 0x8001);
    }
    }
}

/* ------------------------------------------------------------------ INT 2Fh, INT 1Ah */
void int2f(struct dosregs *r)
{
    u16 ax = R_AX(r);
    switch (ax) {
    case 0x1600:
        R_AL(r) = 3;
        R_AH(r) = 95;
        break;
    case 0x1680:
        Sleep(0);
        R_AL(r) = 0;
        break;
    case 0x1683:
        R_BX(r) = 1;
        break;
    case 0x1687:
        R_AX(r) = 1;                    /* no real-mode DPMI entry needed */
        break;
    case 0x4300:
        R_AL(r) = 0;                    /* no XMS */
        break;
    default:
        break;
    }
}

void int1a(struct dosregs *r)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    switch (R_AH(r)) {
    case 0x00: {
        u32 ms = ((t.wHour * 60 + t.wMinute) * 60 + t.wSecond) * 1000 + t.wMilliseconds;
        u32 ticks = (u32)((u64)ms * 1193180 / 65536 / 1000);
        R_CX(r) = (u16)(ticks >> 16);
        R_DX(r) = (u16)ticks;
        R_AL(r) = 0;
        break;
    }
    case 0x02: {
#define BCD(x) (u8)((((x) / 10) << 4) | ((x) % 10))
        R_CH(r) = BCD(t.wHour);
        R_CL(r) = BCD(t.wMinute);
        R_DH(r) = BCD(t.wSecond);
        R_DL(r) = 0;
        r->flags &= ~DR_CF;
        break;
    }
    case 0x04:
        R_CH(r) = BCD(t.wYear / 100);
        R_CL(r) = BCD(t.wYear % 100);
        R_DH(r) = BCD(t.wMonth);
        R_DL(r) = BCD(t.wDay);
        r->flags &= ~DR_CF;
        break;
    default:
        r->flags |= DR_CF;
    }
}
