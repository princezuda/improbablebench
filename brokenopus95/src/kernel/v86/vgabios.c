/*
 * The video BIOS: INT 10h, the standard mode register sets, the default
 * palettes, the ROM fonts (from the machine's own VGA ROM, handed over by
 * the loader) and the BIOS data area video fields. VESA 1.2 banked 256
 * colour modes are provided on top.
 *
 * Mode sets program the virtual registers from 64-byte parameter entries
 * laid out like the IBM video parameter table, and the same entries are
 * copied into the virtual video ROM so programs that read the table (40:A8)
 * find real data.
 */
#include "vm.h"
#include "display.h"

enum { MT_TEXT, MT_MONO, MT_CGA4, MT_CGA2, MT_PLANAR, MT_VGA256, MT_TANDY };

struct vmode {
    u8 mode, type;
    u16 w, h;
    u8 cols, rows_m1, ch;
    u16 pagesz;
    u8 seq[4];
    u8 misc;
    u8 crtc[25];
    u8 attr[20];
    u8 gc[9];
};

#define ATTR_TEXT { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x0C, 0x00, 0x0F, 0x08 }
#define ATTR_EGA  { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x01, 0x00, 0x0F, 0x00 }
#define ATTR_CGA16 { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x01, 0x00, 0x0F, 0x00 }
#define CRTC_T40 { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0xA0, 0xBF, 0x1F, 0x00, 0x4F, 0x0D, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E, 0x8F, 0x14, 0x1F, 0x96, 0xB9, 0xA3, 0xFF }
#define CRTC_T80 { 0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0x4F, 0x0D, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3, 0xFF }
#define CRTC_350 { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x83, 0x85, 0x5D, 0x28, 0x0F, 0x63, 0xBA, 0xE3, 0xFF }
#define GC_TEXT { 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0E, 0x00, 0xFF }
#define GC_PLANAR { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0F, 0xFF }

static const struct vmode modes[] = {
    { 0x00, MT_TEXT, 360, 400, 40, 24, 16, 0x0800, { 0x08, 0x03, 0x00, 0x02 }, 0x67, CRTC_T40, ATTR_TEXT, GC_TEXT },
    { 0x01, MT_TEXT, 360, 400, 40, 24, 16, 0x0800, { 0x08, 0x03, 0x00, 0x02 }, 0x67, CRTC_T40, ATTR_TEXT, GC_TEXT },
    { 0x02, MT_TEXT, 720, 400, 80, 24, 16, 0x1000, { 0x00, 0x03, 0x00, 0x02 }, 0x67, CRTC_T80, ATTR_TEXT, GC_TEXT },
    { 0x03, MT_TEXT, 720, 400, 80, 24, 16, 0x1000, { 0x00, 0x03, 0x00, 0x02 }, 0x67, CRTC_T80, ATTR_TEXT, GC_TEXT },
    { 0x04, MT_CGA4, 320, 200, 40, 24, 8, 0x4000, { 0x09, 0x03, 0x00, 0x02 }, 0x63,
      { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0x80, 0xBF, 0x1F, 0x00, 0xC1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E,
        0x8F, 0x14, 0x00, 0x96, 0xB9, 0xA2, 0xFF },
      { 0x00, 0x13, 0x15, 0x17, 0x02, 0x04, 0x06, 0x07, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x01, 0x00,
        0x03, 0x00 },
      { 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x0F, 0x00, 0xFF } },
    { 0x05, MT_CGA4, 320, 200, 40, 24, 8, 0x4000, { 0x09, 0x03, 0x00, 0x02 }, 0x63,
      { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0x80, 0xBF, 0x1F, 0x00, 0xC1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E,
        0x8F, 0x14, 0x00, 0x96, 0xB9, 0xA2, 0xFF },
      { 0x00, 0x13, 0x15, 0x17, 0x02, 0x04, 0x06, 0x07, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x01, 0x00,
        0x03, 0x00 },
      { 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x0F, 0x00, 0xFF } },
    { 0x06, MT_CGA2, 640, 200, 80, 24, 8, 0x4000, { 0x01, 0x01, 0x00, 0x06 }, 0x63,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0x00, 0xC1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E,
        0x8F, 0x28, 0x00, 0x96, 0xB9, 0xC2, 0xFF },
      { 0x00, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x01, 0x00,
        0x01, 0x00 },
      { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0D, 0x00, 0xFF } },
    { 0x07, MT_MONO, 720, 400, 80, 24, 16, 0x1000, { 0x00, 0x03, 0x00, 0x02 }, 0x66,
      { 0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0x4F, 0x0D, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E,
        0x8F, 0x28, 0x0F, 0x96, 0xB9, 0xA3, 0xFF },
      { 0x00, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x10, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x0E, 0x00,
        0x0F, 0x08 },
      { 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0A, 0x00, 0xFF } },
    /* Tandy 1000 / PCjr 320x200x16: 32 KB at B800h in four banks of 8 KB
     * (row y in bank y & 3, 160 bytes a row, two pixels a byte, the left one
     * in the high nibble). The VGA has no such mode; it is kept here as a
     * linear chain-4 window for the CPU, scanned out by vgarender.c's Tandy
     * path through the 16 palette registers of the video gate array. */
    { 0x09, MT_TANDY, 320, 200, 40, 24, 8, 0x8000, { 0x09, 0x0F, 0x00, 0x0E }, 0x63,
      { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0x80, 0xBF, 0x1F, 0x00, 0xC1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E,
        0x8F, 0x14, 0x40, 0x96, 0xB9, 0xA3, 0xFF },
      ATTR_CGA16, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x0D, 0x0F, 0xFF } },
    { 0x0D, MT_PLANAR, 320, 200, 40, 24, 8, 0x2000, { 0x09, 0x0F, 0x00, 0x06 }, 0x63,
      { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0x80, 0xBF, 0x1F, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E,
        0x8F, 0x14, 0x00, 0x96, 0xB9, 0xE3, 0xFF },
      ATTR_CGA16, GC_PLANAR },
    { 0x0E, MT_PLANAR, 640, 200, 80, 24, 8, 0x4000, { 0x01, 0x0F, 0x00, 0x06 }, 0x63,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E,
        0x8F, 0x28, 0x00, 0x96, 0xB9, 0xE3, 0xFF },
      ATTR_CGA16, GC_PLANAR },
    { 0x0F, MT_PLANAR, 640, 350, 80, 24, 14, 0x8000, { 0x01, 0x0F, 0x00, 0x06 }, 0xA2, CRTC_350,
      { 0x00, 0x08, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x0B, 0x00,
        0x05, 0x00 },
      { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x05, 0xFF } },
    { 0x10, MT_PLANAR, 640, 350, 80, 24, 14, 0x8000, { 0x01, 0x0F, 0x00, 0x06 }, 0xA3, CRTC_350, ATTR_EGA, GC_PLANAR },
    { 0x11, MT_PLANAR, 640, 480, 80, 29, 16, 0xA000, { 0x01, 0x0F, 0x00, 0x06 }, 0xE3,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xEA, 0x8C,
        0xDF, 0x28, 0x00, 0xE7, 0x04, 0xC3, 0xFF },
      { 0x00, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x01, 0x00,
        0x0F, 0x00 },
      { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x01, 0xFF } },
    { 0x12, MT_PLANAR, 640, 480, 80, 29, 16, 0xA000, { 0x01, 0x0F, 0x00, 0x06 }, 0xE3,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xEA, 0x8C,
        0xDF, 0x28, 0x00, 0xE7, 0x04, 0xE3, 0xFF },
      ATTR_EGA, GC_PLANAR },
    { 0x13, MT_VGA256, 320, 200, 40, 24, 8, 0xFA00, { 0x01, 0x0F, 0x00, 0x0E }, 0x63,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0x00, 0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9C, 0x8E,
        0x8F, 0x28, 0x40, 0x96, 0xB9, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x41, 0x00,
        0x0F, 0x00 },
      { 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x0F, 0xFF } },
};

