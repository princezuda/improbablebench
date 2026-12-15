/* Display description shared between the kernel compositor and GDI. */
#ifndef INF_DISPINFO_H
#define INF_DISPINFO_H

#define TILE_SHIFT 5
#define TILE 32
#define SHADOW_VA   0xA0000000u     /* 32bpp shadow framebuffer, up to 64 MB */
#define DISPINFO_VA 0x9FFF0000u     /* struct dispinfo + dirty tile map */

struct dispinfo {
    unsigned int magic;
    unsigned int width, height;
    unsigned int stride;             /* pixels per shadow row */
    unsigned int tiles_x, tiles_y;
    volatile unsigned int seq;       /* bumped on every mode change */
    volatile unsigned int dirty_any;
    volatile int cursor_x, cursor_y;
    volatile unsigned int cursor_visible;
    unsigned int cursor_hot_x, cursor_hot_y;
    unsigned int cursor_w, cursor_h;
    unsigned int cursor_img[32 * 32];        /* ARGB, A=0 transparent */
    unsigned int real_bpp;
    unsigned int refresh_hz;
    unsigned int reserved[16];
    volatile unsigned char dirty[];            /* tiles_x * tiles_y bytes */
};

#endif
