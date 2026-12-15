/*
 * Cinepak ("cvid"). A frame is a stack of horizontal strips; each strip
 * carries (full or partial) V1 and V4 codebooks of 2x2 YUV patches and then
 * a vector chunk that paints every 4x4 block with one V1 patch scaled up, or
 * four V4 patches. Inter strips may skip blocks. Codebooks persist per strip
 * index across frames, and a strip starts from the previous strip's books
 * unless frame flag bit 0 says otherwise.
 *
 * 24/32-bit streams: 6-byte colour entries (Y0..Y3, U, V). Greyscale entries
 * are 4 bytes; in an 8-bit palettised stream they are palette indices.
 */
#include "vidcore.h"

#define MAX_STRIPS 32

typedef struct {
    vu32 rgb[4];                /* 2x2 patch: top-left, top-right, bottom-left, bottom-right */
    vu8 idx[4];
} cv_entry;

typedef struct {
    cv_entry v1[256], v4[256];
} cv_books;

typedef struct {
    cv_books strip[MAX_STRIPS];
} cv_state;

static void make_entry(cv_entry *e, const vu8 *p, int colour, int pal8)
{
    if (colour) {
        int u = (vs8)p[4], v = (vs8)p[5];
        int ug = u / 2;
        for (int i = 0; i < 4; i++) {
            int y = p[i];
            int r = y + v * 2, g = y - ug - v, b = y + u * 2;
            e->rgb[i] = ((vu32)vc_clamp255(r) << 16) | ((vu32)vc_clamp255(g) << 8) | (vu32)vc_clamp255(b);
            e->idx[i] = (vu8)y;
        }
    } else {
        for (int i = 0; i < 4; i++) {
            e->idx[i] = p[i];
            e->rgb[i] = (vu32)p[i] * 0x010101u;
        }
    }
    (void)pal8;
}

static void load_book(cv_entry *book, const vu8 *p, int len, int colour, int partial, int pal8)
{
    int esz = colour ? 6 : 4;
    const vu8 *end = p + len;
    if (!partial) {
        for (int i = 0; i < 256 && p + esz <= end; i++, p += esz)
            make_entry(&book[i], p, colour, pal8);
        return;
    }
    vu32 mask = 0;
    for (int i = 0; i < 256; i++) {
        if (!(i & 31)) {
            if (p + 4 > end)
                return;
            mask = VC_RB32(p);
            p += 4;
        }
        if (mask & 0x80000000u) {
            if (p + esz > end)
                return;
            make_entry(&book[i], p, colour, pal8);
            p += esz;
        }
        mask <<= 1;
    }
}

static inline void put_patch(vcodec *c, int x, int y, const cv_entry *e, int pal8)
{
    /* one 2x2 patch at (x, y) */
    if (x + 1 >= c->w + 1 || y >= c->h)
        return;
    int w2 = (x + 1 < c->w) ? 2 : 1, h2 = (y + 1 < c->h) ? 2 : 1;
    for (int j = 0; j < h2; j++) {
        vu8 *row = c->canon + (size_t)(y + j) * c->cstride;
        for (int i = 0; i < w2; i++) {
            if (pal8)
                row[x + i] = e->idx[j * 2 + i];
            else
                ((vu32 *)row)[x + i] = e->rgb[j * 2 + i];
        }
    }
}

static inline void put_v1(vcodec *c, int x, int y, const cv_entry *e, int pal8)
{
    for (int j = 0; j < 4; j++) {
        if (y + j >= c->h)
            break;
        vu8 *row = c->canon + (size_t)(y + j) * c->cstride;
        for (int i = 0; i < 4; i++) {
            if (x + i >= c->w)
                break;
            int q = ((j >> 1) << 1) | (i >> 1);
            if (pal8)
                row[x + i] = e->idx[q];
            else
                ((vu32 *)row)[x + i] = e->rgb[q];
        }
    }
}