static const struct vmode *find_mode(u8 m)
{
    for (u32 i = 0; i < ARRAY_SIZE(modes); i++)
        if (modes[i].mode == m)
            return &modes[i];
    return NULL;
}

static void mode_to_table(const struct vmode *md, u8 *t)
{
    memset(t, 0, 64);
    t[0] = md->cols;
    t[1] = md->rows_m1;
    t[2] = md->ch;
    t[3] = md->pagesz & 0xFF;
    t[4] = md->pagesz >> 8;
    memcpy(t + 5, md->seq, 4);
    t[9] = md->misc;
    memcpy(t + 10, md->crtc, 25);
    memcpy(t + 35, md->attr, 20);
    memcpy(t + 55, md->gc, 9);
}

/* ------------------------------------------------------------------ BDA helpers */
#define BDA(o) (0x400 + (o))
static u8 b8(struct vm *vm, u32 o) { return vm_rd8(vm, BDA(o)); }
static u16 b16(struct vm *vm, u32 o) { return vm_rd16(vm, BDA(o)); }
static void w8(struct vm *vm, u32 o, u8 v) { vm_wr8(vm, BDA(o), v); }
static void w16(struct vm *vm, u32 o, u16 v) { vm_wr16(vm, BDA(o), v); }

u8 vga_bda_mode(struct vm *vm) { return b8(vm, 0x49); }

static const struct vmode *cur_mode(struct vm *vm)
{
    const struct vmode *m = find_mode(b8(vm, 0x49) & 0x7F);
    return m ? m : find_mode(3);
}

/* ------------------------------------------------------------------ palettes */
static void dac_set(struct vvga *g, int i, u8 r, u8 gg, u8 b)
{
    g->dac[i][0] = r & 0x3F;
    g->dac[i][1] = gg & 0x3F;
    g->dac[i][2] = b & 0x3F;
}

static void load_default_256(struct vvga *g)
{
    static const u8 gray[16] = { 0x00, 0x05, 0x08, 0x0B, 0x0E, 0x11, 0x14, 0x18, 0x1C, 0x20, 0x24, 0x28, 0x2D, 0x32, 0x38, 0x3F };
    static const u8 lv[9][5] = {
        { 0x00, 0x10, 0x1F, 0x2F, 0x3F }, { 0x1F, 0x27, 0x2F, 0x37, 0x3F }, { 0x2D, 0x31, 0x36, 0x3A, 0x3F },
        { 0x00, 0x07, 0x0E, 0x15, 0x1C }, { 0x0E, 0x11, 0x15, 0x18, 0x1C }, { 0x14, 0x16, 0x18, 0x1A, 0x1C },
        { 0x00, 0x04, 0x08, 0x0C, 0x10 }, { 0x08, 0x0A, 0x0C, 0x0E, 0x10 }, { 0x0B, 0x0C, 0x0D, 0x0F, 0x10 },
    };
    for (int i = 0; i < 16; i++) {
        int in = (i >> 3) & 1;
        u8 r = ((i >> 2) & 1) * 0x2A + in * 0x15, gg = ((i >> 1) & 1) * 0x2A + in * 0x15, b = (i & 1) * 0x2A + in * 0x15;
        if (i == 6)
            gg = 0x15;
        dac_set(g, i, r, gg, b);
    }
    for (int i = 0; i < 16; i++)
        dac_set(g, 16 + i, gray[i], gray[i], gray[i]);
    for (int set = 0; set < 9; set++) {
        const u8 *v = lv[set];
        /* 24 hues around the wheel: blue -> magenta -> red -> yellow -> green -> cyan */
        static const u8 pat[24][3] = {
            { 0, 0, 4 }, { 1, 0, 4 }, { 2, 0, 4 }, { 3, 0, 4 }, { 4, 0, 4 }, { 4, 0, 3 }, { 4, 0, 2 }, { 4, 0, 1 },
            { 4, 0, 0 }, { 4, 1, 0 }, { 4, 2, 0 }, { 4, 3, 0 }, { 4, 4, 0 }, { 3, 4, 0 }, { 2, 4, 0 }, { 1, 4, 0 },
            { 0, 4, 0 }, { 0, 4, 1 }, { 0, 4, 2 }, { 0, 4, 3 }, { 0, 4, 4 }, { 0, 3, 4 }, { 0, 2, 4 }, { 0, 1, 4 },
        };
        for (int h = 0; h < 24; h++)
            dac_set(g, 32 + set * 24 + h, v[pat[h][0]], v[pat[h][1]], v[pat[h][2]]);
    }
    for (int i = 248; i < 256; i++)
        dac_set(g, i, 0, 0, 0);
}

static void load_ega64(struct vvga *g)
{
    for (int i = 0; i < 64; i++)
        dac_set(g, i, ((i >> 2) & 1) * 0x2A + ((i >> 5) & 1) * 0x15, ((i >> 1) & 1) * 0x2A + ((i >> 4) & 1) * 0x15,
                (i & 1) * 0x2A + ((i >> 3) & 1) * 0x15);
}

static void load_cga64(struct vvga *g)
{
    for (int i = 0; i < 64; i++) {
        int in = (i >> 4) & 1;
        u8 r = ((i >> 2) & 1) * 0x2A + in * 0x15, gg = ((i >> 1) & 1) * 0x2A + in * 0x15, b = (i & 1) * 0x2A + in * 0x15;
        if ((i & 0x17) == 6)
            gg = 0x15;
        dac_set(g, i, r, gg, b);
    }
}

static void load_mono64(struct vvga *g)
{
    for (int i = 0; i < 64; i++) {
        u8 v = (i & 0x18) == 0x18 ? 0x3F : (i & 0x10) ? 0x15 : (i & 0x08) ? 0x2A : 0;
        dac_set(g, i, v, v, v);
    }
}

/* ------------------------------------------------------------------ fonts */
#define ROMC_8x14 0x1000
#define ROMC_8x8  0x2000
#define ROMC_8x16 0x2800
#define ROMC_ALT  0x3800
#define ROMC_STATIC 0x0010
#define ROMC_SAVEPTR 0x0040
#define ROMC_PARAMS 0x0080
#define ROMC_OEM 0x3810
#define ROMC_VBEMODES 0x3840

