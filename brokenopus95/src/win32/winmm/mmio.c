/*
 * Multimedia file I/O (mmio*): buffered or unbuffered access through an
 * I/O procedure (the built-in DOS file and memory procedures, or ones the
 * application installs), and RIFF chunk navigation.
 *
 * Buffer model: pchBuffer..pchEndRead holds file bytes starting at file
 * offset lBufOffset; pchNext is the current position; pchEndWrite is the end
 * of the buffer. MMIO_DIRTY means the valid part must be written back. A
 * memory file is a file that is entirely its buffer.
 */
#include "winmm.h"

typedef struct MMIO {
    MMIOINFO info;
    BOOL own_buffer;
    BOOL memfile;
} MMIO;

#define MAX_PROCS 16
static struct { FOURCC fcc; LPMMIOPROC proc; } procs[MAX_PROCS];

static MMIO *get(HMMIO h) { return h ? (MMIO *)h : NULL; }

static LRESULT ioproc(MMIO *m, UINT msg, LPARAM a, LPARAM b)
{
    return m->info.pIOProc((LPSTR)&m->info, msg, a, b);
}

/* ------------------------------------------------------------------ built-in I/O procedures */
static LRESULT CALLBACK dos_proc(LPSTR p, UINT msg, LPARAM a, LPARAM b)
{
    MMIOINFO *mi = (MMIOINFO *)p;
    HANDLE f = (HANDLE)mi->adwInfo[0];
    DWORD n = 0;
    switch (msg) {
    case MMIOM_OPEN: {
        DWORD mode = mi->dwFlags & 3;
        DWORD acc = mode == MMIO_WRITE ? GENERIC_WRITE : mode == MMIO_READWRITE ? GENERIC_READ | GENERIC_WRITE
                                                                                   : GENERIC_READ;
        DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
        DWORD sh = mi->dwFlags & 0x70;
        if (sh == MMIO_EXCLUSIVE)
            share = 0;
        else if (sh == MMIO_DENYWRITE)
            share = FILE_SHARE_READ;
        else if (sh == MMIO_DENYREAD)
            share = FILE_SHARE_WRITE;
        DWORD disp = (mi->dwFlags & MMIO_CREATE) ? CREATE_ALWAYS : OPEN_EXISTING;
        f = CreateFileA((LPCSTR)a, acc, share, NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE)
            return GetLastError() == ERROR_FILE_NOT_FOUND ? MMIOERR_FILENOTFOUND : MMIOERR_CANNOTOPEN;
        mi->adwInfo[0] = (DWORD)f;
        mi->lDiskOffset = 0;
        return 0;
    }
    case MMIOM_CLOSE:
        if (!(b & MMIO_FHOPEN))
            CloseHandle(f);
        return 0;
    case MMIOM_READ:
        if (!ReadFile(f, (void *)a, (DWORD)b, &n, NULL))
            return -1;
        mi->lDiskOffset += n;
        return n;
    case MMIOM_WRITE:
    case MMIOM_WRITEFLUSH:
        if (!WriteFile(f, (const void *)a, (DWORD)b, &n, NULL))
            return -1;
        mi->lDiskOffset += n;
        return n;
    case MMIOM_SEEK: {
        DWORD r = SetFilePointer(f, (LONG)a, NULL, (DWORD)b);
        if (r == INVALID_SET_FILE_POINTER)
            return -1;
        mi->lDiskOffset = r;
        return r;
    }
    case MMIOM_RENAME:
        return MoveFileA((LPCSTR)a, (LPCSTR)b) ? 0 : MMIOERR_FILENOTFOUND;
    }
    return MMSYSERR_NOTSUPPORTED;
}

/* a memory file lives entirely in its buffer: the "disk" behind it is empty */
static LRESULT CALLBACK mem_proc(LPSTR p, UINT msg, LPARAM a, LPARAM b)
{
    MMIOINFO *mi = (MMIOINFO *)p;
    switch (msg) {
    case MMIOM_OPEN:
    case MMIOM_CLOSE:
        return 0;
    case MMIOM_READ:
    case MMIOM_WRITE:
    case MMIOM_WRITEFLUSH:
        return 0;
    case MMIOM_SEEK:
        mi->lDiskOffset = (LONG)a;
        return a;
    }
    return MMSYSERR_NOTSUPPORTED;
}

