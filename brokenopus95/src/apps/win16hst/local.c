/* Win16 local heaps: a heap inside a 16-bit data segment (usually DGROUP).
 *
 * The heap lives in the segment itself, as it did on Windows, so near
 * pointers returned by LocalAlloc/LocalLock are plain offsets in DS.
 * Layout: DS:0006 (pLocalHeap) points at a header; blocks follow, each with
 * a 4-byte header {u16 size|flags, u16 handle}; a zero size ends the heap.
 * Data pointers are 4-aligned (fixed "handles" are the pointer itself);
 * moveable handles point at 4-byte entries {u16 ptr, u8 flags, u8 lock}
 * in handle-table blocks at offsets == 2 mod 4, so *(WORD *)h is the
 * pointer, as some old code assumes. */
#include "w16.h"

#define LH_MAGIC 0x484C         /* "LH" */
#define B_USED 1
#define B_MOVE 2
#define E_USED 0x80
#define E_DISC 0x40
#define LMEM_MOVEABLE_ 0x0002
#define LMEM_ZEROINIT_ 0x0040
#define LMEM_MODIFY_   0x0080

struct lhdr {
    u16 magic;
    u16 first;                  /* first block header */
    u16 end;                    /* offset of the terminating header */
    u16 htab;                   /* first handle table (data offset), 0 none */
};

static u8 *segp(u16 sel) { return sel_lin(sel); }

static struct lhdr *heap_of(u16 ds, u8 **base)
{
    u8 *b = segp(ds);
    if (!b || sel_get_limit(ds) < 16)
        return NULL;
    u16 h = *(u16 *)(b + 6);
    if (!h || h + sizeof(struct lhdr) > sel_get_limit(ds))
        return NULL;
    struct lhdr *l = (struct lhdr *)(b + h);
    if (l->magic != LH_MAGIC)
        return NULL;
    *base = b;
    return l;
}

#define BSIZE(p) (*(u16 *)(p) & ~3u)
#define BFLAGS(p) (*(u16 *)(p) & 3u)

bool LocalInit16(u16 sel, u16 start, u16 end)
{
    u8 *b = segp(sel);
    if (!b)
        return false;
    u32 lim = sel_get_limit(sel);
    if (start == 0) {
        /* 'end' is the heap size at the end of the segment */
        u32 segsize = lim + 1;
        u32 size = end;
        if (size > segsize)
            size = segsize;
        start = (u16)(segsize - size);
        end = (u16)(segsize - 1);
    }
    if (end > lim) {
        /* grow the segment if it has room behind it */
        struct gblock *g = gblock_of(sel);
        if (g && end < g->cap)
            sel_set_limit(sel, end | 15);
        lim = sel_get_limit(sel);
        if (end > lim)
            end = (u16)lim;
    }
    u32 h = (start + 3) & ~3u;
    if (h < 16)
        h = 16;
    if (h + sizeof(struct lhdr) + 16 > end)
        return false;
    struct lhdr *l = (struct lhdr *)(b + h);
    l->magic = LH_MAGIC;
    l->first = (u16)((h + sizeof *l + 3) & ~3u);
    u32 e = (end + 1 - 4) & ~3u;       /* terminating header position */
    if (e <= l->first + 8u)
        return false;
    l->end = (u16)e;
    l->htab = 0;
    *(u16 *)(b + l->first) = (u16)(e - l->first);       /* one free block */
    *(u16 *)(b + l->first + 2) = 0;
    *(u16 *)(b + e) = 0;
    *(u16 *)(b + e + 2) = 0;
    *(u16 *)(b + 6) = (u16)h;
    return true;
}

static void coalesce(u8 *b, struct lhdr *l)
{
    u32 p = l->first;
    while (p < l->end && BSIZE(b + p)) {
        u32 n = p + BSIZE(b + p);
        if (!(BFLAGS(b + p) & B_USED)) {
            while (n < l->end && BSIZE(b + n) && !(BFLAGS(b + n) & B_USED)) {
                u32 merged = BSIZE(b + p) + BSIZE(b + n);
                *(u16 *)(b + p) = (u16)merged;
                n = p + merged;
            }
        }
        p = n;
    }
}

