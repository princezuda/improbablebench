/*
 * MCIAVI.DRV: the "avivideo" MCI device. The file is read through AVIFIL32,
 * pictures are decompressed with the Video Compression Manager (MSVFW32:
 * built-in or installed codecs) straight into a 32-bit picture, and the
 * audio (PCM, IMA/MS ADPCM, MPEG layer I/II) is decoded here for waveOut.
 * Everything else is the shared engine (win32/mcicore).
 */
#include "../mcicore/engine.c"
#include <vfw.h>
#include "../vidcore/adpcm.c"
#include "../vidcore/mpa.c"

typedef struct {
    media m;
    PAVIFILE f;
    PAVISTREAM vs, as;
    /* video */
    HIC hic;
    BYTE *vfmt;
    LONG vfmtcap;
    BITMAPINFOHEADER out;
    LONG vstart, vlen, vnext;
    LONG next_change;           /* next frame with a palette change, or -1 */
    BYTE *cbuf;
    LONG csize;
    /* audio */
    vc_afmt af;
    LONG astart, alen, anext;   /* stream samples (blocks) */
    int unit;                   /* PCM frames per stream sample */
    BYTE *araw;
    LONG arawcap;
    vs16 *pcm;
    int pcm_n, pcm_pos, pcm_cap;
    int skip;                   /* PCM frames to drop after a seek */
    mpa_dec *mpa;
    BYTE *es;
    int es_len, es_cap;
    BOOL mpeg_audio;
} avisrc;

static void src_close(media *mm)
{
    avisrc *s = (avisrc *)mm;
    if (s->hic) {
        ICDecompressEnd(s->hic);
        ICClose(s->hic);
    }
    if (s->vs)
        AVIStreamRelease(s->vs);
    if (s->as)
        AVIStreamRelease(s->as);
    if (s->f)
        AVIFileRelease(s->f);
    mpa_close(s->mpa);
    eng_free(s->vfmt);
    eng_free(s->cbuf);
    eng_free(s->araw);
    eng_free(s->pcm);
    eng_free(s->es);
    eng_free(s->m.rgb);
    eng_free(s);
    AVIFileExit();
}

/* ------------------------------------------------------------------ video */
static void load_format(avisrc *s, LONG frame)
{
    LONG n = s->vfmtcap;
    AVIStreamReadFormat(s->vs, s->vstart + frame, s->vfmt, &n);
    LONG nx = AVIStreamFindSample(s->vs, s->vstart + frame + 1, FIND_NEXT | FIND_FORMAT);
    s->next_change = nx < 0 ? -1 : nx - s->vstart;
}

static void decode_frame(avisrc *s, LONG k, int render)
{
    if (k < 0 || k >= s->vlen)
        return;
    if (s->next_change >= 0 && k >= s->next_change)
        load_format(s, k);
    LONG pos = s->vstart + k, bytes = 0, samples = 0;
    if (AVIStreamRead(s->vs, pos, 1, NULL, 0, &bytes, &samples) || bytes < 0)
        bytes = 0;
    if (bytes > s->csize) {
        eng_free(s->cbuf);
        s->cbuf = eng_alloc(bytes + 64);
        s->csize = s->cbuf ? bytes : 0;
    }
    if (bytes && AVIStreamRead(s->vs, pos, 1, s->cbuf, s->csize, &bytes, &samples))
        bytes = 0;
    BITMAPINFOHEADER *in = (BITMAPINFOHEADER *)s->vfmt;
    in->biSizeImage = bytes;
    DWORD flags = 0;
    if (!bytes)
        flags |= ICDECOMPRESS_NULLFRAME;
    if (AVIStreamFindSample(s->vs, pos, FIND_PREV | FIND_KEY) != pos)
        flags |= ICDECOMPRESS_NOTKEYFRAME;
    if (!render)
        flags |= ICDECOMPRESS_HURRYUP;
    if (ICDecompress(s->hic, flags, in, s->cbuf, &s->out, s->m.rgb) == ICERR_OK && render)
        s->m.have_picture = 1;
}

static int src_peek(media *mm, vs64 *us)
{
    avisrc *s = (avisrc *)mm;
    if (!s->hic || s->vnext >= s->vlen)
        return 0;
    *us = eng_frame_us(mm, s->vnext);
    return 1;
}

static void src_take(media *mm, int render)
{
    avisrc *s = (avisrc *)mm;
    decode_frame(s, s->vnext, render);
    s->vnext++;
}

