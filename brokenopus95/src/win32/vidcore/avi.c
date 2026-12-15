/*
 * AVI (RIFF 'AVI ') parsing: the header list, stream headers and formats,
 * and a chunk index built from (in order of preference) the OpenDML super
 * indexes ('indx' -> 'ix##', which reach the AVIX extension RIFFs of files
 * over 1 GB), the AVI 1.0 'idx1' (offsets relative to 'movi' or absolute),
 * or a scan of every movi list, descending into LIST 'rec '.
 */
#include "vidcore.h"

#define FCC VC_FCC

static int rd(vc_io *io, vu64 off, void *buf, vu32 n)
{
    if (off >= io->size)
        return 0;
    if (off + n > io->size)
        n = (vu32)(io->size - off);
    return io->read(io->ctx, off, buf, n);
}

/* stream number of a chunk id like '01wb', or -1 */
static int stream_of(vu32 ckid)
{
    int a = ckid & 0xFF, b = (ckid >> 8) & 0xFF;
    int hi = a >= '0' && a <= '9' ? a - '0' : a >= 'a' && a <= 'f' ? a - 'a' + 10 : a >= 'A' && a <= 'F' ? a - 'A' + 10 : -1;
    int lo = b >= '0' && b <= '9' ? b - '0' : b >= 'a' && b <= 'f' ? b - 'a' + 10 : b >= 'A' && b <= 'F' ? b - 'A' + 10 : -1;
    if (hi < 0 || lo < 0)
        return -1;
    return hi * 10 + lo;
}

static int add_chunk(avi_stream *s, vu64 off, vu32 size, vu32 flags)
{
    if (s->nchunks == s->cap) {
        vu32 nc = s->cap ? s->cap * 2 : 256;
        avi_chunk *n = vc_malloc(sizeof(avi_chunk) * nc);
        if (!n)
            return 0;
        if (s->chunks) {
            memcpy(n, s->chunks, sizeof(avi_chunk) * s->nchunks);
            vc_free(s->chunks);
        }
        s->chunks = n;
        s->cap = nc;
    }
    avi_chunk *c = &s->chunks[s->nchunks++];
    c->off = off;
    c->size = size;
    c->flags = flags;
    return 1;
}

/* palette changes are kept in the video stream's list with a size of 0x80000000 | size */
#define PC_FLAG 0x80000000u

static void index_chunk(avi_file *a, vu32 ckid, vu64 dataoff, vu32 size, vu32 flags)
{
    int n = stream_of(ckid);
    if (n < 0 || n >= a->ns)
        return;
    avi_stream *s = &a->s[n];
    vu32 two = ckid >> 16;
    if (two == ('p' | ('c' << 8))) {
        add_chunk(s, dataoff, size | PC_FLAG, 0);
        return;
    }
    if (!s->twocc)
        s->twocc = two;
    add_chunk(s, dataoff, size, flags);
}

static vu32 audio_block(const avi_stream *s)
{
    if (s->samplesize)
        return s->samplesize;
    if (s->fmt && s->fmtlen >= 14) {
        vu32 ba = VC_RL16(s->fmt + 12);
        if (ba)
            return ba;
    }
    return 1;
}

static void finish_stream(avi_stream *s)
{
    vu32 n = 0;
    int per_bytes = s->type == FCC('a', 'u', 'd', 's') && s->samplesize != 0;
    if (s->type == FCC('a', 'u', 'd', 's') && s->fmt && s->fmtlen >= 2) {
        int tag = VC_RL16(s->fmt);
        /* PCM-like formats count samples as blocks; VBR MPEG audio counts chunks */
        per_bytes = s->samplesize != 0 || tag == 1;
    }
    vu32 blk = per_bytes ? audio_block(s) : 1;
    for (vu32 i = 0; i < s->nchunks; i++) {
        avi_chunk *c = &s->chunks[i];
        c->start = n;
        if (c->size & PC_FLAG)
            continue;
        n += per_bytes ? c->size / blk : 1;
    }
    s->nsamples = n;
    if (!s->scale)
        s->scale = 1;
    if (!s->rate)
        s->rate = 1;
}

static void parse_strl(avi_file *a, vc_io *io, vu64 off, vu64 end)
{
    if (a->ns >= AVI_MAX_STREAMS)
        return;
    avi_stream *s = &a->s[a->ns++];
    vu8 h[64];
    while (off + 8 <= end) {
        if (rd(io, off, h, 8) < 8)
            return;
        vu32 id = VC_RL32(h), sz = VC_RL32(h + 4);
        vu64 data = off + 8;
        if (id == FCC('s', 't', 'r', 'h')) {
            memset(h, 0, sizeof h);
            rd(io, data, h, sz < 64 ? sz : 64);
            s->type = VC_RL32(h);
            s->handler = VC_RL32(h + 4);
            s->flags = VC_RL32(h + 8);
            s->priority_lang = VC_RL32(h + 12);
            s->initial_frames = VC_RL32(h + 16);
            s->scale = VC_RL32(h + 20);
            s->rate = VC_RL32(h + 24);
            s->start = VC_RL32(h + 28);
            s->length = VC_RL32(h + 32);
            s->bufsize = VC_RL32(h + 36);
            s->quality = VC_RL32(h + 40);
            s->samplesize = VC_RL32(h + 44);
            for (int i = 0; i < 4; i++)
                s->frame[i] = (vs16)VC_RL16(h + 48 + i * 2);
        } else if (id == FCC('s', 't', 'r', 'f')) {
            vu32 n = sz > 65536 ? 65536 : sz;
            s->fmt = vc_malloc(n + 1064);   /* room for a full palette */
            if (s->fmt) {
                rd(io, data, s->fmt, n);
                s->fmtlen = n;
            }
        } else if (id == FCC('s', 't', 'r', 'n')) {
            vu32 n = sz < sizeof s->name - 1 ? sz : sizeof s->name - 1;
            rd(io, data, s->name, n);
            s->name[n] = 0;
        }
        off = data + sz + (sz & 1);
    }
}

/* OpenDML: follow the super index of stream n */
static int read_odml(avi_file *a, vc_io *io, int n, vu64 indx_off, vu32 indx_size)
{
    vu8 h[24];
    if (rd(io, indx_off, h, 24) < 24)
        return 0;
    int longs = VC_RL16(h), type = h[3];
    vu32 count = VC_RL32(h + 4);
    if (type != 0 || longs != 4)
        return 0;
    avi_stream *s = &a->s[n];
    for (vu32 e = 0; e < count; e++) {
        vu8 ent[16];
        if (rd(io, indx_off + 24 + e * 16, ent, 16) < 16)
            return 0;
        vu64 ix = (vu64)VC_RL32(ent) | ((vu64)VC_RL32(ent + 4) << 32);
        vu8 ih[32];
        if (rd(io, ix, ih, 32) < 32)
            return 0;
        /* 'ix##' chunk: header, then the standard index */
        int sl = VC_RL16(ih + 8), st = ih[11];
        vu32 cnt = VC_RL32(ih + 12);
        vu32 ckid = VC_RL32(ih + 16);
        vu64 base = (vu64)VC_RL32(ih + 20) | ((vu64)VC_RL32(ih + 24) << 32);
        if (st != 1 || sl != 2)
            return 0;
        (void)ckid;
        vu32 chunk = 4096;
        vu8 *buf = vc_malloc(chunk * 8);
        if (!buf)
            return 0;
        for (vu32 i = 0; i < cnt; i += chunk) {
            vu32 m = cnt - i < chunk ? cnt - i : chunk;
            rd(io, ix + 32 + (vu64)i * 8, buf, m * 8);
            for (vu32 k = 0; k < m; k++) {
                vu32 o = VC_RL32(buf + k * 8), sz = VC_RL32(buf + k * 8 + 4);
                add_chunk(s, base + o, sz & 0x7FFFFFFF, (sz & 0x80000000u) ? 0 : 0x10);
            }
        }
        vc_free(buf);
    }
    return 1;
}

static void scan_movi(avi_file *a, vc_io *io, vu64 off, vu64 end, int depth)
{
    vu8 h[12];
    while (off + 8 <= end) {
        if (rd(io, off, h, 12) < 8)
            return;
        vu32 id = VC_RL32(h), sz = VC_RL32(h + 4);
        if (id == FCC('L', 'I', 'S', 'T')) {
            if (depth < 4)
                scan_movi(a, io, off + 12, off + 8 + sz, depth + 1);
        } else if (id != FCC('J', 'U', 'N', 'K') && (id & 0xFFFF) != ('i' | ('x' << 8))) {
            index_chunk(a, id, off + 8, sz, 0);
        }
        if (sz > end - off)
            return;
        off += 8 + sz + (sz & 1);
    }
}

int avi_parse(avi_file *a, vc_io *io)
{
    memset(a, 0, sizeof *a);
    vu8 h[64];
    if (rd(io, 0, h, 12) < 12 || VC_RL32(h) != FCC('R', 'I', 'F', 'F') || VC_RL32(h + 8) != FCC('A', 'V', 'I', ' '))
        return 0;
    vu64 riff_end = 8 + (vu64)VC_RL32(h + 4);
    if (riff_end > io->size)
        riff_end = io->size;
    vu64 idx1_off = 0;
    vu32 idx1_size = 0;
    vu64 indx_off[AVI_MAX_STREAMS] = { 0 };
    vu32 indx_size[AVI_MAX_STREAMS] = { 0 };
    vu64 movis[64][2];
    int nmovi = 0;
    vu64 off = 12;
    vu64 end = riff_end;
    int in_avix = 0;
    for (;;) {
        while (off + 8 <= end) {
            if (rd(io, off, h, 12) < 8)
                break;
            vu32 id = VC_RL32(h), sz = VC_RL32(h + 4);
            vu64 data = off + 8;
            if (id == FCC('L', 'I', 'S', 'T') && sz >= 4) {
                vu32 lt = VC_RL32(h + 8);
                if (lt == FCC('h', 'd', 'r', 'l') && !in_avix) {
                    vu64 p = data + 4, pe = data + sz;
                    while (p + 8 <= pe) {
                        vu8 c[12];
                        if (rd(io, p, c, 12) < 8)
                            break;
                        vu32 cid = VC_RL32(c), csz = VC_RL32(c + 4);
                        if (cid == FCC('a', 'v', 'i', 'h')) {
                            vu8 m[56];
                            memset(m, 0, sizeof m);
                            rd(io, p + 8, m, csz < 56 ? csz : 56);
                            a->usec_per_frame = VC_RL32(m);
                            a->max_bytes_per_sec = VC_RL32(m + 4);
                            a->flags = VC_RL32(m + 12);
                            a->total_frames = VC_RL32(m + 16);
                            a->initial_frames = VC_RL32(m + 20);
                            a->nstreams = VC_RL32(m + 24);
                            a->bufsize = VC_RL32(m + 28);
                            a->width = VC_RL32(m + 32);
                            a->height = VC_RL32(m + 36);
                        } else if (cid == FCC('L', 'I', 'S', 'T') && VC_RL32(c + 8) == FCC('s', 't', 'r', 'l')) {
                            int n = a->ns;
                            parse_strl(a, io, p + 12, p + 8 + csz);
                            /* the stream's OpenDML super index, if any */
                            vu64 q = p + 12, qe = p + 8 + csz;
                            while (q + 8 <= qe && n < AVI_MAX_STREAMS) {
                                vu8 d[8];
                                if (rd(io, q, d, 8) < 8)
                                    break;
                                vu32 did = VC_RL32(d), dsz = VC_RL32(d + 4);
                                if (did == FCC('i', 'n', 'd', 'x')) {
                                    indx_off[n] = q + 8;
                                    indx_size[n] = dsz;
                                }
                                q += 8 + dsz + (dsz & 1);
                            }
                        } else if (cid == FCC('L', 'I', 'S', 'T') && VC_RL32(c + 8) == FCC('o', 'd', 'm', 'l')) {
                            vu8 d[12];
                            if (rd(io, p + 12, d, 12) == 12 && VC_RL32(d) == FCC('d', 'm', 'l', 'h'))
                                a->total_frames = VC_RL32(d + 8);
                        }
                        p += 8 + csz + (csz & 1);
                    }
                } else if (lt == FCC('m', 'o', 'v', 'i')) {
                    if (!a->movi_off) {
                        a->movi_off = data;
                        a->movi_end = data + sz;
                    }
                    if (nmovi < 64) {
                        movis[nmovi][0] = data + 4;
                        movis[nmovi][1] = data + sz < end ? data + sz : end;
                        nmovi++;
                    }
                }
            } else if (id == FCC('i', 'd', 'x', '1') && !in_avix) {
                idx1_off = data;
                idx1_size = sz;
            }
            if (sz > end - off)
                break;
            off = data + sz + (sz & 1);
        }
        /* OpenDML extension RIFFs follow the first one */
        if (off + 12 > io->size || rd(io, off, h, 12) < 12 || VC_RL32(h) != FCC('R', 'I', 'F', 'F') ||
            VC_RL32(h + 8) != FCC('A', 'V', 'I', 'X'))
            break;
        end = off + 8 + VC_RL32(h + 4);
        if (end > io->size)
            end = io->size;
        off += 12;
        in_avix = 1;
    }
    if (!a->ns)
        return 0;
    /* 1: OpenDML indexes for every stream */
    int odml = 1;
    for (int i = 0; i < a->ns; i++)
        if (!indx_off[i])
            odml = 0;
    if (odml) {
        for (int i = 0; i < a->ns && odml; i++)
            if (!read_odml(a, io, i, indx_off[i], indx_size[i]))
                odml = 0;
        if (odml)
            a->indexed_by = 2;
        else
            for (int i = 0; i < a->ns; i++)
                a->s[i].nchunks = 0;
    }
    /* 2: idx1 */
    if (!a->indexed_by && idx1_size >= 16 && a->movi_off) {
        vu32 n = idx1_size / 16;
        vu8 *buf = vc_malloc(idx1_size);
        if (buf && rd(io, idx1_off, buf, n * 16) == (int)(n * 16)) {
            /* offsets relative to the 'movi' fourcc, or absolute */
            vu64 base = a->movi_off;
            for (vu32 i = 0; i < n; i++) {
                vu32 ck = VC_RL32(buf + i * 16);
                if (ck == FCC('r', 'e', 'c', ' ') || stream_of(ck) < 0)
                    continue;
                vu32 o = VC_RL32(buf + i * 16 + 8);
                vu8 c[4];
                if (rd(io, base + o, c, 4) == 4 && VC_RL32(c) == ck)
                    break;
                if (rd(io, o, c, 4) == 4 && VC_RL32(c) == ck) {
                    base = 0;
                    break;
                }
                break;
            }
            for (vu32 i = 0; i < n; i++) {
                const vu8 *e = buf + i * 16;
                vu32 ck = VC_RL32(e);
                if (ck == FCC('r', 'e', 'c', ' '))
                    continue;
                index_chunk(a, ck, base + VC_RL32(e + 8) + 8, VC_RL32(e + 12), VC_RL32(e + 4));
            }
            a->indexed_by = 1;
        }
        vc_free(buf);
    }
    /* 3: scan */
    if (!a->indexed_by) {
        for (int m = 0; m < nmovi; m++)
            scan_movi(a, io, movis[m][0], movis[m][1], 0);
        a->indexed_by = 3;
        /* without an index, only the first video frame is known to be a key frame
         * (uncompressed video: every frame) */
        for (int i = 0; i < a->ns; i++) {
            avi_stream *s = &a->s[i];
            int all = s->type != FCC('v', 'i', 'd', 's');
            if (!all && s->fmt && s->fmtlen >= 20) {
                vu32 comp = VC_RL32(s->fmt + 16);
                all = comp == 0 || comp == 3;
            }
            int first = 1;
            for (vu32 k = 0; k < s->nchunks; k++) {
                if (s->chunks[k].size & PC_FLAG)
                    continue;
                s->chunks[k].flags = (all || first) ? 0x10 : 0;
                first = 0;
            }
        }
    }
    for (int i = 0; i < a->ns; i++)
        finish_stream(&a->s[i]);
    return 1;
}