static bool grow(u16 ds, u8 *b, struct lhdr *l, u32 need)
{
    struct gblock *g = gblock_of(ds);
    if (!g)
        return false;
    u32 maxend = (g->cap > 0x10000 ? 0x10000 : g->cap) - 16;
    if (l->end >= maxend)
        return false;
    u32 want = l->end + need + 256;
    if (want > maxend)
        want = maxend;
    want &= ~3u;
    if (want <= l->end)
        return false;
    if (sel_get_limit(ds) < want + 3) {
        sel_set_limit(ds, (want + 16) | 15);
        if (g->size < want + 16)
            g->size = want + 16;
    }
    /* turn the old terminator into a free block and put a new one at the end */
    u32 old = l->end;
    *(u16 *)(b + old) = (u16)(want - old);
    *(u16 *)(b + old + 2) = 0;
    *(u16 *)(b + want) = 0;
    *(u16 *)(b + want + 2) = 0;
    l->end = (u16)want;
    coalesce(b, l);
    return true;
}

static u16 block_alloc(u16 ds, u8 *b, struct lhdr *l, u32 size, bool zero)
{
    u32 need = (size + 4 + 3) & ~3u;
    if (need < 8)
        need = 8;
    if (need > 0xFFF0)
        return 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        for (u32 p = l->first; p < l->end && BSIZE(b + p); p += BSIZE(b + p)) {
            u32 bs = BSIZE(b + p);
            if ((BFLAGS(b + p) & B_USED) || bs < need)
                continue;
            if (bs - need >= 8) {
                *(u16 *)(b + p + need) = (u16)(bs - need);
                *(u16 *)(b + p + need + 2) = 0;
                bs = need;
            }
            *(u16 *)(b + p) = (u16)(bs | B_USED);
            *(u16 *)(b + p + 2) = 0;
            if (zero)
                memset(b + p + 4, 0, bs - 4);
            return (u16)(p + 4);
        }
        coalesce(b, l);
        if (!grow(ds, b, l, need))
            break;
    }
    return 0;
}

static void block_free(u8 *b, struct lhdr *l, u16 ptr)
{
    u32 p = ptr - 4u;
    *(u16 *)(b + p) &= ~(u16)(B_USED | B_MOVE);
    *(u16 *)(b + p + 2) = 0;
    coalesce(b, l);
}

static bool is_block(u8 *b, struct lhdr *l, u16 ptr)
{
    for (u32 p = l->first; p < l->end && BSIZE(b + p); p += BSIZE(b + p))
        if (p + 4 == ptr)
            return (BFLAGS(b + p) & B_USED) != 0;
    return false;
}

static bool is_handle(u8 *b, struct lhdr *l, u16 h)
{
    if ((h & 3) != 2)
        return false;
    for (u16 t = l->htab; t; t = *(u16 *)(b + t))
        if (h > t && h < t + 2 + 16 * 4 && ((h - t - 2) & 3) == 0)
            return (b[h + 2] & E_USED) != 0;
    return false;
}

static u16 handle_new(u16 ds, u8 *b, struct lhdr *l)
{
    for (u16 t = l->htab; t; t = *(u16 *)(b + t))
        for (int i = 0; i < 16; i++) {
            u16 e = t + 2 + i * 4;
            if (!(b[e + 2] & E_USED))
                return e;
        }
    u16 t = block_alloc(ds, b, l, 2 + 16 * 4 + 2, true);
    if (!t)
        return 0;
    b = segp(ds);
    *(u16 *)(b + t) = l->htab;
    l->htab = t;
    return t + 2;
}

u16 LocalAlloc16(u16 ds, u16 flags, u16 size)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l)
        return 0;
    if (flags & LMEM_MOVEABLE_) {
        u16 e = handle_new(ds, b, l);
        if (!e)
            return 0;
        b = segp(ds);
        u16 p = 0;
        if (size) {
            p = block_alloc(ds, b, l, size, flags & LMEM_ZEROINIT_);
            if (!p)
                return 0;
            b = segp(ds);
            *(u16 *)(b + p - 2) = e;
            *(u16 *)(b + p - 4) |= B_MOVE;
        }
        *(u16 *)(b + e) = p;
        b[e + 2] = E_USED | (p ? 0 : E_DISC);
        b[e + 3] = 0;
        return e;
    }
    return block_alloc(ds, b, l, size, flags & LMEM_ZEROINIT_);
}

static u16 ptr_of(u8 *b, struct lhdr *l, u16 h)
{
    if (is_handle(b, l, h))
        return *(u16 *)(b + h);
    return h;
}

u16 LocalLock16(u16 ds, u16 h)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l || !h)
        return 0;
    if (is_handle(b, l, h)) {
        if (b[h + 3] < 255)
            b[h + 3]++;
        return *(u16 *)(b + h);
    }
    return h;
}

bool LocalUnlock16(u16 ds, u16 h)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l)
        return false;
    if (is_handle(b, l, h)) {
        if (b[h + 3])
            b[h + 3]--;
        return b[h + 3] != 0;
    }
    return false;
}

