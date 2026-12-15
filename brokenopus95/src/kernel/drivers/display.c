/*
 * Display driver.
 *
 * The screen is double buffered: USER/GDI (running in the shared arena of
 * every process) draw into a 32bpp shadow buffer and mark 32x32 tiles dirty.
 * A kernel compositor thread copies dirty tiles to the real framebuffer,
 * converting to whatever format the hardware uses (32/24/16/15/8 bpp), and
 * draws the mouse cursor on top. Writes to video memory are slow on emulated
 * hardware (QEMU tracks every store to its framebuffer), so the compositor
 * keeps a copy of what it last wrote to each pixel (the mirror) and stores
 * only the pixels that changed: a game redrawing its whole window each frame
 * usually changes a fraction of it. The cursor is moved straight from the mouse
 * interrupt path, so it never freezes while an application is busy, and
 * overlapping or dragged windows cannot leave droppings on the hardware.
 *
 * Mode sources: the VBE linear framebuffer set up by INFLDR, and the Bochs/QEMU
 * "BGA" dispi interface (ports 1CE/1CF) for switching resolution at runtime.
 */
#include "kernel.h"
#include "display.h"
#include "devices.h"

struct display disp;
const u8 *font8x16;
const u8 *font8x14;
const u8 *font8x8;
static struct kobj *comp_event;
static volatile bool comp_paused;
static u32 shadow_pages;
static int last_cx = -1000, last_cy = -1000, last_cw, last_ch;
static volatile bool cursor_dirty;

#define BGA_INDEX 0x1CE
#define BGA_DATA 0x1CF

static u16 bga_read(u16 idx) { outw(BGA_INDEX, idx); return inw(BGA_DATA); }
static void bga_write(u16 idx, u16 v) { outw(BGA_INDEX, idx); outw(BGA_DATA, v); }

static inline u32 conv(u32 rgb)
{
    u32 r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return ((r >> (8 - disp.rsize)) << disp.rpos) | ((g >> (8 - disp.gsize)) << disp.gpos) |
           ((b >> (8 - disp.bsize)) << disp.bpos);
}

static inline u8 cube_index(u32 rgb)
{
    u32 r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return 16 + (r * 5 + 127) / 255 * 36 + (g * 5 + 127) / 255 * 6 + (b * 5 + 127) / 255;
}

static void put_fb_pixel(int x, int y, u32 rgb)
{
    if (x < 0 || y < 0 || (u32)x >= disp.width || (u32)y >= disp.height)
        return;
    u8 *p = disp.fb + y * disp.pitch;
    switch (disp.bpp) {
    case 32:
        ((u32 *)p)[x] = conv(rgb);
        break;
    case 24:
        p += x * 3;
        p[0] = rgb & 0xFF;
        p[1] = (rgb >> 8) & 0xFF;
        p[2] = (rgb >> 16) & 0xFF;
        break;
    case 16:
    case 15:
        ((u16 *)p)[x] = (u16)conv(rgb);
        break;
    case 8:
        p[x] = cube_index(rgb);
        break;
    }
}

/* the mirror: what the compositor last stored to each pixel, valid for the
 * tiles marked in mirror_ok (a tile becomes valid when it is copied whole);
 * anything else that writes the framebuffer (the boot console, the splash)
 * sets fb_direct and every tile is copied whole again */
static u32 *mirror;
static u32 mirror_w, mirror_h;
static u8 *mirror_ok;
static volatile bool fb_direct;

static void put_span(int x, int y, int w, const u32 *src)
{
    u8 *dst = disp.fb + y * disp.pitch;
    switch (disp.bpp) {
    case 32:
        if (disp.rpos == 16 && disp.gpos == 8 && disp.bpos == 0)
            memcpy(dst + x * 4, src, w * 4);
        else
            for (int i = 0; i < w; i++)
                ((u32 *)dst)[x + i] = conv(src[i]);
        break;
    case 24:
        dst += x * 3;
        for (int i = 0; i < w; i++) {
            u32 c = src[i];
            dst[0] = c & 0xFF;
            dst[1] = (c >> 8) & 0xFF;
            dst[2] = (c >> 16) & 0xFF;
            dst += 3;
        }
        break;
    case 16:
    case 15:
        for (int i = 0; i < w; i++)
            ((u16 *)dst)[x + i] = (u16)conv(src[i]);
        break;
    case 8:
        for (int i = 0; i < w; i++)
            dst[x + i] = cube_index(src[i]);
        break;
    }
}

