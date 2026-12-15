/*
 * In-kernel CD-ROM interface (kernel/drivers/cdrom.c).
 *
 * Every CD-ROM drive - an ATAPI drive on either IDE channel, or a virtual
 * drive serving an .iso / .cue+.bin image file (SYS_CD_MOUNT, ISOMOUNT.EXE) -
 * is a "unit" numbered 0..cdrom_units()-1 and owns one drive letter for as
 * long as it exists, disc or no disc. Its ISO 9660 / Joliet file system is
 * mounted on that letter by the VFS; everything here is below the file
 * system: sectors, the table of contents, the tray and CD audio.
 *
 * All functions are callable from any kernel thread (not from interrupt
 * context), may sleep, and are bounded: a missing, spinning-up or bad disc
 * makes them fail with an error, never hang. Results are 0 (or a count) on
 * success and negative Win32 error codes on failure:
 *   -ERROR_INVALID_DRIVE   no such unit / letter
 *   -ERROR_NOT_READY       no disc (tray open, empty, still spinning up)
 *   -ERROR_MEDIA_CHANGED   the disc was changed since the caller last asked;
 *                          the unit has already rescanned, retry the call
 *   -ERROR_READ_FAULT      unreadable sector (after retries)
 *   -ERROR_SECTOR_NOT_FOUND LBA past the end of the disc
 *   -ERROR_INVALID_FUNCTION the drive or track cannot do it (e.g. a cooked
 *                          read of an audio sector, analog play on a drive
 *                          without audio)
 *
 * Addresses are LBAs ("HSG" in MSCDEX terms). Red Book MSF addresses convert
 * with cd_msf_to_lba / cd_lba_to_msf: LBA 0 is MSF 00:02:00.
 *
 * ------------------------------------------------------------------ MSCDEX
 * How the DOS machine's INT 2Fh AX=15xxh handler maps onto this interface
 * (the redirector side - DOS file access on the CD letter - is plain VFS
 * access to that letter, which already speaks the disc's names):
 *
 *   Units are 0..CD_MAX_UNITS-1 and may have holes (an unmounted virtual
 *   drive); a unit exists when cdrom_letter(unit) != 0. MSCDEX numbers the
 *   drives it reports 0..n-1 in that order (subunit n -> the n-th such unit).
 *   1500h install check       BX = cdrom_units(), CX = letter of the first unit
 *   1501h device list         one entry per unit: subunit = its index in that
 *                             order; the device header address is the DOS side's
 *   1502h/1503h/1504h         copyright / abstract / bibliographic file names:
 *                             cdrom_read_vtoc(unit, 0, buf, &type) and take
 *                             the 37-byte fields at offsets 702, 739, 776
 *   1505h read VTOC           cdrom_read_vtoc(unit, DX, buf, &type): AX = type
 *                             (1 primary, 2 supplementary, 0xFF terminator)
 *   1508h absolute read       cdrom_read(unit, SI:DI, CX, buf)  (cooked 2048)
 *   1509h absolute write      fail with AX = 15 (read only)
 *   150Bh drive check         cdrom_unit_of_letter(CX + 'A') >= 0 -> AX != 0,
 *                             BX = ADADh
 *   150Ch version             DOS side (2.23)
 *   150Dh drive letters       cdrom_letter(i) - 'A' for each unit
 *   150Eh VD preference       DOS side bookkeeping only
 *   150Fh directory entry     cdrom_dirent(unit, path, buf, 255): the raw ISO
 *                             9660 record of the PRIMARY tree (DOS names)
 *   1510h device request      by command code:
 *     IOCTL input (3):
 *       0  device header      DOS side
 *       1  head location      cdrom_status(): st.position (HSG, or MSF by the
 *                             request's addressing mode)
 *       4  audio channel info cdrom_get_volume(unit, vol[4]); inputs are 0..3
 *       6  device status      cdrom_device_status(unit) (MSCDEX bit layout,
 *                             CDDS_* below)
 *       7  sector size        2048 cooked / 2352 raw
 *       8  volume size        cdrom_info(): info.sectors
 *       9  media changed      cdrom_media_changed(unit, &gen): 1 not changed,
 *                             0xFF changed (keep gen per DOS drive), 0 unknown
 *      10  audio disk info    cdrom_toc(): first, last, leadout (as MSF)
 *      11  audio track info   cdrom_toc(): t[i].start (MSF) and control << 4
 *      12  audio Q-channel    cdrom_status(): track, index, track_pos (MSF),
 *                             position (MSF); MSCDEX wants TNO/INDEX in BCD
 *      13  sub-channel info   not supported (fail with "unknown command")
 *      14  UPC code           cdrom_upc(unit, out): 13 digits, or failure
 *      15  audio status       cdrom_status(): paused bit, play_from, play_to
 *     IOCTL output (12):
 *       0  eject              cdrom_eject(unit)
 *       1  lock/unlock door   cdrom_lock(unit, lock)
 *       2  reset              cdrom_reset(unit)
 *       3  audio channel ctl  cdrom_set_volume(unit, vol[4])
 *       5  close tray         cdrom_load(unit)
 *     128 READ LONG           cdrom_read (cooked) / cdrom_read_raw (raw
 *                             mode 1: 2352-byte sectors); interleave ignored
 *     130 READ LONG PREFETCH  nothing to do (or a read into a scratch buffer)
 *     131 SEEK                cdrom_seek(unit, lba)
 *     132 PLAY AUDIO          cdrom_play(unit, start, start + count)
 *     133 STOP AUDIO          cdrom_pause(unit) if playing, else cdrom_stop
 *                             (MSCDEX: stop pauses, a second stop resets)
 *     136 RESUME AUDIO        cdrom_resume(unit)
 *   Status word: set "busy" (bit 9) while cdrom_status().mode == CDS_PLAYING;
 *   errors map -ERROR_NOT_READY -> 2 (drive not ready), -ERROR_MEDIA_CHANGED
 *   -> 15 (invalid disk change), -ERROR_READ_FAULT -> 11, -ERROR_SECTOR_NOT_FOUND
 *   -> 8, -ERROR_INVALID_FUNCTION -> 3 (unknown command).
 */
