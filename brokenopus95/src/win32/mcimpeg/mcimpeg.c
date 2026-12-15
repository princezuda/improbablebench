/*
 * MCIMPEG.DRV: the "mpegvideo" MCI device. MPEG-1 system streams (.mpg,
 * .mpeg, .mpe), elementary video (.m1v), elementary audio (.mp2, .mp1,
 * .mpa; layer III decodes as silence) and VideoCD .DAT files (RIFF CDXA:
 * raw 2352-byte sectors). Pictures come in display order from the vidcore
 * MPEG-1 decoder with their PTS; audio frames carry their own PTS, so the
 * two stay locked to one timeline (the SCR/PTS base of the file) and the
 * engine's wave clock drives both.
 */
#include "../mcicore/engine.c"
#include "../vidcore/mpeg1v.c"
#include "../vidcore/mps.c"
#include "../vidcore/mpa.c"

/* YCbCr -> RGB lives with the other converters */
int vc_crv[256], vc_cbu[256], vc_cgu[256], vc_cgv[256], vc_yy[256];
int vc_tables_ready;

void vc_yuv_tables(void)
{
    if (vc_tables_ready)
        return;
    for (int i = 0; i < 256; i++) {
        vc_yy[i] = (i - 16) * 76309 + 32768;
        vc_crv[i] = (i - 128) * 104597;
        vc_cgv[i] = (i - 128) * 53279;
        vc_cgu[i] = (i - 128) * 25675;
        vc_cbu[i] = (i - 128) * 132201;
    }
    vc_tables_ready = 1;
}

void vc_yuv420_to_rgb32(const vu8 *y, int ys, const vu8 *u, const vu8 *v, int cs, int w, int h, vu32 *out,
                        int ostride)
{
    vc_yuv_tables();
    for (int j = 0; j < h; j++) {
        const vu8 *yr = y + (size_t)j * ys, *ur = u + (size_t)(j >> 1) * cs, *vr = v + (size_t)(j >> 1) * cs;
        vu32 *o = (vu32 *)((vu8 *)out + (size_t)j * ostride);
        for (int i = 0; i < w; i += 2) {
            int uu = ur[i >> 1], vv = vr[i >> 1];
            int rv = vc_crv[vv], gv = vc_cgv[vv] + vc_cgu[uu], bu = vc_cbu[uu];
            for (int k = 0; k < 2 && i + k < w; k++) {
                int l = vc_yy[yr[i + k]];
                o[i + k] = ((vu32)vc_clamp255((l + rv) >> 16) << 16) | ((vu32)vc_clamp255((l - gv) >> 16) << 8) |
                           (vu32)vc_clamp255((l + bu) >> 16);
            }
        }
    }
}

enum { K_PS, K_VIDEO, K_AUDIO };

#define RBUF (256 * 1024)
#define APTS 64

typedef struct {
    media m;
    HANDLE h;
    vu64 fsize;
    int kind;
    BOOL cdxa;
    vu64 data_off;              /* first sector (CDXA) */
    vu64 lsize;                 /* logical stream size */
    /* demux input */
    vu8 *buf;
    vu32 blen, bpos;
    vu64 boff;                  /* logical offset of buf[0] */
    BOOL eof;
    /* decoders */
    mpv_dec *vd;
    mpa_dec *ad;
    int audio_id;
    vu8 *aes;
    vu32 alen, acap;
    struct {
        vu32 off;
        vu64 pts;
    } apts[APTS];
    int napts;
    vs16 pcm[1152 * 2];
    int pcm_n, pcm_pos;
    vs64 a_next;                /* time of the next PCM frame the engine will get */
    vs64 a_frame_t;             /* time of the frame after the last decoded one */
    int a_silence;              /* frames of silence still to insert */
    /* timing */
    vu64 base_pts;
    BOOL have_base;
    vs64 last_t;
    vs64 frame_us;
    /* pending picture */
    mpv_picture *pend;
    BOOL have_pend;
    vs64 pend_t;
    vs64 skip_until;
    int skip_b;
    BOOL vflushed;
} mpgsrc;

/* ------------------------------------------------------------------ logical reads (CDXA sectors are unwrapped) */
static DWORD phys_read(mpgsrc *s, vu64 off, void *out, DWORD n)
{
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)off;
    DWORD got = 0;
    if (SetFilePointerEx(s->h, li, NULL, FILE_BEGIN))
        ReadFile(s->h, out, n, &got, NULL);
    return got;
}