static LPMMIOPROC find_proc(FOURCC fcc)
{
    if (fcc == FOURCC_DOS)
        return dos_proc;
    if (fcc == FOURCC_MEM)
        return mem_proc;
    for (int i = 0; i < MAX_PROCS; i++)
        if (procs[i].fcc == fcc && procs[i].proc)
            return procs[i].proc;
    return NULL;
}

FOURCC WINAPI mmioStringToFOURCCA(LPCSTR s, UINT flags)
{
    char c[4] = { ' ', ' ', ' ', ' ' };
    for (int i = 0; i < 4 && s && s[i]; i++) {
        char ch = s[i];
        if ((flags & MMIO_TOUPPER) && ch >= 'a' && ch <= 'z')
            ch -= 32;
        c[i] = ch;
    }
    return mmioFOURCC(c[0], c[1], c[2], c[3]);
}

FOURCC WINAPI mmioStringToFOURCCW(LPCWSTR s, UINT flags)
{
    char a[8];
    mm_w2a(s, a, sizeof a);
    return mmioStringToFOURCCA(a, flags);
}

LPMMIOPROC WINAPI mmioInstallIOProcA(FOURCC fcc, LPMMIOPROC proc, DWORD flags)
{
    LPMMIOPROC r = NULL;
    mm_lock();
    if (flags & MMIO_INSTALLPROC) {
        for (int i = 0; i < MAX_PROCS; i++)
            if (!procs[i].proc) {
                procs[i].fcc = fcc;
                procs[i].proc = proc;
                r = proc;
                break;
            }
    } else if (flags & MMIO_REMOVEPROC) {
        for (int i = 0; i < MAX_PROCS; i++)
            if (procs[i].fcc == fcc && procs[i].proc && (!proc || procs[i].proc == proc)) {
                r = procs[i].proc;
                procs[i].proc = NULL;
                procs[i].fcc = 0;
                break;
            }
    } else {
        r = find_proc(fcc);
    }
    mm_unlock();
    return r;
}

LPMMIOPROC WINAPI mmioInstallIOProcW(FOURCC fcc, LPMMIOPROC proc, DWORD flags)
{
    return mmioInstallIOProcA(fcc, proc, flags);
}

/* ------------------------------------------------------------------ buffer management */
static inline BOOL buffered(MMIO *m) { return m->info.pchBuffer != NULL; }
static inline LONG position(MMIO *m)
{
    return buffered(m) ? m->info.lBufOffset + (LONG)(m->info.pchNext - m->info.pchBuffer) : m->info.lDiskOffset;
}

static MMRESULT flush(MMIO *m)
{
    MMIOINFO *i = &m->info;
    if (!buffered(m) || !(i->dwFlags & MMIO_DIRTY) || m->memfile) {
        i->dwFlags &= ~MMIO_DIRTY;
        return MMSYSERR_NOERROR;
    }
    LONG n = (LONG)(i->pchEndRead - i->pchBuffer);
    if (n > 0) {
        if (i->lDiskOffset != i->lBufOffset && ioproc(m, MMIOM_SEEK, i->lBufOffset, SEEK_SET) < 0)
            return MMIOERR_CANNOTSEEK;
        if (ioproc(m, MMIOM_WRITEFLUSH, (LPARAM)i->pchBuffer, n) != n)
            return MMIOERR_CANNOTWRITE;
    }
    i->dwFlags &= ~MMIO_DIRTY;
    return MMSYSERR_NOERROR;
}

/* start an empty buffer at `pos` */
static void rebase(MMIO *m, LONG pos)
{
    m->info.lBufOffset = pos;
    m->info.pchNext = m->info.pchEndRead = m->info.pchBuffer;
}

