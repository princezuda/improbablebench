/*
 * Host-side proof that the Infinity 95 video decoders are right: builds the
 * very same win32/vidcore sources natively, decodes every file tools/mkvideo.py
 * generated and compares the result with the encoder's own reconstruction.
 *
 *   gcc -O2 -Iwin32/vidcore tools/vidcheck.c win32/vidcore/{*.c} -o build/vidcheck
 *   build/vidcheck build/media build/mediaref
 *
 * Video must match exactly (PSNR "inf"); ADPCM/PCM audio exactly; MPEG audio
 * (lossy, and decoded with this tree's own derived filterbank) must beat 30 dB
 * against the original tone. Exit status 1 on any failure.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vidcore.h"

void *vc_malloc(size_t n) { return calloc(1, n); }
void vc_free(void *p) { free(p); }

static int failures;

static unsigned char *slurp(const char *path, long *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc(*size + 16);
    if (fread(b, 1, *size, f) != (size_t)*size) {
        fclose(f);
        free(b);
        return NULL;
    }
    fclose(f);
    memset(b + *size, 0, 16);
    return b;
}

typedef struct {
    unsigned char *data;
    long size;
} memfile;

static int memread(void *ctx, vu64 off, void *buf, vu32 n)
{
    memfile *m = ctx;
    if (off >= (vu64)m->size)
        return 0;
    if (off + n > (vu64)m->size)
        n = (vu32)(m->size - off);
    memcpy(buf, m->data + off, n);
    return (int)n;
}

static double psnr(const unsigned char *a, const unsigned char *b, long n)
{
    double se = 0;
    for (long i = 0; i < n; i++) {
        double d = (double)a[i] - b[i];
        se += d * d;
    }
    if (se == 0)
        return INFINITY;
    return 10 * log10(255.0 * 255.0 * n / se);
}

static void verdict(const char *what, double v, double need)
{
    int ok = v >= need;
    if (!ok)
        failures++;
    if (isinf(v))
        printf("  %-34s PSNR inf (bit exact)      %s\n", what, ok ? "ok" : "FAIL");
    else
        printf("  %-34s %6.2f dB (need %.0f)       %s\n", what, v, need, ok ? "ok" : "FAIL");
}

/* ------------------------------------------------------------------ AVI */
static void fmt_from_bih(vc_fmt *f, const vu8 *b, vu32 len)
{
    memset(f, 0, sizeof *f);
    f->width = (vs32)VC_RL32(b + 4);
    f->height = (vs32)VC_RL32(b + 8);
    f->bpp = VC_RL16(b + 14);
    f->compression = VC_RL32(b + 16);
    vu32 hs = VC_RL32(b);
    vu32 used = VC_RL32(b + 32);
    if (f->bpp <= 8) {
        vu32 n = used ? used : (1u << f->bpp);
        if (hs + n * 4 > len)
            n = len > hs ? (len - hs) / 4 : 0;
        f->ncolors = n;
        for (vu32 i = 0; i < n && i < 256; i++) {
            const vu8 *q = b + hs + i * 4;
            f->pal[i] = (q[2] << 16) | (q[1] << 8) | q[0];
        }
    }
}