/* one row of a tile run to the framebuffer: with diff, only the pixels that
 * differ from the mirror */
static void copy_row_diff(int x, int y, int w, bool diff)
{
    u32 *src = disp.shadow + y * disp.info->stride + x;
    if (!mirror || (u32)(x + w) > mirror_w || (u32)y >= mirror_h) {
        put_span(x, y, w, src);
        return;
    }
    u32 *m = mirror + y * mirror_w + x;
    if (!diff) {
        put_span(x, y, w, src);
        memcpy(m, src, w * 4);
        return;
    }
    int i = 0;
    while (i < w) {
        if (src[i] == m[i]) {
            i++;
            continue;
        }
        int j = i + 1;
        while (j < w && src[j] != m[j])
            j++;
        put_span(x + i, y, j - i, src + i);
        memcpy(m + i, src + i, (j - i) * 4);
        i = j;
    }
}

static void copy_row(int x, int y, int w) { copy_row_diff(x, y, w, false); }

static void mirror_alloc(u32 w, u32 h, u32 tiles)
{
    fb_direct = true;
    if (mirror && mirror_w == w && mirror_h == h)
        return;
    if (mirror)
        vfree(mirror);
    kfree(mirror_ok);
    mirror = vmalloc(w * h * 4);
    mirror_ok = kzalloc(tiles);
    if (!mirror || !mirror_ok) {
        if (mirror)
            vfree(mirror);
        kfree(mirror_ok);
        mirror = NULL;
        mirror_ok = NULL;
        mirror_w = mirror_h = 0;
        return;
    }
    mirror_w = w;
    mirror_h = h;
}

static void set_cube_palette(void)
{
    outb(0x3C8, 0);
    for (int i = 0; i < 256; i++) {
        u32 r, g, b;
        if (i < 16) {
            static const u32 base[16] = { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080,
                                          0xC0C0C0, 0x808080, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF,
                                          0x00FFFF, 0xFFFFFF };
            r = base[i] >> 16;
            g = (base[i] >> 8) & 0xFF;
            b = base[i] & 0xFF;
        } else if (i < 232) {
            int k = i - 16;
            r = (k / 36) * 51;
            g = ((k / 6) % 6) * 51;
            b = (k % 6) * 51;
        } else {
            r = g = b = (i - 232) * 10;
        }
        outb(0x3C9, r >> 2);
        outb(0x3C9, g >> 2);
        outb(0x3C9, b >> 2);
    }
}

void fb_fill(int x, int y, int w, int h, u32 rgb)
{
    fb_direct = true;
    if (!disp.fb)
        return;
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            put_fb_pixel(i, j, rgb);
}

/* ------------------------------------------------------------------ fbcon */
static int con_col, con_row, con_cols, con_rows;
static u32 con_fg = 0xC0C0C0, con_bg = 0x000000;
static bool con_ready;
static u16 *vga_text = NULL;

static void con_drawchar(int col, int row, u8 c)
{
    if (vga_text) {
        vga_text[row * 80 + col] = c | 0x0700 | (con_bg == 0x000080 ? 0x1F00 : 0);
        return;
    }
    const u8 *g = font8x16 + c * 16;
    int px = col * 8, py = row * 16;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 8; x++)
            put_fb_pixel(px + x, py + y, (g[y] & (0x80 >> x)) ? con_fg : con_bg);
}

static void con_scroll(void)
{
    if (vga_text) {
        memmove(vga_text, vga_text + 80, 80 * 24 * 2);
        for (int i = 0; i < 80; i++)
            vga_text[24 * 80 + i] = 0x0720;
        return;
    }
    u32 rowbytes = disp.pitch * 16;
    memmove(disp.fb, disp.fb + rowbytes, rowbytes * (con_rows - 1));
    fb_fill(0, (con_rows - 1) * 16, disp.width, 16, con_bg);
}

void fbcon_init(void)
{
    struct bootinfo *bi = bootinfo;
    font8x16 = bi->font16;
    font8x14 = bi->font14;
    font8x8 = bi->font8;
    if (disp.text_only || !disp.fb) {
        vga_text = PHYS2VIRT(0xB8000);
        con_cols = 80;
        con_rows = 25;
    } else {
        con_cols = disp.width / 8;
        con_rows = disp.height / 16;
    }
    con_col = con_row = 0;
    con_ready = true;
}