static void load_font_plane2(struct vm *vm, const u8 *src, u32 h, u32 first, u32 count, u32 block)
{
    struct vvga *g = &vm->vga;
    u8 *p2 = g->planes + 0x20000;
    u32 base = ((block & 3) << 14) | ((block & 4) << 11);
    for (u32 c = 0; c < count; c++) {
        u8 *d = p2 + ((base + (first + c) * 32) & 0xFFFF);
        memset(d, 0, 32);
        memcpy(d, src + c * h, MIN(h, 32u));
    }
    g->dirty = true;
}

static const u8 *rom_font(u32 h)
{
    return h >= 16 ? font8x16 : h >= 14 ? font8x14 : font8x8;
}

/* ------------------------------------------------------------------ ROM */
void vga_write_font_rom(struct vm *vm)
{
    u8 *rom = vm_ptr(vm, LIN(VGAROM_SEG, 0));
    if (!rom)
        return;
    /* the ROM is several pages: write through each page pointer */
    enum { ROM_BYTES = 0x4000 };
    u8 *img = kzalloc(ROM_BYTES);
    if (!img)
        return;
    img[0] = 0x55;
    img[1] = 0xAA;
    img[2] = 0x40;
    img[3] = 0xCB;
    memcpy(img + 0x1E, "IBM", 3);       /* where EGA/VGA detection code looks for a BIOS */
    memcpy(img + ROMC_8x14, font8x14, 3584);
    memcpy(img + ROMC_8x8, font8x8, 2048);
    memcpy(img + ROMC_8x16, font8x16, 4096);
    /* static functionality table */
    static const u8 sft[16] = { 0xFF, 0xE0, 0x0F, 0, 0, 0, 0, 0x07, 0x02, 0x08, 0xE7, 0x0C, 0, 0, 0x00, 0 };
    memcpy(img + ROMC_STATIC, sft, 16);
    /* save pointer table: parameter table, then empty slots */
    u32 *sp = (u32 *)(img + ROMC_SAVEPTR);
    sp[0] = ((u32)VGAROM_SEG << 16) | ROMC_PARAMS;
    /* parameter table in IBM index order (29 entries) */
    static const u8 order[29] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x03, 0x03, 0x03, 0x03, 0x03,
                                  0x0D, 0x0E, 0x0F, 0x10, 0x0F, 0x10, 0x01, 0x01, 0x03, 0x03, 0x01, 0x03, 0x07,
                                  0x11, 0x12, 0x13 };
    for (int i = 0; i < 29; i++)
        mode_to_table(find_mode(order[i]), img + ROMC_PARAMS + i * 64);
    memcpy(img + ROMC_OEM, "INFINITY 95 VGA", 16);
    u16 *ml = (u16 *)(img + ROMC_VBEMODES);
    ml[0] = 0x100;
    ml[1] = 0x101;
    ml[2] = 0x103;
    ml[3] = 0xFFFF;
    for (u32 off = 0; off < ROM_BYTES; off += 4096) {
        u8 *p = vm_ptr(vm, LIN(VGAROM_SEG, off));
        if (p)
            memcpy(p, img + off, 4096);
    }
    kfree(img);
    /* the system BIOS keeps the first half of the 8x8 font at F000:FA6E */
    for (u32 i = 0; i < 1024; i++) {
        u8 *p = vm_ptr(vm, LIN(ROM_SEG, 0xFA6E + i));
        if (p)
            *p = font8x8[i];
    }
}

/* ------------------------------------------------------------------ cursor & pages */
static void crtc_set(struct vm *vm, u8 idx, u8 v)
{
    if (idx == 0x0C || idx == 0x0D)
        vga_latch(vm);
    vm->vga.crtc[idx] = v;
    vm->vga.dirty = true;
}

static void update_cursor_hw(struct vm *vm)
{
    u8 page = b8(vm, 0x62);
    u16 pos = b16(vm, 0x50 + page * 2);
    u8 col = pos & 0xFF, row = pos >> 8;
    u16 cols = b16(vm, 0x4A);
    u16 start = b16(vm, 0x4E);
    u16 off = start / 2 + row * cols + col;
    crtc_set(vm, 0x0E, off >> 8);
    crtc_set(vm, 0x0F, off & 0xFF);
}

static void set_cursor_shape(struct vm *vm, u8 cs, u8 ce)
{
    w8(vm, 0x60, ce);
    w8(vm, 0x61, cs);
    u8 ch = b8(vm, 0x85);
    if (!ch)
        ch = 16;
    u8 s = cs & 0x1F, e = ce & 0x1F;
    bool off = (cs & 0x60) == 0x20;
    if (!(b8(vm, 0x87) & 1) && ch > 8 && s < 8 && e < 8) {
        /* CGA-style shapes on a taller character cell */
        if (e >= s && s >= 4) {
            s += ch - 8;
            e += ch - 8;
        } else if (e >= s) {
            s = s * ch / 8;
            e = e == 7 ? ch - 1 : (e + 1) * ch / 8 - 1;
        }
    }
    crtc_set(vm, 0x0A, (s & 0x1F) | (off ? 0x20 : 0));
    crtc_set(vm, 0x0B, e & 0x1F);
}

static void set_page(struct vm *vm, u8 page)
{
    const struct vmode *m = cur_mode(vm);
    if (page > 7)
        return;
    w8(vm, 0x62, page);
    u16 start = page * b16(vm, 0x4C);
    w16(vm, 0x4E, start);
    u16 crt = (m->type == MT_TEXT || m->type == MT_MONO) ? start / 2 : start;
    crtc_set(vm, 0x0C, crt >> 8);
    crtc_set(vm, 0x0D, crt & 0xFF);
    update_cursor_hw(vm);
}

/* ------------------------------------------------------------------ pixels */
static u32 page_base(struct vm *vm, u8 page) { return page * b16(vm, 0x4C); }

static void put_pixel(struct vm *vm, const struct vmode *m, u8 page, u32 x, u32 y, u8 c)
{
    struct vvga *g = &vm->vga;
    if (g->vbe) {
        if (x >= g->vbe_w || y >= g->vbe_h)
            return;
        u32 a = y * g->vbe_pitch + x;
        if (a < g->svga_pages * 4096)
            g->svga[a] = c;
        g->dirty = true;
        return;
    }
    if (x >= m->w || y >= m->h)
        return;
    switch (m->type) {
    case MT_VGA256:
        vm_wr8(vm, 0xA0000 + y * 320 + x, c);
        break;
    case MT_CGA4: {
        u32 a = 0xB8000 + (y & 1) * 0x2000 + (y >> 1) * 80 + x / 4;
        int sh = 6 - 2 * (x & 3);
        u8 v = vm_rd8(vm, a);
        if (c & 0x80)
            v ^= (c & 3) << sh;
        else
            v = (v & ~(3 << sh)) | ((c & 3) << sh);
        vm_wr8(vm, a, v);
        break;
    }
    case MT_CGA2: {
        u32 a = 0xB8000 + (y & 1) * 0x2000 + (y >> 1) * 80 + x / 8;
        u8 bit = 0x80 >> (x & 7);
        u8 v = vm_rd8(vm, a);
        if (c & 0x80)
            v ^= (c & 1) ? bit : 0;
        else
            v = (c & 1) ? (v | bit) : (v & ~bit);
        vm_wr8(vm, a, v);
        break;
    }
    case MT_TANDY: {
        u32 a = 0xB8000 + (y & 3) * 0x2000 + (y >> 2) * 160 + x / 2;
        int sh = (x & 1) ? 0 : 4;
        u8 v = vm_rd8(vm, a);
        if (c & 0x80)
            v ^= (c & 15) << sh;
        else
            v = (v & ~(15 << sh)) | ((c & 15) << sh);
        vm_wr8(vm, a, v);
        break;
    }
    case MT_PLANAR: {
        u32 bpl = m->w / 8;
        u32 off = (page_base(vm, page) + y * bpl + x / 8) & 0xFFFF;
        u8 bit = 0x80 >> (x & 7);
        for (int p = 0; p < 4; p++) {
            u8 *d = g->planes + p * 0x10000 + off;
            bool on = (c >> p) & 1;
            if (c & 0x80) {
                if (on)
                    *d ^= bit;
            } else {
                *d = on ? (*d | bit) : (*d & ~bit);
            }
        }
        g->dirty = true;
        break;
    }
    default:
        break;
    }
}

