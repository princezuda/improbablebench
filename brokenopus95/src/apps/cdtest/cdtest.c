/*
 * CD-ROM self test. Started at boot when C:\INFINITY\CDTEST.CFG exists; run
 * by apps/cdtest/cdcheck.py, which builds the discs with tools/mkiso.py,
 * boots QEMU with the test ISO in the ATAPI drive and the image files on D:,
 * and checks the recorded audio.
 *
 *   - the ATAPI drive: GetDriveType, GetVolumeInformation (label, CDFS,
 *     serial), GetDiskFreeSpace, FindFirstFile, every file of the manifest
 *     read and CRC-checked (long, deep, Latin-1 and short names, a 4.5 MB file,
 *     a multi-extent file), writes refused, \\.\E: refused, tray open/close
 *   - virtual drives from D:\CDTEST: a .cue/.bin disc with a data track and two
 *     tone tracks, the same with one file per track, a Rock Ridge .iso, the
 *     test .iso itself; unmount
 *   - MCI cdaudio (strings and commands, TMSF/MSF/ms), aux CD volume, play
 *     with notify, position advancing, pause/resume/stop; "sndtest-style"
 *     marks for the recording check
 *   - media not present: the virtual tray opened under an open file
 *   - with CDTEST.CFG = "eject": the host ejects the real disc (QEMU monitor)
 *     while a file is open, then puts it back
 */
#include <windows.h>
#include <mmsystem.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
static int failures, checks;
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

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
    say("cdtest: %-56s %s", what, ok ? "ok" : "FAILED");
    return ok;
}

static void mark(const char *what)
{
    u32 info[6] = { 0 };
    SYSCALL(SYS_SOUND_INFO, (u32)info, 6);
    say("cdtest: %s at frame %u (t=%u ms)", what, info[4], GetTickCount());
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

static int eqi(const char *a, const char *b) { return !lstrcmpiA(a, b); }

static char *slurp(const char *path, DWORD *len)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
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
    return b;
}

static u32 hexval(const char *s)
{
    u32 v = 0;
    for (; *s; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10
                : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : -1;
        if (d < 0)
            break;
        v = v * 16 + d;
    }
    return v;
}

static u32 decval(const char *s)
{
    u32 v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    return v;
}

/* split a manifest line in place: returns the number of fields */
static int fields(char *line, char **f, int max)
{
    int n = 0;
    f[n++] = line;
    for (char *p = line; *p && n < max; p++)
        if (*p == '\t') {
            *p = 0;
            f[n++] = p + 1;
        }
    return n;
}

static BOOL wait_ready(char letter, DWORD ms)
{
    char root[4] = { letter, ':', '\\', 0 };
    DWORD t0 = GetTickCount();
    for (;;) {
        char lbl[64], fs[16];
        if (GetVolumeInformationA(root, lbl, sizeof lbl, NULL, NULL, NULL, fs, sizeof fs))
            return TRUE;
        if (GetTickCount() - t0 > ms)
            return FALSE;
        Sleep(100);
    }
}

/* read the whole file in chunks of `chunk` bytes; CRC and size */
static BOOL file_crc(const char *path, DWORD chunk, u32 *crc, DWORD *size)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    static char buf[65536];
    u32 c = 0;
    DWORD total = 0, got;
    BOOL ok = TRUE;
    for (;;) {
        if (!ReadFile(h, buf, chunk, &got, NULL)) {
            ok = FALSE;
            break;
        }
        if (!got)
            break;
        c = crc32(c, buf, got);
        total += got;
    }
    *size = GetFileSize(h, NULL);
    CloseHandle(h);
    *crc = c;
    return ok && total == *size;
}

