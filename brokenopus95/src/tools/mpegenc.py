#!/usr/bin/env python3
"""A small MPEG-1 encoder for Infinity 95 test media: video (I, P and B
pictures, half-pel motion vectors, skipped macroblocks, custom intra matrix)
and MPEG-1 layer II audio, multiplexed into a system stream. It keeps the
decoder's own reconstruction (same integer IDCT, same rounding) so the host
check in tools/vidcheck.c can demand bit-exact pictures.

Used by tools/mkvideo.py."""
import math
import mpegtab
import mpa_tables

TABS = mpegtab.load()
ENC = {k: mpegtab.encoder(v) for k, v in TABS.items()}

ZIGZAG = [0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7,
          14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46,
          53, 60, 61, 54, 47, 55, 62, 63]
INTRA_Q = [8, 16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26,
           27, 29, 34, 37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58, 26, 27, 29, 34, 38, 46,
           56, 69, 27, 29, 35, 38, 46, 56, 69, 83]
MB_QUANT, MB_FWD, MB_BWD, MB_PAT, MB_INTRA = 1, 2, 4, 8, 16


class Bits:
    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.n = 0

    def put(self, v, n):
        for i in range(n - 1, -1, -1):
            self.acc = (self.acc << 1) | ((v >> i) & 1)
            self.n += 1
            if self.n == 8:
                self.out.append(self.acc)
                self.acc = 0
                self.n = 0

    def code(self, s):
        for c in s:
            self.put(1 if c == "1" else 0, 1)

    def align(self):
        while self.n:
            self.put(0, 1)

    def startcode(self, c):
        self.align()
        self.out += bytes([0, 0, 1, c])


# ------------------------------------------------------------------ integer IDCT (== mpeg1v.c)
def _descale(x, n):
    return (x + (1 << (n - 1))) >> n


def idct(blk):
    b = list(blk)
    for c in range(8):
        i = [b[c + 8 * r] for r in range(8)]
        if not any(i[1:]):
            dc = i[0] << 2
            for r in range(8):
                b[c + 8 * r] = dc
            continue
        z2, z3 = i[2], i[6]
        z1 = (z2 + z3) * 4433
        tmp2 = z1 + z3 * -15137
        tmp3 = z1 + z2 * 6270
        tmp0 = (i[0] + i[4]) << 13
        tmp1 = (i[0] - i[4]) << 13
        t10, t13, t11, t12 = tmp0 + tmp3, tmp0 - tmp3, tmp1 + tmp2, tmp1 - tmp2
        tmp0, tmp1, tmp2, tmp3 = i[7], i[5], i[3], i[1]
        z1, z2, z3, z4 = tmp0 + tmp3, tmp1 + tmp2, tmp0 + tmp2, tmp1 + tmp3
        z5 = (z3 + z4) * 9633
        tmp0 *= 2446; tmp1 *= 16819; tmp2 *= 25172; tmp3 *= 12299
        z1 *= -7373; z2 *= -20995; z3 *= -16069; z4 *= -3196
        z3 += z5; z4 += z5
        tmp0 += z1 + z3; tmp1 += z2 + z4; tmp2 += z2 + z3; tmp3 += z1 + z4
        o = [t10 + tmp3, t11 + tmp2, t12 + tmp1, t13 + tmp0, t13 - tmp0, t12 - tmp1, t11 - tmp2, t10 - tmp3]
        for r in range(8):
            b[c + 8 * r] = _descale(o[r], 11)
    for r in range(8):
        i = b[r * 8:r * 8 + 8]
        if not any(i[1:]):
            dc = _descale(i[0], 5)
            b[r * 8:r * 8 + 8] = [dc] * 8
            continue
        z2, z3 = i[2], i[6]
        z1 = (z2 + z3) * 4433
        tmp2 = z1 + z3 * -15137
        tmp3 = z1 + z2 * 6270
        tmp0 = (i[0] + i[4]) << 13
        tmp1 = (i[0] - i[4]) << 13
        t10, t13, t11, t12 = tmp0 + tmp3, tmp0 - tmp3, tmp1 + tmp2, tmp1 - tmp2
        tmp0, tmp1, tmp2, tmp3 = i[7], i[5], i[3], i[1]
        z1, z2, z3, z4 = tmp0 + tmp3, tmp1 + tmp2, tmp0 + tmp2, tmp1 + tmp3
        z5 = (z3 + z4) * 9633
        tmp0 *= 2446; tmp1 *= 16819; tmp2 *= 25172; tmp3 *= 12299
        z1 *= -7373; z2 *= -20995; z3 *= -16069; z4 *= -3196
        z3 += z5; z4 += z5
        tmp0 += z1 + z3; tmp1 += z2 + z4; tmp2 += z2 + z3; tmp3 += z1 + z4
        o = [t10 + tmp3, t11 + tmp2, t12 + tmp1, t13 + tmp0, t13 - tmp0, t12 - tmp1, t11 - tmp2, t10 - tmp3]
        b[r * 8:r * 8 + 8] = [_descale(v, 18) for v in o]
    return b