static DWORD lread(mpgsrc *s, vu64 off, void *out, DWORD n)
{
    if (off >= s->lsize)
        return 0;
    if (off + n > s->lsize)
        n = (DWORD)(s->lsize - off);
    if (!s->cdxa)
        return phys_read(s, off, out, n);
    DWORD done = 0;
    while (done < n) {
        vu64 sec = (off + done) / 2324, in = (off + done) % 2324;
        DWORD take = (DWORD)(2324 - in);
        if (take > n - done)
            take = n - done;
        DWORD got = phys_read(s, s->data_off + sec * 2352 + 24 + in, (BYTE *)out + done, take);
        done += got;
        if (got < take)
            break;
    }
    return done;
}

static void demux_at(mpgsrc *s, vu64 off)
{
    s->boff = off;
    s->blen = s->bpos = 0;
    s->eof = FALSE;
}

static BOOL refill(mpgsrc *s)
{
    if (s->eof)
        return FALSE;
    if (s->bpos > 0) {
        memmove(s->buf, s->buf + s->bpos, s->blen - s->bpos);
        s->boff += s->bpos;
        s->blen -= s->bpos;
        s->bpos = 0;
    }
    DWORD got = lread(s, s->boff + s->blen, s->buf + s->blen, RBUF - s->blen);
    if (!got)
        s->eof = TRUE;
    s->blen += got;
    return got != 0;
}

/* ------------------------------------------------------------------ audio elementary stream bytes */
static void aes_add(mpgsrc *s, const vu8 *d, vu32 n, int has_pts, vu64 pts)
{
    if (s->alen + n > s->acap) {
        vu32 nc = s->acap ? s->acap * 2 : 65536;
        while (nc < s->alen + n)
            nc *= 2;
        vu8 *nb = eng_alloc(nc);
        if (!nb)
            return;
        memcpy(nb, s->aes, s->alen);
        eng_free(s->aes);
        s->aes = nb;
        s->acap = nc;
    }
    if (has_pts && s->napts < APTS) {
        s->apts[s->napts].off = s->alen;
        s->apts[s->napts].pts = pts;
        s->napts++;
    }
    memcpy(s->aes + s->alen, d, n);
    s->alen += n;
}

static void aes_drop(mpgsrc *s, vu32 n)
{
    memmove(s->aes, s->aes + n, s->alen - n);
    s->alen -= n;
    int k = 0;
    for (int i = 0; i < s->napts; i++) {
        if (s->apts[i].off < n)
            continue;
        s->apts[k].off = s->apts[i].off - n;
        s->apts[k].pts = s->apts[i].pts;
        k++;
    }
    s->napts = k;
}

