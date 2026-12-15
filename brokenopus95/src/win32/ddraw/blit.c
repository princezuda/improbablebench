/* Blt and BltFast: colour fills, copies with nearest-neighbour stretching,
 * mirroring, source and destination colour keys (with ranges) and clipping
 * by an attached clipper, between surfaces of one pixel format. */
#include "dd.h"

#define MAXCLIP 256

static inline u32 px_get(const BYTE *p, int bpp)
{
    switch (bpp) {
    case 8: return *p;
    case 16: return *(const u16 *)p;
    case 24: return p[0] | (p[1] << 8) | (p[2] << 16);
    default: return *(const u32 *)p;
    }
}

static inline void px_put(BYTE *p, int bpp, u32 v)
{
    switch (bpp) {
    case 8: *p = (BYTE)v; break;
    case 16: *(u16 *)p = (u16)v; break;
    case 24: p[0] = (BYTE)v; p[1] = (BYTE)(v >> 8); p[2] = (BYTE)(v >> 16); break;
    default: *(u32 *)p = v; break;
    }
}

static void fill_rect(SURFOBJ *s, const RECT *r, u32 v)
{
    int bpp = s->bpp, B = (bpp + 7) / 8, w = rect_w(r);
    for (int y = r->top; y < r->bottom; y++) {
        BYTE *row = s->b.bits + y * s->b.pitch + r->left * B;
        if (bpp == 8) {
            memset(row, (BYTE)v, w);
        } else if (bpp == 16) {
            u16 *p = (u16 *)row;
            for (int x = 0; x < w; x++)
                p[x] = (u16)v;
        } else if (bpp == 32) {
            u32 *p = (u32 *)row;
            for (int x = 0; x < w; x++)
                p[x] = v;
        } else {
            for (int x = 0; x < w; x++)
                px_put(row + x * 3, 24, v);
        }
    }
}

/* the destination rectangles a blit may touch: the clipper's list, or the
 * whole surface; returns -1 when the clipper has nothing to clip with */
static int dest_clip(SURFOBJ *dst, RECT *out)
{
    RECT whole = { 0, 0, dst->w, dst->h };
    if (!dst->clip) {
        out[0] = whole;
        return 1;
    }
    RECT tmp[MAXCLIP];
    int n = clip_rects(dst->clip, dst, tmp, MAXCLIP);
    if (n < 0)
        return -1;
    int k = 0;
    for (int i = 0; i < n; i++)
        if (rect_clip(&out[k], &tmp[i], &whole))
            k++;
    return k;
}

typedef struct {
    BOOL skey, dkey;
    u32 slo, shi, dlo, dhi;
    BOOL mirror_x, mirror_y;
} BLTOPT;

/* copy src rectangle sr (full, unclipped) onto dst rectangle dr, touching only
 * the part of dr inside clip rectangle c */
