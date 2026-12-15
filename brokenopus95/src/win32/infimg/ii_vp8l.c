/* INFIMG: WebP lossless (VP8L) decoder: prefix-code groups with meta codes,
 * colour cache, LZ77 backward references with the 2-D distance map, and
 * the four transforms (predictor, cross-colour, subtract-green, colour
 * indexing). Also decodes the header-less stream used by the ALPH chunk. */
#include "ii.h"

#define NUM_LITERAL 256
#define NUM_LENGTH 24
#define NUM_DIST 40

/* distance-map codes 1..120: (dx, dy) offsets near the current pixel */
static const signed char dist_map[120][2] = {
    { 0, 1 }, { 1, 0 }, { 1, 1 }, { -1, 1 }, { 0, 2 }, { 2, 0 }, { 1, 2 }, { -1, 2 },
    { 2, 1 }, { -2, 1 }, { 2, 2 }, { -2, 2 }, { 0, 3 }, { 3, 0 }, { 1, 3 }, { -1, 3 },
    { 3, 1 }, { -3, 1 }, { 2, 3 }, { -2, 3 }, { 3, 2 }, { -3, 2 }, { 0, 4 }, { 4, 0 },
    { 1, 4 }, { -1, 4 }, { 4, 1 }, { -4, 1 }, { 3, 3 }, { -3, 3 }, { 2, 4 }, { -2, 4 },
    { 4, 2 }, { -4, 2 }, { 0, 5 }, { 3, 4 }, { -3, 4 }, { 4, 3 }, { -4, 3 }, { 5, 0 },
    { 1, 5 }, { -1, 5 }, { 5, 1 }, { -5, 1 }, { 2, 5 }, { -2, 5 }, { 5, 2 }, { -5, 2 },
    { 4, 4 }, { -4, 4 }, { 3, 5 }, { -3, 5 }, { 5, 3 }, { -5, 3 }, { 0, 6 }, { 6, 0 },
    { 1, 6 }, { -1, 6 }, { 6, 1 }, { -6, 1 }, { 2, 6 }, { -2, 6 }, { 6, 2 }, { -6, 2 },
    { 4, 5 }, { -4, 5 }, { 5, 4 }, { -5, 4 }, { 3, 6 }, { -3, 6 }, { 6, 3 }, { -6, 3 },
    { 0, 7 }, { 7, 0 }, { 1, 7 }, { -1, 7 }, { 5, 5 }, { -5, 5 }, { 7, 1 }, { -7, 1 },
    { 4, 6 }, { -4, 6 }, { 6, 4 }, { -6, 4 }, { 2, 7 }, { -2, 7 }, { 7, 2 }, { -7, 2 },
    { 3, 7 }, { -3, 7 }, { 7, 3 }, { -7, 3 }, { 5, 6 }, { -5, 6 }, { 6, 5 }, { -6, 5 },
    { 8, 0 }, { 4, 7 }, { -4, 7 }, { 7, 4 }, { -7, 4 }, { 8, 1 }, { 8, 2 }, { 6, 6 },
    { -6, 6 }, { 8, 3 }, { 5, 7 }, { -5, 7 }, { 7, 5 }, { -7, 5 }, { 8, 4 }, { 6, 7 },
    { -6, 7 }, { 7, 6 }, { -7, 6 }, { 8, 5 }, { 7, 7 }, { -7, 7 }, { 8, 6 }, { 8, 7 } };

typedef struct {
    ii_huff h[5];
} htree_group;

typedef struct {
    int type;
    int bits;
    int xsize;          /* image width when this transform applies */
    ii_u32 *data;
    int ndata;
} vtransform;

typedef struct {
    ii_bits br;
    int err;
    vtransform tr[4];
    int ntr;
} vp8l;