static LONG fill(MMIO *m, LONG pos)
{
    MMIOINFO *i = &m->info;
    rebase(m, pos);
    if (i->lDiskOffset != pos && ioproc(m, MMIOM_SEEK, pos, SEEK_SET) < 0)
        return -1;
    LONG got = (LONG)ioproc(m, MMIOM_READ, (LPARAM)i->pchBuffer, i->cchBuffer);
    if (got > 0)
        i->pchEndRead = i->pchBuffer + got;
    return got;
}

static BOOL grow_memfile(MMIO *m, LONG need)
{
    MMIOINFO *i = &m->info;
    if (!m->own_buffer || !i->adwInfo[0])
        return FALSE;
    LONG inc = MAX((LONG)i->adwInfo[0], need);
    LONG next = (LONG)(i->pchNext - i->pchBuffer), end = (LONG)(i->pchEndRead - i->pchBuffer);
    char *nb = mm_realloc(i->pchBuffer, i->cchBuffer + inc);
    if (!nb)
        return FALSE;
    i->pchBuffer = nb;
    i->cchBuffer += inc;
    i->pchNext = nb + next;
    i->pchEndRead = nb + end;
    i->pchEndWrite = nb + i->cchBuffer;
    return TRUE;
}

/* ------------------------------------------------------------------ open / close */
HMMIO WINAPI mmioOpenA(LPSTR name, LPMMIOINFO in, DWORD flags)
{
    if (flags & MMIO_PARSE) {
        if (!name)
            return NULL;
        char full[MAX_PATH];
        char *part;
        if (!GetFullPathNameA(name, sizeof full, full, &part))
            return NULL;
        mm_strlcpy(name, full, 128);
        return (HMMIO)TRUE;
    }
    MMIOINFO local;
    memset(&local, 0, sizeof local);
    if (in)
        local = *in;
    LPMMIOPROC proc = local.pIOProc;
    FOURCC fcc = local.fccIOProc;
    if (!proc && fcc)
        proc = find_proc(fcc);
    else if (!proc && name) {
        /* "FILE.EXT+element": the extension names the I/O procedure */
        char *plus = NULL;
        for (char *p = name; *p; p++)
            if (*p == '+')
                plus = p;
        if (plus) {
            char *dot = plus;
            while (dot > name && *dot != '.')
                dot--;
            if (*dot == '.') {
                char ext[5] = { 0 };
                for (int k = 0; k < 4 && dot + 1 + k < plus; k++)
                    ext[k] = dot[1 + k];
                fcc = mmioStringToFOURCCA(ext, MMIO_TOUPPER);
                proc = find_proc(fcc);
            }
        }
    }
    if (!proc) {
        if (fcc && fcc != FOURCC_DOS) {
            if (in)
                in->wErrorRet = MMIOERR_INVALIDFILE;
            return NULL;
        }
        proc = dos_proc;
        fcc = FOURCC_DOS;
    }
    if (proc == dos_proc) {
        if (flags & MMIO_EXIST)
            return name && GetFileAttributesA(name) != INVALID_FILE_ATTRIBUTES ? (HMMIO)TRUE : NULL;
        if (flags & MMIO_DELETE)
            return name && DeleteFileA(name) ? (HMMIO)TRUE : NULL;
        if (!name) {
            if (in)
                in->wErrorRet = MMIOERR_FILENOTFOUND;
            return NULL;
        }
    }
    MMIO *m = mm_alloc(sizeof *m);
    if (!m) {
        if (in)
            in->wErrorRet = MMIOERR_OUTOFMEMORY;
        return NULL;
    }
    MMIOINFO *i = &m->info;
    *i = local;
    i->dwFlags = flags & ~MMIO_DIRTY;
    i->pIOProc = proc;
    i->fccIOProc = fcc;
    i->hmmio = (HMMIO)m;
    i->lDiskOffset = 0;
    i->wErrorRet = 0;
    if (proc == mem_proc) {
        m->memfile = TRUE;
        if (!i->pchBuffer) {
            LONG n = i->cchBuffer ? i->cchBuffer : (LONG)(i->adwInfo[0] ? i->adwInfo[0] : MMIO_DEFAULTBUFFER);
            i->pchBuffer = mm_alloc(n);
            i->cchBuffer = n;
            m->own_buffer = TRUE;
            if (!i->pchBuffer) {
                mm_free(m);
                if (in)
                    in->wErrorRet = MMIOERR_OUTOFMEMORY;
                return NULL;
            }
        }
        i->lBufOffset = 0;
        i->pchNext = i->pchBuffer;
        i->pchEndRead = i->pchBuffer + ((flags & MMIO_CREATE) || m->own_buffer ? 0 : i->cchBuffer);
        i->pchEndWrite = i->pchBuffer + i->cchBuffer;
    } else if ((flags & MMIO_ALLOCBUF) || i->pchBuffer) {
        if (!i->pchBuffer) {
            if (!i->cchBuffer)
                i->cchBuffer = MMIO_DEFAULTBUFFER;
            i->pchBuffer = mm_alloc(i->cchBuffer);
            m->own_buffer = TRUE;
        }
        if (i->pchBuffer) {
            i->pchEndWrite = i->pchBuffer + i->cchBuffer;
            rebase(m, 0);
        }
    } else {
        i->pchBuffer = i->pchNext = i->pchEndRead = i->pchEndWrite = NULL;
        i->cchBuffer = 0;
    }
    LRESULT r = ioproc(m, MMIOM_OPEN, (LPARAM)name, 0);
    if (r) {
        if (m->own_buffer)
            mm_free(i->pchBuffer);
        mm_free(m);
        if (in)
            in->wErrorRet = (UINT)r;
        return NULL;
    }
    if (in) {
        in->wErrorRet = 0;
        in->hmmio = (HMMIO)m;
    }
    return (HMMIO)m;
}

