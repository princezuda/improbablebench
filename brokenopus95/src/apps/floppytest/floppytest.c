/*
 * Floppy disk self test. Started at boot when C:\INFINITY\FLOPPYTEST.CFG
 * exists; run by apps/floppytest/fdcheck.py, which builds the test disks
 * itself (tools/mkfloppy.py), boots QEMU with one of them in the real floppy
 * drive A: and the virtual-drive images on D:\FLOPPY, and changes and
 * ejects the disk in A: through the QEMU monitor whenever this program logs
 * "floppytest: host: <command>".
 *
 *   - drive A: on the floppy controller: GetLogicalDrives, GetDriveType,
 *     GetVolumeInformation (label, serial, FAT12), GetDiskFreeSpace,
 *     FindFirstFile, files read and checked (a 200 KB file over many
 *     cylinders, a subdirectory), files written, copied, read back, deleted,
 *     raw sectors (SYS_FD_SECTOR)
 *   - disk changes seen through the disk-change line: a different disk, an
 *     open handle failing with ERROR_WRONG_DISK on the other disk and working
 *     again when its disk is back, no disk (ERROR_NOT_READY everywhere), a
 *     720 KB disk, a DOS 3.3 disk without a serial number, an unformatted disk
 *     (ERROR_UNRECOGNIZED_MEDIA), a write-protected disk (ERROR_WRITE_PROTECT)
 *   - virtual drive B: from image files (SYS_FD_MOUNT): read, write, swap
 *     (disk change), eject, write protect, 720 KB image, unmount
 *   - DOS: FDTEST.COM in a DOS machine, INT 11h, INT 13h AH=00/01/02/03/04/
 *     05/08/15/16/18, INT 1Eh, INT 25h, INT 21h on the floppy drive, the
 *     change line across disk swaps on the virtual and on the real drive, and
 *     critical errors (INT 24h: the program's handler with Fail and Retry, and
 *     the built-in "Abort, Retry, Fail?")
 */
#include <windows.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
static int failures, checks;

static void say(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
}

static BOOL check(const char *what, BOOL ok)
{
    checks++;
    if (!ok)
        failures++;
    say("floppytest: %-58s %s", what, ok ? "ok" : "FAILED");
    return ok;
}

static BOOL checkf(BOOL ok, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return check(buf, ok);
}

static void host(const char *cmd)
{
    say("floppytest: host: %s", cmd);
}

/* ------------------------------------------------------------------ helpers */
static u32 crctab[256];
static void crc_init(void)
{
    for (u32 i = 0; i < 256; i++) {
        u32 c = i;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ ((c & 1) ? 0xEDB88320u : 0);
        crctab[i] = c;
    }
}

static u32 crc32(u32 c, const void *p, u32 n)
{
    const u8 *b = p;
    c = ~c;
    while (n--)
        c = crctab[(c ^ *b++) & 0xFF] ^ (c >> 8);
    return ~c;
}

/* the test files' contents, the same function as fdcheck.py's */
static u8 pattern(u32 i, u32 seed) { return (u8)((i * 7 + (i >> 8) * 13 + seed) & 0xFF); }

static char *slurp(const char *path, DWORD *len, DWORD *err)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (err)
            *err = GetLastError();
        return NULL;
    }
    DWORD n = GetFileSize(h, NULL), got = 0;
    char *b = HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (b && !ReadFile(h, b, n, &got, NULL))
        got = 0;
    CloseHandle(h);
    if (!b)
        return NULL;
    b[got] = 0;
    if (len)
        *len = got;
    if (err)
        *err = 0;
    return b;
}

static BOOL file_is(const char *path, const char *text)
{
    DWORD n;
    char *b = slurp(path, &n, NULL);
    BOOL ok = b && n == (DWORD)lstrlenA(text) && !memcmp(b, text, n);
    if (b)
        HeapFree(GetProcessHeap(), 0, b);
    return ok;
}

static BOOL pattern_file_ok(const char *path, u32 size, u32 seed)
{
    DWORD n;
    u8 *b = (u8 *)slurp(path, &n, NULL);
    if (!b)
        return FALSE;
    BOOL ok = n == size;
    for (u32 i = 0; ok && i < size; i++)
        if (b[i] != pattern(i, seed))
            ok = FALSE;
    HeapFree(GetProcessHeap(), 0, b);
    return ok;
}