_COS = [[(math.sqrt(0.125) if u == 0 else 0.5) * math.cos((2 * x + 1) * u * math.pi / 16) for x in range(8)]
        for u in range(8)]


def fdct(px):
    tmp = [0.0] * 64
    for y in range(8):
        row = px[y * 8:y * 8 + 8]
        for u in range(8):
            c = _COS[u]
            tmp[y * 8 + u] = sum(c[x] * row[x] for x in range(8))
    out = [0.0] * 64
    for u in range(8):
        for v in range(8):
            c = _COS[v]
            out[v * 8 + u] = sum(c[y] * tmp[y * 8 + u] for y in range(8))
    return out


def clamp(v, lo=0, hi=255):
    return lo if v < lo else hi if v > hi else v


# ------------------------------------------------------------------ pictures
class Plane:
    def __init__(self, w, h, fill=0):
        self.w, self.h = w, h
        self.p = [fill] * (w * h)

    def get(self, x, y):
        return self.p[y * self.w + x]


def rgb_to_yuv(frame, w, h, pw, ph):
    """frame: rows of (r,g,b) -> Y, U, V planes padded to pw x ph (edge replicated)"""
    Y, U, V = Plane(pw, ph), Plane(pw // 2, ph // 2), Plane(pw // 2, ph // 2)
    for y in range(ph):
        row = frame[min(y, h - 1)]
        for x in range(pw):
            r, g, b = row[min(x, w - 1)]
            Y.p[y * pw + x] = clamp(int(round(16 + (65.738 * r + 129.057 * g + 25.064 * b) / 256)))
    for y in range(ph // 2):
        for x in range(pw // 2):
            sr = sg = sb = 0
            for dy in (0, 1):
                row = frame[min(2 * y + dy, h - 1)]
                for dx in (0, 1):
                    r, g, b = row[min(2 * x + dx, w - 1)]
                    sr += r; sg += g; sb += b
            r, g, b = sr / 4, sg / 4, sb / 4
            U.p[y * (pw // 2) + x] = clamp(int(round(128 + (-37.945 * r - 74.494 * g + 112.439 * b) / 256)))
            V.p[y * (pw // 2) + x] = clamp(int(round(128 + (112.439 * r - 94.154 * g - 18.285 * b) / 256)))
    return Y, U, V


def predict(ref, x, y, size, mx, my):
    """half-pel block prediction (== mpeg1v.c predict, in-picture case)"""
    sx, sy, hx, hy = x + (mx >> 1), y + (my >> 1), mx & 1, my & 1
    w = ref.w
    p = ref.p
    out = []
    for j in range(size):
        o = (sy + j) * w + sx
        for i in range(size):
            a = p[o + i]
            if hx and hy:
                out.append((a + p[o + i + 1] + p[o + i + w] + p[o + i + w + 1] + 2) >> 2)
            elif hx:
                out.append((a + p[o + i + 1] + 1) >> 1)
            elif hy:
                out.append((a + p[o + i + w] + 1) >> 1)
            else:
                out.append(a)
    return out


def ctrunc(v):
    return int(v / 2)       # C division toward zero


def mb_prediction(refs, mbx, mby, kind, mvf, mvb):
    """kind: 'F', 'B', 'I' (interpolated): six prediction blocks lists (Y16x16, U8, V8)"""
    def one(ref, mv):
        Y, U, V = ref
        py = predict(Y, mbx * 16, mby * 16, 16, mv[0], mv[1])
        cx, cy = ctrunc(mv[0]), ctrunc(mv[1])
        pu = predict(U, mbx * 8, mby * 8, 8, cx, cy)
        pv = predict(V, mbx * 8, mby * 8, 8, cx, cy)
        return py, pu, pv
    if kind == "F":
        return one(refs[0], mvf)
    if kind == "B":
        return one(refs[1], mvb)
    a, b = one(refs[0], mvf), one(refs[1], mvb)
    return tuple([(x + y + 1) >> 1 for x, y in zip(pa, pb)] for pa, pb in zip(a, b))


def mv_ok(mv, mbx, mby, pw, ph):
    sx, sy = mbx * 16 + (mv[0] >> 1), mby * 16 + (mv[1] >> 1)
    if sx < 0 or sy < 0 or sx + 16 + (mv[0] & 1) > pw or sy + 16 + (mv[1] & 1) > ph:
        return False
    cx, cy = ctrunc(mv[0]), ctrunc(mv[1])
    sx, sy = mbx * 8 + (cx >> 1), mby * 8 + (cy >> 1)
    return not (sx < 0 or sy < 0 or sx + 8 + (cx & 1) > pw // 2 or sy + 8 + (cy & 1) > ph // 2)


def mb_blocks(Y, U, V, mbx, mby):
    """the six 8x8 source blocks of a macroblock"""
    out = []
    for bi in range(4):
        bx, by = mbx * 16 + (bi & 1) * 8, mby * 16 + (bi >> 1) * 8
        out.append([Y.p[(by + j) * Y.w + bx + i] for j in range(8) for i in range(8)])
    for P in (U, V):
        out.append([P.p[(mby * 8 + j) * P.w + mbx * 8 + i] for j in range(8) for i in range(8)])
    return out


def pred_blocks(pred):
    py, pu, pv = pred
    out = []
    for bi in range(4):
        ox, oy = (bi & 1) * 8, (bi >> 1) * 8
        out.append([py[(oy + j) * 16 + ox + i] for j in range(8) for i in range(8)])
    out.append(pu)
    out.append(pv)
    return out


# ------------------------------------------------------------------ coefficient coding
def put_coefs(bits, levels, start, intra):
    """levels in zigzag order; start = first position to code (1 for intra, 0 otherwise)"""
    dct = ENC["dct_defs"]
    run = 0
    first = not intra
    for pos in range(start, 64):
        lv = levels[pos]
        if lv == 0:
            run += 1
            continue
        a = abs(lv)
        if first and run == 0 and a == 1:
            bits.code("1")
            bits.put(1 if lv < 0 else 0, 1)
        elif (run, a) in dct:
            bits.code(dct[(run, a)])
            bits.put(1 if lv < 0 else 0, 1)
        else:
            bits.code(dct["ESC"])
            bits.put(run, 6)
            if -127 <= lv <= 127:
                bits.put(lv & 0xFF, 8)
            elif lv > 0:
                bits.put(0, 8)
                bits.put(lv, 8)
            else:
                bits.put(0x80, 8)
                bits.put((lv + 256) & 0xFF, 8)
        run = 0
        first = False
    bits.code(dct["EOB"])


def dequant(levels, intra, qscale, qmat, dcval=None):
    """-> natural-order coefficients as the decoder builds them"""
    blk = [0] * 64
    for pos in range(64):
        lv = levels[pos]
        n = ZIGZAG[pos]
        if intra and pos == 0:
            blk[0] = dcval * 8
            continue
        if not lv:
            continue
        a = abs(lv)
        v = (2 * a * qscale * qmat[n]) // 16 if intra else ((2 * a + 1) * qscale * qmat[n]) // 16
        if not (v & 1) and v:
            v -= 1
        v = min(v, 2047)
        blk[n] = -v if lv < 0 else v
    return blk


def quant_intra(coef, qscale, qmat):
    lv = [0] * 64
    for pos in range(1, 64):
        n = ZIGZAG[pos]
        c = coef[n] * 8 / (qscale * qmat[n])
        v = int(abs(c) + 0.4)
        lv[pos] = max(-255, min(255, -v if c < 0 else v))
    return lv


def quant_inter(coef, qscale):
    lv = [0] * 64
    for pos in range(64):
        n = ZIGZAG[pos]
        c = coef[n] * 8 / (qscale * 16)
        v = int((abs(c) - 0.5) / 2 + 0.25) if abs(c) > 0.5 else 0
        lv[pos] = max(-255, min(255, -v if c < 0 else v))
    return lv


def put_dc(bits, diff, chroma):
    size = 0 if diff == 0 else abs(diff).bit_length()
    tab = ENC["dcc_defs" if chroma else "dcl_defs"]
    bits.code(tab[size])
    if size:
        v = diff if diff > 0 else diff + (1 << size) - 1
        bits.put(v, size)


def put_mv(bits, v, pred, fcode):
    f = 1 << (fcode - 1)
    delta = v - pred
    if delta > 16 * f - 1:
        delta -= 32 * f
    elif delta < -16 * f:
        delta += 32 * f
    mv = ENC["mv_defs"]
    if delta == 0:
        bits.code(mv[0])
        return
    if f == 1:
        bits.code(mv[abs(delta)])
        bits.put(1 if delta < 0 else 0, 1)
        return
    a = abs(delta) - 1
    code, r = a // f + 1, a % f
    bits.code(mv[code])
    bits.put(1 if delta < 0 else 0, 1)
    bits.put(r, fcode - 1)


# ------------------------------------------------------------------ the video encoder
class VideoEncoder:
    def __init__(self, w, h, rate_code=2, qi=5, qp=7):
        self.w, self.h = w, h
        self.mbw, self.mbh = (w + 15) // 16, (h + 15) // 16
        self.pw, self.ph = self.mbw * 16, self.mbh * 16
        self.rate_code = rate_code
        self.qi, self.qp = qi, qp
        self.qmat = INTRA_Q
        self.bits = Bits()
        self.pictures = []          # (display index, coded type, byte offset in the ES)
        self.stats = {}

    def sequence_header(self):
        b = self.bits
        b.startcode(0xB3)
        b.put(self.w, 12)
        b.put(self.h, 12)
        b.put(1, 4)                 # square pixels
        b.put(self.rate_code, 4)
        b.put(0x3FFFF, 18)          # variable bit rate
        b.put(1, 1)
        b.put(20, 10)
        b.put(0, 1)
        b.put(1, 1)                 # load the intra matrix (the default values, in zigzag order)
        for pos in range(64):
            b.put(self.qmat[ZIGZAG[pos]], 8)
        b.put(0, 1)

    def gop(self, frame_no, closed):
        b = self.bits
        b.startcode(0xB8)
        secs = frame_no // 24
        b.put(0, 1)
        b.put(0, 5)
        b.put(secs // 60, 6)
        b.put(1, 1)
        b.put(secs % 60, 6)
        b.put(frame_no % 24, 6)
        b.put(1 if closed else 0, 1)
        b.put(0, 1)

    def encode_picture(self, src, ptype, tref, refs, fcode=2):
        """src: (Y,U,V); refs: (fwd, bwd) reconstructions. Returns the reconstruction."""
        b = self.bits
        self.pictures.append((tref, ptype, len(b.out)))
        b.startcode(0x00)
        b.put(tref & 1023, 10)
        b.put(ptype, 3)
        b.put(0xFFFF, 16)
        if ptype in (2, 3):
            b.put(0, 1)
            b.put(fcode, 3)
        if ptype == 3:
            b.put(0, 1)
            b.put(fcode, 3)
        b.put(0, 1)
        Y, U, V = src
        R = (Plane(self.pw, self.ph), Plane(self.pw // 2, self.ph // 2), Plane(self.pw // 2, self.ph // 2))
        q = self.qi if ptype == 1 else self.qp
        f = 1 << (fcode - 1)
        # slices: one per macroblock row, except rows 2 and 3 which share one (it wraps)
        rows = list(range(self.mbh))
        slices = []
        i = 0
        while i < len(rows):
            if i == 2 and self.mbh > 4:
                slices.append((i, 2))
                i += 2
            else:
                slices.append((i, 1))
                i += 1
        for srow, nrows in slices:
            b.startcode(srow + 1)
            b.put(q, 5)
            b.put(0, 1)
            dc_pred = [128, 128, 128]
            mvf_pred = [0, 0]
            mvb_pred = [0, 0]
            prev_addr = (srow) * self.mbw - 1
            past_intra = -2
            last = None     # (kind, mvf, mvb) of the previous coded non-intra MB in a B picture
            addrs = list(range(srow * self.mbw, (srow + nrows) * self.mbw))
            for k, addr in enumerate(addrs):
                mbx, mby = addr % self.mbw, addr // self.mbw
                srcb = mb_blocks(Y, U, V, mbx, mby)
                decision = self.decide(src, refs, mbx, mby, ptype, f)
                kind, mvf, mvb = decision
                edge = k == 0 or k == len(addrs) - 1
                st = self.stats
                st[kind] = st.get(kind, 0) + 1
                for mv in (mvf, mvb):
                    if kind != "X" and mv and (mv[0] & 1 or mv[1] & 1):
                        st["halfpel"] = st.get("halfpel", 0) + 1
                coded = None
                if kind != "X":
                    pred = pred_blocks(mb_prediction(refs, mbx, mby, kind, mvf, mvb))
                    levels, recs = [], []
                    for bi in range(6):
                        resid = [s - p for s, p in zip(srcb[bi], pred[bi])]
                        if max(map(abs, resid)) < 2:
                            lv = [0] * 64       # nothing a coefficient could carry
                        else:
                            lv = quant_inter(fdct(resid), q)
                        levels.append(lv)
                    cbp = sum((32 >> bi) for bi in range(6) if any(levels[bi]))
                    # skipped macroblock?
                    if not edge and cbp == 0:
                        if ptype == 2 and kind == "F" and mvf == [0, 0]:
                            coded = "skip"
                        elif ptype == 3 and last is not None and last == (kind, mvf, mvb):
                            coded = "skip"
                    if coded == "skip":
                        self.stats["skipped"] = self.stats.get("skipped", 0) + 1
                        self.store(R, mbx, mby, pred, [None] * 6)
                        if ptype == 2:
                            mvf_pred = [0, 0]
                        dc_pred = [128, 128, 128]
                        continue
                    inc = addr - prev_addr
                    prev_addr = addr
                    while inc > 33:
                        b.code(ENC["mba_defs"][34])
                        inc -= 33
                    b.code(ENC["mba_defs"][inc])
                    if ptype == 2:
                        t = (MB_FWD if kind == "F" and mvf != [0, 0] else 0) | (MB_PAT if cbp else 0)
                        if t == 0:
                            t = MB_FWD      # MC, not coded, zero vector
                    else:
                        t = {"F": MB_FWD, "B": MB_BWD, "I": MB_FWD | MB_BWD}[kind] | (MB_PAT if cbp else 0)
                    tab = ENC["mbtype_p" if ptype == 2 else "mbtype_b"]
                    b.code(tab[t])
                    if t & MB_FWD:
                        put_mv(b, mvf[0], mvf_pred[0], fcode)
                        put_mv(b, mvf[1], mvf_pred[1], fcode)
                        mvf_pred = list(mvf)
                    elif ptype == 2:
                        mvf_pred = [0, 0]
                    if t & MB_BWD:
                        put_mv(b, mvb[0], mvb_pred[0], fcode)
                        put_mv(b, mvb[1], mvb_pred[1], fcode)
                        mvb_pred = list(mvb)
                    if cbp:
                        b.code(ENC["cbp_defs"][cbp])
                    resid_rec = []
                    for bi in range(6):
                        if cbp & (32 >> bi):
                            put_coefs(b, levels[bi], 0, False)
                            resid_rec.append(idct(dequant(levels[bi], False, q, [16] * 64)))
                        else:
                            resid_rec.append(None)
                    self.store(R, mbx, mby, pred, resid_rec)
                    dc_pred = [128, 128, 128]
                    if ptype == 3:
                        last = (kind, list(mvf), list(mvb))
                    continue
                # intra macroblock
                inc = addr - prev_addr
                prev_addr = addr
                while inc > 33:
                    b.code(ENC["mba_defs"][34])
                    inc -= 33
                b.code(ENC["mba_defs"][inc])
                if ptype == 1:
                    b.code(ENC["mbtype_i"][MB_INTRA])
                else:
                    b.code(ENC["mbtype_p" if ptype == 2 else "mbtype_b"][MB_INTRA])
                    mvf_pred = [0, 0]
                    mvb_pred = [0, 0]
                    last = None
                if addr - past_intra > 1:
                    dc_pred = [128, 128, 128]
                past_intra = addr
                recs = []
                for bi in range(6):
                    coef = fdct(srcb[bi])
                    comp = 0 if bi < 4 else bi - 3
                    dc = clamp(int(round(coef[0] / 8)), 0, 255)
                    put_dc(b, dc - dc_pred[comp], bi >= 4)
                    dc_pred[comp] = dc
                    lv = quant_intra(coef, q, self.qmat)
                    put_coefs(b, lv, 1, True)
                    recs.append(idct(dequant(lv, True, q, self.qmat, dc)))
                self.store(R, mbx, mby, None, recs)
        return R

    def decide(self, src, refs, mbx, mby, ptype, f):
        if ptype == 1:
            return ("X", None, None)
        Y = src[0]
        cur = [Y.p[(mby * 16 + j) * Y.w + mbx * 16 + i] for j in range(16) for i in range(16)]
        mean = sum(cur) / 256
        intra_cost = sum(abs(v - mean) for v in cur) + 500
        rng = 16 * f - 1

        def sad(ref, mv):
            p = predict(ref[0], mbx * 16, mby * 16, 16, mv[0], mv[1])
            return sum(abs(a - c) for a, c in zip(p, cur))

        def best(ref, hints, sign):
            bm, bs = None, None
            for m in [[0, 0]] + [list(h) for h in hints]:
                mv = [m[0] * sign, m[1] * sign]
                if abs(mv[0]) > rng or abs(mv[1]) > rng or not mv_ok(mv, mbx, mby, self.pw, self.ph):
                    continue
                s = sad(ref, mv)
                if bs is None or s < bs:
                    bm, bs = mv, s
            return bm, bs

        mf, sf = best(refs[0], self.hints_f, 1)
        if ptype == 2:
            if mf is None or sf > intra_cost:
                return ("X", None, None)
            return ("F", mf, [0, 0])
        mb, sb = best(refs[1], self.hints_b, -1)
        options = []
        if mf is not None:
            options.append((sf, "F"))
        if mb is not None:
            options.append((sb, "B"))
        if mf is not None and mb is not None:
            pi = mb_prediction(refs, mbx, mby, "I", mf, mb)[0]
            options.append((sum(abs(a - c) for a, c in zip(pi, cur)) - 64, "I"))
        if not options:
            return ("X", None, None)
        s, k = min(options)
        if s > intra_cost:
            return ("X", None, None)
        return (k, mf or [0, 0], mb or [0, 0])

    def store(self, R, mbx, mby, pred, resid):
        for bi in range(6):
            if bi < 4:
                P, x0, y0 = R[0], mbx * 16 + (bi & 1) * 8, mby * 16 + (bi >> 1) * 8
            else:
                P, x0, y0 = R[bi - 3], mbx * 8, mby * 8
            for j in range(8):
                for i in range(8):
                    if pred is None:
                        v = clamp(resid[bi][j * 8 + i])
                    else:
                        v = pred[bi][j * 8 + i]
                        if resid[bi] is not None:
                            v = clamp(v + resid[bi][j * 8 + i])
                    P.p[(y0 + j) * P.w + x0 + i] = v

    def encode(self, frames, gop_len=12, hints_per_frame=None):
        """frames: list of RGB frames (rows of (r,g,b)). hints_per_frame(d): candidate full-frame
        motion (half-pel) for a prediction distance of d frames. Returns (es bytes, recon list in
        display order, [(display index, es offset, ptype)] in coded order)"""
        yuv = [rgb_to_yuv(f, self.w, self.h, self.pw, self.ph) for f in frames]
        n = len(frames)
        # coded order: I0 P3 B1 B2 P6 B4 B5 ...; a reference at a multiple of gop_len is an I that
        # opens a new (open) GOP whose leading B pictures still predict from the previous GOP
        order = [(0, 1, None, None, 0)]
        last_ref, gop_first = 0, 0
        while last_ref < n - 1:
            nxt = min(last_ref + 3, n - 1)
            typ = 1 if nxt % gop_len == 0 else 2
            if typ == 1:
                gop_first = last_ref + 1
            order.append((nxt, typ, last_ref, None, gop_first))
            for bidx in range(last_ref + 1, nxt):
                order.append((bidx, 3, last_ref, nxt, gop_first))
            last_ref = nxt
        recon = [None] * n
        coded = []
        self.sequence_header()
        for disp, typ, fwd, bwd, first in order:
            if typ == 1:
                if disp > 0:
                    self.sequence_header()
                self.gop(first, closed=(disp == 0))
            tref = disp - first
            self.hints_f = hints_per_frame(disp - fwd) if hints_per_frame and fwd is not None else []
            self.hints_b = hints_per_frame(bwd - disp) if hints_per_frame and bwd is not None else []
            if typ == 2:
                refs = (recon[fwd], None)
            elif typ == 3:
                refs = (recon[fwd], recon[bwd])
            else:
                refs = (None, None)
            off = len(self.bits.out)
            recon[disp] = self.encode_picture(yuv[disp], typ, tref, refs)
            coded.append((disp, off, typ))
        self.bits.startcode(0xB7)
        return bytes(self.bits.out), recon, coded


# ------------------------------------------------------------------ MPEG-1 layer II audio
def mp2_encode(pcm, rate=32000, kbps=64):
    """mono 16-bit samples (ints) -> list of layer II frames"""
    sr_index = {44100: 0, 48000: 1, 32000: 2}[rate]
    br_index = [0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384].index(kbps)
    # table a (27 subbands) for 56..80 kbps mono at 32/44.1 kHz, or anything at 48
    assert 56 <= kbps <= 80
    sblimit = 27

    def sbinfo(sb):
        if sb < 3:
            return 4, [None, 3, 7, 15, 31, 63, 127, 255, 511, 1023, 2047, 4095, 8191, 16383, 32767, 65535]
        if sb < 11:
            return 4, [None, 3, 5, 7, 9, 15, 31, 63, 127, 255, 511, 1023, 2047, 4095, 8191, 65535]
        if sb < 23:
            return 3, [None, 3, 5, 7, 9, 15, 31, 65535]
        return 2, [None, 3, 5, 65535]

    c = mpa_tables.window()
    x = [v / 32768.0 for v in pcm]
    pad = (-len(x)) % 1152
    x += [0.0] * (pad + 1152)       # flush the filter delay
    sub = mpa_tables.analysis(x, c)
    frames = []
    flen = 144000 * kbps // rate
    sf_table = [mpa_tables.scalefactor(i) for i in range(63)]
    for fstart in range(0, len(sub) - 35, 36):
        blocks = sub[fstart:fstart + 36]    # 36 slots of 32 subbands
        # scalefactors per subband and part
        sfi = [[62] * 3 for _ in range(32)]
        for sb in range(sblimit):
            for part in range(3):
                m = max(abs(blocks[part * 12 + k][sb]) for k in range(12))
                i = 0
                while i + 1 < 63 and sf_table[i + 1] >= m:
                    i += 1
                sfi[sb][part] = i
        # bit allocation: greedy by energy
        header_bits = 32
        avail = flen * 8 - header_bits
        alloc = [0] * 32
        used = sum(sbinfo(sb)[0] for sb in range(sblimit))

        def cost(sb, a):
            nb, cls = sbinfo(sb)
            if not a:
                return 0
            L = cls[a]
            bits = {3: 5, 5: 7, 9: 10}.get(L)
            smp = 12 * bits if bits else 36 * (L.bit_length())
            return 2 + 18 + smp     # scfsi + three scalefactors + samples

        energy = [sum(blocks[k][sb] ** 2 for k in range(36)) for sb in range(32)]
        while True:
            bestsb, bestgain = None, 0
            for sb in range(sblimit):
                cls = sbinfo(sb)[1]
                if alloc[sb] + 1 >= len(cls) or energy[sb] < 1e-9:
                    continue
                extra = cost(sb, alloc[sb] + 1) - cost(sb, alloc[sb])
                if used + extra > avail:
                    continue
                gain = energy[sb] / (4.0 ** alloc[sb]) / extra
                if gain > bestgain:
                    bestsb, bestgain = sb, gain
            if bestsb is None:
                break
            used += cost(bestsb, alloc[bestsb] + 1) - cost(bestsb, alloc[bestsb])
            alloc[bestsb] += 1
        b = Bits()
        b.put(0xFFF, 12)
        b.put(1, 1)     # MPEG-1
        b.put(2, 2)     # layer II
        b.put(1, 1)     # no CRC
        b.put(br_index, 4)
        b.put(sr_index, 2)
        b.put(0, 1)
        b.put(0, 1)
        b.put(3, 2)     # mono
        b.put(0, 2)
        b.put(0, 1)
        b.put(1, 1)
        b.put(0, 2)
        for sb in range(sblimit):
            b.put(alloc[sb], sbinfo(sb)[0])
        for sb in range(sblimit):
            if alloc[sb]:
                b.put(0, 2)     # three scalefactors
        for sb in range(sblimit):
            if alloc[sb]:
                for part in range(3):
                    b.put(sfi[sb][part], 6)
        for gr in range(12):
            part = gr // 4
            for sb in range(sblimit):
                if not alloc[sb]:
                    continue
                L = sbinfo(sb)[1][alloc[sb]]
                s = sf_table[sfi[sb][part]]
                codes = []
                for k in range(3):
                    v = blocks[gr * 3 + k][sb] / s if s else 0.0
                    cq = int(math.floor((v * L + (L - 1)) / 2 + 0.5))
                    codes.append(max(0, min(L - 1, cq)))
                if L in (3, 5, 9):
                    b.put(codes[0] + L * (codes[1] + L * codes[2]), {3: 5, 5: 7, 9: 10}[L])
                else:
                    nb = L.bit_length()
                    for cq in codes:
                        b.put(cq, nb)
        b.align()
        data = bytes(b.out)
        assert len(data) <= flen, (len(data), flen)
        frames.append(data + bytes(flen - len(data)))
    return frames


# ------------------------------------------------------------------ system stream
def ts_bytes(prefix, ts):
    return bytes([(prefix << 4) | (((ts >> 30) & 7) << 1) | 1, (ts >> 22) & 0xFF, (((ts >> 15) & 0x7F) << 1) | 1,
                  (ts >> 7) & 0xFF, ((ts & 0x7F) << 1) | 1])


def pack_header(scr, mux_rate=2500):
    b = bytearray(b"\x00\x00\x01\xBA")
    b += bytes([0x20 | (((scr >> 30) & 7) << 1) | 1, (scr >> 22) & 0xFF, (((scr >> 15) & 0x7F) << 1) | 1,
                (scr >> 7) & 0xFF, ((scr & 0x7F) << 1) | 1])
    b += bytes([0x80 | ((mux_rate >> 15) & 0x7F), (mux_rate >> 7) & 0xFF, ((mux_rate & 0x7F) << 1) | 1])
    return bytes(b)


def system_header():
    body = bytes([0x80, 0x09, 0xC5, 0x05, 0xE1, 0xFF, 0xE0, 0xE0, 0x2E, 0xC0, 0xC0, 0x20])
    return b"\x00\x00\x01\xBB" + len(body).to_bytes(2, "big") + body


def packet(stream_id, payload, pts=None, dts=None):
    h = bytearray()
    if pts is not None and dts is not None and dts != pts:
        h += ts_bytes(3, pts) + ts_bytes(1, dts)
    elif pts is not None:
        h += ts_bytes(2, pts)
    else:
        h += b"\x0F"
    body = bytes(h) + payload
    return b"\x00\x00\x01" + bytes([stream_id]) + len(body).to_bytes(2, "big") + body


def mux(video_es, coded, fps, audio_frames, audio_frame_ticks, start=45000, chunk=2000):
    """interleave video and audio into packs; PTS/DTS from the coded picture order"""
    frame_ticks = int(round(90000 / fps))
    # video access units: (es offset, pts, dts)
    units = []
    for k, (disp, off, typ) in enumerate(coded):
        units.append((off, start + frame_ticks + disp * frame_ticks, start + k * frame_ticks))
    items = []
    # split the video ES into chunks, each labelled with the first AU that starts in it
    pos = 0
    ui = 0
    while pos < len(video_es):
        end = min(len(video_es), pos + chunk)
        pts = dts = None
        while ui < len(units) and units[ui][0] < pos:
            ui += 1
        if ui < len(units) and units[ui][0] < end:
            _, pts, dts = units[ui]
            ui += 1
        t = dts if dts is not None else (items[-1][0] if items else start)
        items.append((t, 0xE0, video_es[pos:end], pts, dts))
        pos = end
    for i, fr in enumerate(audio_frames):
        pts = start + frame_ticks + i * audio_frame_ticks
        items.append((pts - 20000, 0xC0, fr, pts, None))
    items.sort(key=lambda it: (it[0], it[1]))
    out = bytearray()
    for n, (t, sid, payload, pts, dts) in enumerate(items):
        out += pack_header(max(0, t - 9000))
        if n == 0:
            out += system_header()
        out += packet(sid, payload, pts, dts)
    out += b"\x00\x00\x01\xB9"
    return bytes(out)