HMMIO WINAPI mmioOpenW(LPWSTR name, LPMMIOINFO in, DWORD flags)
{
    char a[MAX_PATH];
    if (!name)
        return mmioOpenA(NULL, in, flags);
    mm_w2a(name, a, sizeof a);
    HMMIO h = mmioOpenA(a, in, flags);
    if (flags & MMIO_PARSE && h)
        mm_a2w(a, name, 128);
    return h;
}

MMRESULT WINAPI mmioClose(HMMIO h, UINT flags)
{
    MMIO *m = get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    MMRESULT r = flush(m);
    LRESULT c = ioproc(m, MMIOM_CLOSE, 0, flags);
    if (m->own_buffer)
        mm_free(m->info.pchBuffer);
    mm_free(m);
    return r ? r : (MMRESULT)c;
}

/* ------------------------------------------------------------------ data */
LONG WINAPI mmioRead(HMMIO h, HPSTR dst, LONG n)
{
    MMIO *m = get(h);
    if (!m || n < 0)
        return -1;
    MMIOINFO *i = &m->info;
    if (!buffered(m))
        return (LONG)ioproc(m, MMIOM_READ, (LPARAM)dst, n);
    LONG total = 0;
    while (n > 0) {
        LONG avail = (LONG)(i->pchEndRead - i->pchNext);
        if (avail > 0) {
            LONG k = MIN(avail, n);
            memcpy(dst + total, i->pchNext, k);
            i->pchNext += k;
            total += k;
            n -= k;
            continue;
        }
        if (m->memfile)
            break;
        LONG pos = position(m);
        if (flush(m))
            return total ? total : -1;
        if (n >= i->cchBuffer) {        /* large read: go around the buffer */
            rebase(m, pos);
            if (i->lDiskOffset != pos && ioproc(m, MMIOM_SEEK, pos, SEEK_SET) < 0)
                return total ? total : -1;
            LONG got = (LONG)ioproc(m, MMIOM_READ, (LPARAM)(dst + total), n);
            if (got > 0) {
                total += got;
                rebase(m, pos + got);
            }
            break;
        }
        LONG got = fill(m, pos);
        if (got <= 0)
            break;
    }
    return total;
}

