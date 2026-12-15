#ifndef INF_DISPLAY_H
#define INF_DISPLAY_H
#include "types.h"



#include "dispinfo.h"

struct display {
    u32 width, height, pitch, bpp;
    u32 fb_phys;
    u8 *fb;
    u8 rpos, rsize, gpos, gsize, bpos, bsize;
    u32 *shadow;
    struct dispinfo *info;
    bool ready;
    bool bga;
    bool text_only;
    u32 vram_size;
    const char *source;
};
extern struct display disp;

void display_init(void);
int display_set_mode(u32 w, u32 h);
void display_mark_dirty(int x, int y, int w, int h);
void compositor_start(void);
void compositor_kick(void);
void display_cursor_moved(void);
int display_list_modes(u32 *out, int max);

void fbcon_init(void);
void fbcon_puts(const char *s);
void fbcon_clear(u32 bg);
void fbcon_panic_begin(void);
void fbcon_draw_text(int x, int y, const char *s, u32 fg, u32 bg);
void fb_fill(int x, int y, int w, int h, u32 rgb);
extern const u8 *font8x16;
extern const u8 *font8x14;
extern const u8 *font8x8;

#endif