static void check_avi(const char *dir, const char *refdir, const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    memfile m;
    m.data = slurp(path, &m.size);
    if (!m.data) {
        printf("%s: missing\n", name);
        failures++;
        return;
    }
    vc_io io = { memread, &m, (vu64)m.size };
    avi_file a;
    if (!avi_parse(&a, &io)) {
        printf("%s: not parsed\n", name);
        failures++;
        return;
    }
    static const char *how[] = { "?", "idx1", "OpenDML indx", "movi scan" };
    printf("%s: %d streams, %u frames, index from %s\n", name, a.ns, a.total_frames, how[a.indexed_by]);
    char base[64];
    snprintf(base, sizeof base, "%s", name);
    char *dot = strchr(base, '.');
    if (dot)
        *dot = 0;
    for (int si = 0; si < a.ns; si++) {
        avi_stream *s = &a.s[si];
        if (s->type == VC_FCC('v', 'i', 'd', 's')) {
            vc_fmt f;
            fmt_from_bih(&f, s->fmt, s->fmtlen);
            vcodec *c = vc_open(&f);
            char fcc[5] = { 0 };
            memcpy(fcc, &f.compression, 4);
            if (f.compression < 4)
                snprintf(fcc, sizeof fcc, "%s", f.compression == 0 ? "RGB" : f.compression == 1 ? "RLE8" : "RLE4");
            if (!c) {
                printf("  video %s %dx%dx%d: no decoder\n", fcc, f.width, f.height, f.bpp);
                failures++;
                continue;
            }
            snprintf(path, sizeof path, "%s/%s.VREF", refdir, base);
            long rs;
            unsigned char *ref = slurp(path, &rs);
            if (!ref) {
                printf("  no reference %s\n", path);
                failures++;
                continue;
            }
            int w = VC_RL32(ref + 4), h = VC_RL32(ref + 8), n = VC_RL32(ref + 12);
            vc_fmt of;
            memset(&of, 0, sizeof of);
            of.width = w;
            of.height = -h;
            of.bpp = 24;
            vu32 stride = vc_dib_stride(w, 24);
            unsigned char *out = malloc(stride * h), *pix = malloc(w * h * 3);
            double worst = INFINITY;
            int frame = 0, exact = 0;
            vu32 pc_done = 0;
            for (vu32 k = 0; k < s->nchunks && frame < n; k++) {
                avi_chunk *ch = &s->chunks[k];
                if (ch->size & 0x80000000u) {
                    /* palette change */
                    vu32 sz = ch->size & 0x7FFFFFFF;
                    unsigned char *p = m.data + ch->off;
                    int first = p[0], cnt = p[1] ? p[1] : 256;
                    vu32 pal[256];
                    memcpy(pal, c->pal, sizeof pal);
                    for (int i = 0; i < cnt && 4 + i * 4 + 3 < (int)sz; i++)
                        pal[first + i] = (p[4 + i * 4] << 16) | (p[5 + i * 4] << 8) | p[6 + i * 4];
                    vc_set_palette(c, pal, 256);
                    pc_done++;
                    continue;
                }
                vc_decode(c, m.data + ch->off, ch->size, (ch->flags & 0x10) != 0);
                vc_convert(c, out, &of);
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++) {
                        /* the reference is RGB, the DIB is BGR */
                        unsigned char *o = out + y * stride + x * 3;
                        pix[(y * w + x) * 3] = o[2];
                        pix[(y * w + x) * 3 + 1] = o[1];
                        pix[(y * w + x) * 3 + 2] = o[0];
                    }
                double p = psnr(pix, ref + 16 + (long)frame * w * h * 3, (long)w * h * 3);
                if (isinf(p))
                    exact++;
                if (p < worst)
                    worst = p;
                frame++;
            }
            char what[96];
            snprintf(what, sizeof what, "video %s %dx%d %d-bit, %d/%d frames exact%s", fcc, w, h, f.bpp, exact,
                     frame, pc_done ? ", palette change" : "");
            if (frame != n) {
                printf("  %s: decoded %d of %d frames\n", what, frame, n);
                failures++;
            }
            verdict(what, worst, 1e9);
            vc_close(c);
            free(out);
            free(pix);
            free(ref);
        } else if (s->type == VC_FCC('a', 'u', 'd', 's')) {
            vc_afmt af;
            if (!vc_afmt_parse(&af, s->fmt, s->fmtlen)) {
                printf("  audio: format not understood\n");
                failures++;
                continue;
            }
            snprintf(path, sizeof path, "%s/%s.AREF", refdir, base);
            long rs;
            unsigned char *ref = slurp(path, &rs);
            if (!ref) {
                printf("  no audio reference\n");
                failures++;
                continue;
            }
            int ch = VC_RL32(ref + 4), total = VC_RL32(ref + 12);
            const short *rp = (const short *)(ref + 16);
            short *pcm = malloc(sizeof(short) * (total * ch + 65536));
            long got = 0;
            /* concatenate the stream's chunks, then decode block by block */
            long bytes = 0;
            for (vu32 k = 0; k < s->nchunks; k++)
                bytes += s->chunks[k].size;
            unsigned char *all = malloc(bytes + 16), *q = all;
            for (vu32 k = 0; k < s->nchunks; k++) {
                memcpy(q, m.data + s->chunks[k].off, s->chunks[k].size);
                q += s->chunks[k].size;
            }
            const char *tag = "?";
            if (af.tag == VC_WAVE_PCM) {
                tag = af.bits == 8 ? "PCM 8-bit" : "PCM 16-bit";
                long ns = bytes / (af.bits / 8);
                for (long i = 0; i < ns && got < (long)total * ch; i++)
                    pcm[got++] = af.bits == 8 ? (short)((all[i] - 128) << 8) : ((short *)all)[i];
            } else {
                tag = af.tag == VC_WAVE_IMAADPCM ? "IMA ADPCM" : "MS ADPCM";
                for (long o = 0; o + af.block_align <= bytes && got < (long)total * ch; o += af.block_align) {
                    int n = af.tag == VC_WAVE_IMAADPCM ? vc_ima_block(&af, all + o, af.block_align, pcm + got)
                                                        : vc_msadpcm_block(&af, all + o, af.block_align, pcm + got);
                    got += n * ch;
                }
            }
            if (got > (long)total * ch)
                got = (long)total * ch;
            long same = 0;
            for (long i = 0; i < got; i++)
                same += pcm[i] == rp[i];
            char what[96];
            snprintf(what, sizeof what, "audio %s %d Hz %d ch, %ld/%d samples", tag, af.rate, af.channels, got / ch,
                     total);
            int ok = same == got && got >= (long)total * ch - af.samples_per_block * ch;
            printf("  %-34s %s\n", what, ok ? "bit exact           ok" : "MISMATCH            FAIL");
            if (!ok)
                failures++;
            free(all);
            free(pcm);
            free(ref);
        }
    }
    avi_free(&a);
    free(m.data);
}