#ifndef INF_CDROM_H
#define INF_CDROM_H
#include "types.h"

#define ERROR_SECTOR_NOT_FOUND 27
#define ERROR_WRONG_DISK       34
#define ERROR_MEDIA_CHANGED    1110
#define ERROR_NO_MEDIA_IN_DRIVE 1112

#define CD_SECTOR      2048u        /* cooked user data */
#define CD_RAW_SECTOR  2352u        /* raw sector / one CD-DA frame (588 stereo 16-bit samples) */
#define CD_FPS         75u          /* frames (sectors) a second */
#define CD_MSF_OFFSET  150u         /* LBA 0 = 00:02:00 */

static inline u32 cd_msf_to_lba(u32 m, u32 s, u32 f) { return (m * 60 + s) * CD_FPS + f - CD_MSF_OFFSET; }
static inline void cd_lba_to_msf(u32 lba, u8 *m, u8 *s, u8 *f)
{
    u32 a = lba + CD_MSF_OFFSET;
    *m = a / (60 * CD_FPS);
    *s = (a / CD_FPS) % 60;
    *f = a % CD_FPS;
}

struct cd_track {
    u8 number;                  /* 1..99 */
    u8 control;                 /* Q sub-channel control nibble; bit 2 = data */
    u8 is_data;
    u8 session;
    u32 start;                  /* LBA of index 1 */
    u32 length;                 /* frames up to the next track / lead-out */
};

struct cd_toc {
    u8 first, last;             /* track numbers */
    u8 ntracks;
    u8 sessions;
    u32 leadout;                /* LBA */
    u32 last_session_start;     /* LBA of the first track of the last session */
    struct cd_track t[99];      /* t[0] is track `first` */
};

enum { CD_NO_DISC = 0, CD_OPEN, CD_STOPPED, CD_PLAYING, CD_PAUSED };   /* same as CDS_* in infsys.h */