/* every entry of a mkiso.py manifest, on drive `letter` */
static void verify_manifest(const char *man_path, char letter, const char *tag, BOOL full)
{
    DWORD len;
    char *m = slurp(man_path, &len);
    char what[160];
    rtl_snprintf(what, sizeof what, "%s: manifest %s", tag, man_path);
    if (!check(what, m != NULL))
        return;
    int files = 0, dirs = 0, bad = 0, shorts = 0, badshort = 0;
    char root[4] = { letter, ':', '\\', 0 };
    for (char *line = m; line && *line;) {
        char *nl = line;
        while (*nl && *nl != '\r' && *nl != '\n')
            nl++;
        char *next = *nl ? nl + 1 : NULL;
        *nl = 0;
        if (next && *next == '\n')
            next++;
        char *f[6];
        int n = fields(line, f, 6);
        char path[MAX_PATH];
        if (n >= 2 && eqi(f[0], "LABEL")) {
            char lbl[64] = "", fs[16] = "";
            DWORD serial = 0, maxlen = 0, flags = 0;
            BOOL ok = GetVolumeInformationA(root, lbl, sizeof lbl, &serial, &maxlen, &flags, fs, sizeof fs);
            rtl_snprintf(what, sizeof what, "%s: GetVolumeInformation label \"%s\" fs %s", tag, lbl, fs);
            check(what, ok && !lstrcmpA(lbl, f[1]) && eqi(fs, "CDFS") && (flags & 0x80000));
        } else if (n >= 2 && eqi(f[0], "SERIAL")) {
            DWORD serial = 0;
            GetVolumeInformationA(root, NULL, 0, &serial, NULL, NULL, NULL, 0);
            rtl_snprintf(what, sizeof what, "%s: volume serial %04X-%04X", tag, serial >> 16, serial & 0xFFFF);
            check(what, serial == hexval(f[1]));
        } else if (n >= 2 && f[0][0] == 'D') {
            rtl_snprintf(path, sizeof path, "%c:%s", letter, f[1]);
            DWORD a = GetFileAttributesA(path);
            dirs++;
            if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY) || !(a & FILE_ATTRIBUTE_READONLY)) {
                say("cdtest: %s: directory %s attributes %x", tag, path, a);
                bad++;
            }
        } else if (n >= 4 && f[0][0] == 'F') {
            rtl_snprintf(path, sizeof path, "%c:%s", letter, f[3]);
            u32 crc = 0;
            DWORD size = 0;
            /* odd chunk sizes: reads that start and end inside sectors and extents */
            DWORD chunk = full ? (files % 3 == 0 ? 65536 : files % 3 == 1 ? 7919 : 2048) : 65536;
            BOOL ok = file_crc(path, chunk, &crc, &size);
            DWORD a = GetFileAttributesA(path);
            files++;
            if (!ok || crc != hexval(f[2]) || size != decval(f[1]) || !(a & FILE_ATTRIBUTE_READONLY)) {
                say("cdtest: %s: %s size %u crc %08X attr %x (want %s %s)", tag, path, size, crc, a, f[1], f[2]);
                bad++;
            }
        } else if (n >= 3 && f[0][0] == 'S') {
            rtl_snprintf(path, sizeof path, "%c:%s", letter, f[1]);
            char sp[MAX_PATH] = "";
            GetShortPathNameA(path, sp, sizeof sp);
            const char *last = sp;
            for (const char *q = sp; *q; q++)
                if (*q == '\\')
                    last = q + 1;
            BOOL ok = eqi(last, f[2]);
            /* files: FindFirstFile reports the same alternate name */
            DWORD a2 = GetFileAttributesA(path);
            if (ok && a2 != INVALID_FILE_ATTRIBUTES && !(a2 & FILE_ATTRIBUTE_DIRECTORY)) {
                WIN32_FIND_DATAA fd;
                HANDLE h = FindFirstFileA(path, &fd);
                ok = h != INVALID_HANDLE_VALUE && eqi(fd.cAlternateFileName, f[2]);
                if (h != INVALID_HANDLE_VALUE)
                    FindClose(h);
            }
            /* and the short path opens the same thing */
            DWORD a1 = GetFileAttributesA(sp);
            ok = ok && a1 != INVALID_FILE_ATTRIBUTES && a1 == a2;
            shorts++;
            if (!ok) {
                say("cdtest: %s: short path of %s is \"%s\" (want %s), attr %x/%x", tag, path, sp, f[2], a1, a2);
                badshort++;
            }
        }
        line = next;
    }
    HeapFree(GetProcessHeap(), 0, m);
    rtl_snprintf(what, sizeof what, "%s: %d files read, CRCs match, %d directories", tag, files, dirs);
    check(what, files > 0 && bad == 0);
    if (shorts) {
        rtl_snprintf(what, sizeof what, "%s: %d generated 8.3 names", tag, shorts);
        check(what, badshort == 0);
    }
}

