/*
 * MSCDEX 2.23 for the DOS machines: the CD-ROM extensions API (INT 2Fh
 * AH=15h) and a CD-ROM device driver ("MSCD001") that programs may also
 * call directly through its strategy and interrupt entry points.
 *
 * DOS file access to a CD letter needs nothing here: the VFS mounts the
 * disc's ISO 9660 / Joliet file system on that letter and INT 21h reaches it
 * like any other drive. This file is what CD-aware programs ask for on top:
 * drive enumeration, raw sector reads, the volume descriptors, directory
 * records, and CD audio (play / stop / resume, track table, Q channel,
 * volume), all mapped onto the kernel CD-ROM interface (cdrom.h, which also
 * documents the mapping function by function).
 *
 * MSCDEX numbers the drives it reports 0..n-1 in unit order; subunit k of
 * the driver is the k-th existing unit. Drives that appear later (a virtual
 * CD mounted while the program runs) are picked up on the next call.
 */
#include "vm.h"
#include "cdrom.h"

#define CD_BATCH 16                 /* sectors per kernel bounce buffer */

/* ------------------------------------------------------------------ helpers */
static int cd_list(int *units)
{
    int n = 0;
    for (int u = 0; u < CD_MAX_UNITS; u++)
        if (cdrom_letter(u))
            units[n++] = u;
    return n;
}

static int unit_of_drive(u16 drive)
{
    if (drive >= 26)
        return -1;
    int u = cdrom_unit_of_letter((char)('A' + drive));
    return u >= 0 && u < CD_MAX_UNITS ? u : -1;
}

static int unit_of_subunit(u8 sub)
{
    int list[CD_MAX_UNITS];
    int n = cd_list(list);
    return sub < n ? list[sub] : -1;
}

/* the driver's device header: next, attributes, strategy, interrupt, name,
 * reserved, drive letter, unit count */
static void write_header(struct vm *vm)
{
    int list[CD_MAX_UNITS];
    u32 l = LIN(EMM_SEG, CDDEV_OFF);
    vm_wr32(vm, l, 0xFFFFFFFF);
    vm_wr16(vm, l + 4, 0xC800);     /* character device, IOCTL, open/close/removable */
    vm_wr16(vm, l + 6, CDDEV_STRAT);
    vm_wr16(vm, l + 8, CDDEV_INTR);
    vm_write(vm, l + 10, "MSCD001 ", 8);
    vm_wr16(vm, l + 0x12, 0);
    int n = cd_list(list);
    vm_wr8(vm, l + 0x14, n ? (u8)(cdrom_letter(list[0]) - 'A' + 1) : 0);
    vm_wr8(vm, l + 0x15, (u8)n);
}

u32 mscdex_init(struct vm *vm)
{
    static const u8 entry[4] = { 0x63, 0xFF, 0xCB, 0x90 };  /* trap, RETF */
    vm_write(vm, LIN(EMM_SEG, CDDEV_STRAT), entry, 4);
    vm_write(vm, LIN(EMM_SEG, CDDEV_INTR), entry, 4);
    write_header(vm);
    memset(&vm->cd, 0, sizeof vm->cd);
    for (int u = 0; u < CD_MAX_UNITS; u++)
        vm->cd.vd_pref[u] = 0x0100;
    return ((u32)EMM_SEG << 16) | CDDEV_OFF;
}

static u32 far_lin(u32 farptr) { return LIN(farptr >> 16, farptr & 0xFFFF); }

static u32 redbook(u32 lba)
{
    u8 m, s, f;
    cd_lba_to_msf(lba, &m, &s, &f);
    return (u32)f | ((u32)s << 8) | ((u32)m << 16);
}