static u8 get_pixel(struct vm *vm, const struct vmode *m, u8 page, u32 x, u32 y)
{
    struct vvga *g = &vm->vga;
    if (g->vbe) {
        u32 a = y * g->vbe_pitch + x;
        return a < g->svga_pages * 4096 ? g->svga[a] : 0;
    }
    if (x >= m->w || y >= m->h)
        return 0;
    switch (m->type) {
    case MT_VGA256:
        return vm_rd8(vm, 0xA0000 + y * 320 + x);
    case MT_CGA4:
        return (vm_rd8(vm, 0xB8000 + (y & 1) * 0x2000 + (y >> 1) * 80 + x / 4) >> (6 - 2 * (x & 3))) & 3;
    case MT_CGA2:
        return (vm_rd8(vm, 0xB8000 + (y & 1) * 0x2000 + (y >> 1) * 80 + x / 8) >> (7 - (x & 7))) & 1;
    case MT_TANDY:
        return (vm_rd8(vm, 0xB8000 + (y & 3) * 0x2000 + (y >> 2) * 160 + x / 2) >> ((x & 1) ? 0 : 4)) & 15;
    case MT_PLANAR: {
        u32 off = (page_base(vm, page) + y * (m->w / 8) + x / 8) & 0xFFFF;
        u8 c = 0;
        for (int p = 0; p < 4; p++)
            if (g->planes[p * 0x10000 + off] & (0x80 >> (x & 7)))
                c |= 1 << p;
        return c;
    }
    default:
        return 0;
    }
}

/* glyph for graphics text: INT 43h font, INT 1Fh for the top half of 8x8 */
static void glyph(struct vm *vm, u8 ch, u32 h, u8 *out)
{
    u32 ptr;
    if (h == 8 && ch >= 128) {
        ptr = vm_rd32(vm, 0x1F * 4);
        ch -= 128;
    } else {
        ptr = vm_rd32(vm, 0x43 * 4);
    }
    u32 lin = LIN(ptr >> 16, ptr & 0xFFFF) + ch * h;
    for (u32 i = 0; i < h; i++)
        out[i] = vm_rd8(vm, lin + i);
}

static void gfx_char(struct vm *vm, const struct vmode *m, u8 page, u32 col, u32 row, u8 ch, u8 color)
{
    u32 h = b8(vm, 0x85);
    if (!h || h > 32)
        h = 8;
    u8 gl[32];
    glyph(vm, ch, h, gl);
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < 8; x++) {
            bool on = (gl[y] >> (7 - x)) & 1;
            if (color & 0x80) {
                if (on)
                    put_pixel(vm, m, page, col * 8 + x, row * h + y, color);
            } else {
                put_pixel(vm, m, page, col * 8 + x, row * h + y, on ? color : 0);
            }
        }
}

/* ------------------------------------------------------------------ text cells */
static bool is_text(const struct vmode *m) { return m->type == MT_TEXT || m->type == MT_MONO; }

static u32 text_base(struct vm *vm, const struct vmode *m) { return m->type == MT_MONO ? 0xB0000 : 0xB8000; }

static void write_cell(struct vm *vm, const struct vmode *m, u8 page, u32 col, u32 row, u8 ch, u8 attr,
                       bool set_attr)
{
    if (is_text(m)) {
        u16 cols = b16(vm, 0x4A);
        u32 a = text_base(vm, m) + page_base(vm, page) + (row * cols + col) * 2;
        vm_wr8(vm, a, ch);
        if (set_attr)
            vm_wr8(vm, a + 1, attr);
    } else {
        gfx_char(vm, m, page, col, row, ch, attr);
    }
}

static void scroll(struct vm *vm, int dir, u8 n, u8 attr, u8 r1, u8 c1, u8 r2, u8 c2, u8 page)
{
    const struct vmode *m = cur_mode(vm);
    u16 cols = b16(vm, 0x4A);
    u8 rows = b8(vm, 0x84) + 1;
    if (r2 >= rows) r2 = rows - 1;
    if (c2 >= cols) c2 = cols - 1;
    if (r1 > r2 || c1 > c2)
        return;
    u32 height = r2 - r1 + 1;
    if (n == 0 || n > height)
        n = height;
    if (is_text(m)) {
        u32 base = text_base(vm, m) + page_base(vm, page);
        u32 w = (c2 - c1 + 1) * 2;
        u8 line[512];
        for (u32 i = 0; i < height; i++) {
            u32 row = dir > 0 ? r1 + i : r2 - i;
            u32 src = dir > 0 ? row + n : row - n;
            u32 dst = base + (row * cols + c1) * 2;
            if ((dir > 0 && src <= r2) || (dir < 0 && (int)src >= (int)r1 && src <= r2 && row >= r1 + n)) {
                vm_read(vm, base + (src * cols + c1) * 2, line, w);
                vm_write(vm, dst, line, w);
            } else {
                for (u32 k = 0; k < w; k += 2) {
                    line[k] = ' ';
                    line[k + 1] = attr;
                }
                vm_write(vm, dst, line, w);
            }
        }
        return;
    }
    /* graphics: move character rows of pixels */
    u32 ch = b8(vm, 0x85);
    if (!ch)
        ch = 8;
    for (u32 i = 0; i < height; i++) {
        u32 row = dir > 0 ? r1 + i : r2 - i;
        u32 src = dir > 0 ? row + n : row - n;
        bool copy = dir > 0 ? src <= r2 : (row >= r1 + n);
        for (u32 y = 0; y < ch; y++)
            for (u32 x = c1 * 8; x < (u32)(c2 + 1) * 8; x++) {
                u8 v = copy ? get_pixel(vm, m, page, x, src * ch + y) : attr;
                put_pixel(vm, m, page, x, row * ch + y, v & 0x7F);
            }
    }
}