void fbcon_clear(u32 bg)
{
    fb_direct = true;
    con_bg = bg;
    con_col = con_row = 0;
    if (vga_text) {
        for (int i = 0; i < 80 * 25; i++)
            vga_text[i] = 0x0720;
        return;
    }
    fb_fill(0, 0, disp.width, disp.height, bg);
}

void fbcon_puts(const char *s)
{
    fb_direct = true;
    if (!con_ready)
        return;
    for (; *s; s++) {
        u8 c = *s;
        if (c == '\n') {
            con_col = 0;
            con_row++;
        } else if (c == '\r') {
            con_col = 0;
        } else {
            con_drawchar(con_col, con_row, c);
            if (++con_col >= con_cols) {
                con_col = 0;
                con_row++;
            }
        }
        if (con_row >= con_rows) {
            con_scroll();
            con_row = con_rows - 1;
        }
    }
}

void fbcon_draw_text(int x, int y, const char *s, u32 fg, u32 bg)
{
    fb_direct = true;
    for (; *s; s++, x += 8) {
        const u8 *g = font8x16 + (u8)*s * 16;
        for (int j = 0; j < 16; j++)
            for (int i = 0; i < 8; i++) {
                u32 c = (g[j] & (0x80 >> i)) ? fg : bg;
                if (c != 0xFFFFFFFF)
                    put_fb_pixel(x + i, y + j, c);
            }
    }
}

void fbcon_panic_begin(void)
{
    comp_paused = true;
    if (!con_ready)
        fbcon_init();
    con_fg = 0xFFFFFF;
    fbcon_clear(0x000080);
}

/* ------------------------------------------------------------------ shadow */
static bool shadow_alloc(u32 w, u32 h)
{
    u32 tiles_x = (w + TILE - 1) / TILE, tiles_y = (h + TILE - 1) / TILE;
    /* dispinfo + dirty map */
    u32 info_bytes = ALIGN_UP(sizeof(struct dispinfo) + tiles_x * tiles_y, PAGE_SIZE);
    for (u32 a = 0; a < info_bytes; a += PAGE_SIZE) {
        if (!vmm_translate(kernel_pd, DISPINFO_VA + a)) {
            u32 p = pmm_alloc();
            if (!p)
                return false;
            memset(PHYS2VIRT(p), 0, PAGE_SIZE);
            vmm_map(kernel_pd, DISPINFO_VA + a, p, PTE_W | PTE_U);
        }
    }
    u32 pages = ALIGN_UP(w * h * 4, PAGE_SIZE) / PAGE_SIZE;
    for (u32 i = shadow_pages; i < pages; i++) {
        u32 p = pmm_alloc();
        if (!p)
            return false;
        memset(PHYS2VIRT(p), 0, PAGE_SIZE);
        vmm_map(kernel_pd, SHADOW_VA + i * PAGE_SIZE, p, PTE_W | PTE_U);
    }
    if (pages > shadow_pages)
        shadow_pages = pages;
    disp.shadow = (u32 *)SHADOW_VA;
    disp.info = (struct dispinfo *)DISPINFO_VA;
    struct dispinfo *in = disp.info;
    in->magic = 0x44495350;
    in->width = w;
    in->height = h;
    in->stride = w;
    in->tiles_x = tiles_x;
    in->tiles_y = tiles_y;
    in->real_bpp = disp.bpp;
    in->refresh_hz = 60;
    in->seq++;
    memset((void *)in->dirty, 1, tiles_x * tiles_y);
    in->dirty_any = 1;
    mirror_alloc(w, h, tiles_x * tiles_y);
    return true;
}

static bool bga_present(void)
{
    u16 id = bga_read(0);
    return id >= 0xB0C0 && id <= 0xB0C5;
}