static const ii_u8 clen_order[19] = { 17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

static int read_code(vp8l *v, ii_huff *out, int alphabet)
{
    ii_bits *b = &v->br;
    ii_u8 *lens = (ii_u8 *)ii_alloc(alphabet);
    if (!lens)
        return -1;
    int ok = 0;
    if (ii_bits_get(b, 1)) {
        int nsym = ii_bits_get(b, 1) + 1;
        int first8 = ii_bits_get(b, 1);
        int s0 = ii_bits_get(b, first8 ? 8 : 1);
        if (s0 < alphabet)
            lens[s0] = 1;
        if (nsym == 2) {
            int s1 = ii_bits_get(b, 8);
            if (s1 < alphabet)
                lens[s1] = 1;
        }
        ok = 1;
    } else {
        ii_u8 cl[19];
        ii_memset(cl, 0, sizeof cl);
        int n = 4 + ii_bits_get(b, 4);
        if (n > 19)
            goto done;
        for (int i = 0; i < n; i++)
            cl[clen_order[i]] = (ii_u8)ii_bits_get(b, 3);
        ii_huff ch;
        if (ii_huff_build(&ch, cl, 19, 1))
            goto done;
        int max_symbol = alphabet;
        if (ii_bits_get(b, 1)) {
            int nbits = 2 + 2 * ii_bits_get(b, 3);
            max_symbol = 2 + ii_bits_get(b, nbits);
            if (max_symbol > alphabet) {
                ii_huff_free(&ch);
                goto done;
            }
        }
        int sym = 0, prev = 8;
        while (sym < alphabet) {
            if (max_symbol-- == 0)
                break;
            int c = ii_huff_decode(&ch, b);
            if (c < 0 || b->overrun > 8) {
                ii_huff_free(&ch);
                goto done;
            }
            if (c < 16) {
                lens[sym++] = (ii_u8)c;
                if (c)
                    prev = c;
            } else {
                int rep, val = 0;
                if (c == 16) {
                    rep = 3 + ii_bits_get(b, 2);
                    val = prev;
                } else if (c == 17)
                    rep = 3 + ii_bits_get(b, 3);
                else
                    rep = 11 + ii_bits_get(b, 7);
                if (sym + rep > alphabet) {
                    ii_huff_free(&ch);
                    goto done;
                }
                while (rep--)
                    lens[sym++] = (ii_u8)val;
            }
        }
        ii_huff_free(&ch);
        ok = 1;
    }
done:
    if (ok && ii_huff_build(out, lens, alphabet, 1))
        ok = 0;
    ii_free(lens);
    return ok ? 0 : -1;
}

static int prefix_value(ii_bits *b, int sym)
{
    if (sym < 4)
        return sym + 1;
    int extra = (sym - 2) >> 1;
    int offset = (2 + (sym & 1)) << extra;
    return offset + (int)ii_bits_get(b, extra) + 1;
}

/* decode an entropy-coded image of xs*ys pixels into out; level0 enables meta codes */
static int decode_image(vp8l *v, int xs, int ys, int level0, ii_u32 *out)
{
    ii_bits *b = &v->br;
    int cache_bits = 0;
    if (ii_bits_get(b, 1)) {
        cache_bits = ii_bits_get(b, 4);
        if (cache_bits < 1 || cache_bits > 11)
            return -1;
    }
    int meta_bits = 0, ngroups = 1, meta_w = 0;
    ii_u32 *meta = 0;
    if (level0 && ii_bits_get(b, 1)) {
        meta_bits = ii_bits_get(b, 3) + 2;
        meta_w = (xs + (1 << meta_bits) - 1) >> meta_bits;
        int meta_h = (ys + (1 << meta_bits) - 1) >> meta_bits;
        meta = (ii_u32 *)ii_alloc((size_t)meta_w * meta_h * 4);
        if (!meta)
            return -1;
        if (decode_image(v, meta_w, meta_h, 0, meta)) {
            ii_free(meta);
            return -1;
        }
        for (int i = 0; i < meta_w * meta_h; i++) {
            meta[i] = (meta[i] >> 8) & 0xffff;
            if ((int)meta[i] + 1 > ngroups)
                ngroups = (int)meta[i] + 1;
        }
    }
    int csize = cache_bits ? 1 << cache_bits : 0;
    htree_group *g = (htree_group *)ii_alloc(sizeof(htree_group) * ngroups);
    ii_u32 *cache = csize ? (ii_u32 *)ii_alloc(csize * 4) : 0;
    int rc = -1;
    if (!g || (csize && !cache))
        goto out;
    for (int i = 0; i < ngroups; i++) {
        static const int base[5] = { NUM_LITERAL + NUM_LENGTH, NUM_LITERAL, NUM_LITERAL, NUM_LITERAL, NUM_DIST };
        for (int k = 0; k < 5; k++) {
            int alpha = base[k] + (k == 0 ? csize : 0);
            if (read_code(v, &g[i].h[k], alpha))
                goto out_free;
        }
    }
    {
        int npix = xs * ys, pos = 0;
        htree_group *cur = g;
        int last_cached = 0;
        while (pos < npix) {
            int x = pos % xs, y = pos / xs;
            if (meta && (x & ((1 << meta_bits) - 1)) == 0)
                cur = g + meta[(y >> meta_bits) * meta_w + (x >> meta_bits)];
            if (b->overrun > 8)
                goto out_free;
            int s = ii_huff_decode(&cur->h[0], b);
            if (s < 0)
                goto out_free;
            if (s < NUM_LITERAL) {
                int r = ii_huff_decode(&cur->h[1], b);
                int bl = ii_huff_decode(&cur->h[2], b);
                int a = ii_huff_decode(&cur->h[3], b);
                if (r < 0 || bl < 0 || a < 0)
                    goto out_free;
                out[pos++] = ((ii_u32)a << 24) | ((ii_u32)r << 16) | ((ii_u32)s << 8) | (ii_u32)bl;
            } else if (s < NUM_LITERAL + NUM_LENGTH) {
                int len = prefix_value(b, s - NUM_LITERAL);
                int ds = ii_huff_decode(&cur->h[4], b);
                if (ds < 0)
                    goto out_free;
                int dc = prefix_value(b, ds);
                int dist;
                if (dc > 120)
                    dist = dc - 120;
                else {
                    dist = dist_map[dc - 1][0] + dist_map[dc - 1][1] * xs;
                    if (dist < 1)
                        dist = 1;
                }
                if (dist > pos || pos + len > npix)
                    goto out_free;
                for (int i = 0; i < len; i++, pos++)
                    out[pos] = out[pos - dist];
                /* meta group may change inside a copy: reselect on the next symbol */
                if (meta) {
                    int nx = pos % xs, ny = pos / xs;
                    if (pos < npix)
                        cur = g + meta[(ny >> meta_bits) * meta_w + (nx >> meta_bits)];
                }
            } else {
                int idx = s - NUM_LITERAL - NUM_LENGTH;
                if (idx >= csize)
                    goto out_free;
                while (last_cached < pos) {
                    ii_u32 p = out[last_cached++];
                    cache[(0x1e35a7bdu * p) >> (32 - cache_bits)] = p;
                }
                out[pos++] = cache[idx];
            }
            if (csize)
                while (last_cached < pos) {
                    ii_u32 p = out[last_cached++];
                    cache[(0x1e35a7bdu * p) >> (32 - cache_bits)] = p;
                }
        }
        rc = 0;
    }
out_free:
    for (int i = 0; i < ngroups; i++)
        for (int k = 0; k < 5; k++)
            ii_huff_free(&g[i].h[k]);
out:
    if (g) ii_free(g);
    if (cache) ii_free(cache);
    if (meta) ii_free(meta);
    return rc;
}

/* ------------------------------------------------------------ transforms */
static inline ii_u32 add_px(ii_u32 a, ii_u32 b)
{
    ii_u32 ag = (a & 0xff00ff00u) + (b & 0xff00ff00u);
    ii_u32 rb = (a & 0x00ff00ffu) + (b & 0x00ff00ffu);
    return (ag & 0xff00ff00u) | (rb & 0x00ff00ffu);
}

static inline ii_u32 avg2(ii_u32 a, ii_u32 b) { return (((a ^ b) & 0xfefefefeu) >> 1) + (a & b); }

static inline int ch(ii_u32 p, int s) { return (p >> s) & 0xff; }

static ii_u32 select_px(ii_u32 L, ii_u32 T, ii_u32 TL)
{
    int pl = 0, pt = 0;
    for (int s = 0; s < 32; s += 8) {
        int a = ch(T, s) - ch(TL, s), c = ch(L, s) - ch(TL, s);
        pl += a < 0 ? -a : a;
        pt += c < 0 ? -c : c;
    }
    return pl < pt ? L : T;
}

static ii_u32 clamp_full(ii_u32 a, ii_u32 b, ii_u32 c)
{
    ii_u32 r = 0;
    for (int s = 0; s < 32; s += 8)
        r |= (ii_u32)ii_clamp255(ch(a, s) + ch(b, s) - ch(c, s)) << s;
    return r;
}

static ii_u32 clamp_half(ii_u32 a, ii_u32 b)
{
    ii_u32 r = 0;
    for (int s = 0; s < 32; s += 8) {
        int x = ch(a, s), y = ch(b, s);
        r |= (ii_u32)ii_clamp255(x + (x - y) / 2) << s;
    }
    return r;
}

static ii_u32 predict(int mode, const ii_u32 *px, int pos, int xs)
{
    ii_u32 L = px[pos - 1], T = px[pos - xs], TL = px[pos - xs - 1], TR = px[pos - xs + 1];
    switch (mode) {
    case 1: return L;
    case 2: return T;
    case 3: return TR;
    case 4: return TL;
    case 5: return avg2(avg2(L, TR), T);
    case 6: return avg2(L, TL);
    case 7: return avg2(L, T);
    case 8: return avg2(TL, T);
    case 9: return avg2(T, TR);
    case 10: return avg2(avg2(L, TL), avg2(T, TR));
    case 11: return select_px(L, T, TL);
    case 12: return clamp_full(L, T, TL);
    case 13: return clamp_half(avg2(L, T), TL);
    default: return 0xff000000u;
    }
}

static void inv_predictor(vtransform *t, ii_u32 *px, int ys)
{
    int xs = t->xsize, bw = (xs + (1 << t->bits) - 1) >> t->bits;
    for (int y = 0; y < ys; y++)
        for (int x = 0; x < xs; x++) {
            int pos = y * xs + x;
            ii_u32 pred;
            if (y == 0)
                pred = x == 0 ? 0xff000000u : px[pos - 1];
            else if (x == 0)
                pred = px[pos - xs];
            else {
                int mode = (t->data[(y >> t->bits) * bw + (x >> t->bits)] >> 8) & 15;
                /* the top-right of the last column is the first pixel of this row;
                 * pos - xs + 1 addresses exactly that */
                pred = predict(mode, px, pos, xs);
            }
            px[pos] = add_px(px[pos], pred);
        }
}

static inline int ctd(ii_s8 t, ii_s8 c) { return ((int)t * (int)c) >> 5; }

static void inv_color(vtransform *t, ii_u32 *px, int ys)
{
    int xs = t->xsize, bw = (xs + (1 << t->bits) - 1) >> t->bits;
    for (int y = 0; y < ys; y++)
        for (int x = 0; x < xs; x++) {
            ii_u32 e = t->data[(y >> t->bits) * bw + (x >> t->bits)];
            ii_s8 g2r = (ii_s8)(e & 0xff), g2b = (ii_s8)((e >> 8) & 0xff), r2b = (ii_s8)((e >> 16) & 0xff);
            ii_u32 p = px[y * xs + x];
            int g = (p >> 8) & 0xff, r = (p >> 16) & 0xff, b = p & 0xff;
            r = (r + ctd(g2r, (ii_s8)g)) & 0xff;
            b = (b + ctd(g2b, (ii_s8)g)) & 0xff;
            b = (b + ctd(r2b, (ii_s8)r)) & 0xff;
            px[y * xs + x] = (p & 0xff00ff00u) | ((ii_u32)r << 16) | (ii_u32)b;
        }
}

static void inv_subtract_green(ii_u32 *px, int n)
{
    for (int i = 0; i < n; i++) {
        ii_u32 p = px[i];
        ii_u32 g = (p >> 8) & 0xff;
        ii_u32 rb = (p & 0x00ff00ffu) + ((g << 16) | g);
        px[i] = (p & 0xff00ff00u) | (rb & 0x00ff00ffu);
    }
}

/* colour indexing expands packed pixels (width t->xsize) to width full_w */
static void inv_index(vtransform *t, const ii_u32 *src, ii_u32 *dst, int full_w, int ys)
{
    int per = 1 << t->bits, bpp = 8 >> t->bits;
    for (int y = 0; y < ys; y++)
        for (int x = 0; x < full_w; x++) {
            ii_u32 p = src[y * t->xsize + (x >> t->bits)];
            int idx = (p >> 8) & 0xff;
            if (t->bits)
                idx = (idx >> ((x & (per - 1)) * bpp)) & ((1 << bpp) - 1);
            dst[y * full_w + x] = idx < t->ndata ? t->data[idx] : 0;
        }
}

/* decode transforms + main image of size w*h; returns pixels (ARGB) */
static ii_u32 *decode_stream(vp8l *v, int w, int h)
{
    ii_bits *b = &v->br;
    int xs = w;
    int seen = 0;
    v->ntr = 0;
    while (ii_bits_get(b, 1)) {
        int type = ii_bits_get(b, 2);
        if (seen & (1 << type) || v->ntr >= 4)
            return 0;
        seen |= 1 << type;
        vtransform *t = &v->tr[v->ntr++];
        t->type = type;
        t->xsize = xs;
        t->data = 0;
        if (type == 0 || type == 1) {
            t->bits = ii_bits_get(b, 3) + 2;
            int bw = (xs + (1 << t->bits) - 1) >> t->bits, bh = (h + (1 << t->bits) - 1) >> t->bits;
            t->data = (ii_u32 *)ii_alloc((size_t)bw * bh * 4);
            if (!t->data || decode_image(v, bw, bh, 0, t->data))
                return 0;
        } else if (type == 3) {
            int n = ii_bits_get(b, 8) + 1;
            t->ndata = n;
            t->data = (ii_u32 *)ii_alloc(256 * 4);
            if (!t->data || decode_image(v, n, 1, 0, t->data))
                return 0;
            for (int i = 1; i < n; i++)
                t->data[i] = add_px(t->data[i], t->data[i - 1]);
            t->bits = n <= 2 ? 3 : n <= 4 ? 2 : n <= 16 ? 1 : 0;
            xs = (xs + (1 << t->bits) - 1) >> t->bits;
        }
    }
    ii_u32 *px = (ii_u32 *)ii_alloc((size_t)xs * h * 4);
    if (!px)
        return 0;
    if (decode_image(v, xs, h, 1, px)) {
        ii_free(px);
        return 0;
    }
    for (int i = v->ntr - 1; i >= 0; i--) {
        vtransform *t = &v->tr[i];
        switch (t->type) {
        case 0: inv_predictor(t, px, h); break;
        case 1: inv_color(t, px, h); break;
        case 2: inv_subtract_green(px, t->xsize * h); break;
        case 3: {
            ii_u32 *np = (ii_u32 *)ii_alloc((size_t)t->xsize * h * 4);
            if (!np) {
                ii_free(px);
                return 0;
            }
            /* the packed width is what the later transforms saw */
            vtransform tt = *t;
            tt.xsize = (t->xsize + (1 << t->bits) - 1) >> t->bits;
            inv_index(&tt, px, np, t->xsize, h);
            ii_free(px);
            px = np;
            break;
        }
        }
    }
    return px;
}

static void free_tr(vp8l *v)
{
    for (int i = 0; i < 4; i++)
        if (v->tr[i].data) {
            ii_free(v->tr[i].data);
            v->tr[i].data = 0;
        }
}

int ii_vp8l_decode(const ii_u8 *d, size_t n, ii_image *out)
{
    if (n < 5 || d[0] != 0x2f)
        return II_EFORMAT;
    vp8l *v = (vp8l *)ii_alloc(sizeof(vp8l));
    if (!v)
        return II_ENOMEM;
    ii_bits_init(&v->br, d + 1, n - 1);
    int w = ii_bits_get(&v->br, 14) + 1, h = ii_bits_get(&v->br, 14) + 1;
    ii_bits_get(&v->br, 1);
    if (ii_bits_get(&v->br, 3) != 0) {
        ii_free(v);
        return II_EUNSUPPORTED;
    }
    int err = ii_image_new(out, w, h);
    if (!err) {
        ii_u32 *px = decode_stream(v, w, h);
        if (!px) {
            err = II_ECORRUPT;
            ii_image_free(out);
        } else {
            ii_memcpy(out->px, px, (size_t)w * h * 4);
            ii_free(px);
        }
    }
    free_tr(v);
    ii_free(v);
    return err;
}

int ii_vp8l_decode_alpha(const ii_u8 *d, size_t n, int w, int h, ii_u8 *alpha)
{
    vp8l *v = (vp8l *)ii_alloc(sizeof(vp8l));
    if (!v)
        return II_ENOMEM;
    ii_bits_init(&v->br, d, n);
    ii_u32 *px = decode_stream(v, w, h);
    int err = II_OK;
    if (!px)
        err = II_ECORRUPT;
    else {
        for (int i = 0; i < w * h; i++)
            alpha[i] = (ii_u8)(px[i] >> 8);
        ii_free(px);
    }
    free_tr(v);
    ii_free(v);
    return err;
}