void vga_tty_out(struct vm *vm, u8 c, u8 attr, bool use_attr)
{
    const struct vmode *m = cur_mode(vm);
    u8 page = b8(vm, 0x62);
    u16 pos = b16(vm, 0x50 + page * 2);
    u32 col = pos & 0xFF, row = pos >> 8;
    u16 cols = b16(vm, 0x4A);
    u8 rows = b8(vm, 0x84) + 1;
    switch (c) {
    case 7:
        return;
    case 8:
        if (col)
            col--;
        break;
    case 10:
        row++;
        break;
    case 13:
        col = 0;
        break;
    default:
        write_cell(vm, m, page, col, row, c, attr, use_attr);
        col++;
        break;
    }
    if (col >= cols) {
        col = 0;
        row++;
    }
    if (row >= rows) {
        u8 fill = 0;
        if (is_text(m)) {
            u32 a = text_base(vm, m) + page_base(vm, page) + ((rows - 1) * cols + col) * 2 + 1;
            fill = vm_rd8(vm, a);
        }
        scroll(vm, 1, 1, fill, 0, 0, rows - 1, cols - 1, page);
        row = rows - 1;
    }
    w16(vm, 0x50 + page * 2, (row << 8) | col);
    if (page == b8(vm, 0x62))
        update_cursor_hw(vm);
}

/* ------------------------------------------------------------------ mode set */
static void clear_video(struct vm *vm, const struct vmode *m)
{
    struct vvga *g = &vm->vga;
    if (is_text(m)) {
        for (u32 a = 0; a < 0x10000; a += 2) {
            g->planes[a] = ' ';
            g->planes[0x10000 + a] = 0x07;
        }
    } else {
        memset(g->planes, 0, 0x10000);
        memset(g->planes + 0x10000, 0, 0x10000);
        memset(g->planes + 0x30000, 0, 0x10000);
        if (m->type != MT_TEXT)
            memset(g->planes + 0x20000, 0, 0x10000);
    }
}

static int set_mode(struct vm *vm, u8 al)
{
    u8 mode = al & 0x7F;
    bool noclear = al & 0x80;
    const struct vmode *m = find_mode(mode);
    if (!m)
        return -1;
    struct vvga *g = &vm->vga;
    kmutex_lock(&vm->lock);
    /* the shadows may hold newer data than the planes: fold them in, then
     * drop to trapped access while the registers change */
    vga_sync_shadows(vm, true);
    g->c4_live = g->oe_live = false;
    g->map = MAP_TRAP;
    for (u32 pg = 0xA0; pg < 0xC0; pg++)
        vm_set_pte(vm, pg, 0, 0);
    g->vbe = false;
    u8 t[64];
    mode_to_table(m, t);
    g->seq[2] = 0x0F;
    g->seq[4] = 0x06;
    if (!noclear)
        clear_video(vm, m);
    if (is_text(m))
        load_font_plane2(vm, rom_font(m->ch), m->ch, 0, 256, 0);
    load_default_256(g);
    if (m->type == MT_TEXT || (m->type == MT_PLANAR && m->h >= 350))
        load_ega64(g);
    else if (m->type == MT_MONO || mode == 0x0F)
        load_mono64(g);
    else if (m->type != MT_VGA256)
        load_cga64(g);
    g->pel_mask = 0xFF;
    g->pal_dirty = true;
    g->map = -1;
    g->tandy = m->type == MT_TANDY;
    for (int i = 0; i < 16; i++)
        g->tandy_pal[i] = i;
    vga_set_mode_regs(vm, t);
    kmutex_unlock(&vm->lock);

    w8(vm, 0x49, mode);
    w16(vm, 0x4A, m->cols);
    w16(vm, 0x4C, m->pagesz);
    w16(vm, 0x4E, 0);
    for (int i = 0; i < 8; i++)
        w16(vm, 0x50 + i * 2, 0);
    w8(vm, 0x62, 0);
    w16(vm, 0x63, m->type == MT_MONO ? 0x3B4 : 0x3D4);
    w8(vm, 0x65, is_text(m) ? 0x29 : 0x1E);
    w8(vm, 0x66, mode == 6 ? 0x3F : 0x30);
    w8(vm, 0x84, m->rows_m1);
    w16(vm, 0x85, m->ch);
    w8(vm, 0x87, 0x60 | (noclear ? 0x80 : 0));
    w8(vm, 0x89, (b8(vm, 0x89) & ~0x90) | 0x10 | 0x01);
    /* graphics character fonts */
    u32 gfont = m->ch >= 16 ? ROMC_8x16 : m->ch >= 14 ? ROMC_8x14 : ROMC_8x8;
    vm_wr32(vm, 0x43 * 4, ((u32)VGAROM_SEG << 16) | gfont);
    vm_wr32(vm, 0x1F * 4, ((u32)VGAROM_SEG << 16) | (ROMC_8x8 + 128 * 8));
    if (is_text(m))
        set_cursor_shape(vm, 0x06, 0x07);
    mouse_mode_changed(vm);
    if (vm->vga.rast)
        vm->vga.rast->n = vm->vga.rast->done_n = 0;     /* a new mode: no split yet */
    vga_mark_dirty(vm);
    return 0;
}

/* ------------------------------------------------------------------ VESA */
static const struct { u16 mode, w, h; } vbe_modes[] = { { 0x100, 640, 400 }, { 0x101, 640, 480 }, { 0x103, 800, 600 } };

static int vbe_find(u16 mode)
{
    mode &= 0x1FF;
    for (u32 i = 0; i < ARRAY_SIZE(vbe_modes); i++)
        if (vbe_modes[i].mode == mode)
            return i;
    return -1;
}

static int vbe_set(struct vm *vm, u16 mode)
{
    int i = vbe_find(mode);
    if (i < 0)
        return -1;
    struct vvga *g = &vm->vga;
    if (!g->svga) {
        g->svga_pages = 256;
        g->svga = vmalloc(g->svga_pages * 4096);
        g->svga_fr = kmalloc(g->svga_pages * 4);
        if (!g->svga || !g->svga_fr)
            return -1;
        for (u32 k = 0; k < g->svga_pages; k++)
            g->svga_fr[k] = vmm_translate(kernel_pd, (u32)g->svga + k * 4096) & ~0xFFFu;
    }
    set_mode(vm, 0x13 | (mode & 0x8000 ? 0x80 : 0));
    kmutex_lock(&vm->lock);
    if (!(mode & 0x8000))
        memset(g->svga, 0, g->svga_pages * 4096);
    g->vbe = true;
    g->vbe_mode = mode & 0x1FF;
    g->vbe_w = vbe_modes[i].w;
    g->vbe_h = vbe_modes[i].h;
    g->vbe_bpp = 8;
    g->vbe_pitch = g->vbe_w;
    g->vbe_bank = 0;
    g->vbe_start = 0;
    g->map = -1;
    vga_update_map(vm);
    g->dirty = true;
    kmutex_unlock(&vm->lock);
    w16(vm, 0x4A, g->vbe_w / 8);
    w8(vm, 0x84, g->vbe_h / 16 - 1);
    w16(vm, 0x85, 16);
    vm_wr32(vm, 0x43 * 4, ((u32)VGAROM_SEG << 16) | ROMC_8x16);
    mouse_mode_changed(vm);
    return 0;
}

