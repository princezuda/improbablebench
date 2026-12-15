/* Selectors (LDT descriptors through the kernel) and the Win16 global heap.
 *
 * Every global memory block is a piece of this process's flat memory plus
 * one selector (several consecutive ones for blocks over 64 KB, spaced
 * __AHINCR = 8 apart). Moving or growing a block only changes descriptor
 * bases, so "moveable" and "fixed" blocks behave the same and a selector
 * never changes for the life of the block. A moveable block's handle is its
 * selector with bit 0 clear; GlobalLock sets it again. */
#include "w16.h"

u32 w16_selbase[NSEL];
u32 w16_sellimit[NSEL];
u8 w16_selflags[NSEL];
static struct gblock *gtab[NSEL];      /* by selector index, every tile of a block */

static bool ldt_call_set(u16 sel, u32 base, u32 limit, u32 fl)
{
    u32 r = SYSCALL(SYS_LDT_SET, sel, base, limit, fl);
    if (SYSERR(r)) {
        w16_log("WIN16: LDT set %04x base %08x limit %08x flags %x failed (%d)", sel, base, limit, fl, (int)r);
        return false;
    }
    u32 i = sel >> 3;
    w16_selbase[i] = base;
    w16_sellimit[i] = limit;
    w16_selflags[i] = (w16_selflags[i] & ~(SF_CODE | SF_32)) | ((fl & LDT_F_CODE) ? SF_CODE : 0) |
                      ((fl & LDT_F_32BIT) ? SF_32 : 0);
    return true;
}

u16 sel_alloc(int count)
{
    if (count <= 0 || count > 1024)
        return 0;
    u32 r = SYSCALL(SYS_LDT_ALLOC, count);
    if (SYSERR(r)) {
        w16_log("WIN16: out of selectors (%d wanted)", count);
        return 0;
    }
    u16 sel = (u16)r;
    for (int k = 0; k < count; k++) {
        u32 i = (sel >> 3) + k;
        w16_selbase[i] = 0;
        w16_sellimit[i] = 0;
        w16_selflags[i] = SF_USED;
        gtab[i] = NULL;
    }
    return sel;
}

void sel_free(u16 sel, int count)
{
    if (!sel_valid(sel))
        return;
    SYSCALL(SYS_LDT_FREE, sel, count);
    for (int k = 0; k < count; k++) {
        u32 i = (sel >> 3) + k;
        if (i >= NSEL)
            break;
        w16_selflags[i] = 0;
        w16_selbase[i] = 0;
        w16_sellimit[i] = 0;
        gtab[i] = NULL;
    }
}

bool sel_set(u16 sel, u32 base, u32 limit, u32 fl)
{
    if (!sel_valid(sel))
        return false;
    return ldt_call_set(sel, base, limit, fl);
}

static u32 cur_flags(u16 sel)
{
    u8 f = w16_selflags[sel >> 3];
    return ((f & SF_CODE) ? LDT_F_CODE : 0) | ((f & SF_32) ? LDT_F_32BIT : 0);
}

bool sel_set_base(u16 sel, u32 base)
{
    if (!sel_valid(sel))
        return false;
    return ldt_call_set(sel, base, w16_sellimit[sel >> 3], cur_flags(sel));
}

bool sel_set_limit(u16 sel, u32 limit)
{
    if (!sel_valid(sel))
        return false;
    return ldt_call_set(sel, w16_selbase[sel >> 3], limit, cur_flags(sel));
}

u32 sel_get_limit(u16 sel) { return sel_valid(sel) ? w16_sellimit[sel >> 3] : 0; }

u16 sel_alias(u16 sel, bool code)
{
    if (!sel_valid(sel))
        return 0;
    u16 n = sel_alloc(1);
    if (!n)
        return 0;
    if (!ldt_call_set(n, w16_selbase[sel >> 3], w16_sellimit[sel >> 3], code ? LDT_F_CODE : 0)) {
        sel_free(n, 1);
        return 0;
    }
    return n;
}

/* a small ring of selectors for handing 32-bit memory to 16-bit code */
#define NMAPLS 64
static u16 mapls_sel[NMAPLS];
static u32 mapls_base[NMAPLS];
static int mapls_next;