static BOOL write_pattern(const char *path, u32 size, u32 seed)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    u8 *b = HeapAlloc(GetProcessHeap(), 0, size);
    for (u32 i = 0; i < size; i++)
        b[i] = pattern(i, seed);
    DWORD w = 0;
    BOOL ok = WriteFile(h, b, size, &w, NULL) && w == size;
    ok = CloseHandle(h) && ok;
    HeapFree(GetProcessHeap(), 0, b);
    return ok;
}

static BOOL label_is(const char *root, const char *want, DWORD *serial, DWORD *err)
{
    char label[32] = "", fs[16] = "";
    DWORD ser = 0, maxc, fl;
    BOOL ok = GetVolumeInformationA(root, label, sizeof label, &ser, &maxc, &fl, fs, sizeof fs);
    if (err)
        *err = ok ? 0 : GetLastError();
    if (serial)
        *serial = ser;
    return ok && !lstrcmpA(label, want);
}

/* wait until the disk in the drive carries the label (the host is changing it) */
static BOOL wait_label(const char *root, const char *want, DWORD ms)
{
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < ms) {
        if (label_is(root, want, NULL, NULL))
            return TRUE;
        Sleep(250);
    }
    return FALSE;
}

/* wait until the drive has no disk */
static BOOL wait_empty(const char *root, DWORD ms)
{
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < ms) {
        DWORD e;
        if (!label_is(root, "\x01", NULL, &e) && e == ERROR_NOT_READY)
            return TRUE;
        Sleep(250);
    }
    return FALSE;
}

/* wait until the drive's disk is not FAT */
static BOOL wait_error(const char *root, DWORD want, DWORD ms)
{
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < ms) {
        DWORD e;
        if (!label_is(root, "\x01", NULL, &e) && e == want)
            return TRUE;
        Sleep(250);
    }
    return FALSE;
}

static BOOL fdinfo(u32 unit, struct inf_fdinfo *i)
{
    memset(i, 0, sizeof *i);
    i->size = sizeof *i;
    return !SYSERR(SYSCALL(SYS_FD_INFO, unit, (u32)i));
}

static int count_files(const char *spec, DWORD *err)
{
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(spec, &fd);
    if (f == INVALID_HANDLE_VALUE) {
        if (err)
            *err = GetLastError();
        return -1;
    }
    int n = 0;
    do
        if (lstrcmpA(fd.cFileName, ".") && lstrcmpA(fd.cFileName, ".."))
            n++;
    while (FindNextFileA(f, &fd));
    FindClose(f);
    return n;
}

/* a DOS program in a test VM; returns its exit code (0xFFFFFFFF if it did not end) */
static u32 run_dos(const char *prog, const char *args, DWORD timeout_ms, u32 *vmh)
{
    u32 h = SYSCALL(SYS_VM_CREATE, (u32)prog, (u32)args, (u32)"C:\\INFINITY\\DOSTEST", VMF_TEST | VMF_NOSOUND);
    if (SYSERR(h))
        return 0xFFFFFFFF;
    if (vmh) {
        *vmh = h;
        return 0;
    }
    DWORD w = WaitForSingleObject((HANDLE)h, timeout_ms);
    if (w != WAIT_OBJECT_0) {
        SYSCALL(SYS_VM_CONTROL, h, VMC_CLOSE, 254);
        WaitForSingleObject((HANDLE)h, 5000);
    }
    u32 code = 0xFFFFFFFF;
    SYSCALL(SYS_VM_STATE, h, (u32)&code);
    CloseHandle((HANDLE)h);
    return w == WAIT_OBJECT_0 ? code : 0xFFFFFFFF;
}

static u32 wait_dos(u32 h, DWORD timeout_ms)
{
    DWORD w = WaitForSingleObject((HANDLE)h, timeout_ms);
    if (w != WAIT_OBJECT_0) {
        SYSCALL(SYS_VM_CONTROL, h, VMC_CLOSE, 254);
        WaitForSingleObject((HANDLE)h, 5000);
    }
    u32 code = 0xFFFFFFFF;
    SYSCALL(SYS_VM_STATE, h, (u32)&code);
    CloseHandle((HANDLE)h);
    return w == WAIT_OBJECT_0 ? code : 0xFFFFFFFF;
}