/* ------------------------------------------------------------------ MPEG */
typedef struct {
    unsigned char *yref;
    int w, h, n;
    int got, exact;
    double worst;
    short *pcm;
    long npcm;
    int rate;
    int bframes, pframes, iframes;
} mpeg_result;

static void take_picture(mpeg_result *r, mpv_picture *p)
{
    if (!p->y)
        return;
    if (r->got >= r->n) {
        r->got++;
        return;
    }
    int w = r->w, h = r->h;
    long fs = w * h * 3 / 2;
    unsigned char *mine = malloc(fs), *q = mine;
    for (int y = 0; y < h; y++, q += w)
        memcpy(q, p->y + y * p->ys, w);
    for (int y = 0; y < h / 2; y++, q += w / 2)
        memcpy(q, p->u + y * p->cs, w / 2);
    for (int y = 0; y < h / 2; y++, q += w / 2)
        memcpy(q, p->v + y * p->cs, w / 2);
    double ps = psnr(mine, r->yref + 16 + (long)r->got * fs, fs);
    if (getenv("VIDCHECK_VERBOSE")) {
        const unsigned char *rf = r->yref + 16 + (long)r->got * fs;
        long k = 0;
        while (k < fs && mine[k] == rf[k]) k++;
        printf("    picture %d type %d psnr %.2f first diff at %ld (%d vs %d)\n", r->got, p->type, ps, k, k < fs ? mine[k] : -1, k < fs ? rf[k] : -1);
    }
    if (isinf(ps))
        r->exact++;
    if (ps < r->worst)
        r->worst = ps;
    if (p->type == 1) r->iframes++;
    if (p->type == 2) r->pframes++;
    if (p->type == 3) r->bframes++;
    r->got++;
    free(mine);
}