SEGPTR MapLS(void *p)
{
    u32 lin = (u32)p;
    if (!p)
        return 0;
    if (lin + 0x10000 > 0x80000000u) {
        w16_log("WIN16: MapLS of %08x (shared arena) not possible", lin);
        return 0;
    }
    for (int i = 0; i < NMAPLS; i++)
        if (mapls_sel[i] && mapls_base[i] <= lin && lin - mapls_base[i] < 0x8000)
            return MAKESEG(mapls_sel[i], lin - mapls_base[i]);
    int i = mapls_next;
    mapls_next = (mapls_next + 1) % NMAPLS;
    if (!mapls_sel[i])
        mapls_sel[i] = sel_alloc(1);
    if (!mapls_sel[i])
        return 0;
    mapls_base[i] = lin;
    ldt_call_set(mapls_sel[i], lin, 0xFFFF, 0);
    return MAKESEG(mapls_sel[i], 0);
}

void UnMapLS(SEGPTR p) { (void)p; }

/* ------------------------------------------------------------------ global heap */
static u16 sel_to_handle(struct gblock *b)
{
    return (b->flags & GM_MOVEABLE) ? (b->sel & ~1) : b->sel;
}

struct gblock *gblock_of(u16 h)
{
    u16 sel = h | 1;
    if ((sel & 7) != 7)
        return NULL;
    u32 i = sel >> 3;
    if (i >= NSEL || !(w16_selflags[i] & SF_USED))
        return NULL;
    return gtab[i];
}

static bool back(struct gblock *b, u32 size)
{
    u32 cap = (size + 15) & ~15u;
    if (cap < 16)
        cap = 16;
    u8 *mem;
    bool virt = cap >= 0x8000;
    if (virt)
        mem = VirtualAlloc(NULL, cap, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    else
        mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cap);
    if (!mem)
        return false;
    if (virt)
        memset(mem, 0, cap);
    if (b->mem) {
        memcpy(mem, b->mem, b->size < size ? b->size : size);
        if (b->virt)
            VirtualFree(b->mem, 0, MEM_RELEASE);
        else
            HeapFree(GetProcessHeap(), 0, b->mem);
    }
    b->mem = mem;
    b->cap = cap;
    b->virt = virt;
    return true;
}

static void set_tiles(struct gblock *b)
{
    u32 total = b->cap;
    for (int k = 0; k < b->nsel; k++) {
        u32 off = (u32)k << 16;
        u32 lim;
        if (b->discarded || off >= total)
            lim = 0;
        else {
            u32 rem = total - off;
            /* the first tile may reach the whole block (32-bit offsets), the others at least their 64 KB */
            lim = rem - 1;
        }
        ldt_call_set(b->sel + k * 8, (u32)b->mem + off, lim, b->code && k == 0 ? LDT_F_CODE : 0);
        gtab[(b->sel >> 3) + k] = b;
    }
}

static struct gblock *galloc(u16 flags, u32 size, u16 owner, u32 capacity)
{
    int nsel = size > 0x10000 ? (int)((size + 0xFFFF) >> 16) : 1;
    if (capacity > size && capacity <= 0x10000)
        nsel = 1;
    u16 sel = sel_alloc(nsel);
    if (!sel)
        return NULL;
    struct gblock *b = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *b);
    if (!b) {
        sel_free(sel, nsel);
        return NULL;
    }
    b->sel = sel;
    b->nsel = nsel;
    b->flags = flags;
    b->owner = owner;
    b->size = size;
    if (size == 0 && (flags & GM_MOVEABLE)) {
        b->discarded = true;
    } else if (!back(b, capacity > size ? capacity : size)) {
        HeapFree(GetProcessHeap(), 0, b);
        sel_free(sel, nsel);
        return NULL;
    }
    w16_selflags[sel >> 3] |= SF_BLOCK;
    set_tiles(b);
    if (!b->discarded && capacity > size) {
        /* limit covers what was asked for; the rest is room to grow in place */
        ldt_call_set(sel, (u32)b->mem, ((size + 15) & ~15u) - 1, 0);
    }
    return b;
}

u16 GlobalAlloc16(u16 flags, u32 size, u16 owner)
{
    if (size > 16 * 1024 * 1024)
        return 0;
    struct gblock *b = galloc(flags, size, owner, 0);
    return b ? sel_to_handle(b) : 0;
}

u16 alloc_segment(u32 size, bool code, u16 owner)
{
    /* data segments get 64 KB of backing so they can grow in place */
    struct gblock *b = galloc(GM_FIXED, size ? size : 0x10000, owner, code ? 0 : 0x10000);
    if (!b)
        return 0;
    if (code) {
        b->code = true;
        set_tiles(b);
    }
    return b->sel;
}

void set_segment_code(u16 sel, bool code)
{
    struct gblock *b = gblock_of(sel);
    if (!b)
        return;
    b->code = code;
    ldt_call_set(b->sel, w16_selbase[b->sel >> 3], w16_sellimit[b->sel >> 3], code ? LDT_F_CODE : 0);
}

