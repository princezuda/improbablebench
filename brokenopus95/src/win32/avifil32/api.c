/*
 * The flat AVIFile API over the COM-style objects, plus AVISave (streams
 * copied sample for sample: no recompression) and the editing/clipboard
 * entry points, which are refused politely.
 */
#include "avi.h"

static LONG inits;

void WINAPI AVIFileInit(void) { InterlockedIncrement(&inits); }
void WINAPI AVIFileExit(void) { InterlockedDecrement(&inits); }

HRESULT WINAPI AVIFileOpenA(PAVIFILE *ppfile, LPCSTR szFile, UINT uMode, LPCLSID lpHandler)
{
    if (!ppfile || !szFile)
        return AVIERR_BADPARAM;
    AVIFILEX *f;
    HRESULT r = av_open(&f, szFile, uMode);
    *ppfile = SUCCEEDED(r) ? (PAVIFILE)f : NULL;
    return r;
}

HRESULT WINAPI AVIFileOpenW(PAVIFILE *ppfile, LPCWSTR szFile, UINT uMode, LPCLSID lpHandler)
{
    char a[MAX_PATH];
    if (!szFile)
        return AVIERR_BADPARAM;
    av_w2a(szFile, a, sizeof a);
    return AVIFileOpenA(ppfile, a, uMode, lpHandler);
}

ULONG WINAPI AVIFileAddRef(PAVIFILE pfile) { return pfile ? pfile->lpVtbl->AddRef(pfile) : 0; }
ULONG WINAPI AVIFileRelease(PAVIFILE pfile) { return pfile ? pfile->lpVtbl->Release(pfile) : 0; }