static void audio_bytes(mpeg_result *r, mpa_dec *ad, unsigned char *abuf, long *alen, const unsigned char *d, long n)
{
    memcpy(abuf + *alen, d, n);
    *alen += n;
    long pos = 0;
    for (;;) {
        while (pos + 4 <= *alen && !(abuf[pos] == 0xFF && (abuf[pos + 1] & 0xE0) == 0xE0))
            pos++;
        if (pos + 4 > *alen)
            break;
        int len = mpa_header(abuf + pos, NULL, NULL, NULL, NULL);
        if (!len) {
            pos++;
            continue;
        }
        if (pos + len > *alen)
            break;
        int ch, rate;
        int ns = mpa_decode_frame(ad, abuf + pos, len, r->pcm + r->npcm, &ch, &rate);
        r->npcm += ns * ch;
        r->rate = rate;
        pos += len;
    }
    memmove(abuf, abuf + pos, *alen - pos);
    *alen -= pos;
}

static void mpeg_report(const char *name, mpeg_result *r, int video)
{
    if (video) {
        char what[128];
        snprintf(what, sizeof what, "video %dx%d, %d/%d pictures exact (I %d P %d B %d)", r->w, r->h, r->exact, r->got,
                 r->iframes, r->pframes, r->bframes);
        if (r->got != r->n) {
            printf("  %s: %d pictures, expected %d\n", name, r->got, r->n);
            failures++;
        }
        verdict(what, r->worst, 1e9);
    }
}

static double audio_snr(const short *ref, long nref, const short *got, long ngot, int *delay_out)
{
    double best = -1e9;
    int bestd = 0;
    for (int d = 0; d < 1200; d++) {
        double se = 0, sig = 0;
        long n = 0;
        for (long i = 2000; i < nref - 2000 && i + d < ngot; i++) {
            double e = (double)got[i + d] - ref[i];
            se += e * e;
            sig += (double)ref[i] * ref[i];
            n++;
        }
        if (n < 1000)
            continue;
        double snr = 10 * log10(sig / (se + 1e-9));
        if (snr > best) {
            best = snr;
            bestd = d;
        }
    }
    *delay_out = bestd;
    return best;
}