static u32 from_addr(u8 mode, u32 v)
{
    if (mode != 1)
        return v;
    u32 lba = cd_msf_to_lba((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    return (s32)lba < 0 ? 0 : lba;
}

static u8 bcd(u32 v) { return (u8)(((v / 10) % 10) << 4 | (v % 10)); }

/* kernel error -> device driver status error code */
static u16 drv_err(int e)
{
    switch (-e) {
    case ERROR_NOT_READY:
    case ERROR_NO_MEDIA_IN_DRIVE: return 2;
    case ERROR_MEDIA_CHANGED: return 15;
    case ERROR_READ_FAULT: return 11;
    case ERROR_SECTOR_NOT_FOUND: return 8;
    case ERROR_INVALID_FUNCTION: return 3;
    case ERROR_INVALID_DRIVE: return 1;
    default: return 12;
    }
}

/* kernel error -> INT 2Fh error in AX */
static u16 api_err(int e)
{
    switch (-e) {
    case ERROR_INVALID_DRIVE: return 15;
    case ERROR_FILE_NOT_FOUND: return 2;
    case ERROR_PATH_NOT_FOUND: return 3;
    default: return 21;             /* not ready */
    }
}

/* first-time media check for this VM seeds the generation, so a program
 * starting with a disc in the drive sees it as unchanged */
static void seed_gen(struct vm *vm, int unit)
{
    if (vm->cd.seen[unit])
        return;
    struct cd_info inf;
    if (cdrom_info(unit, &inf) == 0)
        vm->cd.gen[unit] = inf.media_gen;
    vm->cd.seen[unit] = true;
}

/* read `count` cooked or raw sectors to guest memory; one retry after a
 * media change (the unit has rescanned by then) */
static int read_sectors(struct vm *vm, int unit, u32 lba, u32 count, u32 dst, bool raw)
{
    u32 ss = raw ? CD_RAW_SECTOR : CD_SECTOR;
    u8 *buf = kmalloc(CD_BATCH * CD_RAW_SECTOR);
    if (!buf)
        return -ERROR_NOT_READY;
    int rc = 0;
    while (count) {
        u32 k = count < CD_BATCH ? count : CD_BATCH;
        rc = raw ? cdrom_read_raw(unit, lba, k, buf) : cdrom_read(unit, lba, k, buf);
        if (rc == -ERROR_MEDIA_CHANGED)
            rc = raw ? cdrom_read_raw(unit, lba, k, buf) : cdrom_read(unit, lba, k, buf);
        if (rc < 0)
            break;
        vm_write(vm, dst, buf, k * ss);
        dst += k * ss;
        lba += k;
        count -= k;
        rc = 0;
    }
    kfree(buf);
    return rc;
}

/* ------------------------------------------------------------------ device requests */
static u16 ioctl_input(struct vm *vm, int unit, u32 cb, u16 len)
{
    (void)len;
    u8 code = vm_rd8(vm, cb);
    struct cd_status st;
    struct cd_toc *toc;
    int rc;
    switch (code) {
    case 0:                         /* address of the device header */
        vm_wr32(vm, cb + 1, ((u32)EMM_SEG << 16) | CDDEV_OFF);
        return 0;
    case 1: {                       /* location of the head */
        u8 mode = vm_rd8(vm, cb + 1);
        if ((rc = cdrom_status(unit, &st)) < 0)
            return 0x8000 | drv_err(rc);
        vm_wr32(vm, cb + 2, mode == 1 ? redbook(st.position) : st.position);
        return 0;
    }
    case 4: {                       /* audio channel info */
        u8 vol[4];
        if ((rc = cdrom_get_volume(unit, vol)) < 0)
            return 0x8000 | drv_err(rc);
        for (int i = 0; i < 4; i++) {
            vm_wr8(vm, cb + 1 + i * 2, (u8)i);
            vm_wr8(vm, cb + 2 + i * 2, vol[i]);
        }
        return 0;
    }
    case 5:                         /* drive bytes: none */
        vm_wr8(vm, cb + 1, 0);
        return 0;
    case 6:                         /* device status */
        vm_wr32(vm, cb + 1, cdrom_device_status(unit));
        return 0;
    case 7:                         /* sector size */
        vm_wr16(vm, cb + 2, vm_rd8(vm, cb + 1) == 1 ? CD_RAW_SECTOR : CD_SECTOR);
        return 0;
    case 8: {                       /* volume size */
        struct cd_info inf;
        if ((rc = cdrom_info(unit, &inf)) < 0)
            return 0x8000 | drv_err(rc);
        if (!inf.media)
            return 0x8002;
        vm_wr32(vm, cb + 1, inf.sectors);
        return 0;
    }
    case 9:                         /* media changed: 1 no, 0FFh yes */
        seed_gen(vm, unit);
        rc = cdrom_media_changed(unit, &vm->cd.gen[unit]);
        vm_wr8(vm, cb + 1, rc == 1 ? 1 : rc == 0xFF ? 0xFF : 0);
        return 0;
    case 10:                        /* audio disk info */
    case 11:                        /* audio track info */
        toc = kmalloc(sizeof *toc);
        if (!toc)
            return 0x800C;
        rc = cdrom_toc(unit, toc);
        if (rc < 0) {
            kfree(toc);
            return 0x8000 | drv_err(rc);
        }
        if (code == 10) {
            vm_wr8(vm, cb + 1, toc->first);
            vm_wr8(vm, cb + 2, toc->last);
            vm_wr32(vm, cb + 3, redbook(toc->leadout));
        } else {
            u8 tno = vm_rd8(vm, cb + 1);
            int i = tno - toc->first;
            if (tno < toc->first || tno > toc->last || i >= toc->ntracks) {
                kfree(toc);
                return 0x8008;
            }
            vm_wr32(vm, cb + 2, redbook(toc->t[i].start));
            vm_wr8(vm, cb + 6, (u8)(toc->t[i].control << 4 | 1));
        }
        kfree(toc);
        return 0;
    case 12: {                      /* audio Q-channel info */
        if ((rc = cdrom_status(unit, &st)) < 0)
            return 0x8000 | drv_err(rc);
        u8 ctl = 0x01;
        toc = kmalloc(sizeof *toc);
        if (toc && st.track && cdrom_toc(unit, toc) == 0 && st.track >= toc->first &&
            st.track - toc->first < toc->ntracks)
            ctl = (u8)(toc->t[st.track - toc->first].control << 4 | 1);
        if (toc)
            kfree(toc);
        u8 m, s, f;
        u8 q[11];
        q[0] = ctl;
        q[1] = bcd(st.track);
        q[2] = bcd(st.index ? st.index : 1);
        /* running time within the track, then on the disc (binary) */
        u32 tp = st.track_pos;
        q[3] = (u8)(tp / (60 * CD_FPS));
        q[4] = (u8)((tp / CD_FPS) % 60);
        q[5] = (u8)(tp % CD_FPS);
        q[6] = 0;
        cd_lba_to_msf(st.position, &m, &s, &f);
        q[7] = m;
        q[8] = s;
        q[9] = f;
        vm_write(vm, cb + 1, q, 10);
        return 0;
    }
    case 14: {                      /* UPC / EAN catalogue number */
        char upc[14];
        u8 out[10];
        memset(out, 0, sizeof out);
        if (cdrom_upc(unit, upc) >= 0) {
            out[0] = 0x02;
            for (int i = 0; i < 13; i++) {
                u8 d = (u8)(upc[i] >= '0' && upc[i] <= '9' ? upc[i] - '0' : 0);
                out[1 + i / 2] |= i & 1 ? d : (u8)(d << 4);
            }
        }
        vm_write(vm, cb + 1, out, 10);
        return 0;
    }
    case 15:                        /* audio status */
        if ((rc = cdrom_status(unit, &st)) < 0)
            return 0x8000 | drv_err(rc);
        vm_wr16(vm, cb + 1, st.mode == CD_PAUSED ? 1 : 0);
        vm_wr32(vm, cb + 3, redbook(st.play_from));
        vm_wr32(vm, cb + 7, redbook(st.play_to));
        return 0;
    default:                        /* 2 reserved, 3 error statistics, 13 sub-channel */
        return 0x8003;
    }
}

static u16 ioctl_output(struct vm *vm, int unit, u32 cb)
{
    u8 code = vm_rd8(vm, cb);
    int rc = 0;
    switch (code) {
    case 0: rc = cdrom_eject(unit); break;
    case 1: rc = cdrom_lock(unit, vm_rd8(vm, cb + 1) != 0); break;
    case 2: rc = cdrom_reset(unit); vm->cd.stop_paused[unit] = false; break;
    case 3: {
        u8 vol[4];
        for (int i = 0; i < 4; i++)
            vol[i] = vm_rd8(vm, cb + 2 + i * 2);
        rc = cdrom_set_volume(unit, vol);
        break;
    }
    case 4: break;                  /* device control string: nothing to send */
    case 5: rc = cdrom_load(unit); break;
    default: return 0x8003;
    }
    return rc < 0 ? 0x8000 | drv_err(rc) : 0;
}

/* run the request at `req` for `unit`; returns the status word (done set) */
static u16 request(struct vm *vm, u32 req, int unit)
{
    u8 cmd = vm_rd8(vm, req + 2);
    u16 st = 0;
    int rc;
    if (unit < 0) {
        st = 0x8001;
        goto out;
    }
    seed_gen(vm, unit);
    switch (cmd) {
    case 0:                         /* init */
        break;
    case 3:                         /* IOCTL input */
        st = ioctl_input(vm, unit, far_lin(vm_rd32(vm, req + 0x0E)), vm_rd16(vm, req + 0x12));
        break;
    case 12:                        /* IOCTL output */
        st = ioctl_output(vm, unit, far_lin(vm_rd32(vm, req + 0x0E)));
        break;
    case 7:                         /* input flush */
    case 11:                        /* output flush */
    case 13:                        /* device open */
    case 14:                        /* device close */
        break;
    case 128:                       /* READ LONG */
    case 130: {                     /* READ LONG PREFETCH */
        u8 mode = vm_rd8(vm, req + 0x0D);
        u32 dst = far_lin(vm_rd32(vm, req + 0x0E));
        u16 n = vm_rd16(vm, req + 0x12);
        u32 lba = from_addr(mode, vm_rd32(vm, req + 0x14));
        bool raw = vm_rd8(vm, req + 0x18) == 1;
        if (cmd == 130)
            rc = cdrom_seek(unit, lba);
        else
            rc = n ? read_sectors(vm, unit, lba, n, dst, raw) : 0;
        if (rc < 0)
            st = 0x8000 | drv_err(rc);
        break;
    }
    case 131:                       /* SEEK */
        rc = cdrom_seek(unit, from_addr(vm_rd8(vm, req + 0x0D), vm_rd32(vm, req + 0x14)));
        if (rc < 0)
            st = 0x8000 | drv_err(rc);
        break;
    case 132: {                     /* PLAY AUDIO: start, sector count */
        u32 from = from_addr(vm_rd8(vm, req + 0x0D), vm_rd32(vm, req + 0x0E));
        u32 count = vm_rd32(vm, req + 0x12);
        rc = cdrom_play(unit, from, from + count);
        vm->cd.stop_paused[unit] = false;
        if (rc < 0)
            st = 0x8000 | drv_err(rc);
        break;
    }
    case 133: {                     /* STOP AUDIO: pause, a second stop resets */
        struct cd_status cs;
        rc = cdrom_status(unit, &cs);
        if (rc >= 0 && cs.mode == CD_PLAYING) {
            rc = cdrom_pause(unit);
            vm->cd.stop_paused[unit] = true;
        } else if (rc >= 0) {
            rc = cdrom_stop(unit);
            vm->cd.stop_paused[unit] = false;
        }
        if (rc < 0)
            st = 0x8000 | drv_err(rc);
        break;
    }
    case 136: {                     /* RESUME AUDIO */
        struct cd_status cs;
        rc = cdrom_status(unit, &cs);
        if (rc >= 0 && cs.mode != CD_PAUSED)
            st = 0x800C;            /* nothing paused: general failure, as MSCDEX */
        else if (rc >= 0)
            rc = cdrom_resume(unit);
        if (rc < 0)
            st = 0x8000 | drv_err(rc);
        vm->cd.stop_paused[unit] = false;
        break;
    }
    default:                        /* WRITE LONG and anything unknown */
        st = 0x8003;
        break;
    }
    if (unit >= 0) {
        struct cd_status cs;
        if (cdrom_status(unit, &cs) >= 0 && cs.mode == CD_PLAYING)
            st |= 0x0200;           /* busy while audio plays */
    }
out:
    st |= 0x0100;                   /* done */
    vm_wr16(vm, req + 3, st);
    return st;
}

void mscdex_driver(struct vm *vm, struct regs *r, int id)
{
    if (id == SV_CD_STRAT) {
        vm->cd.req = LIN(ES(r), BX(r));
        return;
    }
    u32 req = vm->cd.req;
    if (!req)
        return;
    request(vm, req, unit_of_subunit(vm_rd8(vm, req + 1)));
}

/* ------------------------------------------------------------------ INT 2Fh AH=15h */
static bool fail(struct regs *r, u16 err)
{
    SET_AX(r, err);
    set_cf(r, true);
    return true;
}

static bool ok(struct regs *r)
{
    set_cf(r, false);
    return true;
}

/* copyright / abstract / bibliographic file name from the primary descriptor */
static bool vtoc_name(struct vm *vm, struct regs *r, int unit, u32 off)
{
    u8 *vd = kmalloc(CD_SECTOR);
    if (!vd)
        return fail(r, 21);
    u8 type = 0;
    int rc = cdrom_read_vtoc(unit, 0, vd, &type);
    if (rc < 0) {
        kfree(vd);
        return fail(r, api_err(rc));
    }
    char name[38];
    memcpy(name, vd + off, 37);
    kfree(vd);
    int n = 37;
    while (n > 0 && (name[n - 1] == ' ' || !name[n - 1]))
        n--;
    name[n] = 0;
    vm_write(vm, LIN(ES(r), BX(r)), name, (u32)n + 1);
    return ok(r);
}

/* 150Fh with CH bit 0: the record in MSCDEX's fixed structure */
static void dirent_struct(struct vm *vm, u32 dst, const u8 *rec, int len)
{
    u8 out[0x120];
    memset(out, 0, sizeof out);
    out[0] = rec[1];                                /* XAR length */
    memcpy(out + 1, rec + 2, 4);                    /* extent */
    out[5] = 0x00; out[6] = 0x08;                   /* logical block size 2048 */
    memcpy(out + 7, rec + 10, 4);                   /* data length */
    memcpy(out + 11, rec + 18, 7);                  /* recording time */
    out[18] = rec[25];                              /* flags */
    out[19] = rec[26];                              /* interleave size */
    out[20] = rec[27];                              /* interleave skip */
    memcpy(out + 21, rec + 28, 2);                  /* volume sequence number */
    int nl = rec[32];
    int vers = 1;
    int keep = nl;
    for (int i = 0; i < nl; i++)
        if (rec[33 + i] == ';') {
            keep = i;
            vers = 0;
            for (int j = i + 1; j < nl; j++)
                vers = vers * 10 + (rec[33 + j] - '0');
            break;
        }
    if (keep > 37)
        keep = 37;
    out[23] = (u8)keep;
    memcpy(out + 24, rec + 33, keep);
    out[62] = (u8)vers;
    out[63] = (u8)(vers >> 8);
    int su = 33 + nl + ((nl & 1) ? 0 : 1);
    int sul = len > su ? len - su : 0;
    if (sul > 220)
        sul = 220;
    out[64] = (u8)sul;
    memcpy(out + 65, rec + su, sul);
    vm_write(vm, dst, out, 65 + 220);
}

bool vm_mscdex(struct vm *vm, struct regs *r)
{
    int list[CD_MAX_UNITS];
    int unit;
    switch (AX(r)) {
    case 0x1500: {                  /* installation check */
        int n = cd_list(list);
        SET_BX(r, n);
        if (n)
            SET_CX(r, cdrom_letter(list[0]) - 'A');
        write_header(vm);
        return true;
    }
    case 0x1501: {                  /* drive device list */
        int n = cd_list(list);
        u32 l = LIN(ES(r), BX(r));
        for (int i = 0; i < n; i++) {
            vm_wr8(vm, l + i * 5, (u8)i);
            vm_wr32(vm, l + i * 5 + 1, ((u32)EMM_SEG << 16) | CDDEV_OFF);
        }
        return ok(r);
    }
    case 0x1502:
    case 0x1503:
    case 0x1504:
        if ((unit = unit_of_drive(CX(r))) < 0)
            return fail(r, 15);
        return vtoc_name(vm, r, unit, 702 + (AX(r) - 0x1502) * 37);
    case 0x1505: {                  /* read volume descriptor DX */
        if ((unit = unit_of_drive(CX(r))) < 0)
            return fail(r, 15);
        u8 *vd = kmalloc(CD_SECTOR);
        if (!vd)
            return fail(r, 21);
        u8 type = 0;
        int rc = cdrom_read_vtoc(unit, DX(r), vd, &type);
        if (rc >= 0)
            vm_write(vm, LIN(ES(r), BX(r)), vd, CD_SECTOR);
        kfree(vd);
        if (rc < 0)
            return fail(r, api_err(rc));
        SET_AX(r, type == 1 ? 1 : type == 0xFF ? 0xFF : 0);
        return ok(r);
    }
    case 0x1506:                    /* debugging on / off: no-ops */
    case 0x1507:
        return true;
    case 0x1508: {                  /* absolute sector read */
        if ((unit = unit_of_drive(CX(r))) < 0)
            return fail(r, 15);
        u32 lba = ((u32)SI(r) << 16) | DI(r);
        int rc = read_sectors(vm, unit, lba, DX(r), LIN(ES(r), BX(r)), false);
        return rc < 0 ? fail(r, api_err(rc)) : ok(r);
    }
    case 0x1509:                    /* absolute write: read-only media */
        return fail(r, unit_of_drive(CX(r)) < 0 ? 15 : 21);
    case 0x150A:
        return true;
    case 0x150B:                    /* drive check */
        SET_AX(r, unit_of_drive(CX(r)) >= 0 ? 0x5AD8 : 0);
        SET_BX(r, 0xADAD);
        return true;
    case 0x150C:                    /* version 2.23 */
        SET_BX(r, 0x0217);
        return true;
    case 0x150D: {                  /* drive letters */
        int n = cd_list(list);
        for (int i = 0; i < n; i++)
            vm_wr8(vm, LIN(ES(r), BX(r)) + i, (u8)(cdrom_letter(list[i]) - 'A'));
        return true;
    }
    case 0x150E:                    /* volume descriptor preference */
        if ((unit = unit_of_drive(CX(r))) < 0)
            return fail(r, 15);
        if (BX(r) == 0) {
            SET_DX(r, vm->cd.vd_pref[unit]);
            return ok(r);
        }
        if (BX(r) == 1 && (DX(r) >> 8) >= 1 && (DX(r) >> 8) <= 2) {
            vm->cd.vd_pref[unit] = DX(r);
            return ok(r);
        }
        return fail(r, 1);
    case 0x150F: {                  /* directory entry */
        if ((unit = unit_of_drive(CL(r))) < 0)
            return fail(r, 15);
        char path[260];
        u32 pl = LIN(ES(r), BX(r));
        int i = 0;
        for (; i < (int)sizeof path - 1; i++)
            if (!(path[i] = (char)vm_rd8(vm, pl + i)))
                break;
        path[i] = 0;
        u8 rec[256];
        int len = cdrom_dirent(unit, path, rec, 255);
        if (len < 0)
            return fail(r, api_err(len));
        u32 dst = LIN(SI(r), DI(r));
        if (CH(r) & 1)
            dirent_struct(vm, dst, rec, len);
        else
            vm_write(vm, dst, rec, (u32)len);
        SET_AX(r, 1);               /* ISO 9660 */
        return ok(r);
    }
    case 0x1510: {                  /* send device request */
        unit = unit_of_drive(CX(r));
        u32 req = LIN(ES(r), BX(r));
        if (unit < 0) {
            vm_wr16(vm, req + 3, 0x8101);
            return fail(r, 15);
        }
        int n = cd_list(list);
        for (int k = 0; k < n; k++)
            if (list[k] == unit)
                vm_wr8(vm, req + 1, (u8)k);
        request(vm, req, unit);
        return ok(r);
    }
    default:
        return false;
    }
}