u16 LocalFree16(u16 ds, u16 h)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l || !h)
        return h;
    if (is_handle(b, l, h)) {
        u16 p = *(u16 *)(b + h);
        if (p)
            block_free(b, l, p);
        *(u16 *)(b + h) = 0;
        b[h + 2] = 0;
        b[h + 3] = 0;
        return 0;
    }
    if (!is_block(b, l, h))
        return h;
    block_free(b, l, h);
    return 0;
}

u16 LocalSize16(u16 ds, u16 h)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l)
        return 0;
    u16 p = ptr_of(b, l, h);
    if (!p || !is_block(b, l, p))
        return 0;
    return (u16)(BSIZE(b + p - 4) - 4);
}

u16 LocalReAlloc16(u16 ds, u16 h, u16 size, u16 flags)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l)
        return 0;
    if (flags & LMEM_MODIFY_)
        return h;
    bool hnd = is_handle(b, l, h);
    u16 p = hnd ? *(u16 *)(b + h) : h;
    if (p && !is_block(b, l, p))
        return 0;
    u32 need = (size + 4 + 3) & ~3u;
    if (need < 8)
        need = 8;
    if (p) {
        u32 hdr = p - 4u;
        u32 cur = BSIZE(b + hdr);
        if (need <= cur) {
            /* shrink in place */
            if (cur - need >= 8) {
                *(u16 *)(b + hdr) = (u16)(need | BFLAGS(b + hdr));
                *(u16 *)(b + hdr + need) = (u16)(cur - need);
                *(u16 *)(b + hdr + need + 2) = 0;
                coalesce(b, l);
            }
            return h;
        }
        /* grow in place into a free neighbour */
        u32 n = hdr + cur;
        if (n < l->end && BSIZE(b + n) && !(BFLAGS(b + n) & B_USED) && cur + BSIZE(b + n) >= need) {
            u32 total = cur + BSIZE(b + n);
            if (total - need >= 8) {
                *(u16 *)(b + hdr + need) = (u16)(total - need);
                *(u16 *)(b + hdr + need + 2) = 0;
                total = need;
            }
            *(u16 *)(b + hdr) = (u16)(total | BFLAGS(b + hdr));
            if (flags & LMEM_ZEROINIT_)
                memset(b + hdr + cur, 0, total - cur);
            return h;
        }
        if (!hnd && !(flags & LMEM_MOVEABLE_))
            return 0;
    }
    u16 np = block_alloc(ds, b, l, size, flags & LMEM_ZEROINIT_);
    if (!np)
        return 0;
    b = segp(ds);
    if (p) {
        u32 old = BSIZE(b + p - 4) - 4;
        memcpy(b + np, b + p, old < size ? old : size);
        u16 hv = *(u16 *)(b + p - 2);
        block_free(b, l, p);
        *(u16 *)(b + np - 2) = hv;
    }
    if (hnd) {
        *(u16 *)(b + h) = np;
        b[h + 2] &= ~E_DISC;
        *(u16 *)(b + np - 4) |= B_MOVE;
        *(u16 *)(b + np - 2) = h;
        return h;
    }
    return np;
}

u16 LocalHandle16(u16 ds, u16 p)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l || !p || !is_block(b, l, p))
        return 0;
    u16 hv = *(u16 *)(b + p - 2);
    return hv ? hv : p;
}

u16 LocalFlags16(u16 ds, u16 h)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l)
        return 0;
    if (is_handle(b, l, h))
        return b[h + 3] | ((b[h + 2] & E_DISC) ? 0x4000 : 0);
    return 0;
}

u16 LocalCompact16(u16 ds, u16 min)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l)
        return 0;
    coalesce(b, l);
    u32 best = 0;
    for (u32 p = l->first; p < l->end && BSIZE(b + p); p += BSIZE(b + p))
        if (!(BFLAGS(b + p) & B_USED) && BSIZE(b + p) - 4 > best)
            best = BSIZE(b + p) - 4;
    struct gblock *g = gblock_of(ds);
    if (g && g->cap >= 0x10000)
        best += 0xFFF0 - l->end;
    return best > 0xFFF0 ? 0xFFF0 : (u16)best;
}

u16 LocalCountFree16(u16 ds)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    if (!l)
        return 0;
    u32 total = 0;
    for (u32 p = l->first; p < l->end && BSIZE(b + p); p += BSIZE(b + p))
        if (!(BFLAGS(b + p) & B_USED))
            total += BSIZE(b + p) - 4;
    return total > 0xFFFF ? 0xFFFF : (u16)total;
}

u16 LocalHeapSize16(u16 ds)
{
    u8 *b;
    struct lhdr *l = heap_of(ds, &b);
    return l ? (u16)(l->end - l->first) : 0;
}