static void src_catchup(media *mm, vs64 us)
{
    avisrc *s = (avisrc *)mm;
    LONG k = (LONG)eng_us_frame(mm, us);
    if (k >= s->vlen)
        k = s->vlen - 1;
    LONG key = AVIStreamFindSample(s->vs, s->vstart + k, FIND_PREV | FIND_KEY) - s->vstart;
    if (key > s->vnext)
        s->vnext = key;
}

/* ------------------------------------------------------------------ audio */
static BOOL pcm_room(avisrc *s, int frames)
{
    int need = frames * s->af.channels;
    if (need <= s->pcm_cap)
        return TRUE;
    eng_free(s->pcm);
    s->pcm = eng_alloc(need * 2 + 64);
    s->pcm_cap = s->pcm ? need : 0;
    return s->pcm != NULL;
}

/* decode the next unit of audio into s->pcm */
static BOOL audio_unit(avisrc *s)
{
    s->pcm_n = s->pcm_pos = 0;
    if (s->anext >= s->alen && (!s->mpeg_audio || s->es_len < 4))
        return FALSE;
    int ch = s->af.channels;
    if (s->mpeg_audio) {
        for (;;) {
            /* a whole frame in the buffer? */
            int p = 0;
            while (p + 4 <= s->es_len && !(s->es[p] == 0xFF && (s->es[p + 1] & 0xE0) == 0xE0 &&
                                         mpa_header(s->es + p, NULL, NULL, NULL, NULL)))
                p++;
            int len = p + 4 <= s->es_len ? mpa_header(s->es + p, NULL, NULL, NULL, NULL) : 0;
            if (len && p + len <= s->es_len) {
                pcm_room(s, 1152);
                int c, r;
                int n = mpa_decode_frame(s->mpa, s->es + p, len, s->pcm, &c, &r);
                memmove(s->es, s->es + p + len, s->es_len - p - len);
                s->es_len -= p + len;
                if (c != ch) {
                    /* channel count changed mid-stream: fold or duplicate */
                    if (c == 2 && ch == 1)
                        for (int i = 0; i < n; i++)
                            s->pcm[i] = (vs16)((s->pcm[2 * i] + s->pcm[2 * i + 1]) / 2);
                    else if (c == 1 && ch == 2)
                        for (int i = n - 1; i >= 0; i--)
                            s->pcm[2 * i] = s->pcm[2 * i + 1] = s->pcm[i];
                }
                s->pcm_n = n;
                return n > 0;
            }
            if (p > 0 && p + 4 > s->es_len) {
                memmove(s->es, s->es + p, s->es_len - p);
                s->es_len -= p;
            }
            if (s->anext >= s->alen)
                return FALSE;
            LONG bytes = 0, samples = 0;
            if (AVIStreamRead(s->as, s->astart + s->anext, AVISTREAMREAD_CONVENIENT, NULL, 0, &bytes, &samples) ||
                !samples) {
                s->anext = s->alen;
                return FALSE;
            }
            if (s->es_len + bytes > s->es_cap) {
                int nc = s->es_len + bytes + 8192;
                BYTE *nb = eng_alloc(nc);
                if (!nb)
                    return FALSE;
                memcpy(nb, s->es, s->es_len);
                eng_free(s->es);
                s->es = nb;
                s->es_cap = nc;
            }
            AVIStreamRead(s->as, s->astart + s->anext, samples, s->es + s->es_len, bytes, &bytes, &samples);
            s->es_len += bytes;
            s->anext += samples ? samples : 1;
        }
    }
    if (s->af.tag == VC_WAVE_PCM) {
        LONG want = 4096 / s->af.block_align;
        if (want < 1)
            want = 1;
        if (want > s->alen - s->anext)
            want = s->alen - s->anext;
        LONG need = want * s->af.block_align;
        if (need > s->arawcap) {
            eng_free(s->araw);
            s->araw = eng_alloc(need + 16);
            s->arawcap = s->araw ? need : 0;
        }
        LONG bytes = 0, samples = 0;
        if (AVIStreamRead(s->as, s->astart + s->anext, want, s->araw, s->arawcap, &bytes, &samples) || !samples) {
            s->anext = s->alen;
            return FALSE;
        }
        s->anext += samples;
        pcm_room(s, samples);
        int n = samples * ch;
        if (s->af.bits == 8)
            for (int i = 0; i < n; i++)
                s->pcm[i] = (vs16)((s->araw[i] - 128) << 8);
        else
            memcpy(s->pcm, s->araw, n * 2);
        s->pcm_n = samples;
        return TRUE;
    }
    /* ADPCM: one block per stream sample */
    LONG ba = s->af.block_align;
    if (ba > s->arawcap) {
        eng_free(s->araw);
        s->araw = eng_alloc(ba + 16);
        s->arawcap = s->araw ? ba : 0;
    }
    LONG bytes = 0, samples = 0;
    if (AVIStreamRead(s->as, s->astart + s->anext, 1, s->araw, s->arawcap, &bytes, &samples) || !bytes) {
        s->anext = s->alen;
        return FALSE;
    }
    s->anext++;
    pcm_room(s, s->af.samples_per_block + 8);
    int n = s->af.tag == VC_WAVE_IMAADPCM ? vc_ima_block(&s->af, s->araw, bytes, s->pcm)
                                          : vc_msadpcm_block(&s->af, s->araw, bytes, s->pcm);
    s->pcm_n = n;
    return n > 0;
}

