/*
 * Microsoft Video 1 ("CRAM" / "MSVC" / "WHAM"), 8-bit palettised and 16-bit
 * RGB555. The picture is a grid of 4x4 blocks stored bottom row first (DIB
 * order); each block is skipped, filled with one colour, or painted with two
 * colours (or two colours per quadrant) chosen by a 16-bit mask.
 */
#include "vidcore.h"

static inline vu32 c555(vu32 c)
{
    vu32 r = (c >> 10) & 31, g = (c >> 5) & 31, b = c & 31;
    return (((r << 3) | (r >> 2)) << 16) | (((g << 3) | (g >> 2)) << 8) | ((b << 3) | (b >> 2));
}

static int msvc_decode(vcodec *c, const vu8 *d, vu32 len, int key)
{
    int bw = c->w / 4, bh = c->h / 4;
    int total = bw * bh;
    const vu8 *p = d, *end = d + len;
    int skip = 0;
    int eight = c->in.bpp == 8;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++, total--) {
            if (skip) {
                skip--;
                continue;
            }
            if (p + 2 > end)
                return 1;
            int a = p[0], b = p[1];
            p += 2;
            if (a == 0 && b == 0 && total == 0)
                return 1;
            vu32 col[8];
            int mode;           /* 0 fill, 1 two colours, 2 eight colours */
            vu32 flags = ((vu32)b << 8) | a;
            if ((b & 0xFC) == 0x84) {
                skip = ((b - 0x84) << 8) + a - 1;
                continue;
            }
            if (eight) {
                if (b < 0x80) {
                    if (p + 2 > end)
                        return 1;
                    col[0] = p[0];
                    col[1] = p[1];
                    p += 2;
                    mode = 1;
                } else if (b >= 0x90) {
                    if (p + 8 > end)
                        return 1;
                    for (int i = 0; i < 8; i++)
                        col[i] = p[i];
                    p += 8;
                    mode = 2;
                } else {
                    col[0] = a;
                    mode = 0;
                }
            } else {
                if (b < 0x80) {
                    if (p + 4 > end)
                        return 1;
                    col[0] = VC_RL16(p);
                    col[1] = VC_RL16(p + 2);
                    p += 4;
                    mode = 1;
                    if (col[0] & 0x8000) {
                        if (p + 12 > end)
                            return 1;
                        for (int i = 2; i < 8; i++, p += 2)
                            col[i] = VC_RL16(p);
                        mode = 2;
                    }
                    for (int i = 0; i < (mode == 2 ? 8 : 2); i++)
                        col[i] = c555(col[i]);
                } else {
                    col[0] = c555(flags);
                    mode = 0;
                }
            }
            for (int py = 0; py < 4; py++) {
                /* py counts up from the bottom row of the block */
                int y = c->h - 1 - (by * 4 + py);
                vu8 *row = c->canon + (size_t)y * c->cstride;
                for (int px = 0; px < 4; px++, flags >>= 1) {
                    vu32 v;
                    if (mode == 0)
                        v = col[0];
                    else if (mode == 1)
                        v = col[(flags & 1) ^ 1];
                    else
                        v = col[((py & 2) << 1) + (px & 2) + ((flags & 1) ^ 1)];
                    int x = bx * 4 + px;
                    if (eight)
                        row[x] = (vu8)v;
                    else
                        ((vu32 *)row)[x] = v;
                }
            }
        }
    }
    return 1;
}

int vc_init_msvc(vcodec *c)
{
    c->canon8 = c->in.bpp == 8;
    c->decode = msvc_decode;
    return 1;
}