HRESULT WINAPI AVIFileInfoW(PAVIFILE pfile, LPAVIFILEINFOW pfi, LONG lSize)
{
    return pfile ? pfile->lpVtbl->Info(pfile, pfi, lSize) : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIFileInfoA(PAVIFILE pfile, LPAVIFILEINFOA pfi, LONG lSize)
{
    if (!pfile || !pfi)
        return AVIERR_BADPARAM;
    AVIFILEINFOW w;
    HRESULT r = pfile->lpVtbl->Info(pfile, &w, sizeof w);
    if (FAILED(r))
        return r;
    AVIFILEINFOA a;
    memcpy(&a, &w, offsetof(AVIFILEINFOA, szFileType));
    av_w2a(w.szFileType, a.szFileType, sizeof a.szFileType);
    memcpy(pfi, &a, lSize < (LONG)sizeof a ? lSize : (LONG)sizeof a);
    return lSize < (LONG)sizeof a ? AVIERR_BUFFERTOOSMALL : S_OK;
}

HRESULT WINAPI AVIFileGetStream(PAVIFILE pfile, PAVISTREAM *ppavi, DWORD fccType, LONG lParam)
{
    return pfile ? pfile->lpVtbl->GetStream(pfile, ppavi, fccType, lParam) : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIFileCreateStreamW(PAVIFILE pfile, PAVISTREAM *ppavi, AVISTREAMINFOW *psi)
{
    return pfile ? pfile->lpVtbl->CreateStream(pfile, ppavi, psi) : AVIERR_BADHANDLE;
}

static void info_a2w(const AVISTREAMINFOA *a, AVISTREAMINFOW *w)
{
    memcpy(w, a, offsetof(AVISTREAMINFOW, szName));
    av_a2w(a->szName, w->szName, 64);
}

static void info_w2a(const AVISTREAMINFOW *w, AVISTREAMINFOA *a)
{
    memcpy(a, w, offsetof(AVISTREAMINFOA, szName));
    av_w2a(w->szName, a->szName, 64);
}

HRESULT WINAPI AVIFileCreateStreamA(PAVIFILE pfile, PAVISTREAM *ppavi, AVISTREAMINFOA *psi)
{
    if (!psi)
        return AVIERR_BADPARAM;
    AVISTREAMINFOW w;
    info_a2w(psi, &w);
    return AVIFileCreateStreamW(pfile, ppavi, &w);
}

HRESULT WINAPI AVIFileWriteData(PAVIFILE pfile, DWORD ckid, LPVOID lpData, LONG cbData)
{
    return pfile ? pfile->lpVtbl->WriteData(pfile, ckid, lpData, cbData) : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIFileReadData(PAVIFILE pfile, DWORD ckid, LPVOID lpData, LONG *lpcbData)
{
    return pfile ? pfile->lpVtbl->ReadData(pfile, ckid, lpData, lpcbData) : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIFileEndRecord(PAVIFILE pfile) { return pfile ? pfile->lpVtbl->EndRecord(pfile) : AVIERR_BADHANDLE; }

ULONG WINAPI AVIStreamAddRef(PAVISTREAM pavi) { return pavi ? pavi->lpVtbl->AddRef(pavi) : 0; }
ULONG WINAPI AVIStreamRelease(PAVISTREAM pavi) { return pavi ? pavi->lpVtbl->Release(pavi) : 0; }

HRESULT WINAPI AVIStreamInfoW(PAVISTREAM pavi, LPAVISTREAMINFOW psi, LONG lSize)
{
    return pavi ? pavi->lpVtbl->Info(pavi, psi, lSize) : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIStreamInfoA(PAVISTREAM pavi, LPAVISTREAMINFOA psi, LONG lSize)
{
    if (!pavi || !psi)
        return AVIERR_BADPARAM;
    AVISTREAMINFOW w;
    HRESULT r = pavi->lpVtbl->Info(pavi, &w, sizeof w);
    if (FAILED(r))
        return r;
    AVISTREAMINFOA a;
    info_w2a(&w, &a);
    memcpy(psi, &a, lSize < (LONG)sizeof a ? lSize : (LONG)sizeof a);
    return lSize < (LONG)sizeof a ? AVIERR_BUFFERTOOSMALL : S_OK;
}

LONG WINAPI AVIStreamFindSample(PAVISTREAM pavi, LONG lPos, LONG lFlags)
{
    return pavi ? pavi->lpVtbl->FindSample(pavi, lPos, lFlags) : -1;
}

HRESULT WINAPI AVIStreamReadFormat(PAVISTREAM pavi, LONG lPos, LPVOID lpFormat, LONG *lpcbFormat)
{
    return pavi ? pavi->lpVtbl->ReadFormat(pavi, lPos, lpFormat, lpcbFormat) : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIStreamSetFormat(PAVISTREAM pavi, LONG lPos, LPVOID lpFormat, LONG cbFormat)
{
    return pavi ? pavi->lpVtbl->SetFormat(pavi, lPos, lpFormat, cbFormat) : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIStreamReadData(PAVISTREAM pavi, DWORD fcc, LPVOID lp, LONG *lpcb)
{
    return pavi ? pavi->lpVtbl->ReadData(pavi, fcc, lp, lpcb) : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIStreamWriteData(PAVISTREAM pavi, DWORD fcc, LPVOID lp, LONG cb)
{
    return pavi ? pavi->lpVtbl->WriteData(pavi, fcc, lp, cb) : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIStreamRead(PAVISTREAM pavi, LONG lStart, LONG lSamples, LPVOID lpBuffer, LONG cbBuffer,
                             LONG *plBytes, LONG *plSamples)
{
    return pavi ? pavi->lpVtbl->Read(pavi, lStart, lSamples, lpBuffer, cbBuffer, plBytes, plSamples)
                : AVIERR_BADHANDLE;
}

HRESULT WINAPI AVIStreamWrite(PAVISTREAM pavi, LONG lStart, LONG lSamples, LPVOID lpBuffer, LONG cbBuffer,
                              DWORD dwFlags, LONG *plSampWritten, LONG *plBytesWritten)
{
    return pavi ? pavi->lpVtbl->Write(pavi, lStart, lSamples, lpBuffer, cbBuffer, dwFlags, plSampWritten,
                                      plBytesWritten)
                : AVIERR_BADHANDLE;
}

LONG WINAPI AVIStreamStart(PAVISTREAM pavi)
{
    AVISTREAMINFOW si;
    if (!pavi || FAILED(pavi->lpVtbl->Info(pavi, &si, sizeof si)))
        return -1;
    return (LONG)si.dwStart;
}

LONG WINAPI AVIStreamLength(PAVISTREAM pavi)
{
    AVISTREAMINFOW si;
    if (!pavi || FAILED(pavi->lpVtbl->Info(pavi, &si, sizeof si)))
        return -1;
    return (LONG)si.dwLength;
}

LONG WINAPI AVIStreamSampleToTime(PAVISTREAM pavi, LONG lSample)
{
    AVISTREAMINFOW si;
    if (!pavi || FAILED(pavi->lpVtbl->Info(pavi, &si, sizeof si)) || !si.dwRate || lSample < 0)
        return -1;
    /* rounded up, so TimeToSample(SampleToTime(n)) == n */
    return (LONG)(((vs64)lSample * si.dwScale * 1000 + si.dwRate - 1) / si.dwRate);
}

LONG WINAPI AVIStreamTimeToSample(PAVISTREAM pavi, LONG lTime)
{
    AVISTREAMINFOW si;
    if (!pavi || FAILED(pavi->lpVtbl->Info(pavi, &si, sizeof si)) || !si.dwScale || lTime < 0)
        return -1;
    LONG n = (LONG)((vs64)lTime * si.dwRate / ((vs64)si.dwScale * 1000));
    return n;
}

HRESULT WINAPI AVIStreamBeginStreaming(PAVISTREAM pavi, LONG lStart, LONG lEnd, LONG lRate) { return S_OK; }
HRESULT WINAPI AVIStreamEndStreaming(PAVISTREAM pavi) { return S_OK; }

PGETFRAME WINAPI AVIStreamGetFrameOpen(PAVISTREAM pavi, LPBITMAPINFOHEADER lpbiWanted)
{
    if (!pavi || pavi->lpVtbl != &av_stream_vtbl)
        return NULL;
    return av_getframe_open((AVISTREAMX *)pavi, lpbiWanted);
}

LPVOID WINAPI AVIStreamGetFrame(PGETFRAME pg, LONG lPos) { return pg ? pg->lpVtbl->GetFrame(pg, lPos) : NULL; }

HRESULT WINAPI AVIStreamGetFrameClose(PGETFRAME pg)
{
    if (pg)
        pg->lpVtbl->Release(pg);
    return S_OK;
}

HRESULT WINAPI AVIStreamOpenFromFileA(PAVISTREAM *ppavi, LPCSTR szFile, DWORD fccType, LONG lParam, UINT mode,
                                      CLSID *pclsidHandler)
{
    if (!ppavi)
        return AVIERR_BADPARAM;
    *ppavi = NULL;
    PAVIFILE f;
    HRESULT r = AVIFileOpenA(&f, szFile, mode, pclsidHandler);
    if (FAILED(r))
        return r;
    r = AVIFileGetStream(f, ppavi, fccType, lParam);
    AVIFileRelease(f);          /* the stream keeps the file open */
    return r;
}

HRESULT WINAPI AVIStreamOpenFromFileW(PAVISTREAM *ppavi, LPCWSTR szFile, DWORD fccType, LONG lParam, UINT mode,
                                      CLSID *pclsidHandler)
{
    char a[MAX_PATH];
    if (!szFile)
        return AVIERR_BADPARAM;
    av_w2a(szFile, a, sizeof a);
    return AVIStreamOpenFromFileA(ppavi, a, fccType, lParam, mode, pclsidHandler);
}

HRESULT WINAPI AVIStreamCreate(PAVISTREAM *ppavi, LONG lParam1, LONG lParam2, CLSID *pclsidHandler)
{
    if (ppavi)
        *ppavi = NULL;
    return AVIERR_UNSUPPORTED;
}

/* ------------------------------------------------------------------ saving */
HRESULT WINAPI AVISaveVA(LPCSTR szFile, CLSID *pclsidHandler, AVISAVECALLBACK lpfnCallback, int nStreams,
                         PAVISTREAM *ppavi, LPAVICOMPRESSOPTIONS *plpOptions)
{
    if (!szFile || nStreams <= 0 || !ppavi)
        return AVIERR_BADPARAM;
    PAVIFILE out;
    HRESULT r = AVIFileOpenA(&out, szFile, OF_CREATE | OF_WRITE, NULL);
    if (FAILED(r))
        return r;
    PAVISTREAM dst[MAX_WSTREAMS];
    LONG pos[MAX_WSTREAMS], len[MAX_WSTREAMS];
    int n = nStreams > MAX_WSTREAMS ? MAX_WSTREAMS : nStreams;
    LONG total = 0, done = 0;
    for (int i = 0; i < n; i++) {
        AVISTREAMINFOW si;
        dst[i] = NULL;
        if (FAILED(AVIStreamInfoW(ppavi[i], &si, sizeof si)))
            continue;
        si.dwLength = 0;
        if (FAILED(AVIFileCreateStreamW(out, &dst[i], &si)))
            continue;
        LONG fl = 0;
        AVIStreamReadFormat(ppavi[i], 0, NULL, &fl);
        BYTE *fmt = av_alloc(fl + 1);
        AVIStreamReadFormat(ppavi[i], 0, fmt, &fl);
        AVIStreamSetFormat(dst[i], 0, fmt, fl);
        av_free(fmt);
        pos[i] = AVIStreamStart(ppavi[i]);
        len[i] = AVIStreamLength(ppavi[i]);
        total += len[i];
    }
    BYTE *buf = NULL;
    LONG bufsize = 0;
    r = S_OK;
    BOOL more = TRUE;
    while (more && SUCCEEDED(r)) {
        more = FALSE;
        for (int i = 0; i < n; i++) {
            if (!dst[i] || pos[i] >= len[i])
                continue;
            more = TRUE;
            LONG bytes = 0, samples = 0;
            AVIStreamRead(ppavi[i], pos[i], AVISTREAMREAD_CONVENIENT, NULL, 0, &bytes, &samples);
            if (bytes > bufsize) {
                av_free(buf);
                buf = av_alloc(bytes + 16);
                bufsize = bytes;
            }
            if (FAILED(AVIStreamRead(ppavi[i], pos[i], samples, buf, bufsize, &bytes, &samples)) || !samples) {
                pos[i] = len[i];
                continue;
            }
            LONG key = AVIStreamFindSample(ppavi[i], pos[i], FIND_PREV | FIND_KEY) == pos[i];
            r = AVIStreamWrite(dst[i], pos[i], samples, buf, bytes, key ? AVIIF_KEYFRAME : 0, NULL, NULL);
            pos[i] += samples;
            done += samples;
        }
        if (lpfnCallback && total && lpfnCallback((int)((vs64)done * 100 / total))) {
            r = AVIERR_USERABORT;
            break;
        }
    }
    av_free(buf);
    for (int i = 0; i < n; i++)
        if (dst[i])
            AVIStreamRelease(dst[i]);
    AVIFileRelease(out);
    return r;
}

HRESULT WINAPI AVISaveVW(LPCWSTR szFile, CLSID *pclsidHandler, AVISAVECALLBACK lpfnCallback, int nStreams,
                         PAVISTREAM *ppavi, LPAVICOMPRESSOPTIONS *plpOptions)
{
    char a[MAX_PATH];
    if (!szFile)
        return AVIERR_BADPARAM;
    av_w2a(szFile, a, sizeof a);
    return AVISaveVA(a, pclsidHandler, lpfnCallback, nStreams, ppavi, plpOptions);
}

/* AVISave(file, handler, callback, nStreams, stream, options, stream, options, ...) */
HRESULT WINAPIV AVISaveA(LPCSTR szFile, CLSID *pclsidHandler, AVISAVECALLBACK lpfnCallback, int nStreams,
                         PAVISTREAM pfile, LPAVICOMPRESSOPTIONS lpOptions, ...)
{
    PAVISTREAM s[MAX_WSTREAMS];
    LPAVICOMPRESSOPTIONS o[MAX_WSTREAMS];
    if (nStreams <= 0)
        return AVIERR_BADPARAM;
    if (nStreams > MAX_WSTREAMS)
        nStreams = MAX_WSTREAMS;
    s[0] = pfile;
    o[0] = lpOptions;
    va_list ap;
    va_start(ap, lpOptions);
    for (int i = 1; i < nStreams; i++) {
        s[i] = va_arg(ap, PAVISTREAM);
        o[i] = va_arg(ap, LPAVICOMPRESSOPTIONS);
    }
    va_end(ap);
    return AVISaveVA(szFile, pclsidHandler, lpfnCallback, nStreams, s, o);
}

HRESULT WINAPIV AVISaveW(LPCWSTR szFile, CLSID *pclsidHandler, AVISAVECALLBACK lpfnCallback, int nStreams,
                         PAVISTREAM pfile, LPAVICOMPRESSOPTIONS lpOptions, ...)
{
    PAVISTREAM s[MAX_WSTREAMS];
    LPAVICOMPRESSOPTIONS o[MAX_WSTREAMS];
    if (nStreams <= 0)
        return AVIERR_BADPARAM;
    if (nStreams > MAX_WSTREAMS)
        nStreams = MAX_WSTREAMS;
    s[0] = pfile;
    o[0] = lpOptions;
    va_list ap;
    va_start(ap, lpOptions);
    for (int i = 1; i < nStreams; i++) {
        s[i] = va_arg(ap, PAVISTREAM);
        o[i] = va_arg(ap, LPAVICOMPRESSOPTIONS);
    }
    va_end(ap);
    return AVISaveVW(szFile, pclsidHandler, lpfnCallback, nStreams, s, o);
}

INT_PTR WINAPI AVISaveOptions(HWND hwnd, UINT uiFlags, int nStreams, PAVISTREAM *ppavi, LPAVICOMPRESSOPTIONS *plpOptions)
{
    /* no compressors to choose from: every stream is saved as it is */
    for (int i = 0; i < nStreams; i++)
        if (plpOptions && plpOptions[i])
            memset(plpOptions[i], 0, sizeof(AVICOMPRESSOPTIONS));
    return TRUE;
}

HRESULT WINAPI AVISaveOptionsFree(int nStreams, LPAVICOMPRESSOPTIONS *plpOptions) { return S_OK; }

HRESULT WINAPI AVIMakeCompressedStream(PAVISTREAM *ppsCompressed, PAVISTREAM ppsSource, AVICOMPRESSOPTIONS *lpOptions,
                                       CLSID *pclsidHandler)
{
    if (!ppsCompressed || !ppsSource)
        return AVIERR_BADPARAM;
    DWORD h = lpOptions ? lpOptions->fccHandler : 0;
    if (h && h != mmioFOURCC('D', 'I', 'B', ' ') && h != mmioFOURCC('d', 'i', 'b', ' ')) {
        *ppsCompressed = NULL;
        return AVIERR_NOCOMPRESSOR;
    }
    AVIStreamAddRef(ppsSource);
    *ppsCompressed = ppsSource;
    return S_OK;
}

HRESULT WINAPI AVIBuildFilterA(LPSTR lpszFilter, LONG cbFilter, BOOL fSaving)
{
    static const char f[] = "Video for Windows (*.avi)\0*.avi\0Wave files (*.wav)\0*.wav\0All files (*.*)\0*.*\0";
    if (!lpszFilter || cbFilter < (LONG)sizeof f)
        return AVIERR_BUFFERTOOSMALL;
    memcpy(lpszFilter, f, sizeof f);
    return S_OK;
}

HRESULT WINAPI AVIBuildFilterW(LPWSTR lpszFilter, LONG cbFilter, BOOL fSaving)
{
    char a[160];
    HRESULT r = AVIBuildFilterA(a, sizeof a, fSaving);
    if (FAILED(r))
        return r;
    int n = 0;
    while (a[n] || a[n + 1])
        n++;
    n += 2;
    if (cbFilter < n)
        return AVIERR_BUFFERTOOSMALL;
    for (int i = 0; i < n; i++)
        lpszFilter[i] = (BYTE)a[i];
    return S_OK;
}

HRESULT WINAPI AVIMakeFileFromStreams(PAVIFILE *ppfile, int nStreams, PAVISTREAM *papStreams)
{
    if (ppfile)
        *ppfile = NULL;
    return AVIERR_UNSUPPORTED;
}

HRESULT WINAPI AVIMakeStreamFromClipboard(UINT cfFormat, HANDLE hGlobal, PAVISTREAM *ppstream) { return AVIERR_UNSUPPORTED; }
HRESULT WINAPI AVIPutFileOnClipboard(PAVIFILE pf) { return AVIERR_UNSUPPORTED; }
HRESULT WINAPI AVIGetFromClipboard(PAVIFILE *lppf) { return AVIERR_UNSUPPORTED; }
HRESULT WINAPI AVIClearClipboard(void) { return S_OK; }

/* editing: the editable stream is the stream itself; cut/paste are refused */
HRESULT WINAPI CreateEditableStream(PAVISTREAM *ppsEditable, PAVISTREAM psSource)
{
    if (!ppsEditable)
        return AVIERR_BADPARAM;
    *ppsEditable = psSource;
    if (psSource)
        AVIStreamAddRef(psSource);
    return S_OK;
}
HRESULT WINAPI EditStreamCut(PAVISTREAM pavi, LONG *plStart, LONG *plLength, PAVISTREAM *ppResult) { return AVIERR_UNSUPPORTED; }
HRESULT WINAPI EditStreamCopy(PAVISTREAM pavi, LONG *plStart, LONG *plLength, PAVISTREAM *ppResult) { return AVIERR_UNSUPPORTED; }
HRESULT WINAPI EditStreamPaste(PAVISTREAM pavi, LONG *plPos, LONG *plLength, PAVISTREAM pstream, LONG lStart, LONG lEnd)
{
    return AVIERR_UNSUPPORTED;
}
HRESULT WINAPI EditStreamClone(PAVISTREAM pavi, PAVISTREAM *ppResult)
{
    return CreateEditableStream(ppResult, pavi);
}
HRESULT WINAPI EditStreamSetNameA(PAVISTREAM pavi, LPCSTR lpszName) { return AVIERR_UNSUPPORTED; }
HRESULT WINAPI EditStreamSetNameW(PAVISTREAM pavi, LPCWSTR lpszName) { return AVIERR_UNSUPPORTED; }
HRESULT WINAPI EditStreamSetInfoW(PAVISTREAM pavi, LPAVISTREAMINFOW lpInfo, LONG cbInfo)
{
    return pavi ? pavi->lpVtbl->SetInfo(pavi, lpInfo, cbInfo) : AVIERR_BADHANDLE;
}
HRESULT WINAPI EditStreamSetInfoA(PAVISTREAM pavi, LPAVISTREAMINFOA lpInfo, LONG cbInfo)
{
    if (!lpInfo)
        return AVIERR_BADPARAM;
    AVISTREAMINFOW w;
    info_a2w(lpInfo, &w);
    return EditStreamSetInfoW(pavi, &w, sizeof w);
}

/* the COM class object entry points of a DLL server */
HRESULT WINAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID *ppv)
{
    if (ppv)
        *ppv = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}
HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }
