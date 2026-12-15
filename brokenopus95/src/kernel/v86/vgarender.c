/*
 * Turns the virtual VGA's state into a 32-bpp picture.
 *
 * The renderer walks the physical scanlines the way the CRTC does: row scan
 * counter, maximum scan line, double scanning, the offset register, start
 * address, preset row scan, byte and pel panning, line compare (split
 * screen), word/byte/doubleword addressing and the CGA scanline
 * interleave. Rows the hardware repeats for pixel doubling (mode 13h's two
 * scanlines per row, double-scanned modes) are emitted once, so a 320x200
 * mode produces a 320x200 frame; the host does the scaling.
 */
#include "vm.h"

static inline u32 dac_rgb(const u8 *d) { return ((u32)(d[0] << 2 | d[0] >> 4) << 16) | ((u32)(d[1] << 2 | d[1] >> 4) << 8) | (d[2] << 2 | d[2] >> 4); }

struct rstate {
    u8 misc, seq[8], crtc[32], gc[16], attr[32], pel_mask, attr_idx;
    u32 pal16[16];
    u8 pal16_idx[16];               /* the DAC entry each of the 16 colours shows */
    u32 pal256[256];
    u32 border;
    u8 line[1600];
    /* palette changes in the picture (vga_raster) */
    u8 dac[256][3];
    u32 nrast;
    struct rastev rast[RAST_MAX];
};

static void build_palettes(struct vvga *g, struct rstate *s, const u8 (*dac)[3])
{
    for (int c = 0; c < 16; c++) {
        u8 pv = g->attr[c] & 0x3F;
        u8 idx;
        if (g->attr[0x10] & 0x80)
            idx = (pv & 0x0F) | ((g->attr[0x14] & 3) << 4);
        else
            idx = pv;
        idx |= (g->attr[0x14] & 0x0C) << 4;
        s->pal16_idx[c] = idx & g->pel_mask;
        s->pal16[c] = dac_rgb(dac[idx & g->pel_mask]);
    }
    for (int i = 0; i < 256; i++)
        s->pal256[i] = dac_rgb(dac[i & g->pel_mask]);
    u8 ov = g->attr[0x11];
    s->border = dac_rgb(dac[ov & g->pel_mask]);
}

/* the beam reaches scanline pl: the palette changes made before it apply */
static void raster_to(struct rstate *s, u32 *k, u32 pl)
{
    while (*k < s->nrast && s->rast[*k].line < pl) {
        const struct rastev *e = &s->rast[(*k)++];
        u32 rgb = dac_rgb(e->rgb);
        for (u32 i = 0; i < 256; i++)
            if ((i & s->pel_mask) == e->idx)
                s->pal256[i] = rgb;
        for (int c = 0; c < 16; c++)
            if (s->pal16_idx[c] == e->idx)
                s->pal16[c] = rgb;
    }
}

/* a plane byte spread over eight pixels, bit 7 first: pixel i in bit 0 of
 * byte i (lo: pixels 0-3, hi: pixels 4-7), so four planes combine with
 * three shifts and ORs instead of 32 bit extractions */
static u32 spread_lo[256], spread_hi[256];

static void build_spread(void)
{
    if (spread_lo[0x80])
        return;
    for (u32 b = 0; b < 256; b++) {
        u32 lo = 0, hi = 0;
        for (int i = 0; i < 4; i++) {
            lo |= ((b >> (7 - i)) & 1) << (8 * i);
            hi |= ((b >> (3 - i)) & 1) << (8 * i);
        }
        spread_lo[b] = lo;
        spread_hi[b] = hi;
    }
}

static inline u32 xlate(const struct rstate *s, u32 ma, u32 rs)
{
    u32 a;
    if (s->crtc[0x14] & 0x40)
        a = ma;                                 /* doubleword: see vga.c on the chain-4 layout */
    else if (!(s->crtc[0x17] & 0x40))
        a = (ma << 1) | ((s->crtc[0x17] & 0x20) ? (ma >> 15) & 1 : (ma >> 13) & 1);
    else
        a = ma;
    if (!(s->crtc[0x17] & 1))
        a = (a & ~0x2000u) | ((rs & 1) << 13);
    if (!(s->crtc[0x17] & 2))
        a = (a & ~0x4000u) | ((rs & 2) << 13);
    return a & 0xFFFF;
}

static void render_svga(struct vm *vm, struct vvga *g, u32 *fb, u32 stride, u32 maxw, u32 maxh, u32 *w, u32 *h,
                        bool unlock)
{
    u32 W = MIN(g->vbe_w, maxw), H = MIN(g->vbe_h, maxh);
    static u32 pal[256];
    for (int i = 0; i < 256; i++)
        pal[i] = dac_rgb(g->dac[i & g->pel_mask]);
    u32 total = g->svga_pages * 4096;
    u32 vstart = g->vbe_start, pitch = g->vbe_pitch;
    const u8 *mem = g->svga;
    if (unlock)
        kmutex_unlock(&vm->lock);
    for (u32 y = 0; y < H; y++) {
        u32 base = vstart + y * pitch;
        u32 *d = fb + y * stride;
        for (u32 x = 0; x < W; x++) {
            u32 a = base + x;
            d[x] = a < total ? pal[mem[a]] : 0;
        }
    }
    if (unlock)
        kmutex_lock(&vm->lock);
    *w = W;
    *h = H;
}

/* Tandy 320x200x16: four 8 KB banks, two pixels a byte, through the gate
 * array's palette to the 16 RGBI colours of its digital monitor */
static void render_tandy(struct vm *vm, struct vvga *g, u32 *fb, u32 stride, u32 maxw, u32 maxh, u32 *w, u32 *h,
                         bool unlock)
{
    static const u32 rgbi[16] = {
        0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
        0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
    };
    u32 pal[16];
    for (int i = 0; i < 16; i++)
        pal[i] = rgbi[g->tandy_pal[i] & 15];
    u32 W = MIN(320u, maxw), H = MIN(200u, maxh);
    const u8 *pl = g->planes;
    if (unlock)
        kmutex_unlock(&vm->lock);
    for (u32 y = 0; y < H; y++) {
        u32 *d = fb + y * stride;
        u32 row = (y & 3) * 0x2000 + (y >> 2) * 160;
        for (u32 x = 0; x < W; x++) {
            u32 a = row + (x >> 1);                 /* linear: plane a & 3, offset a >> 2 */
            u8 b = pl[(a & 3) * 0x10000 + (a >> 2)];
            d[x] = pal[(x & 1) ? b & 15 : b >> 4];
        }
    }
    if (unlock)
        kmutex_lock(&vm->lock);
    *w = W;
    *h = H;
}

/*
 * unlock: the caller holds vm->lock, and the pixel loops may run without it
 * (the device thread's frames), so the VM thread's port I/O is never held up
 * for the length of a render. Everything the loops need from the registers
 * is copied first; video memory itself is read live, as the CRTC does.
 */
void vga_render(struct vm *vm, u32 *fb, u32 stride, u32 *outw, u32 *outh, int *tcols, int *trows, bool unlock)
{
    struct vvga *g = &vm->vga;
    u32 maxw = vm->fb_max_w, maxh = vm->fb_max_h;
    *tcols = *trows = 0;
    g->shown = 0xFFFF;
    if (g->vbe) {
        render_svga(vm, g, fb, stride, maxw, maxh, outw, outh, unlock);
        return;
    }
    if (g->tandy) {
        render_tandy(vm, g, fb, stride, maxw, maxh, outw, outh, unlock);
        return;
    }
    struct rstate *s = kmalloc(sizeof *s);
    if (!s) {
        *outw = *outh = 0;
        return;
    }
    s->misc = g->misc;
    memcpy(s->seq, g->seq, 8);
    memcpy(s->crtc, g->crtc, 32);
    memcpy(s->gc, g->gc, 16);
    memcpy(s->attr, g->attr, 32);
    s->pel_mask = g->pel_mask;
    s->attr_idx = g->attr_idx;
    s->nrast = (s->gc[6] & 1) ? vga_raster(vm, s->dac, s->rast) : 0;
    if (s->nrast)
        g->dirty = true;            /* a frame drawn with a split: draw the next one too, split or not */
    build_palettes(g, s, s->nrast ? (const u8 (*)[3])s->dac : (const u8 (*)[3])g->dac);
    const u8 *P0 = g->planes, *P1 = g->planes + 0x10000, *P2 = g->planes + 0x20000, *P3 = g->planes + 0x30000;
    u8 *c = s->crtc;
    u32 hde = c[1] + 1;
    u32 vde = (c[0x12] | ((c[7] & 2) << 7) | ((c[7] & 0x40) << 3)) + 1;
    u32 msl = c[9] & 0x1F;
    bool dscan = (c[9] & 0x80) != 0;
    u32 offset = c[0x13] * 2;
    vga_latch(vm);
    u32 start = g->lat_start;
    u32 preset = c[8] & 0x1F, bytepan = (c[8] >> 5) & 3;
    u32 lc = c[0x18] | ((c[7] & 0x10) << 4) | ((c[9] & 0x40) << 3);
    bool text = !(s->gc[6] & 1);
    bool shift256 = (s->gc[5] & 0x40) != 0;
    bool interleave = (s->gc[5] & 0x20) != 0;
    bool nine = !(s->seq[1] & 1);
    u32 pel = g->lat_pel & 0xF;
    bool blank = (s->seq[1] & 0x20) || !(s->attr_idx & 0x20);
    if (vde > 1200)
        vde = 1200;

    if (text) {
        u32 cw = nine ? 9 : 8;
        u32 W = hde * cw, lines = dscan ? vde / 2 : vde;
        if (W > maxw) W = maxw;
        if (lines > maxh) lines = maxh;
        u32 cols = hde, chh = msl + 1;
        u32 seq3 = s->seq[3];
        u32 selA = (((seq3 >> 5) & 1) << 2) | ((seq3 >> 2) & 3);
        u32 selB = (((seq3 >> 4) & 1) << 2) | (seq3 & 3);
        u32 mapA = ((selA & 3) << 14) | ((selA & 4) << 11);
        u32 mapB = ((selB & 3) << 14) | ((selB & 4) << 11);
        bool blinken = (s->attr[0x10] & 8) != 0, lge = (s->attr[0x10] & 4) != 0, monoul = (s->attr[0x10] & 2) != 0;
        bool bphase = (vm->blink_phase & 16) != 0;         /* characters: 32-frame cycle */
        bool cphase = (vm->blink_phase & 8) != 0;          /* cursor: 16-frame cycle */
        u32 cur = ((u32)c[0x0E] << 8) | c[0x0F];
        u32 cs = c[0x0A] & 0x1F, ce = c[0x0B] & 0x1F;
        bool curon = !(c[0x0A] & 0x20);
        u32 ulrow = c[0x14] & 0x1F;
        int pshift = nine ? (pel >= 8 ? 0 : pel + 1) : (pel & 7);
        u32 ma_row = start, rs = preset, sub = 0;
        u32 y = 0;
        if (unlock)
            kmutex_unlock(&vm->lock);
        for (u32 pl = 0; pl < vde && y < lines; pl++) {
            bool emit = !dscan || !(pl & 1);
            if (emit) {
                u32 *d = fb + y * stride;
                if (blank) {
                    for (u32 x = 0; x < W; x++)
                        d[x] = 0;
                } else {
                    int x = -pshift;
                    for (u32 k = 0; k <= cols && x < (int)W; k++) {
                        u32 ma = ma_row + bytepan + k;
                        u32 a = xlate(s, ma, rs);
                        u8 ch = P0[a], at = P1[a];
                        u32 fbase = (at & 8) ? mapA : mapB;
                        u8 bits = P2[(fbase + ch * 32 + (rs & 31)) & 0xFFFF];
                        u8 fg = at & 0xF, bg = at >> 4;
                        if (blinken) {
                            bg &= 7;
                            if ((at & 0x80) && !bphase)
                                bits = 0;
                        }
                        if (monoul && rs == ulrow && (at & 7) == 1)
                            bits = 0xFF;
                        if (curon && ma == cur && rs >= cs && rs <= ce && cphase)
                            bits = 0xFF;
                        u32 fgc = s->pal16[fg], bgc = s->pal16[bg];
                        for (u32 b = 0; b < cw; b++, x++) {
                            if (x < 0 || x >= (int)W)
                                continue;
                            bool on;
                            if (b < 8)
                                on = (bits >> (7 - b)) & 1;
                            else
                                on = lge && ch >= 0xC0 && ch <= 0xDF && (bits & 1);
                            d[x] = on ? fgc : bgc;
                        }
                    }
                }
                y++;
            }
            if (pl == lc) {
                ma_row = 0;
                rs = 0;
                sub = 0;
                if (s->attr[0x10] & 0x20)
                    pshift = 0;
                continue;
            }
            if (dscan && ++sub < 2)
                continue;
            sub = 0;
            if (rs >= msl) {
                rs = 0;
                ma_row += offset;
            } else {
                rs++;
            }
        }
        (void)chh;
        if (unlock)
            kmutex_lock(&vm->lock);
        *outw = W;
        *outh = y;
        *tcols = cols;
        *trows = (dscan ? vde / 2 : vde) / (msl + 1);
        kfree(s);
        return;
    }

    /* graphics */
    u32 W;
    if (shift256)
        W = hde * 4;
    else
        W = hde * 8;
    if (W > maxw)
        W = maxw;
    bool substitute = (c[0x17] & 3) != 3;
    bool collapse = msl > 0 && !substitute;
    u32 ppan = shift256 ? (pel & 7) >> 1 : (pel & 7);
    u8 penable = s->attr[0x12] & 0xF;
    u32 pen4 = penable * 0x01010101u;
    /* byte mode with no address substitution: the address is the counter */
    bool plain = (c[0x17] & 0x43) == 0x43 && !(c[0x14] & 0x40);
    build_spread();
    u32 ma_row = start, rs = preset, sub = 0, y = 0, rk = 0;
    u8 *line = s->line;
    u32 shown = 0;
    if (unlock)
        kmutex_unlock(&vm->lock);
    for (u32 pl = 0; pl < vde && y < maxh; pl++) {
        bool emit = (!dscan || !(pl & 1)) && (!collapse || rs == 0);
        if (s->nrast)
            raster_to(s, &rk, pl + 1);
        if (emit) {
            u32 *d = fb + y * stride;
            if (blank) {
                for (u32 x = 0; x < W; x++)
                    d[x] = s->border;
            } else {
                u32 n = 0;
                u32 need = W + ppan;
                for (u32 k = 0; n < need && n < sizeof s->line - 8; k++) {
                    u32 a = plain ? (ma_row + bytepan + k) & 0xFFFF : xlate(s, ma_row + bytepan + k, rs);
                    u8 b0 = P0[a], b1 = P1[a], b2 = P2[a], b3 = P3[a];
                    if (shift256) {
                        line[n++] = b0;
                        line[n++] = b1;
                        line[n++] = b2;
                        line[n++] = b3;
                    } else if (interleave) {
                        for (int i = 0; i < 4; i++) {
                            int sh = 6 - 2 * i;
                            line[n++] = (((b0 >> sh) & 3) | (((b2 >> sh) & 3) << 2)) & penable;
                        }
                        for (int i = 0; i < 4; i++) {
                            int sh = 6 - 2 * i;
                            line[n++] = (((b1 >> sh) & 3) | (((b3 >> sh) & 3) << 2)) & penable;
                        }
                    } else {
                        u32 lo = spread_lo[b0] | spread_lo[b1] << 1 | spread_lo[b2] << 2 | spread_lo[b3] << 3;
                        u32 hi = spread_hi[b0] | spread_hi[b1] << 1 | spread_hi[b2] << 2 | spread_hi[b3] << 3;
                        *(u32 *)(line + n) = lo & pen4;
                        *(u32 *)(line + n + 4) = hi & pen4;
                        n += 8;
                    }
                }
                /* the pages this row read: a frame that shows none of what
                 * the program wrote since need not be drawn again */
                u32 a0 = plain ? (ma_row + bytepan) & 0xFFFF : xlate(s, ma_row + bytepan, rs);
                u32 nb = need / (shift256 ? 4 : 8) + 2;
                u32 p0 = a0 >> 12, p1 = (a0 + nb * (plain ? 1 : 4)) >> 12;
                if (p1 > 15 || !plain)
                    shown = 0xFFFF;
                else
                    shown |= ((2u << p1) - 1) & ~((1u << p0) - 1);
                const u8 *src = line + ppan;
                if (shift256) {
                    for (u32 x = 0; x < W; x++)
                        d[x] = s->pal256[src[x]];
                } else {
                    for (u32 x = 0; x < W; x++)
                        d[x] = s->pal16[src[x] & 15];
                }
            }
            y++;
        }
        if (pl == lc) {
            ma_row = 0;
            rs = 0;
            sub = 0;
            if (s->attr[0x10] & 0x20)
                ppan = 0;
            continue;
        }
        if (dscan && ++sub < 2)
            continue;
        sub = 0;
        if (rs >= msl) {
            rs = 0;
            ma_row += offset;
        } else {
            rs++;
        }
    }
    if (unlock)
        kmutex_lock(&vm->lock);
    g->shown = blank ? 0 : shown;
    *outw = W;
    *outh = y;
    kfree(s);
}