int display_set_mode(u32 w, u32 h)
{
    if (!disp.bga || w < 640 || h < 480 || w > 1920 || h > 1200)
        return -1;
    if ((u64)w * h * 4 > disp.vram_size)
        return -1;
    comp_paused = true;
    bga_write(4, 0);            /* disable */
    bga_write(1, w);
    bga_write(2, h);
    bga_write(3, 32);
    bga_write(4, 0x41);         /* enable | LFB */
    disp.width = bga_read(1);
    disp.height = bga_read(2);
    disp.bpp = 32;
    disp.pitch = disp.width * 4;
    disp.rpos = 16; disp.gpos = 8; disp.bpos = 0;
    disp.rsize = disp.gsize = disp.bsize = 8;
    if (!shadow_alloc(disp.width, disp.height)) {
        comp_paused = false;
        return -1;
    }
    con_cols = disp.width / 8;
    con_rows = disp.height / 16;
    comp_paused = false;
    compositor_kick();
    klog(LOG_DRV, "display: mode set to %ux%ux32 via BGA", disp.width, disp.height);
    return 0;
}

int display_list_modes(u32 *out, int max)
{
    static const u32 m[][2] = { { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1152, 864 }, { 1280, 1024 },
                                { 1280, 720 }, { 1366, 768 }, { 1600, 1200 }, { 1920, 1080 } };
    int n = 0;
    if (!disp.bga) {
        if (max > 0) {
            out[0] = (disp.width << 16) | disp.height;
            return 1;
        }
        return 0;
    }
    for (u32 i = 0; i < ARRAY_SIZE(m) && n < max; i++)
        if ((u64)m[i][0] * m[i][1] * 4 <= disp.vram_size)
            out[n++] = (m[i][0] << 16) | m[i][1];
    return n;
}

void display_init(void)
{
    struct bootinfo *bi = bootinfo;
    memset(&disp, 0, sizeof disp);
    disp.bga = bga_present();
    disp.vram_size = bi->vbe_mem_64k ? bi->vbe_mem_64k * 65536 : 16 * 1024 * 1024;
    if (disp.bga && disp.vram_size < 8 * 1024 * 1024) {
        u16 vm = bga_read(0x0A);   /* video memory in 64K units (newer BGA) */
        if (vm)
            disp.vram_size = vm * 65536;
    }
    if (bi->flags & BIF_VBE) {
        disp.fb_phys = bi->fb_phys;
        disp.width = bi->fb_width;
        disp.height = bi->fb_height;
        disp.pitch = bi->fb_pitch;
        disp.bpp = bi->fb_bpp;
        disp.rpos = bi->rpos;
        disp.rsize = bi->rsize ? bi->rsize : 8;
        disp.gpos = bi->gpos;
        disp.gsize = bi->gsize ? bi->gsize : 8;
        disp.bpos = bi->bpos;
        disp.bsize = bi->bsize ? bi->bsize : 8;
        if (disp.bpp == 24 || disp.bpp == 32) {
            if (!bi->rsize) {
                disp.rpos = 16; disp.gpos = 8; disp.bpos = 0;
            }
        }
        disp.source = "VESA BIOS Extensions linear framebuffer";
        u32 map = disp.bga ? disp.vram_size : disp.pitch * disp.height;
        disp.fb = ioremap(disp.fb_phys, map, true);
        if (disp.bpp == 8)
            set_cube_palette();
    } else if (disp.bga && !(bi->flags & BIF_TEXTONLY)) {
        disp.fb_phys = 0xFD000000;   /* default QEMU/Bochs LFB when no VBE mode was set */
        disp.fb = ioremap(disp.fb_phys, disp.vram_size, true);
        disp.source = "Bochs dispi (BGA)";
        display_set_mode(1024, 768);
    } else {
        disp.text_only = true;
        disp.source = "VGA text mode";
    }
    fbcon_init();
    if (disp.fb) {
        shadow_alloc(disp.width, disp.height);
        disp.ready = true;
    }
    klog(LOG_DRV, "display: %s, %ux%u %u bpp pitch %u, fb %08x, vram %u KB%s", disp.source, disp.width,
         disp.height, disp.bpp, disp.pitch, disp.fb_phys, disp.vram_size / 1024,
         disp.bga ? ", BGA mode switching available" : "");
    device_add("display", "Standard display adapter (VESA / Bochs dispi)", DEVCLASS_DISPLAY, 0, 0, 0x3C0, 0x20,
               disp.fb_phys, disp.vram_size);
}

void display_mark_dirty(int x, int y, int w, int h)
{
    struct dispinfo *in = disp.info;
    if (!in)
        return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)in->width) w = in->width - x;
    if (y + h > (int)in->height) h = in->height - y;
    if (w <= 0 || h <= 0)
        return;
    for (int ty = y >> TILE_SHIFT; ty <= (y + h - 1) >> TILE_SHIFT; ty++)
        for (int tx = x >> TILE_SHIFT; tx <= (x + w - 1) >> TILE_SHIFT; tx++)
            in->dirty[ty * in->tiles_x + tx] = 1;
    in->dirty_any = 1;
}