/* ------------------------------------------------------------------ the real drive A: */
static HANDLE big;      /* A:\BIG.BIN on disk PHYS_A, held open across the swaps */

static void phys_basics(void)
{
    DWORD mask = GetLogicalDrives();
    check("GetLogicalDrives has A:", (mask & 1) != 0);
    check("GetDriveType(A:) = DRIVE_REMOVABLE", GetDriveTypeA("A:\\") == DRIVE_REMOVABLE);
    struct inf_fdinfo i;
    BOOL have = fdinfo(0, &i);
    checkf(have && i.letter == 'A' && !(i.flags & FDI_VIRTUAL) && i.type == 4,
           "SYS_FD_INFO A: a 1.44 MB drive on the controller (type %u)", i.type);
    checkf(have && (i.flags & FDI_MEDIA) && i.cyls == 80 && i.heads == 2 && i.spt == 18,
           "SYS_FD_INFO A: disk in, 80/2/18 (%u/%u/%u)", i.cyls, i.heads, i.spt);

    DWORD serial = 0, err = 0;
    char label[32] = "", fs[16] = "";
    DWORD maxc, fl;
    BOOL v = GetVolumeInformationA("A:\\", label, sizeof label, &serial, &maxc, &fl, fs, sizeof fs);
    checkf(v && !lstrcmpA(label, "PHYS_A"), "GetVolumeInformation(A:) label PHYS_A (%s)", label);
    checkf(v && serial == 0x11112222, "... serial 1111-2222 (%04X-%04X)", serial >> 16, serial & 0xFFFF);
    checkf(v && !lstrcmpA(fs, "FAT12"), "... file system FAT12 (%s)", fs);
    DWORD spc, bps, freec, total;
    BOOL f = GetDiskFreeSpaceA("A:\\", &spc, &bps, &freec, &total);
    checkf(f && spc == 1 && bps == 512 && total == 2847, "GetDiskFreeSpace(A:) 2847 clusters of 512 (%u x %u x %u)",
           total, spc, bps);
    int n = count_files("A:\\*.*", &err);
    checkf(n == 3, "FindFirstFile A:\\*.* finds 3 entries (%d)", n);
    check("A:\\HELLO.TXT reads", file_is("A:\\HELLO.TXT", "Hello from disk A\r\n"));
    check("A:\\SUB\\DEEP.TXT reads", file_is("A:\\SUB\\DEEP.TXT", "Deep in a folder on disk A\r\n"));
    check("A:\\BIG.BIN (200000 bytes over 11 cylinders) reads right", pattern_file_ok("A:\\BIG.BIN", 200000, 1));

    /* writing */
    DWORD t0 = GetTickCount();
    BOOL w = write_pattern("A:\\WRITTEN.BIN", 50000, 7);
    checkf(w, "write A:\\WRITTEN.BIN (50000 bytes, %u ms)", GetTickCount() - t0);
    check("... reads back", pattern_file_ok("A:\\WRITTEN.BIN", 50000, 7));
    DWORD freec2;
    GetDiskFreeSpaceA("A:\\", &spc, &bps, &freec2, &total);
    checkf(freec2 == freec - 98, "... free clusters %u -> %u", freec, freec2);
    check("CopyFile A:\\HELLO.TXT -> A:\\COPY.TXT", CopyFileA("A:\\HELLO.TXT", "A:\\COPY.TXT", FALSE));
    check("... reads back", file_is("A:\\COPY.TXT", "Hello from disk A\r\n"));
    check("CreateDirectory A:\\NEWDIR", CreateDirectoryA("A:\\NEWDIR", NULL));
    check("MoveFile into it", MoveFileA("A:\\COPY.TXT", "A:\\NEWDIR\\MOVED.TXT"));
    check("... reads there", file_is("A:\\NEWDIR\\MOVED.TXT", "Hello from disk A\r\n"));
    check("DeleteFile, RemoveDirectory", DeleteFileA("A:\\NEWDIR\\MOVED.TXT") && RemoveDirectoryA("A:\\NEWDIR") &&
                                         DeleteFileA("A:\\WRITTEN.BIN"));
    GetDiskFreeSpaceA("A:\\", &spc, &bps, &freec2, &total);
    checkf(freec2 == freec, "... all clusters free again (%u)", freec2);
    /* sector level */
    u8 sec[512 * 2];
    u32 r = SYSCALL(SYS_FD_SECTOR, 'A', 0, 2, (u32)sec, 0);
    check("SYS_FD_SECTOR reads the boot sector", r == 2 && sec[510] == 0x55 && sec[511] == 0xAA &&
                                                     !memcmp(sec + 43, "PHYS_A", 6) && sec[512] == 0xF0);
    big = CreateFileA("A:\\BIG.BIN", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    check("open A:\\BIG.BIN and keep it open", big != INVALID_HANDLE_VALUE);
    u8 b[64];
    DWORD got = 0;
    ReadFile(big, b, 64, &got, NULL);
    check("... first 64 bytes", got == 64 && b[10] == pattern(10, 1));
}

static void phys_changes(void)
{
    host("change A PB");
    check("disk change seen: A: is PHYS_B", wait_label("A:\\", "PHYS_B", 20000));
    check("A:\\HELLO.TXT is the new disk's", file_is("A:\\HELLO.TXT", "Hello from disk B\r\n"));
    u8 b[64];
    DWORD got = 0;
    SetLastError(0);
    BOOL ok = ReadFile(big, b, 64, &got, NULL);
    checkf(!ok && GetLastError() == ERROR_WRONG_DISK, "a handle from PHYS_A fails: ERROR_WRONG_DISK (%u)",
           GetLastError());
    check("the old disk's BIG.BIN is not here", GetFileAttributesA("A:\\BIG.BIN") == INVALID_FILE_ATTRIBUTES);

    host("eject A");
    check("disk out: GetVolumeInformation fails with ERROR_NOT_READY", wait_empty("A:\\", 20000));
    HANDLE h = CreateFileA("A:\\HELLO.TXT", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    checkf(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_NOT_READY, "CreateFile: ERROR_NOT_READY (%u)",
           GetLastError());
    DWORD err = 0;
    int n = count_files("A:\\*.*", &err);
    checkf(n < 0 && err == ERROR_NOT_READY, "FindFirstFile: ERROR_NOT_READY (%u)", err);
    DWORD spc, bps, freec, total;
    check("GetDiskFreeSpace fails", !GetDiskFreeSpaceA("A:\\", &spc, &bps, &freec, &total));
    check("GetDriveType is still DRIVE_REMOVABLE", GetDriveTypeA("A:\\") == DRIVE_REMOVABLE);
    check("GetLogicalDrives still has A:", (GetLogicalDrives() & 1) != 0);
    struct inf_fdinfo i;
    check("SYS_FD_INFO: no disk", fdinfo(0, &i) && !(i.flags & FDI_MEDIA));
    SetLastError(0);
    ok = ReadFile(big, b, 64, &got, NULL);
    checkf(!ok && GetLastError() == ERROR_NOT_READY, "the open handle: ERROR_NOT_READY (%u)", GetLastError());

    host("change A PA");
    check("disk PHYS_A back in", wait_label("A:\\", "PHYS_A", 20000));
    ok = ReadFile(big, b, 64, &got, NULL);
    check("the handle opened on PHYS_A works again", ok && got == 64 && b[0] == pattern(64, 1));
    CloseHandle(big);

    host("change A P720");
    check("a 720 KB disk: LOW_DENS", wait_label("A:\\", "LOW_DENS", 20000));
    check("SYS_FD_INFO: 80/2/9", fdinfo(0, &i) && i.cyls == 80 && i.heads == 2 && i.spt == 9 && i.sectors == 1440);
    check("A:\\HELLO.TXT on it", file_is("A:\\HELLO.TXT", "Hello from a 720 KB disk\r\n"));
    check("write and read back 30000 bytes", write_pattern("A:\\W720.BIN", 30000, 3) &&
                                             pattern_file_ok("A:\\W720.BIN", 30000, 3) && DeleteFileA("A:\\W720.BIN"));
    GetDiskFreeSpaceA("A:\\", &spc, &bps, &freec, &total);
    checkf(spc == 2 && total == 713, "720 KB: 713 clusters of 1024 (%u x %u)", total, spc);

    host("change A POLD");
    DWORD t0 = GetTickCount();
    BOOL seen = FALSE;
    while (GetTickCount() - t0 < 20000 && !seen) {
        seen = file_is("A:\\OLDDISK.TXT", "Made by DOS 3.3\r\n");
        if (!seen)
            Sleep(250);
    }
    check("a DOS 3.3 disk (no serial number): files read", seen);
    check("... and its second file", pattern_file_ok("A:\\DATA.BIN", 70000, 5));

    host("change A BLANK");
    check("an unformatted disk: ERROR_UNRECOGNIZED_MEDIA", wait_error("A:\\", ERROR_UNRECOGNIZED_MEDIA, 20000));
    check("SYS_FD_INFO: a disk is in the drive", fdinfo(0, &i) && (i.flags & FDI_MEDIA));
    check("FindFirstFile on it fails", count_files("A:\\*.*", &err) < 0 && err == ERROR_UNRECOGNIZED_MEDIA);

    host("change A PWP ro");
    check("a write-protected disk: PHYS_WP", wait_label("A:\\", "PHYS_WP", 20000));
    check("it reads", file_is("A:\\HELLO.TXT", "Hello from a write-protected disk\r\n"));
    h = CreateFileA("A:\\NEW.TXT", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD e = GetLastError();
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    checkf(h == INVALID_HANDLE_VALUE && e == ERROR_WRITE_PROTECT, "creating a file: ERROR_WRITE_PROTECT (%u)", e);
    check("SYS_FD_INFO: write protected", fdinfo(0, &i) && (i.flags & FDI_READONLY));

    host("change A PA");
    check("PHYS_A in again", wait_label("A:\\", "PHYS_A", 20000));
}

/* ------------------------------------------------------------------ virtual drive B: */
static void virtual_drives(void)
{
    struct inf_fdinfo i;
    u32 r = SYSCALL(SYS_FD_MOUNT, (u32)"D:\\FLOPPY\\V1.IMA", 'B', 0);
    checkf(r == 'B', "SYS_FD_MOUNT D:\\FLOPPY\\V1.IMA at B: (%d)", (int)r);
    check("GetDriveType(B:) = DRIVE_REMOVABLE", GetDriveTypeA("B:\\") == DRIVE_REMOVABLE);
    check("GetLogicalDrives has B:", (GetLogicalDrives() & 2) != 0);
    check("B: label VIRT_ONE", label_is("B:\\", "VIRT_ONE", NULL, NULL));
    check("SYS_FD_INFO B: virtual, the image", fdinfo('B', &i) && (i.flags & FDI_VIRTUAL) && (i.flags & FDI_MEDIA) &&
                                               !lstrcmpiA(i.image, "D:\\FLOPPY\\V1.IMA"));
    check("B:\\HELLO.TXT", file_is("B:\\HELLO.TXT", "virtual one\r\n"));
    check("write B:\\VW.BIN and read it back", write_pattern("B:\\VW.BIN", 40000, 9) &&
                                               pattern_file_ok("B:\\VW.BIN", 40000, 9));
    HANDLE h = CreateFileA("B:\\HELLO.TXT", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    r = SYSCALL(SYS_FD_MOUNT, (u32)"D:\\FLOPPY\\V2.IMA", 'B', 0);
    checkf(r == 'B', "swap: SYS_FD_MOUNT V2.IMA into B: (%d)", (int)r);
    check("B: label VIRT_TWO at once", label_is("B:\\", "VIRT_TWO", NULL, NULL));
    check("B:\\HELLO.TXT is V2's", file_is("B:\\HELLO.TXT", "virtual two\r\n"));
    char b[16];
    DWORD got;
    SetLastError(0);
    BOOL ok = ReadFile(h, b, 4, &got, NULL);
    checkf(!ok && GetLastError() == ERROR_WRONG_DISK, "a handle from V1: ERROR_WRONG_DISK (%u)", GetLastError());
    CloseHandle(h);
    r = SYSCALL(SYS_FD_EJECT, 'B');
    check("SYS_FD_EJECT B:", !SYSERR(r));
    DWORD e;
    check("B: empty: ERROR_NOT_READY", !label_is("B:\\", "x", NULL, &e) && e == ERROR_NOT_READY);
    check("B: still a drive", GetDriveTypeA("B:\\") == DRIVE_REMOVABLE);
    r = SYSCALL(SYS_FD_MOUNT, (u32)"D:\\FLOPPY\\V1.IMA", 'B', FDM_READONLY);
    check("V1 back in, write protected", r == 'B' && file_is("B:\\HELLO.TXT", "virtual one\r\n") &&
                                         pattern_file_ok("B:\\VW.BIN", 40000, 9));
    h = CreateFileA("B:\\RO.TXT", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    e = GetLastError();
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    checkf(h == INVALID_HANDLE_VALUE && e == ERROR_WRITE_PROTECT, "... writing: ERROR_WRITE_PROTECT (%u)", e);
    r = SYSCALL(SYS_FD_MOUNT, (u32)"D:\\FLOPPY\\V720.IMA", 'B', 0);
    check("a 720 KB image: 80/2/9", r == 'B' && fdinfo('B', &i) && i.spt == 9 && i.sectors == 1440 &&
                                    label_is("B:\\", "VIRT_720", NULL, NULL));
    r = SYSCALL(SYS_FD_MOUNT, (u32)"D:\\FLOPPY\\NOTANIMG.TXT", 'B', 0);
    checkf(SYSERR(r), "a file that is not a disk image is refused (%d)", (int)r);
    r = SYSCALL(SYS_FD_MOUNT, (u32)"D:\\FLOPPY\\V1.IMA", 'A', 0);
    checkf((int)r == -ERROR_ALREADY_EXISTS, "A: belongs to the real drive (%d)", (int)r);
    r = SYSCALL(SYS_FD_UNMOUNT, 'B');
    check("SYS_FD_UNMOUNT B:", !SYSERR(r));
    check("B: is gone", !(GetLogicalDrives() & 2) && GetDriveTypeA("B:\\") == DRIVE_NO_ROOT_DIR);
}

/* ------------------------------------------------------------------ DOS */
static void dos_tests(void)
{
    /* the virtual drive: the program sees V1, then V2 after a swap, then no disk */
    u32 r = SYSCALL(SYS_FD_MOUNT, (u32)"D:\\FLOPPY\\V1.IMA", 'B', 0);
    check("DOS: V1.IMA in B:", r == 'B');
    u32 vm = 0;
    run_dos("C:\\INFINITY\\DOSTEST\\FDTEST.COM", "B VIRT_ONE VIRT_TWO E", 0, &vm);
    check("DOS: FDTEST.COM started", vm != 0);
    if (vm) {
        Sleep(4000);
        SYSCALL(SYS_FD_MOUNT, (u32)"D:\\FLOPPY\\V2.IMA", 'B', 0);
        say("floppytest: swapped V2.IMA into B: for the DOS program");
        Sleep(4000);
        SYSCALL(SYS_FD_EJECT, 'B');
        say("floppytest: ejected B: for the DOS program");
        Sleep(5000);
        SYSCALL(SYS_FD_MOUNT, (u32)"D:\\FLOPPY\\V1.IMA", 'B', 0);
        say("floppytest: V1.IMA back in B: for the DOS program");
        u32 code = wait_dos(vm, 60000);
        checkf(code == 0, "DOS: FDTEST B: INT 13h, INT 21h, INT 25h, INT 24h, change line (exit %d)", (int)code);
    }
    /* the real drive: one swap seen through INT 13h AH=16h */
    vm = 0;
    run_dos("C:\\INFINITY\\DOSTEST\\FDTEST.COM", "A PHYS_A PHYS_B", 0, &vm);
    if (vm) {
        Sleep(4000);
        host("change A PB");
        u32 code = wait_dos(vm, 60000);
        checkf(code == 0, "DOS: FDTEST A: the real drive and its change line (exit %d)", (int)code);
    }
    host("change A PA");
    wait_label("A:\\", "PHYS_A", 20000);
    SYSCALL(SYS_FD_UNMOUNT, 'B');
}

int WINAPI WinMain(HINSTANCE hi, HINSTANCE hp, LPSTR cmd, int show)
{
    (void)hi;
    (void)hp;
    (void)cmd;
    (void)show;
    crc_init();
    (void)crc32;
    SetErrorMode(SEM_FAILCRITICALERRORS);
    char cfg[64] = "";
    DWORD n;
    char *c = slurp("C:\\INFINITY\\FLOPPYTEST.CFG", &n, NULL);
    if (c) {
        lstrcpynA(cfg, c, sizeof cfg);
        HeapFree(GetProcessHeap(), 0, c);
    }
    say("floppytest: starting (%s)", cfg);
    phys_basics();
    phys_changes();
    virtual_drives();
    dos_tests();
    say("floppytest: finished, %d checks, %d failures", checks, failures);
    return failures;
}