static int vesa(struct vm *vm, struct regs *r)
{
    struct vvga *g = &vm->vga;
    u8 fn = AL(r);
    u32 buf = LIN(ES(r), DI(r));
    switch (fn) {
    case 0x00: {
        u8 info[256];
        memset(info, 0, sizeof info);
        memcpy(info, "VESA", 4);
        *(u16 *)(info + 4) = 0x0102;
        *(u32 *)(info + 6) = ((u32)VGAROM_SEG << 16) | ROMC_OEM;
        *(u32 *)(info + 10) = 0;
        *(u32 *)(info + 14) = ((u32)VGAROM_SEG << 16) | ROMC_VBEMODES;
        *(u16 *)(info + 18) = 16;
        vm_write(vm, buf, info, 256);
        SET_AX(r, 0x004F);
        return HLE_RET;
    }
    case 0x01: {
        int i = vbe_find(CX(r));
        if (i < 0) {
            SET_AX(r, 0x014F);
            return HLE_RET;
        }
        u8 mi[256];
        memset(mi, 0, sizeof mi);
        *(u16 *)(mi + 0) = 0x001F;
        mi[2] = 0x07;
        mi[3] = 0x00;
        *(u16 *)(mi + 4) = 64;
        *(u16 *)(mi + 6) = 64;
        *(u16 *)(mi + 8) = 0xA000;
        *(u16 *)(mi + 10) = 0;
        *(u32 *)(mi + 12) = ((u32)ROM_SEG << 16) | (STUB_OFF + SV_VESA_WIN * 4);
        *(u16 *)(mi + 16) = vbe_modes[i].w;
        *(u16 *)(mi + 18) = vbe_modes[i].w;
        *(u16 *)(mi + 20) = vbe_modes[i].h;
        mi[22] = 8;
        mi[23] = 16;
        mi[24] = 1;
        mi[25] = 8;
        mi[26] = 1;
        mi[27] = 4;
        mi[28] = 0;
        mi[29] = (u8)(1024 * 1024 / ((u32)vbe_modes[i].w * vbe_modes[i].h) - 1);
        mi[30] = 1;
        vm_write(vm, buf, mi, 256);
        SET_AX(r, 0x004F);
        return HLE_RET;
    }
    case 0x02:
        if (BX(r) < 0x100) {
            set_mode(vm, BL(r));
            SET_AX(r, 0x004F);
        } else {
            SET_AX(r, vbe_set(vm, BX(r)) == 0 ? 0x004F : 0x014F);
        }
        return HLE_RET;
    case 0x03:
        SET_BX(r, g->vbe ? g->vbe_mode : b8(vm, 0x49));
        SET_AX(r, 0x004F);
        return HLE_RET;
    case 0x05:
        if (BH(r) == 0) {
            if (BL(r) == 0 && g->vbe) {
                kmutex_lock(&vm->lock);
                g->vbe_bank = DX(r) & 0xF;
                vga_update_map(vm);
                kmutex_unlock(&vm->lock);
            }
        } else {
            SET_DX(r, g->vbe_bank);
        }
        SET_AX(r, 0x004F);
        return HLE_RET;
    case 0x06:
        if (BL(r) == 0 || BL(r) == 2) {
            u32 pitch = BL(r) == 0 ? CX(r) : CX(r);
            if (pitch >= g->vbe_w && pitch <= 2048)
                g->vbe_pitch = pitch;
        }
        SET_BX(r, g->vbe_pitch);
        SET_CX(r, g->vbe_pitch);
        SET_DX(r, g->vbe_pitch ? (g->svga_pages * 4096) / g->vbe_pitch : 0);
        SET_AX(r, 0x004F);
        g->dirty = true;
        return HLE_RET;
    case 0x07:
        if (BL(r) == 0 || BL(r) == 0x80) {
            g->vbe_start = DX(r) * g->vbe_pitch + CX(r);
            g->dirty = true;
        } else if (BL(r) == 1) {
            SET_CX(r, g->vbe_pitch ? g->vbe_start % g->vbe_pitch : 0);
            SET_DX(r, g->vbe_pitch ? g->vbe_start / g->vbe_pitch : 0);
        }
        SET_AX(r, 0x004F);
        return HLE_RET;
    case 0x08:
        SET_BH(r, 6);
        SET_AX(r, 0x004F);
        return HLE_RET;
    default:
        SET_AX(r, 0x014F);
        return HLE_RET;
    }
}

/* ------------------------------------------------------------------ palette functions */
static void int10_palette(struct vm *vm, struct regs *r)
{
    struct vvga *g = &vm->vga;
    kmutex_lock(&vm->lock);
    switch (AL(r)) {
    case 0x00:
        if (BL(r) < 16)
            g->attr[BL(r)] = BH(r);
        break;
    case 0x01:
        g->attr[0x11] = BH(r);
        break;
    case 0x02: {
        u32 p = LIN(ES(r), DX(r));
        for (int i = 0; i < 16; i++)
            g->attr[i] = vm_rd8(vm, p + i);
        g->attr[0x11] = vm_rd8(vm, p + 16);
        break;
    }
    case 0x03:
        if (BL(r))
            g->attr[0x10] |= 8;
        else
            g->attr[0x10] &= ~8;
        break;
    case 0x07:
        SET_BH(r, g->attr[BL(r) & 0x1F]);
        break;
    case 0x08:
        SET_BH(r, g->attr[0x11]);
        break;
    case 0x09: {
        u32 p = LIN(ES(r), DX(r));
        for (int i = 0; i < 16; i++)
            vm_wr8(vm, p + i, g->attr[i]);
        vm_wr8(vm, p + 16, g->attr[0x11]);
        break;
    }
    case 0x10:
        dac_set(g, BX(r) & 0xFF, DH(r), CH(r), CL(r));
        break;
    case 0x12: {
        u32 p = LIN(ES(r), DX(r));
        for (u32 i = 0; i < CX(r) && BX(r) + i < 256; i++)
            dac_set(g, BX(r) + i, vm_rd8(vm, p + i * 3), vm_rd8(vm, p + i * 3 + 1), vm_rd8(vm, p + i * 3 + 2));
        break;
    }
    case 0x13:
        if (BL(r) == 0)
            g->attr[0x10] = (g->attr[0x10] & 0x7F) | ((BH(r) & 1) << 7);
        else
            g->attr[0x14] = (g->attr[0x10] & 0x80) ? (BH(r) & 3) : ((BH(r) & 3) << 2);
        break;
    case 0x15: {
        u8 i = BL(r);
        SET_DH(r, g->dac[i][0]);
        SET_CH(r, g->dac[i][1]);
        SET_CL(r, g->dac[i][2]);
        break;
    }
    case 0x17: {
        u32 p = LIN(ES(r), DX(r));
        for (u32 i = 0; i < CX(r) && BX(r) + i < 256; i++) {
            vm_wr8(vm, p + i * 3, g->dac[BX(r) + i][0]);
            vm_wr8(vm, p + i * 3 + 1, g->dac[BX(r) + i][1]);
            vm_wr8(vm, p + i * 3 + 2, g->dac[BX(r) + i][2]);
        }
        break;
    }
    case 0x18:
        g->pel_mask = BL(r);
        break;
    case 0x19:
        SET_BL(r, g->pel_mask);
        break;
    case 0x1A:
        SET_BL(r, g->attr[0x10] >> 7);
        SET_BH(r, (g->attr[0x10] & 0x80) ? (g->attr[0x14] & 3) : ((g->attr[0x14] >> 2) & 3));
        break;
    case 0x1B:
        for (u32 i = 0; i < CX(r) && BX(r) + i < 256; i++) {
            u8 *d = g->dac[BX(r) + i];
            u8 y = (u8)((d[0] * 30 + d[1] * 59 + d[2] * 11 + 50) / 100);
            d[0] = d[1] = d[2] = y;
        }
        break;
    default:
        break;
    }
    g->pal_dirty = true;
    g->dirty = true;
    kmutex_unlock(&vm->lock);
}

