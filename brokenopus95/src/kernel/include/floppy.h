/*
 * Floppy disk drives (kernel/drivers/floppy.c).
 *
 * Unit 0 is A:, unit 1 is B:. A unit is either a drive on the 82077AA /
 * 8272A controller at 3F0h (IRQ 6, DMA channel 2) or a virtual drive serving
 * a .ima / .img image file (SYS_FD_MOUNT, IMAMOUNT.EXE). Either way the unit
 * owns its letter for as long as it exists, disk or no disk, and its FAT12
 * file system is mounted by the VFS when a disk is found in it.
 *
 * Disk changes: every unit counts the media changes it has seen (`gen`).
 * A physical drive learns of one from the controller's disk-change line
 * (DIR bit 7, active from the moment the door opens until a seek with a disk
 * in place); a virtual drive from IMAMOUNT. Each consumer keeps the count it
 * last saw - the FAT driver per volume, every DOS machine per drive for
 * INT 13h AH=16h - so one reader taking the change never hides it from
 * another.
 *
 * All calls may sleep and are bounded (no disk, a dead drive or an
 * unformatted disk fail with an error). Errors are negative Win32 codes:
 *   -ERROR_INVALID_DRIVE      no such unit
 *   -ERROR_NOT_READY          no disk in the drive
 *   -ERROR_WRITE_PROTECT      the disk (or the image) is write protected
 *   -ERROR_SECTOR_NOT_FOUND   no such sector on this disk / wrong format
 *   -ERROR_CRC                data error
 *   -ERROR_UNRECOGNIZED_MEDIA the disk is not formatted (no readable sector 1)
 */
#ifndef INF_FLOPPY_H
#define INF_FLOPPY_H
#include "types.h"

#define FD_UNITS 2
#ifndef ERROR_SECTOR_NOT_FOUND
#define ERROR_SECTOR_NOT_FOUND 27
#endif
#ifndef ERROR_WRONG_DISK
#define ERROR_WRONG_DISK 34
#endif
#ifndef ERROR_UNRECOGNIZED_MEDIA
#define ERROR_UNRECOGNIZED_MEDIA 1785
#endif
#ifndef ERROR_NO_MORE_ITEMS
#define ERROR_NO_MORE_ITEMS 259
#endif

/* CMOS drive types (register 10h) */
enum { FDT_NONE = 0, FDT_360K = 1, FDT_1200K = 2, FDT_720K = 3, FDT_1440K = 4, FDT_2880K = 5 };

struct fd_geom {
    u16 cyls;
    u8 heads, spt;
    u8 rate;                    /* CCR data rate: 0 500 kb/s, 1 300, 2 250, 3 1 Mb/s */
    u8 gap, fmt_gap;            /* read/write and format gap lengths */
    u32 sectors;
};

bool fd_exists(int unit);
bool fd_is_virtual(int unit);
int fd_drive_type(int unit);                /* FDT_* (a virtual drive reports the type of its image) */
void fd_drive_geom(int unit, struct fd_geom *g);  /* the largest format the drive takes */
/* looks at the drive: 1 a disk is in it, 0 none; *gen gets the change count */
int fd_media(int unit, u32 *gen);
int fd_geometry(int unit, struct fd_geom *g);     /* of the disk in the drive */
bool fd_write_protected(int unit);
int fd_read(int unit, u32 lba, u32 count, void *buf);
int fd_write(int unit, u32 lba, u32 count, const void *buf);
/* BIOS-style access by cylinder / head / sector (INT 13h): the sectors must
 * lie on one cylinder; `g` (optional) is the format INT 13h AH=17h/18h set */
int fd_rw_chs(int unit, u32 cyl, u32 head, u32 sec, u32 count, void *buf, bool write, const struct fd_geom *g);
int fd_verify_chs(int unit, u32 cyl, u32 head, u32 sec, u32 count, const struct fd_geom *g);
int fd_format_track(int unit, u32 cyl, u32 head, u32 spt, u8 fill, const struct fd_geom *g);
void fd_reset(int unit);                    /* INT 13h AH=00h: recalibrate before the next access */
struct blockdev *fd_blockdev(int unit);
char fd_letter(int unit);
int fd_unit_of_letter(char letter);         /* -ERROR_INVALID_DRIVE if not a floppy letter */

void fd_init(void);                         /* finds the controller and its drives (before fs_init) */
void fd_start(void);                        /* attaches A: / B: (after fs_init) */
int fd_mount_image(const char *path, char letter, u32 flags);    /* -> letter; swaps a mounted image */
int fd_eject(char letter);
int fd_unmount(char letter);
u32 sys_floppy(u32 n, u32 *a);

#endif
