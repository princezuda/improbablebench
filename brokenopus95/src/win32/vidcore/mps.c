/*
 * MPEG-1 system streams (ISO/IEC 11172-1) and, loosely, MPEG-2 program
 * streams: pack headers with their SCR, system headers, and packets with
 * PTS/DTS. Packet payloads are handed back for the video and audio decoders.
 */
#include "vidcore.h"

static vu64 read_ts(const vu8 *p)
{
    return ((vu64)((p[0] >> 1) & 7) << 30) | ((vu64)p[1] << 22) | ((vu64)(p[2] >> 1) << 15) | ((vu64)p[3] << 7) |
           (p[4] >> 1);
}

int mps_parse(const vu8 *p, vu32 avail, mps_packet *pk)
{
    pk->data = NULL;
    pk->len = 0;
    pk->has_pts = 0;
    if (avail < 4)
        return 0;
    if (p[0] || p[1] || p[2] != 1) {
        /* resync: skip to the next 00 00 01 */
        vu32 i = 1;
        while (i + 3 <= avail && !(p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1))
            i++;
        return i + 3 <= avail ? -(int)i : (avail > 3 ? -(int)(avail - 3) : 0);
    }
    int code = p[3];
    if (code == 0xBA) {                     /* pack header */
        if (avail < 12)
            return 0;
        if ((p[4] & 0xC0) == 0x40) {        /* MPEG-2 */
            if (avail < 14)
                return 0;
            vu64 scr = ((vu64)((p[4] >> 3) & 7) << 30) | ((vu64)(p[4] & 3) << 28) | ((vu64)p[5] << 20) |
                       ((vu64)(p[6] >> 3) << 15) | ((vu64)(p[6] & 3) << 13) | ((vu64)p[7] << 5) | (p[8] >> 3);
            pk->scr = scr;
            int stuff = p[13] & 7;
            return 14 + stuff <= (int)avail ? 14 + stuff : 0;
        }
        pk->scr = read_ts(p + 4);
        return 12;
    }
    if (code == 0xB9)                       /* program end */
        return 4;
    if (code < 0xBB)
        return -4;                          /* an elementary start code in the mux: skip */
    if (avail < 6)
        return 0;
    vu32 len = VC_RB16(p + 4);
    if (avail < 6 + len)
        return 0;
    if (code == 0xBB || code == 0xBE || code == 0xBF || code == 0xBC)
        return 6 + len;                     /* system header, padding, private 2, stream map */
    const vu8 *q = p + 6, *end = p + 6 + len;
    if (code != 0xBD && (code < 0xC0 || code > 0xEF))
        return 6 + len;
    if (q < end && (*q & 0xC0) == 0x80) {
        /* MPEG-2 PES header */
        if (end - q < 3)
            return 6 + len;
        int flags = q[1], hl = q[2];
        const vu8 *h = q + 3;
        if ((flags & 0x80) && hl >= 5) {
            pk->has_pts = 1;
            pk->pts = read_ts(h);
        }
        q += 3 + hl;
    } else {
        while (q < end && *q == 0xFF)
            q++;
        if (q < end && (*q & 0xC0) == 0x40)
            q += 2;                         /* STD buffer */
        if (q < end && (*q & 0xF0) == 0x20) {
            if (end - q >= 5) {
                pk->has_pts = 1;
                pk->pts = read_ts(q);
            }
            q += 5;
        } else if (q < end && (*q & 0xF0) == 0x30) {
            if (end - q >= 10) {
                pk->has_pts = 1;
                pk->pts = read_ts(q);
            }
            q += 10;
        } else if (q < end) {
            q++;                            /* 0000 1111 */
        }
    }
    if (q > end)
        q = end;
    pk->stream_id = code;
    pk->data = q;
    pk->len = (vu32)(end - q);
    return 6 + len;
}
