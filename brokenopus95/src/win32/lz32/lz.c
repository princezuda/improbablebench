/* LZ32.DLL: reading files squeezed by the DOS/Windows "COMPRESS" tools.
 *
 * SZDD  "SZDD" 88 F0 27 33, 'A', last character of the name, DWORD length,
 *       then LZSS: a control byte whose bits (low first) say literal (1) or
 *       match (0); a match is two bytes: position = b0 | (b1 & 0xF0) << 4,
 *       length = (b1 & 15) + 3, in a 4096-byte window of spaces whose write
 *       position starts at 4096 - 16.
 * SZ    the QBasic/MS-DOS 5 variant: "SZ " 88 F0 27 33 D1, DWORD length,
 *       window position 4096 - 18.
 * KWAJ  "KWAJ" 88 F0 27 D1, WORD method, WORD data offset, WORD flags and
 *       optional header fields (length, name, extension...); methods 0
 *       (stored), 1 (XOR FF) and 2 (the SZDD LZSS) are expanded.
 * Any other file reads through unchanged, as LZ32 does.
 *
 * LZ handles are 0x400 + slot; every other value is an ordinary file handle. */
#include <windows.h>
#include <lzexpand.h>

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return TRUE; }

#define LZ_BASE 0x400
#define LZ_SLOTS 16
#define WSIZE 4096

enum { F_SZDD, F_KWAJ_STORE, F_KWAJ_XOR, F_KWAJ_LZSS };

typedef struct {
    BOOL used;
    HFILE file;
    int format;
    LONG data_start; /* file offset of the compressed data */
    LONG length;     /* uncompressed length, -1 unknown */
    int start_pos;   /* initial window position */
    char last_char;  /* SZDD: the replaced last character of the name */
    char kname[16];  /* KWAJ: the original name, when stored */
    /* decoder */
    BYTE window[WSIZE];
    int wpos;
    int control, ctlbits;
    int mpos, mleft;
    LONG out; /* uncompressed position */
    BOOL eof;
    /* input buffer */
    BYTE in[4096];
    int inpos, inlen;
} LZSTATE;

static LZSTATE *slots[LZ_SLOTS];

static LZSTATE *lz_state(INT h)
{
    if (h < LZ_BASE || h >= LZ_BASE + LZ_SLOTS)
        return NULL;
    LZSTATE *s = slots[h - LZ_BASE];
    return s && s->used ? s : NULL;
}

static int in_byte(LZSTATE *s)
{
    if (s->inpos >= s->inlen) {
        UINT n = _lread(s->file, s->in, sizeof s->in);
        if (n == HFILE_ERROR || n == 0)
            return -1;
        s->inlen = n;
        s->inpos = 0;
    }
    return s->in[s->inpos++];
}

static void reset_decoder(LZSTATE *s)
{
    memset(s->window, ' ', WSIZE);
    s->wpos = s->start_pos;
    s->ctlbits = 0;
    s->mleft = 0;
    s->out = 0;
    s->eof = FALSE;
    s->inpos = s->inlen = 0;
    _llseek(s->file, s->data_start, FILE_BEGIN);
}

