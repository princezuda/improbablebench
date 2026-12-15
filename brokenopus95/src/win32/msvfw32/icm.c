/*
 * The Video Compression Manager. A HIC is a driver instance reached through
 * a DriverProc, exactly like an installable codec: the built-in decoders
 * (win32/vidcore) answer through vfw_builtin_proc, codecs installed by
 * programs (ICInstall, ICOpenFunction) and codec DLLs named in the registry
 * (HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Drivers32 "vidc.xxxx")
 * or in the [drivers32] section of SYSTEM.INI through their own.
 */
#include "vfwint.h"

#define HIC_MAGIC 0x31434948u     /* "HIC1" */

typedef struct HICX {
    DWORD magic;
    DWORD type, handler;
    DRIVERPROC proc;
    DWORD_PTR id;
    HMODULE mod;
    UINT mode;
} HICX;

static HICX *hic_get(HIC h)
{
    HICX *x = (HICX *)h;
    if (!x || IsBadReadPtr(x, sizeof *x) || x->magic != HIC_MAGIC)
        return NULL;
    return x;
}

/* ------------------------------------------------------------------ installed handlers */
#define MAX_INSTALLED 32
static struct {
    DWORD type, handler;
    DRIVERPROC proc;            /* ICINSTALL_FUNCTION */
    char driver[MAX_PATH];      /* ICINSTALL_DRIVER */
} installed[MAX_INSTALLED];
static int ninstalled;

BOOL WINAPI ICInstall(DWORD fccType, DWORD fccHandler, LPARAM lParam, LPSTR szDesc, UINT wFlags)
{
    if (ninstalled >= MAX_INSTALLED)
        return FALSE;
    int i = ninstalled++;
    installed[i].type = vfw_lcase(fccType);
    installed[i].handler = vfw_lcase(fccHandler);
    if (wFlags & ICINSTALL_FUNCTION)
        installed[i].proc = (DRIVERPROC)lParam;
    else if (lParam)
        vfw_strlcpy(installed[i].driver, (const char *)lParam, MAX_PATH);
    return TRUE;
}

BOOL WINAPI ICRemove(DWORD fccType, DWORD fccHandler, UINT wFlags)
{
    for (int i = 0; i < ninstalled; i++)
        if (installed[i].handler == vfw_lcase(fccHandler)) {
            installed[i] = installed[--ninstalled];
            return TRUE;
        }
    return FALSE;
}