static void int10_font(struct vm *vm, struct regs *r)
{
    u8 fn = AL(r);
    const struct vmode *m = cur_mode(vm);
    switch (fn) {
    case 0x00: case 0x10: {
        u32 h = BH(r) ? BH(r) : 16;
        u32 src = LIN(ES(r), BP(r));
        u8 *buf = kmalloc(256 * 32);
        if (!buf)
            break;
        u32 cnt = MIN((u32)CX(r), 256u);
        vm_read(vm, src, buf, cnt * h);
        kmutex_lock(&vm->lock);
        vga_sync_shadows(vm, false);
        load_font_plane2(vm, buf, h, DX(r) & 0xFF, cnt, BL(r) & 7);
        kmutex_unlock(&vm->lock);
        kfree(buf);
        if (fn == 0x10)
            goto recalc;
        (void)h;
        break;
    }
    case 0x01: case 0x02: case 0x04: case 0x11: case 0x12: case 0x14: {
        u32 h = (fn & 0xF) == 1 ? 14 : (fn & 0xF) == 2 ? 8 : 16;
        kmutex_lock(&vm->lock);
        load_font_plane2(vm, rom_font(h), h, 0, 256, BL(r) & 7);
        kmutex_unlock(&vm->lock);
        if (fn >= 0x10) {
            SET_BH(r, h);
            goto recalc;
        }
        break;
    }
    case 0x03:
        vm->vga.seq[3] = BL(r);
        vm->vga.dirty = true;
        break;
    case 0x20:
        vm_wr32(vm, 0x1F * 4, ((u32)ES(r) << 16) | BP(r));
        break;
    case 0x21:
    case 0x22:
    case 0x23:
    case 0x24: {
        u32 h = fn == 0x21 ? CX(r) : fn == 0x22 ? 14 : fn == 0x23 ? 8 : 16;
        u32 ptr = fn == 0x21 ? (((u32)ES(r) << 16) | BP(r))
                             : (((u32)VGAROM_SEG << 16) | (h == 14 ? ROMC_8x14 : h == 8 ? ROMC_8x8 : ROMC_8x16));
        vm_wr32(vm, 0x43 * 4, ptr);
        w16(vm, 0x85, h);
        u8 rows = BL(r) == 1 ? 14 : BL(r) == 2 ? 25 : BL(r) == 3 ? 43 : DL(r);
        if (rows)
            w8(vm, 0x84, rows - 1);
        break;
    }
    case 0x30: {
        u32 ptr;
        switch (BH(r)) {
        case 0: ptr = vm_rd32(vm, 0x1F * 4); break;
        case 1: ptr = vm_rd32(vm, 0x43 * 4); break;
        case 2: ptr = ((u32)VGAROM_SEG << 16) | ROMC_8x14; break;
        case 3: ptr = ((u32)VGAROM_SEG << 16) | ROMC_8x8; break;
        case 4: ptr = ((u32)VGAROM_SEG << 16) | (ROMC_8x8 + 1024); break;
        case 5: ptr = ((u32)VGAROM_SEG << 16) | ROMC_ALT; break;
        case 6: ptr = ((u32)VGAROM_SEG << 16) | ROMC_8x16; break;
        default: ptr = ((u32)VGAROM_SEG << 16) | ROMC_ALT; break;
        }
        r->v86_es = ptr >> 16;
        SET_BP(r, ptr & 0xFFFF);
        SET_CX(r, b16(vm, 0x85));
        SET_DL(r, b8(vm, 0x84));
        break;
    }
    default:
        break;
    }
    return;
recalc:
    if (is_text(m)) {
        /* a new character height changes the number of rows (80x50 with 8x8) */
        u32 h = BH(r) ? BH(r) : 16;
        struct vvga *g = &vm->vga;
        kmutex_lock(&vm->lock);
        u32 vde = (g->crtc[0x12] | ((g->crtc[7] & 2) << 7) | ((g->crtc[7] & 0x40) << 3)) + 1;
        g->crtc[9] = (g->crtc[9] & 0xE0) | (h - 1);
        g->crtc[0x0A] = h - 2;
        g->crtc[0x0B] = h - 1;
        g->dirty = true;
        kmutex_unlock(&vm->lock);
        u32 rows = vde / h;
        w8(vm, 0x84, rows - 1);
        w16(vm, 0x85, h);
        w16(vm, 0x4C, (u16)(rows * b16(vm, 0x4A) * 2 + 256) & ~0xFF);
    }
}