/* one uncompressed byte, or -1 at the end */
static int next_byte(LZSTATE *s)
{
    if (s->eof || (s->length >= 0 && s->out >= s->length))
        return -1;
    int c;
    if (s->format == F_KWAJ_STORE || s->format == F_KWAJ_XOR) {
        c = in_byte(s);
        if (c < 0) {
            s->eof = TRUE;
            return -1;
        }
        if (s->format == F_KWAJ_XOR)
            c ^= 0xFF;
        s->out++;
        return c;
    }
    if (s->mleft) {
        c = s->window[s->mpos];
        s->mpos = (s->mpos + 1) & (WSIZE - 1);
        s->mleft--;
    } else {
        if (!s->ctlbits) {
            int ctl = in_byte(s);
            if (ctl < 0) {
                s->eof = TRUE;
                return -1;
            }
            s->control = ctl;
            s->ctlbits = 8;
        }
        int lit = s->control & 1;
        s->control >>= 1;
        s->ctlbits--;
        if (lit) {
            c = in_byte(s);
            if (c < 0) {
                s->eof = TRUE;
                return -1;
            }
        } else {
            int b0 = in_byte(s), b1 = in_byte(s);
            if (b0 < 0 || b1 < 0) {
                s->eof = TRUE;
                return -1;
            }
            s->mpos = b0 | ((b1 & 0xF0) << 4);
            s->mleft = (b1 & 0x0F) + 3;
            c = s->window[s->mpos];
            s->mpos = (s->mpos + 1) & (WSIZE - 1);
            s->mleft--;
        }
    }
    s->window[s->wpos] = (BYTE)c;
    s->wpos = (s->wpos + 1) & (WSIZE - 1);
    s->out++;
    return c;
}

/* inspect the header; TRUE with the state filled in for a compressed file */
static INT read_header(HFILE f, LZSTATE *s)
{
    BYTE h[14];
    _llseek(f, 0, FILE_BEGIN);
    UINT n = _lread(f, h, sizeof h);
    if (n == HFILE_ERROR)
        return LZERROR_READ;
    memset(s, 0, sizeof *s);
    s->file = f;
    if (n >= 14 && !memcmp(h, "SZDD\x88\xF0\x27\x33", 8)) {
        if (h[8] != 'A')
            return LZERROR_UNKNOWNALG;
        s->format = F_SZDD;
        s->last_char = (char)h[9];
        s->length = *(LONG *)(h + 10);
        s->data_start = 14;
        s->start_pos = WSIZE - 16;
        return 1;
    }
    if (n >= 12 && !memcmp(h, "SZ \x88\xF0\x27\x33\xD1", 8)) {
        s->format = F_SZDD;
        s->length = *(LONG *)(h + 8);
        s->data_start = 12;
        s->start_pos = WSIZE - 18;
        return 1;
    }
    if (n >= 14 && !memcmp(h, "KWAJ\x88\xF0\x27\xD1", 8)) {
        WORD method = *(WORD *)(h + 8), off = *(WORD *)(h + 10), flags = *(WORD *)(h + 12);
        s->length = -1;
        s->data_start = off;
        LONG pos = 14;
        BYTE b[32];
        if (flags & 1) {
            _llseek(f, pos, FILE_BEGIN);
            if (_lread(f, b, 4) == 4)
                s->length = *(LONG *)b;
            pos += 4;
        }
        if (flags & 2)
            pos += 2;
        if (flags & 4) {
            _llseek(f, pos, FILE_BEGIN);
            WORD k = 0;
            _lread(f, &k, 2);
            pos += 2 + k;
        }
        if (flags & 0x18) {
            char name[16] = "";
            int o = 0;
            _llseek(f, pos, FILE_BEGIN);
            UINT got = _lread(f, b, sizeof b);
            UINT i = 0;
            if (flags & 8) {
                for (; i < got && b[i] && o < 9; i++)
                    name[o++] = b[i];
                i++;
            }
            if (flags & 0x10) {
                name[o++] = '.';
                for (; i < got && b[i] && o < 14; i++)
                    name[o++] = b[i];
            }
            name[o] = 0;
            lstrcpyA(s->kname, name);
        }
        switch (method) {
        case 0: s->format = F_KWAJ_STORE; break;
        case 1: s->format = F_KWAJ_XOR; break;
        case 2: s->format = F_KWAJ_LZSS; s->start_pos = WSIZE - 16; break;
        default: return LZERROR_UNKNOWNALG;
        }
        return 1;
    }
    return 0;
}

INT WINAPI LZStart(void) { return 1; }
void WINAPI LZDone(void) {}