static void copy_clipped(SURFOBJ *dst, const RECT *dr, const BYTE *sbits, LONG spitch, const RECT *sr, const RECT *c,
                         const BLTOPT *o, int *xs_buf)
{
    int bpp = dst->bpp, B = (bpp + 7) / 8;
    int dw = rect_w(dr), dh = rect_h(dr), sw = rect_w(sr), sh = rect_h(sr);
    BOOL stretch = dw != sw || dh != sh;
    int cw = rect_w(c);
    /* source column for every destination column of the clip rectangle */
    for (int x = c->left; x < c->right; x++) {
        int rx = x - dr->left;
        int xs = stretch ? (int)((long long)rx * sw / dw) : rx;
        if (o->mirror_x)
            xs = sw - 1 - xs;
        xs_buf[x - c->left] = sr->left + xs;
    }
    BOOL plain = !o->skey && !o->dkey && !o->mirror_x && !stretch;
    for (int y = c->top; y < c->bottom; y++) {
        int ry = y - dr->top;
        int ys = stretch ? (int)((long long)ry * sh / dh) : ry;
        if (o->mirror_y)
            ys = sh - 1 - ys;
        const BYTE *srow = sbits + (sr->top + ys) * spitch;
        BYTE *drow = dst->b.bits + y * dst->b.pitch;
        if (plain) {
            memmove(drow + c->left * B, srow + xs_buf[0] * B, cw * B);
            continue;
        }
        if (bpp == 8 && !o->dkey) {
            BYTE *d = drow + c->left;
            if (o->skey) {
                BYTE lo = (BYTE)o->slo, hi = (BYTE)o->shi;
                for (int i = 0; i < cw; i++) {
                    BYTE v = srow[xs_buf[i]];
                    if (v < lo || v > hi)
                        d[i] = v;
                }
            } else {
                for (int i = 0; i < cw; i++)
                    d[i] = srow[xs_buf[i]];
            }
            continue;
        }
        for (int i = 0; i < cw; i++) {
            u32 v = px_get(srow + xs_buf[i] * B, bpp);
            if (o->skey && v >= o->slo && v <= o->shi)
                continue;
            BYTE *dp = drow + (c->left + i) * B;
            if (o->dkey) {
                u32 dv = px_get(dp, bpp);
                if (dv < o->dlo || dv > o->dhi)
                    continue;
            }
            px_put(dp, bpp, v);
        }
    }
}

static u32 pixel_mask(SURFOBJ *s) { return s->bpp >= 32 ? 0xFFFFFFFF : (1u << s->bpp) - 1; }

/* the common engine: dst/src rectangles already validated */
static HRESULT blit_engine(SURFOBJ *dst, const RECT *dr, SURFOBJ *src, const RECT *sr, const BLTOPT *o,
                           BOOL fill, u32 fillv, BOOL use_clipper)
{
    RECT clips[MAXCLIP];
    int n;
    if (use_clipper) {
        n = dest_clip(dst, clips);
        if (n < 0)
            return DDERR_NOCLIPLIST;
    } else {
        clips[0].left = clips[0].top = 0;
        clips[0].right = dst->w;
        clips[0].bottom = dst->h;
        n = 1;
    }
    RECT bound = { 0, 0, 0, 0 };
    BOOL any = FALSE;
    /* a source overlapping the destination on the same surface is copied first */
    BYTE *tmp = NULL;
    const BYTE *sbits = NULL;
    LONG spitch = 0;
    RECT srect = sr ? *sr : *dr;
    if (!fill) {
        sbits = src->b.bits;
        spitch = src->b.pitch;
        RECT ov;
        if (src->b.bits == dst->b.bits && rect_clip(&ov, dr, sr) &&
            (rect_w(dr) != rect_w(sr) || rect_h(dr) != rect_h(sr) || o->mirror_x || o->mirror_y || o->skey ||
             dr->top > sr->top || (dr->top == sr->top && dr->left > sr->left))) {
            int B = (src->bpp + 7) / 8;
            LONG tp = ((rect_w(sr) * B) + 3) & ~3;
            tmp = HeapAlloc(GetProcessHeap(), 0, tp * rect_h(sr) + 4);
            if (!tmp)
                return DDERR_OUTOFMEMORY;
            for (int y = 0; y < rect_h(sr); y++)
                memcpy(tmp + y * tp, src->b.bits + (sr->top + y) * src->b.pitch + sr->left * B, rect_w(sr) * B);
            sbits = tmp;
            spitch = tp;
            srect.left = 0;
            srect.top = 0;
            srect.right = rect_w(sr);
            srect.bottom = rect_h(sr);
        }
    }
    int xs_stack[1024];
    int *xs = xs_stack;
    int *xs_heap = NULL;
    if (rect_w(dr) > 1024) {
        xs_heap = HeapAlloc(GetProcessHeap(), 0, rect_w(dr) * sizeof(int));
        if (!xs_heap) {
            if (tmp)
                HeapFree(GetProcessHeap(), 0, tmp);
            return DDERR_OUTOFMEMORY;
        }
        xs = xs_heap;
    }
    for (int i = 0; i < n; i++) {
        RECT c;
        if (!rect_clip(&c, dr, &clips[i]))
            continue;
        if (fill) {
            if (o->dkey) {
                int B = (dst->bpp + 7) / 8;
                for (int y = c.top; y < c.bottom; y++)
                    for (int x = c.left; x < c.right; x++) {
                        BYTE *p = dst->b.bits + y * dst->b.pitch + x * B;
                        u32 dv = px_get(p, dst->bpp);
                        if (dv >= o->dlo && dv <= o->dhi)
                            px_put(p, dst->bpp, fillv);
                    }
            } else
                fill_rect(dst, &c, fillv);
        } else {
            copy_clipped(dst, dr, sbits, spitch, &srect, &c, o, xs);
        }
        if (!any) {
            bound = c;
            any = TRUE;
        } else
            rect_union(&bound, &c);
    }
    if (xs_heap)
        HeapFree(GetProcessHeap(), 0, xs_heap);
    if (tmp)
        HeapFree(GetProcessHeap(), 0, tmp);
    dst->unique++;
    if (any && dst->dd && dst->dd->primary == dst)
        present_mark(dst, &bound, FALSE);
    return DD_OK;
}