static int src_audio(media *mm, vs16 *out, int frames)
{
    avisrc *s = (avisrc *)mm;
    int ch = s->af.channels, done = 0;
    while (done < frames) {
        if (s->pcm_pos >= s->pcm_n && !audio_unit(s))
            break;
        if (s->skip) {
            int k = s->pcm_n - s->pcm_pos < s->skip ? s->pcm_n - s->pcm_pos : s->skip;
            s->pcm_pos += k;
            s->skip -= k;
            continue;
        }
        int k = s->pcm_n - s->pcm_pos;
        if (k > frames - done)
            k = frames - done;
        memcpy(out + done * ch, s->pcm + s->pcm_pos * ch, k * ch * 2);
        s->pcm_pos += k;
        done += k;
    }
    return done;
}

static void src_seek(media *mm, vs64 us)
{
    avisrc *s = (avisrc *)mm;
    if (s->hic && s->vlen) {
        LONG k = (LONG)eng_us_frame(mm, us);
        if (k >= s->vlen)
            k = s->vlen - 1;
        if (k < 0)
            k = 0;
        LONG key = AVIStreamFindSample(s->vs, s->vstart + k, FIND_PREV | FIND_KEY) - s->vstart;
        if (key < 0 || key > k)
            key = 0;
        load_format(s, key);
        for (LONG f = key; f < k; f++)
            decode_frame(s, f, 0);
        s->vnext = k;
    }
    if (s->as) {
        vs64 frame = us * s->af.rate / 1000000;
        s->pcm_n = s->pcm_pos = 0;
        s->es_len = 0;
        if (s->mpeg_audio) {
            /* no sample-accurate index: by time through the stream's own rate */
            AVISTREAMINFOW si;
            AVIStreamInfoW(s->as, &si, sizeof si);
            s->anext = si.dwScale ? (LONG)(us * si.dwRate / ((vs64)si.dwScale * 1000000)) : 0;
            s->skip = 0;
        } else {
            s->anext = (LONG)(frame / s->unit);
            s->skip = (int)(frame % s->unit);
        }
        if (s->anext > s->alen)
            s->anext = s->alen;
    }
}

static const media_ops avi_ops = { src_close, src_seek, src_peek, src_take, src_catchup, src_audio };