struct cd_status {
    int mode;                   /* CD_* */
    u32 position;               /* LBA heard now (playing/paused) or the stop / seek position */
    u32 track, index;           /* track containing position (0 if none), index 1 */
    u32 track_pos;              /* frames from the start of that track */
    u32 play_from, play_to;     /* last play request [from, to) */
    u32 media_gen;
    u32 flags;                  /* CDSF_* (infsys.h) */
    u32 plays_done;
    u16 vol_l, vol_r;           /* 0..65535 */
};

struct cd_info {
    char letter;
    bool is_virtual, media, door_open, locked;
    bool has_audio, has_fs, joliet, dae, rockridge;
    u32 media_gen;
    u32 sectors;                /* capacity */
    u32 serial;
    u32 disc_id;
    char model[41];
    char label[33];
    char upc[14];
    char image[260];
};

/* MSCDEX device status bits (IOCTL input 6) */
#define CDDS_DOOR_OPEN     0x0001
#define CDDS_DOOR_UNLOCKED 0x0002
#define CDDS_COOKED_RAW    0x0004
#define CDDS_READ_WRITE    0x0008   /* never set */
#define CDDS_DATA_AUDIO    0x0010
#define CDDS_PREFETCH      0x0080
#define CDDS_AUDIO_CHANNEL 0x0100
#define CDDS_HSG_REDBOOK   0x0200
#define CDDS_NO_DISC       0x0800

int cdrom_units(void);
int cdrom_unit_of_letter(char letter);          /* -ERROR_INVALID_DRIVE if not a CD letter */
char cdrom_letter(int unit);                    /* 0 if no such unit (0..CD_MAX_UNITS-1) */
#define CD_MAX_UNITS 8
int cdrom_info(int unit, struct cd_info *out);
int cdrom_media_changed(int unit, u32 *gen);    /* 1 unchanged since *gen, 0xFF changed (*gen updated) */
u32 cdrom_device_status(int unit);              /* CDDS_* */

int cdrom_read(int unit, u32 lba, u32 count, void *buf);       /* cooked, 2048 bytes a sector */
int cdrom_read_raw(int unit, u32 lba, u32 count, void *buf);   /* raw, 2352 bytes a sector (audio or data) */
int cdrom_read_vtoc(int unit, u32 index, void *buf2048, u8 *type); /* volume descriptor `index` */
int cdrom_dirent(int unit, const char *path, void *rec, u32 size); /* raw primary-tree ISO record */
int cdrom_toc(int unit, struct cd_toc *out);
int cdrom_upc(int unit, char out[14]);

int cdrom_play(int unit, u32 from, u32 to);     /* [from, to) in LBAs, clipped to the audio */
int cdrom_stop(int unit);
int cdrom_pause(int unit);
int cdrom_resume(int unit);
int cdrom_seek(int unit, u32 lba);
int cdrom_status(int unit, struct cd_status *out);
int cdrom_set_volume(int unit, const u8 vol[4]); /* MSCDEX style 0..255: [0] left, [1] right */
int cdrom_get_volume(int unit, u8 vol[4]);

int cdrom_eject(int unit);
int cdrom_load(int unit);
int cdrom_lock(int unit, bool lock);
int cdrom_reset(int unit);

/* driver side: an ATAPI drive or a virtual one supplies one packet function.
 * It executes a 12-byte MMC command block; returns 0 when the command
 * completed, 1 on CHECK CONDITION (the class driver then sends REQUEST SENSE),
 * negative on a transport failure (timeout; the transport has reset the
 * device). *xfer = bytes transferred to buf. */
typedef int (*cd_packet_fn)(void *h, const u8 cdb[12], void *buf, u32 len, u32 *xfer, u32 timeout_ms);
int cdrom_register(const char *model, int devid, bool is_virtual, cd_packet_fn fn, void *h);
void cdrom_start(void);                         /* after fs_init: letters, first scan, poll thread */

/* virtual drives (vcd.c) */
int vcd_mount(const char *path, char letter);   /* -> letter */
int vcd_unmount(char letter);

#endif