INT WINAPI LZInit(INT hsrc)
{
    if (hsrc == HFILE_ERROR || hsrc < 0)
        return LZERROR_BADINHANDLE;
    if (lz_state(hsrc))
        return hsrc;
    LZSTATE *s = HeapAlloc(GetProcessHeap(), 0, sizeof *s);
    if (!s)
        return LZERROR_GLOBALLOC;
    INT r = read_header((HFILE)hsrc, s);
    if (r <= 0) {
        HeapFree(GetProcessHeap(), 0, s);
        _llseek((HFILE)hsrc, 0, FILE_BEGIN);
        return r == 0 ? hsrc : r;
    }
    for (int i = 0; i < LZ_SLOTS; i++)
        if (!slots[i] || !slots[i]->used) {
            if (slots[i])
                HeapFree(GetProcessHeap(), 0, slots[i]);
            s->used = TRUE;
            slots[i] = s;
            reset_decoder(s);
            return LZ_BASE + i;
        }
    HeapFree(GetProcessHeap(), 0, s);
    return LZERROR_GLOBALLOC;
}

INT WINAPI LZRead(INT h, LPSTR buf, INT n)
{
    LZSTATE *s = lz_state(h);
    if (!s) {
        if (h < 0)
            return LZERROR_BADINHANDLE;
        UINT r = _lread((HFILE)h, buf, n);
        return r == HFILE_ERROR ? LZERROR_READ : (INT)r;
    }
    if (!buf || n < 0)
        return LZERROR_BADVALUE;
    INT k = 0;
    while (k < n) {
        int c = next_byte(s);
        if (c < 0)
            break;
        buf[k++] = (char)c;
    }
    return k;
}

LONG WINAPI LZSeek(INT h, LONG off, INT from)
{
    LZSTATE *s = lz_state(h);
    if (!s) {
        if (h < 0)
            return LZERROR_BADINHANDLE;
        return _llseek((HFILE)h, off, from);
    }
    LONG target;
    switch (from) {
    case 0: target = off; break;
    case 1: target = s->out + off; break;
    case 2:
        if (s->length < 0)
            return LZERROR_BADVALUE;
        target = s->length + off;
        break;
    default: return LZERROR_BADVALUE;
    }
    if (target < 0 || (s->length >= 0 && target > s->length))
        return LZERROR_BADVALUE;
    if (target < s->out)
        reset_decoder(s);
    while (s->out < target)
        if (next_byte(s) < 0)
            break;
    return s->out;
}

void WINAPI LZClose(INT h)
{
    LZSTATE *s = lz_state(h);
    if (s) {
        _lclose(s->file);
        s->used = FALSE;
        return;
    }
    if (h >= 0)
        _lclose((HFILE)h);
}

LONG WINAPI LZCopy(INT src, INT dst)
{
    BOOL own = FALSE;
    INT h = src;
    if (!lz_state(src)) {
        /* LZCopy expands a plain file handle itself */
        h = LZInit(src);
        if (h < 0)
            return h;
        own = h != src;
    }
    char buf[4096];
    LONG total = 0;
    for (;;) {
        INT n = LZRead(h, buf, sizeof buf);
        if (n < 0) {
            total = n;
            break;
        }
        if (!n)
            break;
        UINT w = _lwrite((HFILE)dst, buf, n);
        if (w == HFILE_ERROR || w != (UINT)n) {
            total = LZERROR_WRITE;
            break;
        }
        total += n;
    }
    if (own) {
        /* the caller closes src; drop only our state */
        LZSTATE *s = lz_state(h);
        if (s)
            s->used = FALSE;
    }
    return total;
}

LONG WINAPI CopyLZFile(INT src, INT dst) { return LZCopy(src, dst); }