void display_cursor_moved(void)
{
    cursor_dirty = true;
    if (comp_event)
        event_set(comp_event);
}

void compositor_kick(void)
{
    if (comp_event)
        event_set(comp_event);
}

static void restore_rect(int x, int y, int w, int h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)disp.width) w = disp.width - x;
    if (y + h > (int)disp.height) h = disp.height - y;
    if (w <= 0 || h <= 0)
        return;
    for (int j = 0; j < h; j++)
        copy_row(x, y + j, w);
}

static void draw_cursor(void)
{
    struct dispinfo *in = disp.info;
    if (!in->cursor_visible) {
        last_cx = -1000;
        return;
    }
    int cx = in->cursor_x - in->cursor_hot_x, cy = in->cursor_y - in->cursor_hot_y;
    int w = in->cursor_w ? in->cursor_w : 32, h = in->cursor_h ? in->cursor_h : 32;
    for (int j = 0; j < h; j++) {
        int y = cy + j;
        if (y < 0 || y >= (int)disp.height)
            continue;
        for (int i = 0; i < w; i++) {
            int x = cx + i;
            if (x < 0 || x >= (int)disp.width)
                continue;
            u32 c = in->cursor_img[j * 32 + i];
            u32 a = c >> 24;
            if (a == 0)
                continue;
            if (a == 0x01) {
                /* inverted pixel */
                u32 under = disp.shadow[y * in->stride + x];
                put_fb_pixel(x, y, ~under & 0xFFFFFF);
            } else {
                put_fb_pixel(x, y, c & 0xFFFFFF);
            }
        }
    }
    last_cx = cx;
    last_cy = cy;
    last_cw = w;
    last_ch = h;
}

static void compositor(void *arg)
{
    (void)arg;
    for (;;) {
        kwait_one(comp_event, 16);
        if (comp_paused || !disp.info)
            continue;
        struct dispinfo *in = disp.info;
        bool drew = false;
        int ccx = in->cursor_x - in->cursor_hot_x, ccy = in->cursor_y - in->cursor_hot_y;
        bool moved = ccx != last_cx || ccy != last_cy || cursor_dirty;
        cursor_dirty = false;
        if (fb_direct) {
            fb_direct = false;
            if (mirror_ok)
                memset(mirror_ok, 0, in->tiles_x * in->tiles_y);
        }
        if (in->dirty_any) {
            in->dirty_any = 0;
            for (u32 ty = 0; ty < in->tiles_y; ty++) {
                for (u32 tx = 0; tx < in->tiles_x; tx++) {
                    if (!in->dirty[ty * in->tiles_x + tx])
                        continue;
                    /* merge a horizontal run of dirty tiles into one copy */
                    u32 run = tx;
                    while (run < in->tiles_x && in->dirty[ty * in->tiles_x + run]) {
                        in->dirty[ty * in->tiles_x + run] = 0;
                        run++;
                    }
                    int x = tx * TILE, y = ty * TILE;
                    int w = MIN((int)(run * TILE), (int)disp.width) - x;
                    int h = MIN(TILE, (int)disp.height - y);
                    bool diff = mirror_ok != NULL;
                    for (u32 k = tx; k < run && diff; k++)
                        diff = mirror_ok[ty * in->tiles_x + k];
                    for (int j = 0; j < h; j++)
                        copy_row_diff(x, y + j, w, diff);
                    if (mirror_ok)
                        memset(mirror_ok + ty * in->tiles_x + tx, 1, run - tx);
                    if (last_cx + last_cw > x && last_cx < x + w && last_cy + last_ch > y && last_cy < y + h)
                        moved = true;
                    drew = true;
                    tx = run - 1;
                }
            }
        }
        if (moved) {
            if (last_cx > -1000)
                restore_rect(last_cx, last_cy, last_cw, last_ch);
            draw_cursor();
        }
        (void)drew;
    }
}

void compositor_start(void)
{
    if (!disp.ready)
        return;
    comp_event = event_create(false, false);
    thread_create_kernel("compositor", compositor, NULL, 24);
}
