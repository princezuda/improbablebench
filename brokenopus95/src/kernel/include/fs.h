#ifndef INF_FS_H
#define INF_FS_H
#include "kernel.h"

/* errors are negative Win32 error codes so they pass straight to user mode */
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_TOO_MANY_OPEN_FILES 4
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_INVALID_DRIVE 15
#define ERROR_CURRENT_DIRECTORY 16
#define ERROR_NOT_SAME_DEVICE 17
#define ERROR_NO_MORE_FILES 18
#define ERROR_WRITE_PROTECT 19
#define ERROR_NOT_READY 21
#define ERROR_CRC 23
#define ERROR_SEEK 25
#define ERROR_WRITE_FAULT 29
#define ERROR_READ_FAULT 30
#define ERROR_GEN_FAILURE 31
#define ERROR_SHARING_VIOLATION 32
#define ERROR_HANDLE_EOF 38
#define ERROR_HANDLE_DISK_FULL 39
#define ERROR_NOT_SUPPORTED 50
#define ERROR_FILE_EXISTS 80
#define ERROR_INVALID_PARAMETER 87
#define ERROR_BROKEN_PIPE 109
#define ERROR_DISK_FULL 112
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_INVALID_NAME 123
#define ERROR_DIR_NOT_EMPTY 145
#define ERROR_BAD_PATHNAME 161
#define ERROR_ALREADY_EXISTS 183
#define ERROR_FILENAME_EXCED_RANGE 206
#define ERROR_DIRECTORY 267
#define ERROR_BAD_FORMAT 11
#define ERROR_MOD_NOT_FOUND 126
#define ERROR_PROC_NOT_FOUND 127
#define ERROR_BAD_FORMAT_PE 193
#define ERROR_DLL_NOT_FOUND 1157
#define ERROR_NO_DATA 232
#define ERROR_MORE_DATA 234
#define ERROR_NOT_OWNER 288
#define ERROR_TOO_MANY_POSTS 298
#define ERROR_TIMEOUT 1460
#define ERROR_UNRECOGNIZED_MEDIA 1785 /* not a FAT disk (unformatted floppy) */
#define ERROR_NO_SYSTEM_RESOURCES 1450
#define ERROR_COMMITMENT_LIMIT 1455
#define ERROR_NOT_ENOUGH_QUOTA 1816
#define ERROR_NOACCESS 998
#define ERROR_CALL_NOT_IMPLEMENTED 120
#define ERROR_INVALID_FUNCTION 1
#define ERROR_DOS_APP 5000          /* internal: route to a DOS virtual machine */
#define ERROR_WIN16_APP 5001        /* internal: route to the Win16 loader */

#define FA_READONLY 0x01
#define FA_HIDDEN   0x02
#define FA_SYSTEM   0x04
#define FA_VOLUME   0x08
#define FA_DIR      0x10
#define FA_ARCHIVE  0x20
#define FA_LFN      0x0F

#define O_READ   0x01
#define O_WRITE  0x02
#define O_CREATE 0x04
#define O_TRUNC  0x08
#define O_EXCL   0x10
#define O_APPEND 0x20
#define O_DIRECTORY 0x40
#define O_NOSHARE_WRITE 0x80

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#define MAX_PATH 260

/* ------------------------------------------------------------------ block devices */
struct blockdev {
    char name[16];
    u32 sectors;
    u32 sector_size;
    int (*read)(struct blockdev *d, u32 lba, u32 count, void *buf);
    int (*write)(struct blockdev *d, u32 lba, u32 count, const void *buf);
    void *priv;
    struct blockdev *parent;    /* for partitions */
    u32 offset;                 /* first sector within parent */
    bool removable;
    bool readonly;
    bool nocache;               /* the driver caches itself (floppies): the sector cache is bypassed */
    /* removable media (floppy drives): looks at the drive; 1 a medium is in it, 0 none, and
     * *gen gets the drive's change count, so a changed medium is never read as the old one */
    int (*media)(struct blockdev *d, u32 *gen);
    int devid;
    u32 reads, writes, errors;
};
int blockdev_register(struct blockdev *d);
struct blockdev *blockdev_get(int i);
int blockdev_count(void);
int blk_read(struct blockdev *d, u32 lba, u32 count, void *buf);
int blk_write(struct blockdev *d, u32 lba, u32 count, const void *buf);
void partitions_scan(struct blockdev *d);