static void check_mpeg(const char *dir, const char *refdir, const char *name, int kind)
{
    /* kind: 0 system stream, 1 elementary video, 2 elementary audio, 3 VideoCD DAT */
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    long size;
    unsigned char *data = slurp(path, &size);
    if (!data) {
        printf("%s: missing\n", name);
        failures++;
        return;
    }
    mpeg_result r;
    memset(&r, 0, sizeof r);
    r.worst = INFINITY;
    snprintf(path, sizeof path, "%s/DEMO.YREF", refdir);
    long rs;
    r.yref = slurp(path, &rs);
    r.w = VC_RL32(r.yref + 4);
    r.h = VC_RL32(r.yref + 8);
    r.n = VC_RL32(r.yref + 12);
    r.pcm = malloc(sizeof(short) * 4000000);
    unsigned char *abuf = malloc(1 << 20);
    long alen = 0;
    mpv_dec *vd = mpv_open();
    mpa_dec *ad = mpa_open();
    mpv_picture *p;
    printf("%s:\n", name);
    unsigned char *stream = data;
    long slen = size;
    if (kind == 3) {
        /* RIFF CDXA: raw 2352-byte sectors carrying 2324 bytes each */
        long off = 12;
        while (off + 8 <= size && memcmp(data + off, "data", 4))
            off += 8 + VC_RL32(data + off + 4);
        long n = VC_RL32(data + off + 4) / 2352;
        stream = malloc(n * 2324 + 16);
        for (long i = 0; i < n; i++)
            memcpy(stream + i * 2324, data + off + 8 + i * 2352 + 24, 2324);
        slen = n * 2324;
        printf("  VideoCD: %ld sectors of 2352 bytes unwrapped\n", n);
    }
    if (kind == 1) {
        for (long o = 0; o < slen; o += 4096) {
            mpv_feed(vd, stream + o, slen - o < 4096 ? slen - o : 4096, 0, 0);
            while ((p = mpv_next(vd, 0)))
                take_picture(&r, p);
        }
    } else if (kind == 2) {
        audio_bytes(&r, ad, abuf, &alen, stream, slen);
    } else {
        long pos = 0;
        int packs = 0, vpk = 0, apk = 0, pts = 0;
        while (pos < slen) {
            mps_packet pk;
            int used = mps_parse(stream + pos, slen - pos, &pk);
            if (used == 0)
                break;
            if (used < 0) {
                pos -= used;
                continue;
            }
            if (stream[pos + 3] == 0xBA)
                packs++;
            if (pk.data && pk.stream_id >= 0xE0 && pk.stream_id <= 0xEF) {
                mpv_feed(vd, pk.data, pk.len, pk.has_pts, pk.pts);
                vpk++;
                pts += pk.has_pts;
                while ((p = mpv_next(vd, 0)))
                    take_picture(&r, p);
            } else if (pk.data && pk.stream_id >= 0xC0 && pk.stream_id <= 0xDF) {
                audio_bytes(&r, ad, abuf, &alen, pk.data, pk.len);
                apk++;
            }
            pos += used;
        }
        printf("  system stream: %d packs, %d video packets (%d with PTS), %d audio packets\n", packs, vpk, pts, apk);
    }
    if (kind != 2) {
        mpv_flush(vd);
        while ((p = mpv_next(vd, 0)))
            take_picture(&r, p);
        mpeg_report(name, &r, 1);
    }
    if (kind != 1) {
        snprintf(path, sizeof path, "%s/DEMO.AREF", refdir);
        unsigned char *aref = slurp(path, &rs);
        int total = VC_RL32(aref + 12);
        int delay;
        double snr = audio_snr((short *)(aref + 16), total, r.pcm, r.npcm, &delay);
        char what[128];
        snprintf(what, sizeof what, "audio layer II %d Hz, %ld samples, delay %d", r.rate, r.npcm, delay);
        verdict(what, snr, 30);
        free(aref);
    }
    /* frame dropping path: decode again skipping B pictures */
    if (kind == 1) {
        mpv_reset(vd);
        int got = 0, skipped = 0;
        mpv_feed(vd, stream, slen, 0, 0);
        mpv_flush(vd);
        while ((p = mpv_next(vd, 1))) {
            if (p->y)
                got++;
            else
                skipped++;
        }
        printf("  %-34s %d decoded, %d B skipped   %s\n", "skip-B (frame dropping) pass", got, skipped,
               got + skipped == r.n ? "ok" : "FAIL");
        if (got + skipped != r.n)
            failures++;
    }
    mpv_close(vd);
    mpa_close(ad);
    if (stream != data)
        free(stream);
    free(data);
    free(r.yref);
    free(r.pcm);
    free(abuf);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "build/media";
    const char *ref = argc > 2 ? argv[2] : "build/mediaref";
    static const char *avis[] = { "RAW24.AVI", "RLE8.AVI", "CRAM16.AVI", "CRAM8.AVI", "CINEPAK.AVI",
                                  "CVIDGREY.AVI", "YUY2.AVI", "I420.AVI" };
    for (unsigned i = 0; i < sizeof avis / sizeof *avis; i++)
        check_avi(dir, ref, avis[i]);
    check_mpeg(dir, ref, "DEMO.MPG", 0);
    check_mpeg(dir, ref, "DEMO.M1V", 1);
    check_mpeg(dir, ref, "DEMO.MP2", 2);
    check_mpeg(dir, ref, "DEMO.DAT", 3);
    printf(failures ? "vidcheck: %d FAILURES\n" : "vidcheck: all decoders match\n", failures);
    return failures ? 1 : 0;
}