/* one demux step: returns 0 at the end of the file */
static int pump(mpgsrc *s)
{
    if (s->kind != K_PS) {
        if (s->bpos >= s->blen && !refill(s))
            return 0;
        vu32 n = s->blen - s->bpos;
        if (n > 32768)
            n = 32768;
        if (s->kind == K_VIDEO)
            mpv_feed(s->vd, s->buf + s->bpos, n, 0, 0);
        else
            aes_add(s, s->buf + s->bpos, n, 0, 0);
        s->bpos += n;
        return 1;
    }
    for (int tries = 0; tries < 64; tries++) {
        if (s->blen - s->bpos < 65536 + 16 && !s->eof)
            refill(s);
        if (s->bpos + 4 > s->blen)
            return 0;
        mps_packet pk;
        int used = mps_parse(s->buf + s->bpos, s->blen - s->bpos, &pk);
        if (used == 0) {
            if (s->eof)
                return 0;
            if (!refill(s) && s->eof)
                return 0;
            continue;
        }
        if (used < 0) {
            s->bpos += (vu32)-used;
            continue;
        }
        s->bpos += used;
        if (!pk.data)
            continue;
        if (pk.stream_id >= 0xE0 && pk.stream_id <= 0xEF && s->m.has_video) {
            mpv_feed(s->vd, pk.data, pk.len, pk.has_pts, pk.pts);
            return 1;
        }
        if (pk.stream_id >= 0xC0 && pk.stream_id <= 0xDF) {
            if (!s->audio_id)
                s->audio_id = pk.stream_id;
            if (pk.stream_id == s->audio_id && s->m.has_audio)
                aes_add(s, pk.data, pk.len, pk.has_pts, pk.pts);
            return 1;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ video */
static vs64 pts_us(mpgsrc *s, vu64 pts)
{
    vs64 d = (vs64)(pts - s->base_pts);
    if (d < -(vs64)90000 * 3600)
        d += (vs64)1 << 33;     /* wrapped */
    return d * 1000000 / 90000;
}

static int src_peek(media *mm, vs64 *us)
{
    mpgsrc *s = (mpgsrc *)mm;
    if (!s->m.has_video)
        return 0;
    for (int guard = 0; guard < 200000; guard++) {
        if (s->have_pend) {
            *us = s->pend_t;
            return 1;
        }
        mpv_picture *p = mpv_next(s->vd, s->skip_b);
        if (p) {
            vs64 t = p->pts_valid && s->have_base ? pts_us(s, p->pts) : s->last_t + s->frame_us;
            if (t < 0)
                t = 0;
            s->last_t = t;
            if (!p->y)
                continue;           /* a B picture skipped while catching up */
            if (s->skip_until >= 0 && t + s->frame_us / 2 <= s->skip_until)
                continue;
            s->skip_until = -1;
            s->skip_b = 0;
            s->pend = p;
            s->pend_t = t;
            s->have_pend = TRUE;
            continue;
        }
        if (!pump(s)) {
            if (s->vflushed)
                return 0;
            mpv_flush(s->vd);
            s->vflushed = TRUE;
        }
    }
    return 0;
}

static void src_take(media *mm, int render)
{
    mpgsrc *s = (mpgsrc *)mm;
    if (!s->have_pend)
        return;
    if (render && s->pend->y) {
        vc_yuv420_to_rgb32(s->pend->y, s->pend->ys, s->pend->u, s->pend->v, s->pend->cs, s->m.w, s->m.h, s->m.rgb,
                           s->m.w * 4);
        s->m.have_picture = 1;
    }
    s->have_pend = FALSE;
}

static void src_catchup(media *mm, vs64 us)
{
    mpgsrc *s = (mpgsrc *)mm;
    s->skip_b = 1;
    s->skip_until = us;
    s->have_pend = FALSE;
}

/* ------------------------------------------------------------------ audio */
static BOOL audio_frame(mpgsrc *s)
{
    for (;;) {
        vu32 p = 0;
        while (p + 4 <= s->alen && !(s->aes[p] == 0xFF && (s->aes[p + 1] & 0xE0) == 0xE0 &&
                                   mpa_header(s->aes + p, NULL, NULL, NULL, NULL)))
            p++;
        int len = p + 4 <= s->alen ? mpa_header(s->aes + p, NULL, NULL, NULL, NULL) : 0;
        if (len && p + len <= s->alen) {
            /* the frame's time: its own PTS, or the one after the last frame */
            vs64 ft = s->a_frame_t;
            for (int i = 0; i < s->napts; i++)
                if (s->apts[i].off <= p + 3 && s->have_base) {
                    ft = pts_us(s, s->apts[i].pts);
                }
            int ch, rate;
            int n = mpa_decode_frame(s->ad, s->aes + p, len, s->pcm, &ch, &rate);
            aes_drop(s, p + len);
            if (n <= 0)
                continue;
            if (ch != s->m.achan) {
                if (ch == 2)
                    for (int i = 0; i < n; i++)
                        s->pcm[i] = (vs16)((s->pcm[2 * i] + s->pcm[2 * i + 1]) / 2);
                else
                    for (int i = n - 1; i >= 0; i--)
                        s->pcm[2 * i] = s->pcm[2 * i + 1] = s->pcm[i];
            }
            vs64 dur = (vs64)n * 1000000 / s->m.arate;
            s->a_frame_t = ft + dur;
            s->pcm_n = n;
            s->pcm_pos = 0;
            /* line the frame up with the timeline */
            if (ft > s->a_next + 30000) {
                vs64 gap = ft - s->a_next;
                if (gap > 2000000)
                    gap = 2000000;
                s->a_silence = (int)(gap * s->m.arate / 1000000);
            } else if (ft + dur <= s->a_next) {
                continue;           /* entirely before the play position */
            } else if (ft < s->a_next) {
                s->pcm_pos = (int)((s->a_next - ft) * s->m.arate / 1000000);
            }
            return TRUE;
        }
        if (p > 0 && p + 4 > s->alen)
            aes_drop(s, p);
        if (!pump(s))
            return FALSE;
    }
}

static int src_audio(media *mm, vs16 *out, int frames)
{
    mpgsrc *s = (mpgsrc *)mm;
    int ch = s->m.achan, done = 0;
    while (done < frames) {
        if (s->a_silence) {
            int k = s->a_silence < frames - done ? s->a_silence : frames - done;
            memset(out + done * ch, 0, k * ch * 2);
            s->a_silence -= k;
            done += k;
            continue;
        }
        if (s->pcm_pos >= s->pcm_n && !audio_frame(s))
            break;
        if (s->a_silence)
            continue;
        int k = s->pcm_n - s->pcm_pos;
        if (k > frames - done)
            k = frames - done;
        memcpy(out + done * ch, s->pcm + s->pcm_pos * ch, k * ch * 2);
        s->pcm_pos += k;
        done += k;
    }
    s->a_next += (vs64)done * 1000000 / (s->m.arate ? s->m.arate : 1);
    return done;
}

/* ------------------------------------------------------------------ seeking */
static void src_seek(media *mm, vs64 us)
{
    mpgsrc *s = (mpgsrc *)mm;
    mpv_reset(s->vd);
    s->alen = 0;
    s->napts = 0;
    s->pcm_n = s->pcm_pos = 0;
    s->a_silence = 0;
    s->have_pend = FALSE;
    s->vflushed = FALSE;
    s->skip_b = 0;
    vu64 off = 0;
    if (us > s->frame_us && s->kind == K_PS && s->m.length_us > 0) {
        /* by the average rate, a second early so the I picture before the target is caught */
        vs64 back = us - 1000000;
        if (back > 0)
            off = (vu64)((double)s->lsize * back / s->m.length_us);
    } else if (us > 0 && s->kind == K_AUDIO && s->m.length_us > 0) {
        off = (vu64)((double)s->lsize * us / s->m.length_us);
    }
    if (off > s->lsize)
        off = s->lsize;
    demux_at(s, off);
    s->last_t = off ? us - 1000000 : -s->frame_us;
    s->skip_until = us > 0 ? us : -1;
    s->a_next = us;
    s->a_frame_t = off ? us : 0;
    if (s->kind == K_VIDEO)
        s->skip_b = us > 0;
}

/* ------------------------------------------------------------------ open */
static void src_close(media *mm)
{
    mpgsrc *s = (mpgsrc *)mm;
    if (s->h != INVALID_HANDLE_VALUE && s->h)
        CloseHandle(s->h);
    mpv_close(s->vd);
    mpa_close(s->ad);
    eng_free(s->buf);
    eng_free(s->aes);
    eng_free(s->m.rgb);
    eng_free(s);
}

static const media_ops mpg_ops = { src_close, src_seek, src_peek, src_take, src_catchup, src_audio };

static int find(const vu8 *b, int n, int code)
{
    for (int i = 0; i + 4 <= n; i++)
        if (!b[i] && !b[i + 1] && b[i + 2] == 1 && b[i + 3] == code)
            return i;
    return -1;
}

/* the largest PTS in a stretch of a system stream */
/* the latest video PTS seen by scan_pts (probing is single-threaded per open) */
static vu64 scan_last_v;
static int scan_have_lv;

static void scan_pts(const vu8 *b, int n, vu64 *first_v, vu64 *first_a, vu64 *last, int *have_v, int *have_a,
                     int *have_last)
{
    for (int i = 0; i + 6 <= n; i++) {
        if (b[i] || b[i + 1] || b[i + 2] != 1 || b[i + 3] < 0xC0 || b[i + 3] > 0xEF)
            continue;
        mps_packet pk;
        int used = mps_parse(b + i, n - i, &pk);
        if (used <= 0 || !pk.data || !pk.has_pts)
            continue;
        BOOL video = b[i + 3] >= 0xE0;
        if (video && !*have_v) {
            *first_v = pk.pts;
            *have_v = 1;
        }
        if (!video && !*have_a) {
            *first_a = pk.pts;
            *have_a = 1;
        }
        if (!*have_last || pk.pts > *last)
            *last = pk.pts;
        *have_last = 1;
        if (video && (!scan_have_lv || pk.pts > scan_last_v)) {
            scan_last_v = pk.pts;
            scan_have_lv = 1;
        }
        i += used - 1;
    }
}

static media *mpg_open(const char *path, DWORD *err)
{
    mpgsrc *s = eng_alloc(sizeof *s);
    if (!s) {
        *err = MCIERR_OUT_OF_MEMORY;
        return NULL;
    }
    s->m.ops = &mpg_ops;
    s->h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (s->h == INVALID_HANDLE_VALUE) {
        eng_free(s);
        *err = MCIERR_FILE_NOT_FOUND;
        return NULL;
    }
    LARGE_INTEGER sz;
    GetFileSizeEx(s->h, &sz);
    s->fsize = s->lsize = (vu64)sz.QuadPart;
    s->buf = eng_alloc(RBUF + 64);
    s->vd = mpv_open();
    s->ad = mpa_open();
    int probe_n = 1 << 20;
    vu8 *pr = eng_alloc(probe_n + 16);
    if (!s->buf || !s->vd || !s->ad || !pr) {
        eng_free(pr);
        src_close(&s->m);
        *err = MCIERR_OUT_OF_MEMORY;
        return NULL;
    }
    /* VideoCD: RIFF CDXA, the 'data' chunk holds raw sectors */
    vu8 hdr[64];
    DWORD hn = phys_read(s, 0, hdr, sizeof hdr);
    if (hn >= 12 && !memcmp(hdr, "RIFF", 4) && !memcmp(hdr + 8, "CDXA", 4)) {
        vu64 off = 12;
        while (off + 8 <= s->fsize) {
            vu8 c[8];
            if (phys_read(s, off, c, 8) < 8)
                break;
            vu32 csz = VC_RL32(c + 4);
            if (!memcmp(c, "data", 4)) {
                s->cdxa = TRUE;
                s->data_off = off + 8;
                vu64 bytes = csz;
                if (s->data_off + bytes > s->fsize)
                    bytes = s->fsize - s->data_off;
                s->lsize = bytes / 2352 * 2324;
                break;
            }
            off += 8 + csz + (csz & 1);
        }
    }
    int n = (int)lread(s, 0, pr, probe_n);
    int start = 0;
    if (n > 10 && !memcmp(pr, "ID3", 3))
        start = 10 + ((pr[6] & 127) << 21 | (pr[7] & 127) << 14 | (pr[8] & 127) << 7 | (pr[9] & 127));
    int sc = find(pr, n > 65536 ? 65536 : n, 0xBA);
    if (sc >= 0 && sc < 4096)
        s->kind = K_PS;
    else if (n >= 4 && !pr[0] && !pr[1] && pr[2] == 1 && pr[3] == 0xB3)
        s->kind = K_VIDEO;
    else if (start + 4 <= n && pr[start] == 0xFF && (pr[start + 1] & 0xE0) == 0xE0)
        s->kind = K_AUDIO;
    else {
        eng_free(pr);
        src_close(&s->m);
        *err = MCIERR_INVALID_FILE;
        return NULL;
    }
    /* the picture size and rate from the first sequence header */
    int sh = s->kind == K_AUDIO ? -1 : find(pr, n, 0xB3);
    if (sh >= 0 && sh + 8 <= n) {
        const vu8 *q = pr + sh + 4;
        s->m.w = (q[0] << 4) | (q[1] >> 4);
        s->m.h = ((q[1] & 15) << 8) | q[2];
        int rc = q[3] & 15;
        s->m.fps_num = mpv_rates[rc][0] ? mpv_rates[rc][0] : 25;
        s->m.fps_den = mpv_rates[rc][0] ? mpv_rates[rc][1] : 1;
        if (s->m.w > 0 && s->m.h > 0 && s->m.w <= 4096 && s->m.h <= 4096) {
            s->m.has_video = 1;
            s->m.bpp = 24;
            s->m.rgb = eng_alloc((size_t)s->m.w * s->m.h * 4 + 64);
        }
    }
    if (!s->m.fps_num) {
        s->m.fps_num = 25;
        s->m.fps_den = 1;
    }
    s->frame_us = (vs64)s->m.fps_den * 1000000 / s->m.fps_num;
    /* the audio format from the first frame header */
    int ai = -1;
    if (s->kind == K_AUDIO)
        ai = start;
    else if (s->kind == K_PS) {
        for (int i = 0; i + 6 <= n && ai < 0; i++) {
            if (pr[i] || pr[i + 1] || pr[i + 2] != 1 || pr[i + 3] < 0xC0 || pr[i + 3] > 0xDF)
                continue;
            mps_packet pk;
            if (mps_parse(pr + i, n - i, &pk) > 0 && pk.data) {
                for (vu32 k = 0; k + 4 <= pk.len; k++)
                    if (pk.data[k] == 0xFF && (pk.data[k + 1] & 0xE0) == 0xE0 &&
                        mpa_header(pk.data + k, NULL, NULL, NULL, NULL)) {
                        ai = (int)(pk.data + k - pr);
                        s->audio_id = pr[i + 3];
                        break;
                    }
            }
        }
    }
    int layer = 0, spf = 1152, alenf = 0;
    if (ai >= 0 && ai + 4 <= n) {
        alenf = mpa_header(pr + ai, &s->m.arate, &s->m.achan, &layer, &spf);
        if (alenf)
            s->m.has_audio = 1;
    }
    /* timeline: the earliest PTS is time zero; the length runs to the latest one */
    if (s->kind == K_PS) {
        vu64 fv = 0, fa = 0, last = 0;
        int hv = 0, ha = 0, hl = 0;
        scan_pts(pr, n, &fv, &fa, &last, &hv, &ha, &hl);
        s->have_base = hv || ha;
        s->base_pts = hv && ha ? (fv < fa ? fv : fa) : hv ? fv : fa;
        vu64 tailn = s->lsize < (vu64)probe_n ? s->lsize : (vu64)probe_n;
        int tn = (int)lread(s, s->lsize - tailn, pr, (DWORD)tailn);
        vu64 tv = 0, ta = 0, tl = 0;
        int thv = 0, tha = 0, thl = 0;
        scan_have_lv = 0;
        scan_pts(pr, tn, &tv, &ta, &tl, &thv, &tha, &thl);
        if (thl && s->have_base && tl >= s->base_pts) {
            /* the length is where the pictures end, unless the sound clearly runs on
             * (a packet's PTS is its first access unit, so the audio's last one is
             * already a little before the end of its sound) */
            vs64 any_us = (vs64)(tl - s->base_pts) * 1000000 / 90000;
            vs64 vid_us = 0;
            if (scan_have_lv && scan_last_v >= s->base_pts) {
                /* whole pictures: the last one's start, to the nearest frame, plus itself */
                vs64 per = (vs64)s->m.fps_den * 90000;
                vs64 pics = ((vs64)(scan_last_v - s->base_pts) * s->m.fps_num + per / 2) / per + 1;
                vid_us = eng_frame_us(&s->m, pics);
            }
            s->m.length_us = vid_us && any_us < vid_us + 250000 ? vid_us : any_us + s->frame_us;
        }
    } else if (s->kind == K_VIDEO) {
        /* count the pictures (or estimate from the header's bit rate on big files) */
        vu64 pics = 0;
        if (s->lsize <= 64u << 20) {
            vu64 off = 0;
            for (;;) {
                int got = (int)lread(s, off, pr, probe_n);
                if (got < 4)
                    break;
                for (int i = 0; i + 4 <= got; i++)
                    if (!pr[i] && !pr[i + 1] && pr[i + 2] == 1 && !pr[i + 3])
                        pics++;
                if (got < probe_n)
                    break;
                off += got - 3;
            }
        } else {
            pics = s->lsize * 8 / 1150000 * s->m.fps_num / s->m.fps_den;
        }
        s->m.length_us = eng_frame_us(&s->m, (vs64)pics);
    } else {
        if (alenf && s->m.arate)
            s->m.length_us = (vs64)((s->lsize - start) / alenf) * spf * 1000000 / s->m.arate;
    }
    if (s->m.length_us <= 0 && s->m.has_audio && alenf && s->m.arate) {
        /* no timestamps: estimate from the audio bit rate */
        s->m.length_us = (vs64)(s->lsize / alenf) * spf * 1000000 / s->m.arate;
    }
    eng_free(pr);
    if (!s->m.has_video && !s->m.has_audio) {
        src_close(&s->m);
        *err = MCIERR_INVALID_FILE;
        return NULL;
    }
    s->m.nframes = (vu32)eng_us_frame(&s->m, s->m.length_us);
    static const char *kinds[] = { "system stream", "video stream", "audio stream" };
    rtl_snprintf(s->m.info, sizeof s->m.info, ", MPEG-1 %s%s%s", kinds[s->kind], s->cdxa ? " (VideoCD)" : "",
                 s->m.has_audio ? (layer == 3 ? ", layer III audio (silent)" : ", layer I/II audio") : "");
    src_seek(&s->m, 0);
    return &s->m;
}

static const eng_driver mpg_driver = { "MPEG video (Infinity MPEG player)", "MPEGWnd32", MCI_FORMAT_MILLISECONDS,
                                       mpg_open };

LRESULT WINAPI DriverProc(DWORD_PTR id, HDRVR h, UINT msg, LPARAM p1, LPARAM p2)
{
    return eng_driver_proc(&mpg_driver, id, h, msg, p1, p2);
}