static media *avi_open(const char *path, DWORD *err)
{
    AVIFileInit();
    avisrc *s = eng_alloc(sizeof *s);
    if (!s) {
        *err = MCIERR_OUT_OF_MEMORY;
        return NULL;
    }
    s->m.ops = &avi_ops;
    HRESULT r = AVIFileOpenA(&s->f, path, OF_READ | OF_SHARE_DENY_WRITE, NULL);
    if (r) {
        *err = r == AVIERR_FILEOPEN ? MCIERR_FILE_NOT_FOUND : MCIERR_INVALID_FILE;
        s->f = NULL;
        src_close(&s->m);
        return NULL;
    }
    char vinfo[40] = "", ainfo[40] = "";
    if (!AVIFileGetStream(s->f, &s->vs, streamtypeVIDEO, 0)) {
        AVISTREAMINFOW si;
        AVIStreamInfoW(s->vs, &si, sizeof si);
        LONG n = 0;
        AVIStreamReadFormat(s->vs, 0, NULL, &n);
        s->vfmtcap = n + 1024;
        s->vfmt = eng_alloc(s->vfmtcap + 64);
        load_format(s, 0);
        BITMAPINFOHEADER *in = (BITMAPINFOHEADER *)s->vfmt;
        int h = in->biHeight < 0 ? -in->biHeight : in->biHeight;
        memset(&s->out, 0, sizeof s->out);
        s->out.biSize = sizeof s->out;
        s->out.biWidth = in->biWidth;
        s->out.biHeight = -h;
        s->out.biPlanes = 1;
        s->out.biBitCount = 32;
        s->out.biCompression = BI_RGB;
        s->out.biSizeImage = in->biWidth * h * 4;
        s->hic = ICLocate(ICTYPE_VIDEO, si.fccHandler, in, &s->out, ICMODE_DECOMPRESS);
        char fcc[5] = { 0 };
        DWORD c = in->biCompression;
        if (c <= 3)
            lstrcpyA(fcc, c == 0 ? "RGB" : c == 3 ? "BITF" : "RLE");
        else
            memcpy(fcc, &c, 4);
        if (s->hic && ICDecompressBegin(s->hic, in, &s->out) == ICERR_OK) {
            s->m.has_video = 1;
            s->m.w = in->biWidth;
            s->m.h = h;
            s->m.bpp = in->biBitCount;
            s->m.rgb = eng_alloc((size_t)in->biWidth * h * 4 + 64);
            s->vstart = (LONG)si.dwStart;
            s->vlen = (LONG)si.dwLength;
            s->m.fps_num = si.dwRate ? si.dwRate : 15;
            s->m.fps_den = si.dwScale ? si.dwScale : 1;
            s->m.nframes = s->vlen;
            s->m.length_us = eng_frame_us(&s->m, s->vlen);
            rtl_snprintf(vinfo, sizeof vinfo, ", video %s %d-bit", fcc, in->biBitCount);
        } else {
            if (s->hic)
                ICClose(s->hic);
            s->hic = NULL;
            rtl_snprintf(vinfo, sizeof vinfo, ", no decompressor for %s", fcc);
        }
    }
    if (!AVIFileGetStream(s->f, &s->as, streamtypeAUDIO, 0)) {
        LONG n = 0;
        AVIStreamReadFormat(s->as, 0, NULL, &n);
        BYTE *w = eng_alloc(n + 64);
        AVIStreamReadFormat(s->as, 0, w, &n);
        AVISTREAMINFOW si;
        AVIStreamInfoW(s->as, &si, sizeof si);
        if (vc_afmt_parse(&s->af, w, n)) {
            s->astart = (LONG)si.dwStart;
            s->alen = (LONG)si.dwLength;
            s->mpeg_audio = s->af.tag == VC_WAVE_MPEG || s->af.tag == VC_WAVE_MP3;
            s->unit = s->af.tag == VC_WAVE_PCM ? 1 : s->af.samples_per_block ? s->af.samples_per_block : 1;
            if (s->mpeg_audio)
                s->mpa = mpa_open();
            s->m.has_audio = 1;
            s->m.arate = s->af.rate;
            s->m.achan = s->af.channels;
            static const char *names[] = { "PCM", "MS ADPCM", "IMA ADPCM", "MPEG audio" };
            int ni = s->af.tag == 1 ? 0 : s->af.tag == 2 ? 1 : s->af.tag == 0x11 ? 2 : 3;
            rtl_snprintf(ainfo, sizeof ainfo, ", %s %d Hz", names[ni], s->af.rate);
            if (!s->m.has_video && si.dwRate) {
                s->m.length_us = (vs64)s->alen * si.dwScale * 1000000 / si.dwRate;
                s->m.fps_num = 15;
                s->m.fps_den = 1;
                s->m.nframes = (vu32)eng_us_frame(&s->m, s->m.length_us);
            }
        } else {
            AVIStreamRelease(s->as);
            s->as = NULL;
        }
        eng_free(w);
    }
    if (!s->m.has_video && !s->m.has_audio) {
        *err = s->vs ? MCIERR_AVI_NOCOMPRESSOR : MCIERR_INVALID_FILE;
        src_close(&s->m);
        return NULL;
    }
    rtl_snprintf(s->m.info, sizeof s->m.info, "%s%s", vinfo, ainfo);
    return &s->m;
}

static const eng_driver avi_driver = { "Video for Windows (Infinity AVI player)", "AVIWnd32", MCI_FORMAT_FRAMES,
                                       avi_open };

LRESULT WINAPI DriverProc(DWORD_PTR id, HDRVR h, UINT msg, LPARAM p1, LPARAM p2)
{
    return eng_driver_proc(&avi_driver, id, h, msg, p1, p2);
}