u16 GlobalReAlloc16(u16 h, u32 size, u16 flags)
{
    struct gblock *b = gblock_of(h);
    if (!b)
        return 0;
    if (flags & GM_MODIFY) {
        if (flags & GM_MOVEABLE)
            b->flags |= GM_MOVEABLE;
        return sel_to_handle(b);
    }
    if (size == 0) {
        /* discard */
        if (!(b->flags & GM_MOVEABLE) || b->lock)
            return 0;
        b->discarded = true;
        set_tiles(b);
        return sel_to_handle(b);
    }
    int nsel = size > 0x10000 ? (int)((size + 0xFFFF) >> 16) : 1;
    if (nsel > b->nsel) {
        /* need more consecutive selectors: only if the next ones are free */
        u16 more = 0;
        for (int k = b->nsel; k < nsel; k++)
            if (w16_selflags[(b->sel >> 3) + k] & SF_USED)
                more = 1;
        if (more) {
            /* taken: a block that may move gets a new run of selectors (and with it a
             * new handle, which is what GlobalReAlloc returns for); a locked one
             * moves only when the caller allowed it */
            if ((b->lock || !(b->flags & GM_MOVEABLE)) && !(flags & GM_MOVEABLE))
                return 0;
            u16 ns = sel_alloc(nsel);
            if (!ns)
                return 0;
            for (int k = 0; k < b->nsel; k++)
                gtab[(b->sel >> 3) + k] = NULL;
            w16_selflags[b->sel >> 3] &= ~SF_BLOCK;
            sel_free(b->sel, b->nsel);
            b->sel = ns;
            w16_selflags[ns >> 3] |= SF_BLOCK;
        } else {
            /* grab exactly the following entries */
            for (int k = b->nsel; k < nsel; k++) {
                u16 s = sel_alloc(1);
                if (s != b->sel + k * 8) {
                    if (s)
                        sel_free(s, 1);
                    return 0;
                }
            }
        }
        b->nsel = nsel;
    }
    if (size > b->cap || b->discarded) {
        u32 old = b->size;
        if (b->discarded)
            b->size = 0;
        if (!back(b, size))
            return 0;
        (void)old;
    } else if (size > b->size) {
        memset(b->mem + b->size, 0, size - b->size);
    }
    b->size = size;
    b->discarded = false;
    set_tiles(b);
    if (b->nsel == 1)
        ldt_call_set(b->sel, (u32)b->mem, ((size + 15) & ~15u) - 1, b->code ? LDT_F_CODE : 0);
    return sel_to_handle(b);
}

u16 GlobalFree16(u16 h)
{
    struct gblock *b = gblock_of(h);
    if (!b)
        return h;
    if (b->mem) {
        if (b->virt)
            VirtualFree(b->mem, 0, MEM_RELEASE);
        else
            HeapFree(GetProcessHeap(), 0, b->mem);
    }
    sel_free(b->sel, b->nsel);
    HeapFree(GetProcessHeap(), 0, b);
    return 0;
}

u32 GlobalSize16(u16 h)
{
    struct gblock *b = gblock_of(h);
    if (!b || b->discarded)
        return 0;
    return (b->size + 15) & ~15u;
}

SEGPTR GlobalLock16(u16 h)
{
    struct gblock *b = gblock_of(h);
    if (!b || b->discarded)
        return 0;
    if (b->lock < 255)
        b->lock++;
    return MAKESEG(b->sel, 0);
}

bool GlobalUnlock16(u16 h)
{
    struct gblock *b = gblock_of(h);
    if (!b)
        return false;
    if (b->lock)
        b->lock--;
    return b->lock != 0;
}

u32 GlobalHandle16(u16 sel)
{
    struct gblock *b = gblock_of(sel);
    if (!b)
        return 0;
    return ((u32)b->sel << 16) | sel_to_handle(b);
}

u16 GlobalFlags16(u16 h)
{
    struct gblock *b = gblock_of(h);
    if (!b)
        return 0;
    return (b->lock & 0xFF) | (b->discarded ? 0x4000 : 0) | ((b->flags & GM_DISCARDABLE) ? 0x0100 : 0);
}

u32 global_free_space(void)
{
    MEMORYSTATUS ms;
    ms.dwLength = sizeof ms;
    GlobalMemoryStatus(&ms);
    return ms.dwAvailPhys > 0x7FFFFFFF ? 0x7FFFFFFF : ms.dwAvailPhys;
}