/* ------------------------------------------------------------------ INT 10h */
int vga_int10(struct vm *vm, struct regs *r)
{
    const struct vmode *m = cur_mode(vm);
    u8 page;
    switch (AH(r)) {
    case 0x00:
        set_mode(vm, AL(r));
        if (AL(r) & 0x7F) {
            u8 md = AL(r) & 0x7F;
            SET_AL(r, md > 7 ? 0x20 : md == 6 ? 0x3F : 0x30);
        }
        break;
    case 0x01:
        set_cursor_shape(vm, CH(r), CL(r));
        break;
    case 0x02:
        page = BH(r) & 7;
        w16(vm, 0x50 + page * 2, DX(r));
        if (page == b8(vm, 0x62))
            update_cursor_hw(vm);
        break;
    case 0x03:
        page = BH(r) & 7;
        SET_DX(r, b16(vm, 0x50 + page * 2));
        SET_CX(r, (b8(vm, 0x61) << 8) | b8(vm, 0x60));
        SET_AX(r, 0);
        break;
    case 0x04:
        SET_AH(r, 0);
        break;
    case 0x05:
        set_page(vm, AL(r));
        break;
    case 0x06:
    case 0x07:
        scroll(vm, AH(r) == 6 ? 1 : -1, AL(r), BH(r), CH(r), CL(r), DH(r), DL(r), b8(vm, 0x62));
        break;
    case 0x08: {
        page = BH(r) & 7;
        u16 pos = b16(vm, 0x50 + page * 2);
        if (is_text(m)) {
            u32 a = text_base(vm, m) + page_base(vm, page) + ((pos >> 8) * b16(vm, 0x4A) + (pos & 0xFF)) * 2;
            SET_AX(r, vm_rd16(vm, a));
        } else {
            SET_AX(r, 0);
        }
        break;
    }
    case 0x09:
    case 0x0A: {
        page = BH(r) & 7;
        u16 pos = b16(vm, 0x50 + page * 2);
        u32 col = pos & 0xFF, row = pos >> 8;
        u16 cols = b16(vm, 0x4A);
        for (u32 i = 0; i < CX(r); i++) {
            u32 c = col + i;
            write_cell(vm, m, page, c % cols, row + c / cols, AL(r), BL(r), AH(r) == 9 || !is_text(m));
        }
        break;
    }
    case 0x0B:
        kmutex_lock(&vm->lock);
        if (BH(r) == 0) {
            vm->vga.attr[0x11] = BL(r) & 0x1F;
            if (!is_text(m)) {
                vm->vga.attr[0] = BL(r) & 0x0F;
                if (BL(r) & 0x10)
                    vm->vga.attr[0] |= 0x10;
            }
        } else if (m->type == MT_CGA4) {
            u8 base = (BL(r) & 1) ? 0x13 : 0x12;
            for (int i = 1; i < 4; i++)
                vm->vga.attr[i] = base + (i - 1) * 2;
        }
        vm->vga.pal_dirty = vm->vga.dirty = true;
        kmutex_unlock(&vm->lock);
        break;
    case 0x0C:
        put_pixel(vm, m, BH(r), CX(r), DX(r), AL(r));
        break;
    case 0x0D:
        SET_AL(r, get_pixel(vm, m, BH(r), CX(r), DX(r)));
        break;
    case 0x0E:
        vga_tty_out(vm, AL(r), BL(r), !is_text(m));
        break;
    case 0x0F:
        SET_AL(r, b8(vm, 0x49) | (b8(vm, 0x87) & 0x80));
        SET_AH(r, b16(vm, 0x4A));
        SET_BH(r, b8(vm, 0x62));
        break;
    case 0x10:
        int10_palette(vm, r);
        break;
    case 0x11:
        int10_font(vm, r);
        break;
    case 0x12:
        switch (BL(r)) {
        case 0x10:
            SET_BX(r, 0x0003);
            SET_CX(r, 0x0009);
            break;
        case 0x30:
        case 0x31:
        case 0x32:
        case 0x33:
        case 0x34:
        case 0x36:
            if (BL(r) == 0x36) {
                vm->vga.seq[1] = (vm->vga.seq[1] & ~0x20) | (AL(r) ? 0x20 : 0);
                vm->vga.dirty = true;
            }
            if (BL(r) == 0x34)
                w8(vm, 0x87, (b8(vm, 0x87) & ~1) | (AL(r) & 1));
            SET_AL(r, 0x12);
            break;
        default:
            break;
        }
        break;
    case 0x13: {
        page = BH(r) & 7;
        u16 save = b16(vm, 0x50 + page * 2);
        w16(vm, 0x50 + page * 2, DX(r));
        u8 save_page = b8(vm, 0x62);
        w8(vm, 0x62, page);
        u32 s = LIN(ES(r), BP(r));
        for (u32 i = 0; i < CX(r); i++) {
            u8 c = vm_rd8(vm, s++);
            u8 a = BL(r);
            if (AL(r) & 2)
                a = vm_rd8(vm, s++);
            if (c == 7 || c == 8 || c == 10 || c == 13)
                vga_tty_out(vm, c, a, false);
            else
                vga_tty_out(vm, c, a, true);
        }
        w8(vm, 0x62, save_page);
        if (!(AL(r) & 1))
            w16(vm, 0x50 + page * 2, save);
        update_cursor_hw(vm);
        break;
    }
    case 0x1A:
        if (AL(r) == 0) {
            SET_AL(r, 0x1A);
            SET_BX(r, 0x0008);
        } else {
            SET_AL(r, 0x1A);
        }
        break;
    case 0x1B: {
        u32 buf = LIN(ES(r), DI(r));
        u8 st[64];
        memset(st, 0, sizeof st);
        *(u32 *)st = ((u32)VGAROM_SEG << 16) | ROMC_STATIC;
        st[4] = b8(vm, 0x49);
        *(u16 *)(st + 5) = b16(vm, 0x4A);
        *(u16 *)(st + 7) = b16(vm, 0x4C);
        *(u16 *)(st + 9) = b16(vm, 0x4E);
        for (int i = 0; i < 8; i++)
            *(u16 *)(st + 11 + i * 2) = b16(vm, 0x50 + i * 2);
        st[0x1B] = b8(vm, 0x60);
        st[0x1C] = b8(vm, 0x61);
        st[0x1D] = b8(vm, 0x62);
        *(u16 *)(st + 0x1E) = b16(vm, 0x63);
        st[0x20] = b8(vm, 0x65);
        st[0x21] = b8(vm, 0x66);
        st[0x22] = b8(vm, 0x84) + 1;
        *(u16 *)(st + 0x23) = b16(vm, 0x85);
        st[0x25] = 0x08;
        *(u16 *)(st + 0x27) = m->type == MT_VGA256 ? 256 : m->type == MT_CGA2 ? 2 : m->type == MT_CGA4 ? 4 : 16;
        st[0x29] = 8;
        st[0x2A] = m->h >= 480 ? 3 : m->h >= 400 ? 2 : m->h >= 350 ? 1 : 0;
        st[0x31] = 3;
        vm_write(vm, buf, st, 64);
        SET_AL(r, 0x1B);
        break;
    }
    case 0x1C:
        if (AL(r) == 0)
            SET_BX(r, 16);
        SET_AL(r, 0x1C);
        break;
    case 0x4F:
        return vesa(vm, r);
    case 0xFE:                              /* TopView shadow buffer query: none */
        break;
    default:
        break;
    }
    return HLE_RET;
}

void vga_bios_init(struct vm *vm)
{
    vga_write_font_rom(vm);
    vm_wr32(vm, BDA(0xA8), ((u32)VGAROM_SEG << 16) | ROMC_SAVEPTR);
    w8(vm, 0x87, 0x60);
    w8(vm, 0x88, 0x09);
    w8(vm, 0x89, 0x51);
    w8(vm, 0x8A, 0x08);
    set_mode(vm, 0x03);
}

u32 vga_text_snapshot(struct vm *vm, char *out, u32 max)
{
    const struct vmode *m = cur_mode(vm);
    u32 n = 0;
    if (!is_text(m)) {
        n = snprintf(out, max, "(graphics mode %02x)\n", b8(vm, 0x49));
        return n;
    }
    u16 cols = b16(vm, 0x4A);
    u8 rows = b8(vm, 0x84) + 1;
    u32 base = text_base(vm, m) + b16(vm, 0x4E);
    for (u32 row = 0; row < rows && n + cols + 2 < max; row++) {
        u32 len = 0;
        char line[140];
        for (u32 c = 0; c < cols && c < 132; c++) {
            u8 ch = vm_rd8(vm, base + (row * cols + c) * 2);
            line[c] = (ch >= 32 && ch < 127) ? ch : ch == 0 ? ' ' : '.';
            if (ch != ' ' && ch != 0)
                len = c + 1;
        }
        memcpy(out + n, line, len);
        n += len;
        out[n++] = '\n';
    }
    while (n >= 2 && out[n - 1] == '\n' && out[n - 2] == '\n')
        n--;
    out[n] = 0;
    return n;
}
