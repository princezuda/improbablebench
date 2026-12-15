#ifndef INF_BOOTINFO_H
#define INF_BOOTINFO_H
#include "types.h"

#define BOOTINFO_MAGIC 0x42353949u   /* 'I95B' */
#define BIF_VBE      1
#define BIF_A20      2
#define BIF_SAFE     4
#define BIF_LOGGED   8
#define BIF_TEXTONLY 16

struct e820_entry {
    u64 base;
    u64 len;
    u32 type;
    u32 ext;
} PACKED;

struct vbe_mode_entry {
    u16 mode, width, height;
    u8 bpp, model;
    u16 pitch;
    u32 lfb;
    u16 pad;
} PACKED;

struct bootinfo {
    u32 magic;              /* 0x000 */
    u32 boot_drive;         /* 0x004 */
    u32 part_lba;           /* 0x008 */
    u32 kernel_size;        /* 0x00C */
    u32 e820_count;         /* 0x010 */
    u32 flags;              /* 0x014 */
    u16 vbe_mode;           /* 0x018 */
    u16 pad0;
    u32 fb_phys;            /* 0x01C */
    u32 fb_width;           /* 0x020 */
    u32 fb_height;          /* 0x024 */
    u32 fb_pitch;           /* 0x028 */
    u32 fb_bpp;             /* 0x02C */
    u8 rpos, rsize, gpos, gsize, bpos, bsize, pad1[2]; /* 0x030 */
    u32 vbe_mem_64k;        /* 0x038 */
    u32 a20_method;         /* 0x03C */
    u32 vbe_count;          /* 0x040 */
    u32 menu_choice;        /* 0x044 */
    u32 bios_ticks;         /* 0x048 */
    u16 equipment;          /* 0x04C */
    u8 reserved[0x100 - 0x4E];
    struct e820_entry e820[64];            /* 0x100 */
    struct vbe_mode_entry vbe_modes[64];   /* 0x700 */
    u8 reserved2[0x1000 - 0xB00];
    u8 font16[4096];        /* 0x1000 */
    u8 font8[2048];         /* 0x2000 */
    u8 font14[3584];        /* 0x2800 */
} PACKED;

#endif