LONG WINAPI mmioWrite(HMMIO h, const char _huge *src, LONG n)
{
    MMIO *m = get(h);
    if (!m || n < 0)
        return -1;
    MMIOINFO *i = &m->info;
    if (!buffered(m))
        return (LONG)ioproc(m, MMIOM_WRITE, (LPARAM)src, n);
    LONG total = 0;
    while (n > 0) {
        LONG room = (LONG)(i->pchEndWrite - i->pchNext);
        if (room > 0) {
            LONG k = MIN(room, n);
            memcpy(i->pchNext, src + total, k);
            i->pchNext += k;
            if (i->pchNext > i->pchEndRead)
                i->pchEndRead = i->pchNext;
            i->dwFlags |= MMIO_DIRTY;
            total += k;
            n -= k;
            continue;
        }
        if (m->memfile) {
            if (!grow_memfile(m, n))
                break;
            continue;
        }
        LONG pos = position(m);
        if (flush(m))
            break;
        rebase(m, pos);
    }
    return total;
}

LONG WINAPI mmioSeek(HMMIO h, LONG off, int origin)
{
    MMIO *m = get(h);
    if (!m)
        return -1;
    MMIOINFO *i = &m->info;
    LONG target;
    switch (origin) {
    case SEEK_SET:
        target = off;
        break;
    case SEEK_CUR:
        target = position(m) + off;
        break;
    case SEEK_END: {
        LONG size;
        if (m->memfile) {
            size = (LONG)(i->pchEndRead - i->pchBuffer);
        } else {
            if (flush(m))
                return -1;
            LONG keep = position(m);
            size = (LONG)ioproc(m, MMIOM_SEEK, 0, SEEK_END);
            if (size < 0)
                return -1;
            if (buffered(m))
                size = MAX(size, i->lBufOffset + (LONG)(i->pchEndRead - i->pchBuffer));
            if (!buffered(m))
                ioproc(m, MMIOM_SEEK, keep, SEEK_SET);
        }
        target = size + off;
        break;
    }
    default:
        return -1;
    }
    if (target < 0)
        return -1;
    if (!buffered(m))
        return (LONG)ioproc(m, MMIOM_SEEK, target, SEEK_SET);
    if (m->memfile) {
        if (target > i->cchBuffer)
            return -1;
        i->pchNext = i->pchBuffer + target;
        return target;
    }
    if (target >= i->lBufOffset && target <= i->lBufOffset + (LONG)(i->pchEndRead - i->pchBuffer)) {
        i->pchNext = i->pchBuffer + (target - i->lBufOffset);
        return target;
    }
    if (flush(m))
        return -1;
    rebase(m, target);
    if (ioproc(m, MMIOM_SEEK, target, SEEK_SET) < 0)
        return -1;
    return target;
}