void avi_free(avi_file *a)
{
    for (int i = 0; i < a->ns; i++) {
        vc_free(a->s[i].chunks);
        vc_free(a->s[i].fmt);
    }
    memset(a, 0, sizeof *a);
}

int avi_find_chunk(const avi_stream *s, vu32 sample)
{
    /* binary search on start, skipping palette entries */
    int lo = 0, hi = (int)s->nchunks - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (s->chunks[mid].start <= sample) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    /* the last chunk starting at or before `sample` that is real data */
    while (best >= 0 && (s->chunks[best].size & PC_FLAG))
        best--;
    if (best < 0)
        return -1;
    /* several chunks can share a start (empty audio chunks): take the first nonempty one covering it */
    return best;
}

vu32 avi_prev_key(const avi_stream *s, vu32 frame)
{
    int c = avi_find_chunk(s, frame);
    while (c > 0 && ((s->chunks[c].size & PC_FLAG) || !(s->chunks[c].flags & 0x10)))
        c--;
    return c < 0 ? 0 : s->chunks[c].start;
}

vu32 avi_next_key(const avi_stream *s, vu32 frame)
{
    int c = avi_find_chunk(s, frame);
    if (c < 0)
        c = 0;
    for (; c < (int)s->nchunks; c++)
        if (!(s->chunks[c].size & PC_FLAG) && (s->chunks[c].flags & 0x10) && s->chunks[c].start >= frame)
            return s->chunks[c].start;
    return s->nsamples;
}