/* "SETUP.EX_" -> "SETUP.EXE" from the SZDD header, the KWAJ stored name otherwise */
static void expanded_name(const char *in, LZSTATE *s, int kind, char *out)
{
    lstrcpyA(out, in);
    if (kind <= 0)
        return;
    char *base = out + lstrlenA(out);
    while (base > out && base[-1] != '\\' && base[-1] != ':' && base[-1] != '/')
        base--;
    if (s->format == F_SZDD) {
        int l = lstrlenA(out);
        if (l && out[l - 1] == '_') {
            char c = s->last_char;
            if (c) {
                /* keep the case of the name */
                BOOL lower = FALSE;
                for (const char *p = base; *p; p++)
                    if (*p >= 'a' && *p <= 'z')
                        lower = TRUE;
                if (lower && c >= 'A' && c <= 'Z')
                    c += 32;
                else if (!lower && c >= 'a' && c <= 'z')
                    c -= 32;
                out[l - 1] = c;
            } else
                out[l - 1] = 0;
        }
    } else if (s->kname[0]) {
        lstrcpyA(base, s->kname);
    } else {
        int l = lstrlenA(out);
        if (l && out[l - 1] == '_')
            out[l - 1] = 0;
    }
}

INT WINAPI GetExpandedNameA(LPSTR src, LPSTR out)
{
    OFSTRUCT of;
    if (!src || !out)
        return LZERROR_BADVALUE;
    HFILE f = OpenFile(src, &of, OF_READ);
    if (f == HFILE_ERROR)
        return LZERROR_BADINHANDLE;
    LZSTATE *s = HeapAlloc(GetProcessHeap(), 0, sizeof *s);
    if (!s) {
        _lclose(f);
        return LZERROR_GLOBALLOC;
    }
    INT k = read_header(f, s);
    _lclose(f);
    expanded_name(src, s, k, out);
    HeapFree(GetProcessHeap(), 0, s);
    return 1;
}

INT WINAPI GetExpandedNameW(LPWSTR src, LPWSTR out)
{
    char a[MAX_PATH], b[MAX_PATH];
    if (!src || !out)
        return LZERROR_BADVALUE;
    WideCharToMultiByte(CP_ACP, 0, src, -1, a, MAX_PATH, NULL, NULL);
    INT r = GetExpandedNameA(a, b);
    if (r > 0)
        MultiByteToWideChar(CP_ACP, 0, b, -1, out, MAX_PATH);
    return r;
}

/* the compressed name convention: last character of the name becomes '_' */
static void compressed_name(const char *in, char *out)
{
    lstrcpynA(out, in, MAX_PATH - 1);
    int l = lstrlenA(out);
    char *dot = NULL;
    for (int i = l - 1; i >= 0 && out[i] != '\\' && out[i] != ':'; i--)
        if (out[i] == '.') {
            dot = out + i;
            break;
        }
    if (!dot) {
        lstrcatA(out, "._");
        return;
    }
    int ext = lstrlenA(dot + 1);
    if (ext >= 3)
        out[l - 1] = '_';
    else
        lstrcatA(out, "_");
}

INT WINAPI LZOpenFileA(LPSTR name, LPOFSTRUCT of, WORD style)
{
    OFSTRUCT tmp;
    if (!of)
        of = &tmp;
    HFILE f = OpenFile(name, of, style);
    if (f == HFILE_ERROR && (style & 0x0F00) == 0 && !(style & (OF_CREATE | OF_DELETE | OF_WRITE | OF_READWRITE))) {
        char alt[MAX_PATH];
        compressed_name(name, alt);
        f = OpenFile(alt, of, style);
    }
    if (f == HFILE_ERROR)
        return LZERROR_BADINHANDLE;
    if (style & (OF_EXIST | OF_DELETE | OF_PARSE))
        return f;
    if ((style & 3) != OF_READ || (style & OF_CREATE))
        return f;
    INT h = LZInit(f);
    if (h < 0)
        _lclose(f);
    return h;
}

INT WINAPI LZOpenFileW(LPWSTR name, LPOFSTRUCT of, WORD style)
{
    char a[MAX_PATH];
    if (!name)
        return LZERROR_BADVALUE;
    WideCharToMultiByte(CP_ACP, 0, name, -1, a, MAX_PATH, NULL, NULL);
    return LZOpenFileA(a, of, style);
}