MMRESULT WINAPI mmioGetInfo(HMMIO h, LPMMIOINFO out, UINT flags)
{
    MMIO *m = get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    if (!out)
        return MMSYSERR_INVALPARAM;
    *out = m->info;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mmioSetInfo(HMMIO h, LPCMMIOINFO in, UINT flags)
{
    MMIO *m = get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    if (!in)
        return MMSYSERR_INVALPARAM;
    MMIOINFO *i = &m->info;
    if (buffered(m) && in->pchNext >= i->pchBuffer && in->pchNext <= i->pchEndWrite) {
        i->pchNext = in->pchNext;
        if (in->pchEndRead > i->pchEndRead && in->pchEndRead <= i->pchEndWrite)
            i->pchEndRead = in->pchEndRead;
        if ((in->dwFlags & MMIO_DIRTY) && i->pchNext > i->pchEndRead)
            i->pchEndRead = i->pchNext;
    }
    i->dwFlags |= in->dwFlags & MMIO_DIRTY;
    memcpy(i->adwInfo, in->adwInfo, sizeof i->adwInfo);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mmioSetBuffer(HMMIO h, LPSTR buf, LONG n, UINT flags)
{
    MMIO *m = get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    if (m->memfile)
        return MMIOERR_CANNOTEXPAND;
    MMIOINFO *i = &m->info;
    LONG pos = position(m);
    if (flush(m))
        return MMIOERR_CANNOTWRITE;
    if (m->own_buffer)
        mm_free(i->pchBuffer);
    m->own_buffer = FALSE;
    i->pchBuffer = NULL;
    i->cchBuffer = 0;
    if (n > 0) {
        if (!buf) {
            buf = mm_alloc(n);
            if (!buf)
                return MMIOERR_OUTOFMEMORY;
            m->own_buffer = TRUE;
        }
        i->pchBuffer = buf;
        i->cchBuffer = n;
        i->pchEndWrite = buf + n;
        rebase(m, pos);
        i->dwFlags |= MMIO_ALLOCBUF & (m->own_buffer ? MMIO_ALLOCBUF : 0);
    } else {
        i->pchNext = i->pchEndRead = i->pchEndWrite = NULL;
        if (i->lDiskOffset != pos)
            ioproc(m, MMIOM_SEEK, pos, SEEK_SET);
    }
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mmioFlush(HMMIO h, UINT flags)
{
    MMIO *m = get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    LONG pos = position(m);
    MMRESULT r = flush(m);
    if (!r && (flags & MMIO_EMPTYBUF) && buffered(m) && !m->memfile)
        rebase(m, pos);
    return r;
}

MMRESULT WINAPI mmioAdvance(HMMIO h, LPMMIOINFO info, UINT flags)
{
    MMIO *m = get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    if (!buffered(m))
        return MMIOERR_UNBUFFERED;
    if (info)
        mmioSetInfo(h, info, 0);
    MMIOINFO *i = &m->info;
    LONG pos = position(m);
    if (m->memfile) {
        if (flags == MMIO_WRITE && i->pchNext >= i->pchEndWrite && !grow_memfile(m, i->cchBuffer))
            return MMIOERR_CANNOTEXPAND;
    } else if (flags == MMIO_WRITE) {
        if (flush(m))
            return MMIOERR_CANNOTWRITE;
        rebase(m, pos);
    } else {
        if (flush(m))
            return MMIOERR_CANNOTWRITE;
        if (fill(m, pos) < 0)
            return MMIOERR_CANNOTREAD;
    }
    if (info)
        *info = m->info;
    return MMSYSERR_NOERROR;
}

LRESULT WINAPI mmioSendMessage(HMMIO h, UINT msg, LPARAM a, LPARAM b)
{
    MMIO *m = get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    if (msg < MMIOM_USER)
        return MMSYSERR_INVALPARAM;
    return ioproc(m, msg, a, b);
}

MMRESULT WINAPI mmioRenameA(LPCSTR from, LPCSTR to, LPCMMIOINFO info, DWORD flags)
{
    if (!from || !to)
        return MMSYSERR_INVALPARAM;
    LPMMIOPROC proc = NULL;
    if (info)
        proc = info->pIOProc ? info->pIOProc : info->fccIOProc ? find_proc(info->fccIOProc) : NULL;
    if (proc && proc != dos_proc) {
        MMIOINFO tmp = *info;
        return (MMRESULT)proc((LPSTR)&tmp, MMIOM_RENAME, (LPARAM)from, (LPARAM)to);
    }
    return MoveFileA(from, to) ? MMSYSERR_NOERROR : MMIOERR_FILENOTFOUND;
}

MMRESULT WINAPI mmioRenameW(LPCWSTR from, LPCWSTR to, LPCMMIOINFO info, DWORD flags)
{
    char a[MAX_PATH], b[MAX_PATH];
    mm_w2a(from, a, sizeof a);
    mm_w2a(to, b, sizeof b);
    return mmioRenameA(from ? a : NULL, to ? b : NULL, info, flags);
}

/* ------------------------------------------------------------------ RIFF chunks */
MMRESULT WINAPI mmioDescend(HMMIO h, LPMMCKINFO ck, const MMCKINFO *parent, UINT flags)
{
    if (!get(h) || !ck)
        return MMSYSERR_INVALPARAM;
    DWORD limit = parent ? parent->dwDataOffset + parent->cksize : 0xFFFFFFFF;
    FOURCC want_id = ck->ckid, want_type = ck->fccType;
    for (;;) {
        LONG pos = mmioSeek(h, 0, SEEK_CUR);
        if (pos < 0 || (DWORD)pos + 8 > limit)
            return MMIOERR_CHUNKNOTFOUND;
        DWORD hdr[2];
        if (mmioRead(h, (HPSTR)hdr, 8) != 8)
            return MMIOERR_CHUNKNOTFOUND;
        MMCKINFO c;
        c.ckid = hdr[0];
        c.cksize = hdr[1];
        c.fccType = 0;
        c.dwDataOffset = pos + 8;
        c.dwFlags = 0;
        BOOL list = c.ckid == FOURCC_RIFF || c.ckid == FOURCC_LIST;
        if (list && mmioRead(h, (HPSTR)&c.fccType, 4) != 4)
            return MMIOERR_CHUNKNOTFOUND;
        BOOL match;
        if (flags & MMIO_FINDCHUNK)
            match = c.ckid == want_id;
        else if (flags & MMIO_FINDRIFF)
            match = c.ckid == FOURCC_RIFF && (!want_type || c.fccType == want_type);
        else if (flags & MMIO_FINDLIST)
            match = c.ckid == FOURCC_LIST && (!want_type || c.fccType == want_type);
        else
            match = TRUE;
        if (match) {
            *ck = c;
            return MMSYSERR_NOERROR;
        }
        DWORD next = c.dwDataOffset + c.cksize + (c.cksize & 1);
        if (next <= (DWORD)pos || mmioSeek(h, next, SEEK_SET) < 0)
            return MMIOERR_CHUNKNOTFOUND;
    }
}

MMRESULT WINAPI mmioAscend(HMMIO h, LPMMCKINFO ck, UINT flags)
{
    if (!get(h) || !ck)
        return MMSYSERR_INVALPARAM;
    if (ck->dwFlags & MMIO_DIRTY) {
        LONG end = mmioSeek(h, 0, SEEK_CUR);
        if (end < 0)
            return MMIOERR_CANNOTSEEK;
        DWORD size = end - ck->dwDataOffset;
        if (size != ck->cksize) {
            if (mmioSeek(h, ck->dwDataOffset - 4, SEEK_SET) < 0 || mmioWrite(h, (const char *)&size, 4) != 4)
                return MMIOERR_CANNOTWRITE;
            ck->cksize = size;
        }
        if (size & 1) {
            char pad = 0;
            if (mmioSeek(h, ck->dwDataOffset + size, SEEK_SET) < 0 || mmioWrite(h, &pad, 1) != 1)
                return MMIOERR_CANNOTWRITE;
        }
        ck->dwFlags &= ~MMIO_DIRTY;
    }
    if (mmioSeek(h, ck->dwDataOffset + ck->cksize + (ck->cksize & 1), SEEK_SET) < 0)
        return MMIOERR_CANNOTSEEK;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mmioCreateChunk(HMMIO h, LPMMCKINFO ck, UINT flags)
{
    if (!get(h) || !ck)
        return MMSYSERR_INVALPARAM;
    LONG pos = mmioSeek(h, 0, SEEK_CUR);
    if (pos < 0)
        return MMIOERR_CANNOTSEEK;
    if (flags & MMIO_CREATERIFF)
        ck->ckid = FOURCC_RIFF;
    else if (flags & MMIO_CREATELIST)
        ck->ckid = FOURCC_LIST;
    DWORD hdr[3] = { ck->ckid, ck->cksize, ck->fccType };
    LONG n = (flags & (MMIO_CREATERIFF | MMIO_CREATELIST)) ? 12 : 8;
    if (mmioWrite(h, (const char *)hdr, n) != n)
        return MMIOERR_CANNOTWRITE;
    ck->dwDataOffset = pos + 8;
    ck->dwFlags = MMIO_DIRTY;
    return MMSYSERR_NOERROR;
}