static int count_dir(const char *pattern, int *dots)
{
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return -(int)GetLastError();
    int n = 0;
    *dots = 0;
    do {
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            (*dots)++;
        else
            n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

/* ------------------------------------------------------------------ MCI with a window */
static HWND win;
static volatile UINT notify_code, notify_count;

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == MM_MCINOTIFY) {
        notify_code = (UINT)wp;
        notify_count++;
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void pump(DWORD ms)
{
    DWORD t0 = GetTickCount();
    do {
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        Sleep(10);
    } while (GetTickCount() - t0 < ms);
}

static BOOL wait_notify(UINT count, DWORD ms)
{
    DWORD t0 = GetTickCount();
    while (notify_count < count && GetTickCount() - t0 < ms)
        pump(20);
    return notify_count >= count;
}

static char mret[256];
static MCIERROR mci(const char *cmd)
{
    mret[0] = 0;
    MCIERROR e = mciSendStringA(cmd, mret, sizeof mret, win);
    say("cdtest:   mci \"%s\" -> %u \"%s\"", cmd, (unsigned)e, mret);
    return e;
}

static BOOL mci_is(const char *cmd, const char *want) { return mci(cmd) == 0 && !lstrcmpiA(mret, want); }

/* ------------------------------------------------------------------ parts */
static char cd_letter;

static void test_atapi(void)
{
    DWORD drives = GetLogicalDrives();
    for (char l = 'C'; l <= 'Z'; l++)
        if ((drives & (1u << (l - 'A'))) && GetDriveTypeA((char[]){ l, ':', '\\', 0 }) == DRIVE_CDROM) {
            cd_letter = l;
            break;
        }
    say("cdtest: CD-ROM drive is %c:", cd_letter ? cd_letter : '?');
    if (!check("an ATAPI CD-ROM drive after the hard disks (E:)", cd_letter == 'E'))
        return;
    check("disc ready within 10 s", wait_ready('E', 10000));
    check("GetDriveType(\"E:\") without a backslash", GetDriveTypeA("E:") == DRIVE_CDROM);
    DWORD spc, bps, freec, total;
    BOOL ok = GetDiskFreeSpaceA("E:\\", &spc, &bps, &freec, &total);
    say("cdtest: GetDiskFreeSpace E: %u x %u bytes, %u of %u free", spc, bps, freec, total);
    check("GetDiskFreeSpace: 2048-byte sectors, nothing free", ok && bps == 2048 && spc == 1 && freec == 0 && total > 4000);
    DWORD maxlen = 0;
    GetVolumeInformationA("E:\\", NULL, 0, NULL, &maxlen, NULL, NULL, 0);
    check("Joliet maximum component length 110", maxlen == 110);
    verify_manifest("D:\\CDTEST\\MANIFEST.TXT", 'E', "E:", TRUE);

    int dots, n = count_dir("E:\\MANY\\*", &dots);
    say("cdtest: E:\\MANY holds %d entries and %d dot entries", n, dots);
    check("150 names in a multi-sector directory, with . and ..", n == 150 && dots == 2);
    n = count_dir("E:\\*.*", &dots);
    check("root: 9 entries, no . or ..", n == 9 && dots == 0);
    n = count_dir("E:\\MANY\\COLLIS~1*.TXT", &dots);
    check("wildcards match generated short names", n >= 1);
    char sp[MAX_PATH];
    DWORD sl = GetShortPathNameA("E:\\Program Files\\Game Folder\\readme first.txt", sp, sizeof sp);
    say("cdtest: short path %s", sp);
    check("GetShortPathName over three long components", sl && eqi(sp, "E:\\PROGRA~1\\GAMEFO~1\\README~1.TXT"));

    /* random access in the 4.5 MB file and across the extents of the spanned one */
    const char *names[2] = { "E:\\BIG\\MOVIE.AVI", "E:\\BIG\\SPANNED.DAT" };
    for (int k = 0; k < 2; k++) {
        HANDLE h = CreateFileA(names[k], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        DWORD size = GetFileSize(h, NULL), got;
        char *all = HeapAlloc(GetProcessHeap(), 0, size);
        ReadFile(h, all, size, &got, NULL);
        BOOL same = got == size;
        u32 seed = 12345;
        char piece[5000];
        for (int i = 0; i < 64 && same; i++) {
            seed = seed * 1103515245 + 12345;
            DWORD off = seed % size, want = MIN(sizeof piece, size - off);
            SetFilePointer(h, off, NULL, FILE_BEGIN);
            if (!ReadFile(h, piece, want, &got, NULL) || got != want || memcmp(piece, all + off, want))
                same = FALSE;
        }
        SetFilePointer(h, size - 10, NULL, FILE_BEGIN);
        ReadFile(h, piece, 100, &got, NULL);
        same = same && got == 10;
        ReadFile(h, piece, 100, &got, NULL);
        same = same && got == 0;
        HeapFree(GetProcessHeap(), 0, all);
        CloseHandle(h);
        check(k ? "random reads across the extents of a multi-extent file" : "random reads in a 4.5 MB file", same);
    }

    /* read only */
    HANDLE h = CreateFileA("E:\\README.TXT", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    check("open for writing refused (ERROR_ACCESS_DENIED)", h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED);
    h = CreateFileA("E:\\NEW.TXT", GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    check("create refused", h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED);
    check("delete refused", !DeleteFileA("E:\\README.TXT") && GetLastError() == ERROR_ACCESS_DENIED);
    check("mkdir refused", !CreateDirectoryA("E:\\NEWDIR", NULL));
    check("rename refused", !MoveFileA("E:\\README.TXT", "E:\\README.OLD"));
    check("missing file: ERROR_FILE_NOT_FOUND",
          GetFileAttributesA("E:\\NOPE.TXT") == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND);
    check("missing directory: ERROR_PATH_NOT_FOUND",
          GetFileAttributesA("E:\\NOPE\\X.TXT") == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_PATH_NOT_FOUND);
    h = CreateFileA("\\\\.\\E:", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    check("CreateFile(\"\\\\.\\E:\") refused", h == INVALID_HANDLE_VALUE);
    u32 r = SYSCALL(SYS_FILE_OPEN, (u32) "\\\\.\\E:", GENERIC_READ, 3, OPEN_EXISTING, 0);
    check("the kernel refuses \\\\.\\E: too", SYSERR(r));
    if (!SYSERR(r))
        CloseHandle((HANDLE)r);

    struct inf_cdinfo ci;
    memset(&ci, 0, sizeof ci);
    ci.size = sizeof ci;
    r = SYSCALL(SYS_CD_INFO, 'E', (u32)&ci);
    say("cdtest: SYS_CD_INFO E: model \"%s\" flags %x tracks %u-%u leadout %u", ci.model, ci.flags, ci.first_track,
        ci.last_track, ci.leadout);
    check("SYS_CD_INFO: ATAPI, disc, ISO + Joliet, one data track",
          !SYSERR(r) && !(ci.flags & CDI_VIRTUAL) && (ci.flags & CDI_MEDIA) && (ci.flags & CDI_JOLIET) &&
          ci.first_track == 1 && ci.last_track == 1);
    static char raw[2352 * 2];
    r = SYSCALL(SYS_CD_READ, 'E', 16, 1, (u32)raw, 0);
    check("SYS_CD_READ cooked: the primary volume descriptor", r == 1 && raw[0] == 1 && !memcmp(raw + 1, "CD001", 5));

    /* the tray, through MCI on the data disc */
    check("MCI open E: as cdaudio", mci("open E: type cdaudio alias cde") == 0);
    check("  one track, and it is data", mci_is("status cde number of tracks", "1") &&
                                         mci_is("status cde type track 1", "other"));
    check("  play of a data-only disc fails, does not hang", mci("play cde") != 0);
    check("  set door open (START STOP UNIT eject)", mci("set cde door open") == 0);
    check("  media present false", mci_is("status cde media present", "false"));
    char lbl[64];
    BOOL vi = GetVolumeInformationA("E:\\", lbl, sizeof lbl, NULL, NULL, NULL, NULL, 0);
    DWORD err = GetLastError();
    say("cdtest: GetVolumeInformation E: with the tray open -> %d, error %u", vi, err);
    check("  GetVolumeInformation: ERROR_NOT_READY", !vi && err == ERROR_NOT_READY);
    check("  still DRIVE_CDROM and in GetLogicalDrives",
          GetDriveTypeA("E:\\") == DRIVE_CDROM && (GetLogicalDrives() & (1 << 4)));
    check("  set door closed", mci("set cde door closed") == 0);
    check("  disc back", wait_ready('E', 10000));
    mci("close cde");
}

static struct { char name[8]; u32 track, start, frames, hz; } audio_rows[8];
static int naudio;

static void load_audio_txt(void)
{
    char *t = slurp("D:\\CDTEST\\AUDIO.TXT", NULL);
    if (!t)
        return;
    for (char *line = t; line && *line && naudio < 8;) {
        char *nl = line;
        while (*nl && *nl != '\r' && *nl != '\n')
            nl++;
        char *next = *nl ? nl + 1 : NULL;
        *nl = 0;
        if (next && *next == '\n')
            next++;
        char *f[6];
        if (fields(line, f, 6) >= 5) {
            lstrcpynA(audio_rows[naudio].name, f[0], 8);
            audio_rows[naudio].track = decval(f[1]);
            audio_rows[naudio].start = decval(f[2]);
            audio_rows[naudio].frames = decval(f[3]);
            audio_rows[naudio].hz = decval(f[4]);
            naudio++;
        }
        line = next;
    }
    HeapFree(GetProcessHeap(), 0, t);
}

static BOOL toc_matches(char letter, const char *name)
{
    struct inf_cdtrack t[99];
    int n = (int)SYSCALL(SYS_CD_TOC, (u32)letter, (u32)t, 99);
    int want = 0, bad = 0;
    for (int i = 0; i < naudio; i++) {
        if (lstrcmpA(audio_rows[i].name, name))
            continue;
        want++;
        int k = audio_rows[i].track - 1;
        if (k >= n || t[k].start != audio_rows[i].start || t[k].is_data != (audio_rows[i].hz == 0) ||
            (audio_rows[i].hz && t[k].length < audio_rows[i].frames)) {
            say("cdtest: %s track %u: start %u len %u data %u (want %u %u)", name, audio_rows[i].track,
                k < n ? t[k].start : 0, k < n ? t[k].length : 0, k < n ? t[k].is_data : 0, audio_rows[i].start,
                audio_rows[i].frames);
            bad++;
        }
    }
    return n == want && want > 0 && !bad;
}

/* a raw audio frame one second into a track is the expected tone, not silence */
static BOOL tone_in(char letter, u32 lba)
{
    static short s[588 * 2 * 4];
    u32 r = SYSCALL(SYS_CD_READ, (u32)letter, lba, 4, (u32)s, 1);
    if (r != 4)
        return FALSE;
    int peak = 0;
    for (int i = 0; i < 588 * 2 * 4; i++)
        peak = MAX(peak, s[i] < 0 ? -s[i] : s[i]);
    return peak > 8000;
}

static u32 frame_of(const char *pos)      /* "tt:mm:ss:ff" or "mm:ss:ff" -> frames within */
{
    int v[4] = { 0 }, k = 0;
    for (const char *p = pos; *p && k < 4; p++) {
        if (*p == ':')
            k++;
        else if (*p >= '0' && *p <= '9')
            v[k] = v[k] * 10 + (*p - '0');
    }
    return k == 3 ? (v[1] * 60 + v[2]) * 75 + v[3] : (v[0] * 60 + v[1]) * 75 + v[2];
}

static void test_virtual_audio(void)
{
    load_audio_txt();
    check("D:\\CDTEST\\AUDIO.TXT", naudio >= 6);
    u32 r = SYSCALL(SYS_CD_MOUNT, (u32) "D:\\CDTEST\\AUDIO.CUE", 0);
    say("cdtest: SYS_CD_MOUNT D:\\CDTEST\\AUDIO.CUE -> %d", (int)r);
    if (!check("mount a .cue/.bin image as the next free letter (F:)", r == 'F'))
        return;
    check("F: is DRIVE_CDROM", GetDriveTypeA("F:\\") == DRIVE_CDROM);
    check("F: ready", wait_ready('F', 5000));
    verify_manifest("D:\\CDTEST\\SMALL.TXT", 'F', "F: data track", FALSE);
    check("TOC of the cue sheet: a data track and two audio tracks with pregaps", toc_matches('F', "AUDIO"));
    u32 t2 = audio_rows[1].start, t3 = audio_rows[2].start;
    check("raw READ CD of track 2: the tone", tone_in('F', t2 + 75));
    static char sec[2048];
    check("cooked read of an audio sector refused", SYSERR(SYSCALL(SYS_CD_READ, 'F', t2 + 10, 1, (u32)sec, 0)));
    struct inf_cdinfo ci;
    memset(&ci, 0, sizeof ci);
    ci.size = sizeof ci;
    SYSCALL(SYS_CD_INFO, 'F', (u32)&ci);
    check("virtual, digital audio, catalog number from the cue sheet",
          (ci.flags & CDI_VIRTUAL) && (ci.flags & CDI_AUDIO) && (ci.flags & CDI_DAE) && !lstrcmpA(ci.upc, "0123456789012"));

    /* aux */
    check("auxGetNumDevs: master + CD audio", auxGetNumDevs() == 2);
    AUXCAPSA ac;
    check("aux 1 is AUXCAPS_CDAUDIO", auxGetDevCapsA(1, &ac, sizeof ac) == 0 && ac.wTechnology == AUXCAPS_CDAUDIO);
    DWORD vol = 0;
    check("auxSetVolume / auxGetVolume on the CD", auxSetVolume(1, 0xC000C000) == 0 && auxGetVolume(1, &vol) == 0 &&
                                                   vol == 0xC000C000);
    auxSetVolume(1, 0xFFFFFFFF);

    /* MCI strings */
    check("open F: type cdaudio alias cd", mci("open F: type cdaudio alias cd") == 0);
    check("  capability can eject / device type",
          mci_is("capability cd can eject", "true") && mci_is("capability cd device type", "cdaudio"));
    check("  status number of tracks = 3", mci_is("status cd number of tracks", "3"));
    check("  track 1 other, track 2 audio",
          mci_is("status cd type track 1", "other") && mci_is("status cd type track 2", "audio"));
    check("  media present, ready, stopped", mci_is("status cd media present", "true") &&
                                             mci_is("status cd ready", "true") && mci_is("status cd mode", "stopped"));
    check("  set time format tmsf", mci("set cd time format tmsf") == 0 && mci_is("status cd time format", "tmsf"));
    /* a track runs to the next one's start: its length includes the next pregap (150 frames) */
    char want[16];
    u32 l2 = t3 - t2;
    rtl_snprintf(want, sizeof want, "%02u:%02u:%02u", l2 / 4500, (l2 / 75) % 60, l2 % 75);
    check("  length track 2 (to track 3, pregap included)", mci_is("status cd length track 2", want));
    check("  length track 3 = one frame short (Win95)", mci_is("status cd length track 3", "00:03:74"));
    check("  position track 3 = 03:00:00:00", mci_is("status cd position track 3", "03:00:00:00"));
    check("  set time format msf; position track 2 absolute",
          mci("set cd time format msf") == 0 && frame_of((mci("status cd position track 2"), mret)) == t2 + 150);
    check("  milliseconds", mci("set cd time format milliseconds") == 0 && mci("status cd position track 2") == 0 &&
                             decval(mret) == (t2 + 150) * 1000 / 75);
    mci("set cd time format tmsf");
    notify_count = 0;
    mark("cd track 2 500Hz start");
    check("  play cd from 2 to 3 notify", mci("play cd from 2 to 3 notify") == 0);
    pump(1500);
    mci("status cd position");
    u32 p1 = frame_of(mret);
    BOOL in2 = mret[0] == '0' && mret[1] == '2';
    check("  playing, in track 2, position advancing past 1 s",
          mci_is("status cd mode", "playing") && in2 && p1 >= 60 && p1 < 200 &&
          mci_is("status cd current track", "2"));
    check("  MM_MCINOTIFY successful at the end of track 2", wait_notify(1, 9000) && notify_code == MCI_NOTIFY_SUCCESSFUL);
    check("  stopped afterwards", mci_is("status cd mode", "stopped"));

    /* MCI commands */
    MCI_OPEN_PARMSA op;
    memset(&op, 0, sizeof op);
    op.lpstrDeviceType = (LPCSTR)(UINT_PTR)MCI_DEVTYPE_CD_AUDIO;
    op.lpstrElementName = "F:";
    MCIERROR e = mciSendCommandA(0, MCI_OPEN, MCI_OPEN_TYPE | MCI_OPEN_TYPE_ID | MCI_OPEN_ELEMENT | MCI_OPEN_SHAREABLE,
                                 (DWORD_PTR)&op);
    if (!check("mciSendCommand MCI_OPEN cdaudio by type id, element F:", e == 0))
        return;
    MCIDEVICEID id = op.wDeviceID;
    MCI_SET_PARMS setp = { 0, MCI_FORMAT_MSF, 0 };
    mciSendCommandA(id, MCI_SET, MCI_SET_TIME_FORMAT, (DWORD_PTR)&setp);
    MCI_STATUS_PARMS st;
    memset(&st, 0, sizeof st);
    st.dwItem = MCI_STATUS_POSITION;
    st.dwTrack = 3;
    e = mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM | MCI_TRACK, (DWORD_PTR)&st);
    DWORD from = st.dwReturn;
    check("  MCI_STATUS position track 3 (MSF)", e == 0 && MCI_MSF_MINUTE(from) * 4500 + MCI_MSF_SECOND(from) * 75 +
                                                          MCI_MSF_FRAME(from) == t3 + 150);
    MCI_PLAY_PARMS pp = { 0, from, 0 };
    mark("cd track 3 750Hz start");
    e = mciSendCommandA(id, MCI_PLAY, MCI_FROM, (DWORD_PTR)&pp);
    check("  MCI_PLAY from track 3 to the end", e == 0);
    Sleep(1200);
    st.dwItem = MCI_STATUS_POSITION;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    DWORD a = st.dwReturn;
    Sleep(400);
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    DWORD b = st.dwReturn;
    u32 fa = MCI_MSF_MINUTE(a) * 4500 + MCI_MSF_SECOND(a) * 75 + MCI_MSF_FRAME(a);
    u32 fb = MCI_MSF_MINUTE(b) * 4500 + MCI_MSF_SECOND(b) * 75 + MCI_MSF_FRAME(b);
    say("cdtest: position %u then %u (track 3 starts at %u)", fa, fb, t3 + 150);
    check("  position advances by about 400 ms", fb > fa && fb - fa >= 20 && fb - fa <= 60 && fa > t3 + 150);
    MCI_GENERIC_PARMS g = { 0 };
    check("  MCI_PAUSE", mciSendCommandA(id, MCI_PAUSE, 0, (DWORD_PTR)&g) == 0);
    st.dwItem = MCI_STATUS_MODE;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    BOOL paused = st.dwReturn == MCI_MODE_PAUSE;
    st.dwItem = MCI_STATUS_POSITION;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    a = st.dwReturn;
    Sleep(400);
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    check("  paused: mode pause, position still", paused && st.dwReturn == a);
    check("  MCI_RESUME", mciSendCommandA(id, MCI_RESUME, 0, (DWORD_PTR)&g) == 0);
    Sleep(300);
    st.dwItem = MCI_STATUS_MODE;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    check("  playing again", st.dwReturn == MCI_MODE_PLAY);
    mark("cd stop");
    check("  MCI_STOP", mciSendCommandA(id, MCI_STOP, 0, (DWORD_PTR)&g) == 0);
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    check("  stopped", st.dwReturn == MCI_MODE_STOP);
    mciSendCommandA(id, MCI_CLOSE, 0, (DWORD_PTR)&g);

    /* media not present: open the virtual tray under an open file */
    HANDLE h = CreateFileA("F:\\README.TXT", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    char buf[64];
    DWORD got = 0;
    check("open F:\\README.TXT", h != INVALID_HANDLE_VALUE && ReadFile(h, buf, 10, &got, NULL) && got == 10);
    check("set cd door open", mci("set cd door open") == 0);
    check("  status mode open, media present false",
          mci_is("status cd mode", "open") && mci_is("status cd media present", "false"));
    char lbl[64];
    BOOL vi = GetVolumeInformationA("F:\\", lbl, sizeof lbl, NULL, NULL, NULL, NULL, 0);
    check("  GetVolumeInformation: ERROR_NOT_READY", !vi && GetLastError() == ERROR_NOT_READY);
    WIN32_FIND_DATAA fd;
    HANDLE fh = FindFirstFileA("F:\\*", &fd);
    check("  FindFirstFile: ERROR_NOT_READY", fh == INVALID_HANDLE_VALUE && GetLastError() == ERROR_NOT_READY);
    BOOL rd = ReadFile(h, buf, 10, &got, NULL);
    check("  read on the open file fails with ERROR_NOT_READY", !rd && GetLastError() == ERROR_NOT_READY);
    check("  CreateFile: ERROR_NOT_READY",
          CreateFileA("F:\\README.TXT", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL) == INVALID_HANDLE_VALUE &&
          GetLastError() == ERROR_NOT_READY);
    check("  play: device not ready", mci("play cd from 2") == MCIERR_DEVICE_NOT_READY);
    check("  still DRIVE_CDROM", GetDriveTypeA("F:\\") == DRIVE_CDROM);
    check("set cd door closed", mci("set cd door closed") == 0 && wait_ready('F', 3000));
    rd = ReadFile(h, buf, 10, &got, NULL);
    check("  the same disc is back: the open file reads again", rd && got == 10);
    CloseHandle(h);
    mci("close cd");

    /* one file per track */
    r = SYSCALL(SYS_CD_MOUNT, (u32) "D:\\CDTEST\\SPLIT.CUE", 'L');
    if (check("mount SPLIT.CUE (a file per track, PREGAP) at L:", r == 'L')) {
        check("  TOC", toc_matches('L', "SPLIT"));
        check("  track 3 tone", tone_in('L', audio_rows[5].start + 75));
        verify_manifest("D:\\CDTEST\\SMALL.TXT", 'L', "L:", FALSE);
        check("  unmount L:", !SYSERR(SYSCALL(SYS_CD_UNMOUNT, 'L')) && GetDriveTypeA("L:\\") == DRIVE_NO_ROOT_DIR);
    }
    check("unmount F:", !SYSERR(SYSCALL(SYS_CD_UNMOUNT, 'F')) && GetDriveTypeA("F:\\") == DRIVE_NO_ROOT_DIR);
}

static void test_virtual_iso(void)
{
    u32 r = SYSCALL(SYS_CD_MOUNT, (u32) "D:\\CDTEST\\RR.ISO", 0);
    if (check("mount a Rock Ridge .iso (no Joliet)", !SYSERR(r))) {
        char l = (char)r;
        wait_ready(l, 3000);
        struct inf_cdinfo ci;
        memset(&ci, 0, sizeof ci);
        ci.size = sizeof ci;
        SYSCALL(SYS_CD_INFO, (u32)l, (u32)&ci);
        check("  Rock Ridge detected", (ci.flags & CDI_ROCKRIDGE) && !(ci.flags & CDI_JOLIET));
        verify_manifest("D:\\CDTEST\\RR.TXT", l, "Rock Ridge", FALSE);
        SYSCALL(SYS_CD_UNMOUNT, (u32)l);
    }
    r = SYSCALL(SYS_CD_MOUNT, (u32) "D:\\CDTEST\\DATA.ISO", 0);
    if (check("mount the test .iso from D:", !SYSERR(r))) {
        char l = (char)r;
        wait_ready(l, 3000);
        verify_manifest("D:\\CDTEST\\MANIFEST.TXT", l, "DATA.ISO", FALSE);
        char p[32];
        rtl_snprintf(p, sizeof p, "%c:\\BIG\\MOVIE.AVI", l);
        HANDLE h = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        check("  unmount with a file open", !SYSERR(SYSCALL(SYS_CD_UNMOUNT, (u32)l)));
        static char buf[4096];
        DWORD got;
        BOOL rd = ReadFile(h, buf, sizeof buf, &got, NULL);
        check("  the open file then fails cleanly", !rd && GetLastError() == ERROR_NOT_READY);
        CloseHandle(h);
        rtl_snprintf(p, sizeof p, "%c:\\", l);
        check("  the letter is gone", GetDriveTypeA(p) == DRIVE_NO_ROOT_DIR);
    }
    r = SYSCALL(SYS_CD_MOUNT, (u32) "D:\\CDTEST\\NOSUCH.ISO", 0);
    check("mounting a missing image fails", SYSERR(r) && -(int)r == ERROR_FILE_NOT_FOUND);
    r = SYSCALL(SYS_CD_MOUNT, (u32) "D:\\CDTEST\\AUDIO.TXT", 0);
    check("mounting a text file fails", SYSERR(r));
}

static DWORD run(const char *cmdline)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    char cl[MAX_PATH];
    lstrcpynA(cl, cmdline, sizeof cl);
    if (!CreateProcessA(NULL, cl, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return 0xFFFFFFFF;
    DWORD code = 0xFFFFFFFE;
    if (WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0)
        GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code;
}

static void test_isomount(void)
{
    DWORD c = run("C:\\INFINITY\\COMMAND\\ISOMOUNT.EXE D:\\CDTEST\\RR.ISO M:");
    check("ISOMOUNT D:\\CDTEST\\RR.ISO M:", c == 0 && GetDriveTypeA("M:\\") == DRIVE_CDROM && wait_ready('M', 3000));
    c = run("C:\\INFINITY\\COMMAND\\ISOMOUNT.EXE");
    check("ISOMOUNT (list)", c == 0);
    c = run("C:\\INFINITY\\COMMAND\\ISOMOUNT.EXE /U M:");
    check("ISOMOUNT /U M:", c == 0 && GetDriveTypeA("M:\\") == DRIVE_NO_ROOT_DIR);
    c = run("C:\\INFINITY\\COMMAND\\ISOMOUNT.EXE /U E:");
    check("ISOMOUNT /U of the real drive refused", c == 1 && GetDriveTypeA("E:\\") == DRIVE_CDROM);
}

static void test_host_eject(void)
{
    HANDLE h = CreateFileA("E:\\BIG\\MOVIE.AVI", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    static char buf[65536];
    DWORD got = 0;
    check("host eject: file open and read", h != INVALID_HANDLE_VALUE && ReadFile(h, buf, sizeof buf, &got, NULL) &&
                                           got == sizeof buf);
    u32 crc0 = crc32(0, buf, got);
    say("cdtest: waiting for eject");
    DWORD t0 = GetTickCount();
    BOOL failed = FALSE;
    DWORD err = 0;
    while (GetTickCount() - t0 < 30000) {
        SetFilePointer(h, 0, NULL, FILE_BEGIN);
        if (!ReadFile(h, buf, sizeof buf, &got, NULL)) {
            failed = TRUE;
            err = GetLastError();
            break;
        }
        Sleep(50);
    }
    say("cdtest: read after eject: error %u after %u ms", err, GetTickCount() - t0);
    check("  reads fail with ERROR_NOT_READY once the disc is gone", failed && err == ERROR_NOT_READY);
    check("  GetVolumeInformation: ERROR_NOT_READY",
          !GetVolumeInformationA("E:\\", NULL, 0, NULL, NULL, NULL, NULL, 0) && GetLastError() == ERROR_NOT_READY);
    check("  drive E: stays, DRIVE_CDROM", GetDriveTypeA("E:\\") == DRIVE_CDROM);
    say("cdtest: waiting for insert");
    check("  disc back within 30 s", wait_ready('E', 30000));
    SetFilePointer(h, 0, NULL, FILE_BEGIN);
    BOOL rd = ReadFile(h, buf, sizeof buf, &got, NULL);
    check("  the same disc: the open file reads the same data again", rd && got == sizeof buf && crc32(0, buf, got) == crc0);
    CloseHandle(h);
    verify_manifest("D:\\CDTEST\\MANIFEST.TXT", 'E', "E: after reinsertion", FALSE);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    say("cdtest: starting");
    crc_init();
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.lpszClassName = "CDTestNotify";
    RegisterClassA(&wc);
    win = CreateWindowA("CDTestNotify", "cdtest", 0, 0, 0, 10, 10, NULL, NULL, inst, NULL);
    char *cfg = slurp("C:\\INFINITY\\CDTEST.CFG", NULL);
    BOOL host_eject = cfg && cfg[0] == 'e';
    test_atapi();
    test_virtual_audio();
    test_virtual_iso();
    test_isomount();
    if (host_eject && cd_letter)
        test_host_eject();
    say("cdtest: finished, %d checks, %d failures", checks, failures);
    return failures;
}