/* sector cache: 4 KB blocks, write-back with a 1 s flusher; metadata is write-through */
void bcache_init(void);
int bcache_read(struct blockdev *d, u32 lba, void *buf, u32 bytes);
int bcache_write(struct blockdev *d, u32 lba, const void *buf, u32 bytes, bool sync);
void bcache_flush(struct blockdev *d);
void bcache_invalidate(struct blockdev *d);
extern volatile bool bcache_panic_mode;

/* ------------------------------------------------------------------ vfs */
struct volume;
struct vfs_stat {
    u32 size;
    u8 attr;
    u16 wdate, wtime, cdate, ctime, adate;
    u8 ctime_ms;
    bool is_dir;
    char name[256];
    char short_name[14];
};

struct file {
    struct volume *vol;
    u32 first_cluster;
    u32 size;
    u32 pos;
    int flags;
    u8 attr;
    bool is_dir;
    bool dirty;                 /* size/timestamp changes pending in the dir entry */
    bool root;                  /* FAT12/16 fixed root directory */
    u32 dirent_cluster;         /* cluster holding the short entry (0 = fixed root) */
    u32 dirent_index;           /* entry index within that directory */
    u32 dir_first_cluster;      /* directory that contains this file */
    u32 cache_cluster;          /* last cluster looked up */
    u32 cache_index;
    int refs;
    u16 wdate, wtime, cdate, ctime;
    char path[MAX_PATH];
    struct list open_link;
    u32 disk_id;                /* removable volumes: the disk it was opened on (volume disk_id) */
    void *devdata;              /* device files (CON, NUL) */
    int dev;                    /* 0 = regular file, else device id */
};

struct vfs_dir {
    struct volume *vol;
    u32 cluster;                /* 0 for FAT12/16 root */
    u32 index;
    bool root_fixed;
    char pattern[MAX_PATH];
    char dirpath[MAX_PATH];
    u32 cd_len;                 /* CDFS: directory length in bytes */
    u32 cd_disc;                /* CDFS: the disc it was opened on */
};

int vfs_ready(void);
int vfs_open(const char *path, int flags, struct file **out);
int vfs_read(struct file *f, void *buf, u32 n);
int vfs_write(struct file *f, const void *buf, u32 n);
s64 vfs_seek(struct file *f, s64 off, int whence);
int vfs_truncate(struct file *f, u32 size);
int vfs_close(struct file *f);
int vfs_flush(struct file *f);
int vfs_fstat(struct file *f, struct vfs_stat *st);
int vfs_set_times(struct file *f, u16 cdate, u16 ctime, u16 adate, u16 wdate, u16 wtime);
int vfs_stat(const char *path, struct vfs_stat *st);
int vfs_unlink(const char *path);
int vfs_rename(const char *from, const char *to);
int vfs_mkdir(const char *path);
int vfs_rmdir(const char *path);
int vfs_setattr(const char *path, u8 attr);
int vfs_opendir(const char *pattern, struct vfs_dir *d);   /* pattern may contain * and ? */
int vfs_readdir(struct vfs_dir *d, struct vfs_stat *st);    /* 0 ok, -ERROR_NO_MORE_FILES at end */
void vfs_closedir(struct vfs_dir *d);
int vfs_append(const char *path, const void *data, u32 len);
int vfs_read_file(const char *path, void **data, u32 *len);  /* kmalloc'd */
int vfs_write_file(const char *path, const void *data, u32 len);
int vfs_statfs(char drive, u32 *total_clusters, u32 *free_clusters, u32 *cluster_bytes, char *label, char *fstype);
int vfs_normalize(const char *in, const char *cwd, char *out); /* -> "C:\DIR\FILE" */
u32 vfs_drives(void);          /* bitmask A=bit0 */
int vfs_drive_type(char drive);
void vfs_sync_all(void);
void vfs_shutdown(void);
void fs_panic_flush(void);
bool wildcard_match(const char *pat, const char *name);
void fs_init(void);
int vfs_short_name(const char *path, char *out, int n);
int vfs_long_name(const char *path, char *out, int n);
/* removable volumes that are not FAT (CD-ROM letters): letter 0 = first free after the
 * hard-disk partitions; returns the letter */
int vfs_attach_volume(struct volume *v, char letter);
void vfs_detach_volume(char letter);
/* floppy drives: a FAT letter whose medium comes and goes; the volume is mounted when a
 * disk is found in the drive and dropped when it changes */
int vfs_attach_removable(struct blockdev *d, char letter);
void vfs_detach_removable(char letter);
int vfs_volinfo(char drive, u32 *serial, char *label, u32 n, u32 *maxcomp, u32 *fsflags);

/* dos date/time helpers */
void dos_now(u16 *date, u16 *time);

#endif
