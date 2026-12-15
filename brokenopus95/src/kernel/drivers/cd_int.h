/* Internals shared by the CD-ROM class driver (cdrom.c), the virtual drive
 * (vcd.c) and the ISO 9660 file system (fs/iso9660.c).
 *
 * Lock order: volume lock -> unit lock -> (cache lock) -> IDE channel lock.
 * Nothing that holds a unit lock ever takes a volume lock; a command that
 * sees a disc change only sets `changed`, and the rescan happens at the next
 * file-system entry or in the poll thread, both of which take the volume
 * lock first. */
#ifndef INF_CD_INT_H
#define INF_CD_INT_H
#include "kernel.h"
#include "fs.h"
#include "cdrom.h"
#include "infsys.h"

#define ERROR_UNRECOGNIZED_VOLUME 1005
#ifndef ERROR_NO_MORE_ITEMS
#define ERROR_NO_MORE_ITEMS 259
#endif

struct cdfs;
struct volume;

struct cd_player {
    struct thread *t;
    struct kobj *wake;
    volatile int state;             /* CD_STOPPED / CD_PLAYING / CD_PAUSED */
    volatile u32 req;               /* bumped by every play / stop / seek */
    volatile u32 from, to;
    volatile u32 pos;
    volatile u32 flags;             /* CDSF_* */
    volatile u32 plays_done;
    u32 vol_l, vol_r;
    volatile int stream;
    bool analog;                    /* this play runs on the drive's own audio output */
};

struct cdrom {
    int unit;
    bool used;
    bool is_virtual;
    char model[41];
    int devid;
    cd_packet_fn packet;
    void *h;
    struct kmutex_simple lock;
    /* the disc */
    volatile bool media;            /* present, TOC read */
    volatile bool door_open;
    volatile bool changed;          /* UNIT ATTENTION / removal seen: rescan pending */
    bool locked;
    u32 media_gen;
    u32 capacity;                   /* sectors */
    u32 disc_id;
    struct cd_toc toc;
    bool has_audio, has_data, dae;
    char upc[14];
    u8 sense[18];
    /* file system */
    char letter;
    struct volume *vol;             /* permanent VFS volume behind the letter */
    struct cdfs *fs;                /* this disc's ISO 9660 mount, NULL if none */
    struct blockdev bd;
    /* audio */
    struct cd_player pl;
    u64 last_io;
    char image[260];                /* virtual drives */
};

struct cdrom *cd_unit(int unit);                /* NULL if unused */
struct cdrom *cd_resolve(u32 unit_or_letter);
void cdrom_unregister(int unit);
/* caller holds cd->lock for these */
int cd_cmd(struct cdrom *cd, const u8 *cdb, void *buf, u32 len, u32 *xfer, u32 timeout);
int cd_read_cooked(struct cdrom *cd, u32 lba, u32 count, void *buf);   /* through the sector cache */
void cd_rescan(struct cdrom *cd);               /* takes the volume lock and the unit lock */
int cd_attach_letter(struct cdrom *cd, char want);
void cd_detach_letter(struct cdrom *cd);
void cd_audio_stop_now(struct cdrom *cd);

/* virtual drive side */
int vcd_packet(void *h, const u8 cdb[12], void *buf, u32 len, u32 *xfer, u32 timeout_ms);

/* ISO 9660 (fs/iso9660.c) */
int cdfs_mount(struct cdrom *cd, u32 session_start, struct cdfs **out);   /* caller holds cd->lock */
void cdfs_free(struct cdfs *m);
u32 cdfs_serial(struct cdfs *m);
u32 cdfs_vd_crc(struct cdfs *m);
const char *cdfs_label(struct cdfs *m);
u32 cdfs_flags(struct cdfs *m);                 /* CDI_JOLIET / CDI_ROCKRIDGE */
u32 cdfs_base(struct cdfs *m);
int cdfs_raw_dirent(struct cdrom *cd, const char *path, void *rec, u32 size);

int cdfs_open(struct volume *v, const char *path, int flags, struct file *f);
int cdfs_read(struct file *f, void *buf, u32 n);
void cdfs_close(struct file *f);
int cdfs_stat(struct volume *v, const char *path, struct vfs_stat *st);
int cdfs_opendir(struct volume *v, const char *path, struct vfs_dir *d);
int cdfs_readdir(struct volume *v, struct vfs_dir *d, struct vfs_stat *st);
int cdfs_statfs(struct volume *v, u32 *total, u32 *freec, u32 *cbytes, char *label, char *fstype);
int cdfs_readonly_op(struct volume *v);         /* -ERROR_NOT_READY or -ERROR_ACCESS_DENIED */
int cdfs_volinfo(struct volume *v, u32 *serial, char *label, u32 n, u32 *maxcomp, u32 *fsflags);

#endif