static int decode_vectors(vcodec *c, cv_books *bk, int id, const vu8 *p, int len, int y0, int y1, int pal8)
{
    const vu8 *end = p + len;
    vu32 flag = 0, mask = 1;
    for (int y = y0; y < y1; y += 4) {
        for (int x = 0; x < c->w; x += 4) {
            if ((id & 1) && !(mask >>= 1)) {
                if (p + 4 > end)
                    return 0;
                flag = VC_RB32(p);
                p += 4;
                mask = 0x80000000u;
            }
            if (!(id & 1) || (flag & mask)) {
                if (!(id & 2) && !(mask >>= 1)) {
                    if (p + 4 > end)
                        return 0;
                    flag = VC_RB32(p);
                    p += 4;
                    mask = 0x80000000u;
                }
                if ((id & 2) || (~flag & mask)) {
                    if (p >= end)
                        return 0;
                    put_v1(c, x, y, &bk->v1[*p++], pal8);
                } else {
                    if (p + 4 > end)
                        return 0;
                    put_patch(c, x, y, &bk->v4[p[0]], pal8);
                    put_patch(c, x + 2, y, &bk->v4[p[1]], pal8);
                    put_patch(c, x, y + 2, &bk->v4[p[2]], pal8);
                    put_patch(c, x + 2, y + 2, &bk->v4[p[3]], pal8);
                    p += 4;
                }
            }
        }
    }
    return 1;
}

static int cvid_decode(vcodec *c, const vu8 *d, vu32 len, int key)
{
    cv_state *st = c->priv;
    if (len < 10)
        return 0;
    int flags = d[0];
    vu32 fsize = VC_RB24(d + 1);
    int nstrips = VC_RB16(d + 8);
    if (fsize && fsize < len)
        len = fsize;
    const vu8 *p = d + 10, *end = d + len;
    int pal8 = c->canon8;
    int y = 0;
    if (nstrips > MAX_STRIPS)
        nstrips = MAX_STRIPS;
    for (int s = 0; s < nstrips; s++) {
        if (p + 12 > end)
            break;
        int ssize = VC_RB16(p + 2);
        int top = VC_RB16(p + 4), bottom = VC_RB16(p + 8);
        int sh = top == 0 ? bottom : (bottom > top ? bottom - top : bottom);
        if (ssize < 12 || p + ssize > end)
            ssize = (int)(end - p);
        cv_books *bk = &st->strip[s];
        if (s > 0 && !(flags & 1))
            memcpy(bk, &st->strip[s - 1], sizeof *bk);
        const vu8 *cp = p + 12, *cend = p + ssize;
        int y1 = y + sh;
        if (y1 > c->h)
            y1 = c->h;
        while (cp + 4 <= cend) {
            int cid = VC_RB16(cp), csize = VC_RB16(cp + 2);
            if (csize < 4 || cp + csize > cend)
                csize = (int)(cend - cp);
            const vu8 *body = cp + 4;
            int blen = csize - 4;
            switch (cid & 0xFF00) {
            case 0x2000: case 0x2100: case 0x2200: case 0x2300:
            case 0x2400: case 0x2500: case 0x2600: case 0x2700:
                load_book((cid & 0x0200) ? bk->v1 : bk->v4, body, blen, !(cid & 0x0400), (cid & 0x0100) != 0, pal8);
                break;
            case 0x3000: case 0x3100: case 0x3200:
                decode_vectors(c, bk, (cid >> 8) & 0x0F, body, blen, y, y1, pal8);
                break;
            }
            cp += csize;
        }
        y = y1;
        p += ssize;
    }
    return 1;
}

static void cvid_destroy(vcodec *c) { vc_free(c->priv); }

int vc_init_cvid(vcodec *c)
{
    c->priv = vc_malloc(sizeof(cv_state));
    if (!c->priv)
        return 0;
    /* palettised streams keep indices; everything else decodes to RGB */
    c->canon8 = c->in.bpp == 8;
    c->decode = cvid_decode;
    c->destroy = cvid_destroy;
    return 1;
}