static BOOL rect_valid_in(const RECT *r, int w, int h)
{
    return r->left >= 0 && r->top >= 0 && r->right <= w && r->bottom <= h && r->left < r->right &&
           r->top < r->bottom;
}

HRESULT blt_do(SURFOBJ *dst, const RECT *dr_in, SURFOBJ *src, const RECT *sr_in, DWORD flags, const DDBLTFX *fx)
{
    if (dst->lost || (src && src->lost))
        return DDERR_SURFACELOST;
    if ((flags & (DDBLT_COLORFILL | DDBLT_DEPTHFILL | DDBLT_ROP | DDBLT_DDFX | DDBLT_KEYSRCOVERRIDE |
                  DDBLT_KEYDESTOVERRIDE)) && !fx)
        return DDERR_INVALIDPARAMS;
    RECT dr = { 0, 0, dst->w, dst->h };
    if (dr_in)
        dr = *dr_in;
    if (dr.left >= dr.right || dr.top >= dr.bottom)
        return DDERR_INVALIDRECT;
    /* without a clipper the destination must lie inside the surface */
    if (!dst->clip && !rect_valid_in(&dr, dst->w, dst->h))
        return DDERR_INVALIDRECT;
    BLTOPT o;
    memset(&o, 0, sizeof o);
    if (flags & DDBLT_KEYDESTOVERRIDE) {
        o.dkey = TRUE;
        o.dlo = fx->ddckDestColorkey.dwColorSpaceLowValue;
        o.dhi = fx->ddckDestColorkey.dwColorSpaceHighValue;
        if (o.dhi < o.dlo)
            o.dhi = o.dlo;
    } else if (flags & DDBLT_KEYDEST) {
        if (!(dst->ckflags & DDCKEY_DESTBLT))
            return DDERR_NOCOLORKEY;
        o.dkey = TRUE;
        o.dlo = dst->ck_dst.dwColorSpaceLowValue;
        o.dhi = dst->ck_dst.dwColorSpaceHighValue;
    }
    DDLOCK();
    HRESULT hr;
    if (flags & (DDBLT_COLORFILL | DDBLT_DEPTHFILL)) {
        u32 v = (flags & DDBLT_COLORFILL) ? fx->dwFillColor : fx->dwFillDepth;
        hr = blit_engine(dst, &dr, NULL, NULL, &o, TRUE, v & pixel_mask(dst), TRUE);
        DDUNLOCK();
        return hr;
    }
    if (flags & DDBLT_ROP) {
        DWORD rop = fx->dwROP;
        if (rop == BLACKNESS || rop == WHITENESS) {
            u32 v = rop == BLACKNESS ? 0 : pixel_mask(dst);
            if (dst->bpp == 8 && rop == BLACKNESS)
                v = 0;
            hr = blit_engine(dst, &dr, NULL, NULL, &o, TRUE, v, TRUE);
            DDUNLOCK();
            return hr;
        }
        if (rop != SRCCOPY) {
            DDUNLOCK();
            return DDERR_NORASTEROPHW;
        }
    }
    if (!src) {
        DDUNLOCK();
        return DDERR_INVALIDPARAMS;
    }
    if (src->bpp != dst->bpp) {
        DDUNLOCK();
        return DDERR_INVALIDPIXELFORMAT;
    }
    RECT sr = { 0, 0, src->w, src->h };
    if (sr_in)
        sr = *sr_in;
    if (!rect_valid_in(&sr, src->w, src->h)) {
        DDUNLOCK();
        return DDERR_INVALIDRECT;
    }
    if (flags & DDBLT_KEYSRCOVERRIDE) {
        o.skey = TRUE;
        o.slo = fx->ddckSrcColorkey.dwColorSpaceLowValue;
        o.shi = fx->ddckSrcColorkey.dwColorSpaceHighValue;
        if (o.shi < o.slo)
            o.shi = o.slo;
    } else if (flags & DDBLT_KEYSRC) {
        if (!(src->ckflags & DDCKEY_SRCBLT)) {
            DDUNLOCK();
            return DDERR_NOCOLORKEY;
        }
        o.skey = TRUE;
        o.slo = src->ck_src.dwColorSpaceLowValue;
        o.shi = src->ck_src.dwColorSpaceHighValue;
    }
    if ((flags & DDBLT_DDFX) && fx) {
        o.mirror_x = (fx->dwDDFX & DDBLTFX_MIRRORLEFTRIGHT) != 0;
        o.mirror_y = (fx->dwDDFX & DDBLTFX_MIRRORUPDOWN) != 0;
    }
    hr = blit_engine(dst, &dr, src, &sr, &o, FALSE, 0, TRUE);
    DDUNLOCK();
    return hr;
}