typedef LONG(WINAPI *REGOPEN)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
typedef LONG(WINAPI *REGQUERY)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG(WINAPI *REGENUM)(HKEY, DWORD, LPSTR, LPDWORD, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG(WINAPI *REGCLOSE)(HKEY);

static void fcc_text(DWORD f, char *out)
{
    for (int i = 0; i < 4; i++) {
        char c = (char)(f >> (i * 8));
        out[i] = c ? c : ' ';
    }
    out[4] = 0;
}

/* driver file for "vidc.xxxx" from the registry or SYSTEM.INI */
static BOOL driver_for(DWORD type, DWORD handler, char *file, DWORD n)
{
    char key[16], t[5], h[5];
    fcc_text(vfw_lcase(type), t);
    fcc_text(vfw_lcase(handler), h);
    rtl_snprintf(key, sizeof key, "%s.%s", t, h);
    file[0] = 0;
    HMODULE adv = GetModuleHandleA("ADVAPI32.DLL");
    if (adv) {
        REGOPEN ro = (REGOPEN)GetProcAddress(adv, "RegOpenKeyExA");
        REGQUERY rq = (REGQUERY)GetProcAddress(adv, "RegQueryValueExA");
        REGCLOSE rc = (REGCLOSE)GetProcAddress(adv, "RegCloseKey");
        HKEY k;
        if (ro && rq && rc && !ro(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Drivers32", 0,
                                  KEY_READ, &k)) {
            DWORD len = n, ty;
            LONG r = rq(k, key, NULL, &ty, (LPBYTE)file, &len);
            rc(k);
            if (!r && file[0])
                return TRUE;
        }
    }
    GetPrivateProfileStringA("drivers32", key, "", file, n, "system.ini");
    return file[0] != 0;
}

/* ------------------------------------------------------------------ open / close */
static HIC open_with(DWORD type, DWORD handler, UINT mode, DRIVERPROC proc, HMODULE mod)
{
    HICX *x = vfw_alloc(sizeof *x);
    if (!x)
        return NULL;
    x->magic = HIC_MAGIC;
    x->type = type;
    x->handler = handler;
    x->proc = proc;
    x->mod = mod;
    x->mode = mode;
    ICOPEN op;
    memset(&op, 0, sizeof op);
    op.dwSize = sizeof op;
    op.fccType = type;
    op.fccHandler = handler;
    op.dwVersion = ICVERSION;
    op.dwFlags = mode;
    if (mod) {
        proc(0, (HDRVR)x, DRV_LOAD, 0, 0);
        proc(0, (HDRVR)x, DRV_ENABLE, 0, 0);
    }
    x->id = proc(0, (HDRVR)x, DRV_OPEN, 0, (LPARAM)&op);
    if (!x->id) {
        if (mod) {
            proc(0, (HDRVR)x, DRV_DISABLE, 0, 0);
            proc(0, (HDRVR)x, DRV_FREE, 0, 0);
        }
        x->magic = 0;
        vfw_free(x);
        return NULL;
    }
    return (HIC)x;
}

HIC WINAPI ICOpen(DWORD fccType, DWORD fccHandler, UINT wMode)
{
    DWORD t = vfw_lcase(fccType), h = vfw_lcase(fccHandler);
    if (!t)
        t = ICTYPE_VIDEO;
    for (int i = 0; i < ninstalled; i++) {
        if (installed[i].handler != h || (installed[i].type && installed[i].type != t))
            continue;
        if (installed[i].proc)
            return open_with(t, fccHandler, wMode, installed[i].proc, NULL);
        HMODULE m = LoadLibraryA(installed[i].driver);
        DRIVERPROC p = m ? (DRIVERPROC)GetProcAddress(m, "DriverProc") : NULL;
        if (p) {
            HIC r = open_with(t, fccHandler, wMode, p, m);
            if (r)
                return r;
        }
        if (m)
            FreeLibrary(m);
    }
    if (t == ICTYPE_VIDEO && vfw_builtin_known(h))
        return open_with(t, h, wMode, vfw_builtin_proc, NULL);
    char file[MAX_PATH];
    if (driver_for(t, h, file, sizeof file)) {
        HMODULE m = LoadLibraryA(file);
        DRIVERPROC p = m ? (DRIVERPROC)GetProcAddress(m, "DriverProc") : NULL;
        if (p) {
            HIC r = open_with(t, fccHandler, wMode, p, m);
            if (r)
                return r;
        }
        if (m)
            FreeLibrary(m);
    }
    return NULL;
}

HIC WINAPI ICOpenFunction(DWORD fccType, DWORD fccHandler, UINT wMode, FARPROC lpfnHandler)
{
    if (!lpfnHandler)
        return NULL;
    return open_with(vfw_lcase(fccType), fccHandler, wMode, (DRIVERPROC)lpfnHandler, NULL);
}

LRESULT WINAPI ICClose(HIC hic)
{
    HICX *x = hic_get(hic);
    if (!x)
        return ICERR_BADHANDLE;
    x->proc(x->id, (HDRVR)x, DRV_CLOSE, 0, 0);
    if (x->mod) {
        x->proc(x->id, (HDRVR)x, DRV_DISABLE, 0, 0);
        x->proc(x->id, (HDRVR)x, DRV_FREE, 0, 0);
        FreeLibrary(x->mod);
    }
    x->magic = 0;
    vfw_free(x);
    return ICERR_OK;
}

LRESULT WINAPI ICSendMessage(HIC hic, UINT msg, DWORD_PTR dw1, DWORD_PTR dw2)
{
    HICX *x = hic_get(hic);
    if (!x)
        return ICERR_BADHANDLE;
    return x->proc(x->id, (HDRVR)x, msg, dw1, dw2);
}

LRESULT WINAPI ICGetInfo(HIC hic, ICINFO *picinfo, DWORD cb)
{
    HICX *x = hic_get(hic);
    if (!x || !picinfo)
        return 0;
    memset(picinfo, 0, cb);
    LRESULT r = ICSendMessage(hic, ICM_GETINFO, (DWORD_PTR)picinfo, cb);
    if (r && cb >= sizeof(ICINFO) && !picinfo->szDriver[0]) {
        if (x->mod) {
            char p[MAX_PATH];
            GetModuleFileNameA(x->mod, p, sizeof p);
            MultiByteToWideChar(CP_ACP, 0, p, -1, picinfo->szDriver, 128);
        }
    }
    return r;
}

/* enumerate: fccHandler < 256 is an index, otherwise a fourcc */
BOOL WINAPI ICInfo(DWORD fccType, DWORD fccHandler, ICINFO *lpicinfo)
{
    if (!lpicinfo)
        return FALSE;
    DWORD t = vfw_lcase(fccType);
    if (t && t != ICTYPE_VIDEO && !ninstalled)
        return FALSE;
    DWORD h = 0;
    if (fccHandler < 256) {
        int i = (int)fccHandler;
        if (i < ninstalled)
            h = installed[i].handler;
        else if (i - ninstalled < vfw_builtin_count())
            h = vfw_builtin_handler(i - ninstalled);
        else
            return FALSE;
    } else {
        h = fccHandler;
    }
    HIC hic = ICOpen(ICTYPE_VIDEO, h, ICMODE_QUERY);
    memset(lpicinfo, 0, sizeof *lpicinfo);
    lpicinfo->dwSize = sizeof *lpicinfo;
    lpicinfo->fccType = ICTYPE_VIDEO;
    lpicinfo->fccHandler = h;
    if (!hic)
        return fccHandler < 256;
    ICGetInfo(hic, lpicinfo, sizeof *lpicinfo);
    lpicinfo->fccHandler = h;
    ICClose(hic);
    return TRUE;
}

/* ------------------------------------------------------------------ locating a codec */
static BOOL try_handler(HIC h, LPBITMAPINFOHEADER in, LPBITMAPINFOHEADER out, WORD flags)
{
    switch (flags & 0xFF) {
    case ICMODE_DECOMPRESS:
    case ICMODE_FASTDECOMPRESS:
        return ICSendMessage(h, ICM_DECOMPRESS_QUERY, (DWORD_PTR)in, (DWORD_PTR)out) == ICERR_OK;
    case ICMODE_DRAW:
        return ICSendMessage(h, ICM_DRAW_QUERY, (DWORD_PTR)in, 0) == ICERR_OK;
    case ICMODE_COMPRESS:
    case ICMODE_FASTCOMPRESS:
        return ICSendMessage(h, ICM_COMPRESS_QUERY, (DWORD_PTR)in, (DWORD_PTR)out) == ICERR_OK;
    }
    return FALSE;
}

HIC WINAPI ICLocate(DWORD fccType, DWORD fccHandler, LPBITMAPINFOHEADER lpbiIn, LPBITMAPINFOHEADER lpbiOut,
                    WORD wFlags)
{
    if (!lpbiIn)
        return NULL;
    UINT mode = wFlags & 0xFF;
    if (mode == ICMODE_FASTDECOMPRESS)
        mode = ICMODE_DECOMPRESS;
    if (mode == ICMODE_FASTCOMPRESS)
        mode = ICMODE_COMPRESS;
    DWORD cands[3] = { fccHandler, 0, 0 };
    int nc = 1;
    if (mode != ICMODE_COMPRESS) {
        DWORD c = lpbiIn->biCompression;
        if (c == BI_RGB || c == BI_BITFIELDS)
            c = mmioFOURCC('D', 'I', 'B', ' ');
        else if (c == BI_RLE8 || c == BI_RLE4)
            c = mmioFOURCC('M', 'R', 'L', 'E');
        cands[nc++] = c;
    }
    for (int i = 0; i < nc; i++) {
        if (!cands[i])
            continue;
        HIC h = ICOpen(fccType ? fccType : ICTYPE_VIDEO, cands[i], mode);
        if (h && try_handler(h, lpbiIn, lpbiOut, mode))
            return h;
        if (h)
            ICClose(h);
    }
    /* everything we know */
    for (int i = 0; i < ninstalled + vfw_builtin_count(); i++) {
        DWORD hd = i < ninstalled ? installed[i].handler : vfw_builtin_handler(i - ninstalled);
        HIC h = ICOpen(ICTYPE_VIDEO, hd, mode);
        if (h && try_handler(h, lpbiIn, lpbiOut, mode))
            return h;
        if (h)
            ICClose(h);
    }
    return NULL;
}

HIC WINAPI ICGetDisplayFormat(HIC hic, LPBITMAPINFOHEADER lpbiIn, LPBITMAPINFOHEADER lpbiOut, int BitDepth, int dx,
                              int dy)
{
    BOOL mine = FALSE;
    if (!lpbiIn || !lpbiOut)
        return NULL;
    if (!hic) {
        hic = ICLocate(ICTYPE_VIDEO, 0, lpbiIn, NULL, ICMODE_DECOMPRESS);
        mine = TRUE;
        if (!hic)
            return NULL;
    }
    if (!dx)
        dx = lpbiIn->biWidth;
    if (!dy)
        dy = lpbiIn->biHeight < 0 ? -lpbiIn->biHeight : lpbiIn->biHeight;
    int depth = BitDepth;
    if (depth <= 0) {
        HDC dc = GetDC(NULL);
        depth = GetDeviceCaps(dc, BITSPIXEL) * GetDeviceCaps(dc, PLANES);
        ReleaseDC(NULL, dc);
    }
    static const int tries[] = { 0, 32, 24, 16, 8 };
    for (unsigned i = 0; i < sizeof tries / sizeof *tries; i++) {
        int bpp = i ? tries[i] : depth;
        if (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)
            continue;
        memset(lpbiOut, 0, sizeof(BITMAPINFOHEADER));
        lpbiOut->biSize = sizeof(BITMAPINFOHEADER);
        lpbiOut->biWidth = dx;
        lpbiOut->biHeight = dy;
        lpbiOut->biPlanes = 1;
        lpbiOut->biBitCount = (WORD)bpp;
        lpbiOut->biCompression = BI_RGB;
        lpbiOut->biSizeImage = vc_dib_stride(dx, bpp) * dy;
        if (bpp == 8) {
            /* let the codec supply its palette */
            if (ICSendMessage(hic, ICM_DECOMPRESS_GET_FORMAT, (DWORD_PTR)lpbiIn, (DWORD_PTR)lpbiOut) != ICERR_OK ||
                lpbiOut->biBitCount != 8)
                continue;
        }
        if (ICSendMessage(hic, ICM_DECOMPRESS_QUERY, (DWORD_PTR)lpbiIn, (DWORD_PTR)lpbiOut) == ICERR_OK)
            return hic;
    }
    if (mine)
        ICClose(hic);
    return NULL;
}

/* ------------------------------------------------------------------ helpers around ICSendMessage */
DWORD WINAPIV ICDecompress(HIC hic, DWORD dwFlags, LPBITMAPINFOHEADER lpbiFormat, LPVOID lpData,
                           LPBITMAPINFOHEADER lpbi, LPVOID lpBits)
{
    ICDECOMPRESS ic;
    ic.dwFlags = dwFlags;
    ic.lpbiInput = lpbiFormat;
    ic.lpInput = lpData;
    ic.lpbiOutput = lpbi;
    ic.lpOutput = lpBits;
    ic.ckid = 0;
    return (DWORD)ICSendMessage(hic, ICM_DECOMPRESS, (DWORD_PTR)&ic, sizeof ic);
}

DWORD WINAPIV ICCompress(HIC hic, DWORD dwFlags, LPBITMAPINFOHEADER lpbiOutput, LPVOID lpData,
                         LPBITMAPINFOHEADER lpbiInput, LPVOID lpBits, LPDWORD lpckid, LPDWORD lpdwFlags,
                         LONG lFrameNum, DWORD dwFrameSize, DWORD dwQuality, LPBITMAPINFOHEADER lpbiPrev,
                         LPVOID lpPrev)
{
    ICCOMPRESS ic;
    ic.dwFlags = dwFlags;
    ic.lpbiOutput = lpbiOutput;
    ic.lpOutput = lpData;
    ic.lpbiInput = lpbiInput;
    ic.lpInput = lpBits;
    ic.lpckid = lpckid;
    ic.lpdwFlags = lpdwFlags;
    ic.lFrameNum = lFrameNum;
    ic.dwFrameSize = dwFrameSize;
    ic.dwQuality = dwQuality;
    ic.lpbiPrev = lpbiPrev;
    ic.lpPrev = lpPrev;
    return (DWORD)ICSendMessage(hic, ICM_COMPRESS, (DWORD_PTR)&ic, sizeof ic);
}

DWORD WINAPIV ICDrawBegin(HIC hic, DWORD dwFlags, HPALETTE hpal, HWND hwnd, HDC hdc, int xDst, int yDst, int dxDst,
                          int dyDst, LPBITMAPINFOHEADER lpbi, int xSrc, int ySrc, int dxSrc, int dySrc, DWORD dwRate,
                          DWORD dwScale)
{
    ICDRAWBEGIN ic;
    ic.dwFlags = dwFlags;
    ic.hpal = hpal;
    ic.hwnd = hwnd;
    ic.hdc = hdc;
    ic.xDst = xDst;
    ic.yDst = yDst;
    ic.dxDst = dxDst;
    ic.dyDst = dyDst;
    ic.lpbi = lpbi;
    ic.xSrc = xSrc;
    ic.ySrc = ySrc;
    ic.dxSrc = dxSrc;
    ic.dySrc = dySrc;
    ic.dwRate = dwRate;
    ic.dwScale = dwScale;
    return (DWORD)ICSendMessage(hic, ICM_DRAW_BEGIN, (DWORD_PTR)&ic, sizeof ic);
}

DWORD WINAPIV ICDraw(HIC hic, DWORD dwFlags, LPVOID lpFormat, LPVOID lpData, DWORD cbData, LONG lTime)
{
    ICDRAW ic;
    ic.dwFlags = dwFlags;
    ic.lpFormat = lpFormat;
    ic.lpData = lpData;
    ic.cbData = cbData;
    ic.lTime = lTime;
    return (DWORD)ICSendMessage(hic, ICM_DRAW, (DWORD_PTR)&ic, sizeof ic);
}

/* decompress one image into a new global packed DIB */
HANDLE WINAPI ICImageDecompress(HIC hic, UINT uiFlags, LPBITMAPINFO lpbiIn, LPVOID lpBits, LPBITMAPINFO lpbiOut)
{
    if (!lpbiIn || !lpBits)
        return NULL;
    BOOL mine = FALSE;
    if (!hic) {
        hic = ICLocate(ICTYPE_VIDEO, 0, &lpbiIn->bmiHeader, lpbiOut ? &lpbiOut->bmiHeader : NULL, ICMODE_DECOMPRESS);
        if (!hic)
            return NULL;
        mine = TRUE;
    }
    BYTE fmt[sizeof(BITMAPINFOHEADER) + 1024];
    BITMAPINFOHEADER *out = (BITMAPINFOHEADER *)fmt;
    if (lpbiOut) {
        memcpy(fmt, lpbiOut, vfw_bih_size(&lpbiOut->bmiHeader) < sizeof fmt ? vfw_bih_size(&lpbiOut->bmiHeader)
                                                                            : sizeof fmt);
    } else if (ICSendMessage(hic, ICM_DECOMPRESS_GET_FORMAT, (DWORD_PTR)lpbiIn, (DWORD_PTR)out) != ICERR_OK) {
        if (mine)
            ICClose(hic);
        return NULL;
    }
    int h = out->biHeight < 0 ? -out->biHeight : out->biHeight;
    DWORD hs = vfw_bih_size(out), img = vc_dib_stride(out->biWidth, out->biBitCount) * h;
    HGLOBAL g = GlobalAlloc(GHND, hs + img);
    BYTE *p = g ? GlobalLock(g) : NULL;
    HANDLE result = NULL;
    if (p) {
        memcpy(p, out, hs);
        ((BITMAPINFOHEADER *)p)->biSizeImage = img;
        if (ICSendMessage(hic, ICM_DECOMPRESS_BEGIN, (DWORD_PTR)lpbiIn, (DWORD_PTR)p) == ICERR_OK &&
            ICDecompress(hic, 0, &lpbiIn->bmiHeader, lpBits, (BITMAPINFOHEADER *)p, p + hs) == ICERR_OK)
            result = g;
        ICSendMessage(hic, ICM_DECOMPRESS_END, 0, 0);
        GlobalUnlock(g);
        if (!result)
            GlobalFree(g);
    }
    if (mine)
        ICClose(hic);
    return result;
}

HANDLE WINAPI ICImageCompress(HIC hic, UINT uiFlags, LPBITMAPINFO lpbiIn, LPVOID lpBits, LPBITMAPINFO lpbiOut,
                              LONG lQuality, LONG *plSize)
{
    return NULL;        /* no compressors */
}

BOOL WINAPI ICCompressorChoose(HWND hwnd, UINT uiFlags, LPVOID pvIn, LPVOID lpData, PCOMPVARS pc, LPSTR lpszTitle)
{
    if (pc) {
        pc->fccType = ICTYPE_VIDEO;
        pc->fccHandler = mmioFOURCC('D', 'I', 'B', ' ');
        pc->hic = NULL;
    }
    return FALSE;
}

void WINAPI ICCompressorFree(PCOMPVARS pc)
{
    if (pc && pc->hic) {
        ICClose(pc->hic);
        pc->hic = NULL;
    }
}

/* sequence compression with the "full frames (uncompressed)" choice: frames pass through */
BOOL WINAPI ICSeqCompressFrameStart(PCOMPVARS pc, LPBITMAPINFO lpbiIn)
{
    if (!pc || !lpbiIn)
        return FALSE;
    pc->lpbiIn = lpbiIn;
    pc->lFrame = 0;
    return TRUE;
}

LPVOID WINAPI ICSeqCompressFrame(PCOMPVARS pc, UINT uiFlags, LPVOID lpBits, BOOL *pfKey, LONG *plSize)
{
    if (!pc || !pc->lpbiIn)
        return NULL;
    BITMAPINFOHEADER *b = &pc->lpbiIn->bmiHeader;
    int h = b->biHeight < 0 ? -b->biHeight : b->biHeight;
    if (pfKey)
        *pfKey = TRUE;
    if (plSize)
        *plSize = (LONG)(vc_dib_stride(b->biWidth, b->biBitCount) * h);
    pc->lFrame++;
    return lpBits;
}

void WINAPI ICSeqCompressFrameEnd(PCOMPVARS pc) {}

/* 32-bit thunking entry point of the original; nothing to thunk here */
LRESULT WINAPI ICMThunk32(DWORD a, DWORD b, DWORD c, DWORD d, DWORD e) { return 0; }
