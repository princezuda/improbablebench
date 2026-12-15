#ifndef INF_FAT_H
#define INF_FAT_H
#include "fs.h"

struct volume {
    char letter;
    int fat_type;               /* 12, 16, 32 */
    struct blockdev *dev;
    u32 spc, cluster_bytes;
    u32 reserved, nfats, fat_size;
    u32 root_entries, root_dir_sectors;
    u32 fat_start, root_start, data_start;
    u32 total_clusters;         /* valid clusters are 2 .. total_clusters + 1 */
    u32 root_cluster;
    u32 fsinfo_sector;
    u32 free_count, next_free;
    bool free_valid;
    char label[12];
    char fstype[9];
    u32 serial;
    struct kmutex_simple lock;
    bool readonly;
    bool was_dirty;
    struct list open_files;
    u32 eoc;
    struct cdrom *cd;           /* non-NULL: a CD-ROM letter, served by fs/iso9660.c */
    /* removable media (floppy drives, dev->media): the volume stays on its letter while disks
     * come and go; fat_media_check() mounts what is in the drive before every access */
    bool removable;
    bool mounted;               /* a FAT disk is in the drive and this volume describes it */
    u32 media_gen;              /* the drive's change count when it was mounted */
    u32 disk_id;                /* the disk: its serial number, or a CRC of its first sectors */
    u32 disk_gen;               /* bumped when a different disk is mounted: older handles fail */
    u8 *fat12;                  /* FAT12: the first FAT, held in memory */
    u32 fat12_dirty;            /* removable: FAT sectors changed in memory, not yet on the disk */
};

struct dirpos {
    u32 dir_cluster;            /* first cluster of the directory, 0 = fixed root */
    u32 index;                  /* entry index of the short entry */
    u32 lfn_first;              /* index of the first LFN entry (== index if none) */
};

struct fat_dirent {
    u8 name[11];
    u8 attr;
    u8 ntres;
    u8 ctime_ms;
    u16 ctime, cdate, adate;
    u16 cluster_hi;
    u16 wtime, wdate;
    u16 cluster_lo;
    u32 size;
} PACKED;

int fat_mount(struct blockdev *dev, char letter, struct volume **out);
int fat_mount_removable(struct blockdev *dev, char letter, struct volume **out);
int fat_media_check(struct volume *v);      /* 0 ready, -ERROR_NOT_READY no disk, ... */
int fat_flush_meta(struct volume *v);       /* write deferred FAT changes (floppies) */
void fat_unmount(struct volume *v, bool clean);
int fat_lookup(struct volume *v, const char *path, struct fat_dirent *de, struct dirpos *pos, char *longname);
int fat_open(struct volume *v, const char *path, int flags, struct file *f);
int fat_read(struct file *f, void *buf, u32 n);
int fat_write(struct file *f, const void *buf, u32 n);
int fat_truncate(struct file *f, u32 size);
int fat_flush_file(struct file *f);
int fat_unlink(struct volume *v, const char *path);
int fat_rmdir(struct volume *v, const char *path);
int fat_mkdir(struct volume *v, const char *path);
int fat_rename(struct volume *v, const char *from, const char *to);
int fat_setattr(struct volume *v, const char *path, u8 attr);
int fat_readdir(struct volume *v, struct vfs_dir *d, struct vfs_stat *st);
int fat_opendir(struct volume *v, const char *dirpath, struct vfs_dir *d);
void fat_stat_from_dirent(struct fat_dirent *de, const char *longname, struct vfs_stat *st);
u32 fat_count_free(struct volume *v);
int fat_check(struct volume *v, bool repair);
void fat_sync(struct volume *v);

#endif