HRESULT blt_fast(SURFOBJ *dst, DWORD x, DWORD y, SURFOBJ *src, const RECT *sr_in, DWORD trans)
{
    if (dst->lost || src->lost)
        return DDERR_SURFACELOST;
    if (dst->clip)
        return DDERR_BLTFASTCANTCLIP;
    if (src->bpp != dst->bpp)
        return DDERR_INVALIDPIXELFORMAT;
    RECT sr = { 0, 0, src->w, src->h };
    if (sr_in)
        sr = *sr_in;
    if (!rect_valid_in(&sr, src->w, src->h))
        return DDERR_INVALIDRECT;
    RECT dr = { (LONG)x, (LONG)y, (LONG)x + rect_w(&sr), (LONG)y + rect_h(&sr) };
    if (!rect_valid_in(&dr, dst->w, dst->h))
        return DDERR_INVALIDRECT;
    BLTOPT o;
    memset(&o, 0, sizeof o);
    if (trans & DDBLTFAST_SRCCOLORKEY) {
        if (!(src->ckflags & DDCKEY_SRCBLT))
            return DDERR_NOCOLORKEY;
        o.skey = TRUE;
        o.slo = src->ck_src.dwColorSpaceLowValue;
        o.shi = src->ck_src.dwColorSpaceHighValue;
    }
    if (trans & DDBLTFAST_DESTCOLORKEY) {
        if (!(dst->ckflags & DDCKEY_DESTBLT))
            return DDERR_NOCOLORKEY;
        o.dkey = TRUE;
        o.dlo = dst->ck_dst.dwColorSpaceLowValue;
        o.dhi = dst->ck_dst.dwColorSpaceHighValue;
    }
    DDLOCK();
    HRESULT hr = blit_engine(dst, &dr, src, &sr, &o, FALSE, 0, FALSE);
    DDUNLOCK();
    return hr;
}
