/*
 * Infinity 95 system call interface, shared by the kernel and the user-mode
 * system DLLs. A system call is `int 0x2E` with EAX = number and EDX -> the
 * argument array (the caller's stack); the result comes back in EAX.
 * Negative results are -Win32 error codes.
 */
#ifndef INFSYS_H
#define INFSYS_H

enum {
    SYS_NULL = 0,
    /* process and thread */
    SYS_EXIT_PROCESS,           /* code */
    SYS_EXIT_THREAD,            /* code */
    SYS_CREATE_PROCESS,         /* path, cmdline, flags, cwd, env, show, out[2]=pid,tid, out handles[2] */
    SYS_CREATE_THREAD,          /* entry, param, stack_size, suspended, out tid -> handle */
    SYS_TERMINATE_PROCESS,      /* handle, code */
    SYS_TERMINATE_THREAD,       /* handle, code */
    SYS_SUSPEND_THREAD,         /* handle -> previous count */
    SYS_RESUME_THREAD,          /* handle -> previous count */
    SYS_SLEEP,                  /* ms */
    SYS_YIELD,
    SYS_GET_EXIT_CODE,          /* handle, out code (259 = still active) */
    SYS_OPEN_PROCESS,           /* pid -> handle */
    SYS_OPEN_THREAD,            /* tid -> handle */
    SYS_SET_PRIORITY,           /* thread handle, priority */
    SYS_GET_PRIORITY,           /* thread handle */
    SYS_PROCESS_INFO,           /* index, out struct inf_procinfo -> 0 / -18 at end */
    SYS_REGISTER_RUNTIME,       /* exception dispatcher, thread start trampoline */
    SYS_CONTINUE,               /* CONTEXT* : restore and resume */
    SYS_REPORT_CRASH,           /* EXCEPTION_RECORD*, CONTEXT*, text buffer, size -> writes report */
    SYS_GET_THREAD_CONTEXT,     /* handle, CONTEXT* */
    SYS_SET_THREAD_CONTEXT,     /* handle, CONTEXT* */
    /* memory */
    SYS_VM_ALLOC = 40,          /* addr, size, type, prot -> base */
    SYS_VM_FREE,                /* addr, size, type */
    SYS_VM_PROTECT,             /* addr, size, prot, out old */
    SYS_VM_QUERY,               /* addr, MEMORY_BASIC_INFORMATION* */
    SYS_SHARED_ALLOC,           /* size -> base in the shared arena */
    SYS_SECTION_CREATE,         /* file handle or -1, size, prot, name -> handle */
    SYS_SECTION_OPEN,           /* name -> handle */
    SYS_SECTION_MAP,            /* handle, addr, offset, size, prot -> base */
    SYS_SECTION_UNMAP,          /* base */
    SYS_SECTION_FLUSH,          /* base */
    SYS_MEMORY_STATUS,          /* out struct inf_memstatus */
    SYS_READ_PROCESS_MEMORY,    /* handle, addr, buf, n */
    SYS_WRITE_PROCESS_MEMORY,   /* handle, addr, buf, n */
    /* files */
    SYS_FILE_OPEN = 60,         /* path, access(O_*), share, disposition, attrs -> handle */
    SYS_FILE_READ,              /* h, buf, n -> bytes */
    SYS_FILE_WRITE,             /* h, buf, n -> bytes */
    SYS_FILE_SEEK,              /* h, lo, hi, whence, out u64 */
    SYS_FILE_SIZE,              /* h, out u64 */
    SYS_FILE_SET_EOF,           /* h */
    SYS_FILE_FLUSH,             /* h */
    SYS_FILE_STAT,              /* h, out struct inf_stat */
    SYS_FILE_SET_TIMES,         /* h, cdate, ctime, adate, wdate, wtime */
    SYS_PATH_STAT,              /* path, out struct inf_stat */
    SYS_DELETE,                 /* path */
    SYS_RENAME,                 /* from, to */
    SYS_MKDIR,                  /* path */
    SYS_RMDIR,                  /* path */
    SYS_SET_ATTR,               /* path, attr */
    SYS_FIND_FIRST,             /* pattern, out struct inf_stat -> handle */
    SYS_FIND_NEXT,              /* handle, out struct inf_stat */
    SYS_DISK_FREE,              /* drive letter, out[3] total, free, bytes/cluster, names[36] (label 16, fstype 16,
                                   u32 serial: 0 = let kernel32 derive one), out char label[33] or 0,
                                   out u32[2] {max component length, FS_* flags} or 0 */
    SYS_DRIVES,                 /* -> bitmask */
    SYS_DRIVE_TYPE,             /* letter */
    SYS_NORMALIZE_PATH,         /* in, cwd, out[260] */
    SYS_SHORT_NAME,             /* path, out, n */
    SYS_LONG_NAME,              /* path, out, n */
    SYS_SYNC,
    SYS_FILE_TYPE,              /* h -> 1 disk, 2 char, 3 pipe */
    SYS_CREATE_PIPE,            /* out[2] read, write handles, size */
    SYS_PIPE_PEEK,              /* h -> bytes available */
    /* synchronisation */
    SYS_EVENT_CREATE = 100,     /* manual, initial, name -> handle */
    SYS_EVENT_SET,
    SYS_EVENT_RESET,
    SYS_EVENT_PULSE,
    SYS_MUTEX_CREATE,           /* owned, name */
    SYS_MUTEX_RELEASE,
    SYS_SEM_CREATE,             /* initial, max, name */
    SYS_SEM_RELEASE,            /* h, count, out prev */
    SYS_OBJECT_OPEN,            /* type, name -> handle */
    SYS_WAIT,                   /* handles*, n, all, timeout -> index; with a 7th argument of 1 the timeout
                                   is a time of the millisecond clock (SYS_TICKS) to wake at */
    SYS_CLOSE_HANDLE,
    SYS_DUP_HANDLE,             /* src process h, h, dst process h, out, access, options */
    SYS_TIMER_CREATE,           /* manual, name */
    SYS_TIMER_SET,              /* h, due ms (relative), period ms */
    SYS_TIMER_CANCEL,
    SYS_WAIT_ADDRESS,           /* futex-style: addr, expected, timeout */
    SYS_WAKE_ADDRESS,           /* addr, count */
    /* modules */
    SYS_LOAD_LIBRARY = 130,     /* name, out init list*, max -> base (and new modules to initialise) */
    SYS_FREE_LIBRARY,           /* base */
    SYS_GET_MODULE,             /* name or NULL (exe) -> base */
    SYS_MODULE_NAME,            /* base, out, n */
    SYS_MODULE_LIST,            /* index, out struct inf_modinfo */
    /* time and system */
    SYS_GET_TIME = 150,         /* out struct inf_time (local) */
    SYS_SET_TIME,               /* struct inf_time */
    SYS_TICKS,                  /* -> ms since boot (low), out u64 */
    SYS_PERF_COUNTER,           /* out u64 counter, out u64 frequency */
    SYS_DEBUG_PRINT,            /* channel, string */
    SYS_SYSTEM_INFO,            /* out struct inf_sysinfo */
    SYS_SHUTDOWN,               /* mode: 1 restart, 2 power off */
    SYS_DEVICE_INFO,            /* index, out struct device_info */
    SYS_LOG_READ,               /* channel, buf, n */
    SYS_IRQ_STATS,              /* out u32[16] counts, names buf */
    SYS_RANDOM,                 /* buf, n */
    SYS_GET_FONT,               /* which (0 8x16, 1 8x14, 2 8x8), buf, n -> bytes */
    SYS_USER_LOCK,              /* address of the USER/GDI lock word (owner tid) */
    SYS_SHELL_READY,            /* the shell announces itself (watchdog) */
    /* display and input */
    SYS_DISPLAY_INFO = 170,     /* -> address of struct dispinfo (shared) */
    SYS_DISPLAY_SET_MODE,       /* w, h */
    SYS_DISPLAY_MODES,          /* out u32[], max */
    SYS_DISPLAY_KICK,           /* compositor refresh */
    SYS_INPUT_READ,             /* out events, max, timeout -> count */
    SYS_CURSOR_POS,             /* x, y  (set) */
    SYS_KEY_STATE,              /* out u8[256] */
    SYS_SAS_WAIT,               /* timeout -> 0 when Ctrl+Alt+Del was pressed */
    SYS_BEEP,                   /* freq, ms */
    SYS_KSTATS = 180,           /* out struct inf_kstats (caller sets .size): kernel resource counters */
    SYS_TIMER_STALLS,           /* in/out struct inf_stalls (caller sets .size and the window) */
    /* registry (kernel/registry). Every hkey argument accepts the predefined
     * keys 0x80000000 (HKEY_CLASSES_ROOT) .. 0x80000006 (HKEY_DYN_DATA) as
     * well as handles returned by SYS_REG_OPEN; names are ANSI, compared
     * without regard to case; a NULL or empty value name is the default value.
     * Results are 0 or -Win32 error. */
    SYS_REG_OPEN = 190,         /* parent hkey, subkey (NULL/"" = parent itself), flags (INF_REG_CREATE,
                                   INF_REG_VOLATILE), out u32 hkey, out u32 disposition (1 created, 2 opened), access */
    SYS_REG_CLOSE,              /* hkey (predefined keys: no-op) */
    SYS_REG_QUERY,              /* hkey, name, out u32 type, buf (NULL: size only), in/out u32 size
                                   -> -ERROR_MORE_DATA with the required size in *size */
    SYS_REG_SET,                /* hkey, name, type, data, size */
    SYS_REG_DELETE_VALUE,       /* hkey, name */
    SYS_REG_DELETE_KEY,         /* hkey, subkey: removes the whole subtree ("" = the key hkey names) */
    SYS_REG_ENUM_KEY,           /* hkey, index, out name, n (chars incl. NUL), out u32 name length,
                                   out u64 last write (FILETIME) -> -ERROR_NO_MORE_ITEMS at the end */
    SYS_REG_ENUM_VALUE,         /* hkey, index, out name, in/out u32 name chars (in: buffer incl. NUL,
                                   out: length), out u32 type, data, in/out u32 size */
    SYS_REG_FLUSH,              /* hkey (ignored): write every changed hive now */
    SYS_REG_INFO,               /* hkey, out struct inf_reginfo */
    SYS_REG_NOTIFY,             /* hkey, event handle, watch subtree, filter (REG_NOTIFY_CHANGE_*):
                                   the event is set once on the next matching change or when hkey closes */
    SYS_REG_SAVE,               /* hkey, full file path: the subtree to a hive file (fails if it exists) */
    SYS_REG_LOAD,               /* HKLM or HKU, subkey, full file path: mount a hive file as a subkey */
    SYS_REG_UNLOAD,             /* HKLM or HKU, subkey: write back and unmount */
    SYS_REG_RESTORE,            /* hkey, full file path, flags: replace the key's contents with the file's */
    SYS_REG_REPLACE,            /* hkey, subkey, new file, old file: back up the key to old, restore from new */
    SYS_REG_KEY_NAME,           /* hkey, out buf, n -> length of "HKEY_LOCAL_MACHINE\..." */
    /* sound: a stream is a handle (closed with SYS_WAVE_CLOSE or SYS_CLOSE_HANDLE) */
    SYS_WAVE_OPEN = 210,        /* rate (4000-48000), channels (1-2), bits (8/16) -> stream handle */
    SYS_WAVE_WRITE,             /* stream, buf, bytes, timeout -> bytes accepted. Blocks while the ring is
                                   full: timeout 0 = up to 5 s, n = up to n ms, 0xFFFFFFFE = never block */
    SYS_WAVE_CLOSE,             /* stream */
    SYS_WAVE_STATUS,            /* stream, out u32[], words (2..5): played bytes (low), queued (written but
                                   not yet heard), played bytes (high), ring size, bytes not yet taken by
                                   the mixer (what a low-latency writer keeps topped up) */
    SYS_WAVE_RESET,             /* stream, mode: 0 drop queued data, 1 pause, 2 resume */
    SYS_OPL_WRITE,              /* reg (0-0x1FF, bank 1 = 0x100+), value; reg 0xFFFFFFFF -> status byte.
                                   The AdLib/OPL3 register file shared with the DOS machines */
    SYS_MIDI_SHORT,             /* packed short message (status | d1 << 8 | d2 << 16), GM on the FM synth;
                                   0xFF = reset, 0xF4 = master volume (14 bits in d1 | d2 << 7) */
    SYS_SOUND_INFO,             /* out u32[], words (4..6, default 4): SNDINFO_* flags, output rate, master
                                   volume (l | r << 16), DSP version (major << 8 | minor), output frames heard
                                   since the card started, output underruns */
    SYS_WAVE_VOLUME,            /* stream, left, right (0-65535); stream 0 = master volume of the mix */
    /* networking. Sockets are handles (closed by CloseHandle or process exit).
     * Addresses are struct sockaddr_in (16 bytes); IP addresses and ports
     * are in network byte order everywhere in this section. Errors come
     * back as -WSAExxx (10000+) or -WSAHOST_NOT_FOUND etc. (11001+). */
    SYS_SOCKET = 230,           /* af, type, proto -> handle */
    SYS_BIND,                   /* s, sockaddr*, len */
    SYS_CONNECT,                /* s, sockaddr*, len (non-blocking: -WSAEWOULDBLOCK, then select) */
    SYS_LISTEN,                 /* s, backlog */
    SYS_ACCEPT,                 /* s, out sockaddr* or 0, in/out int *len or 0 -> new handle */
    SYS_SEND,                   /* s, buf, n, flags -> bytes */
    SYS_RECV,                   /* s, buf, n, flags -> bytes, 0 = orderly close */
    SYS_SENDTO,                 /* s, buf, n, flags, sockaddr*, len -> bytes */
    SYS_RECVFROM,               /* s, buf, n, flags, out sockaddr* or 0, in/out int *len or 0 */
    SYS_SHUTDOWN_SOCK,          /* s, how (0 receive, 1 send, 2 both) */
    SYS_SOCK_OPT,               /* s, set, level, opt, val*, in/out int *len (Winsock 2 option numbers) */
    SYS_SOCK_NAME,              /* s, peer, out sockaddr*, in/out int *len */
    SYS_SELECT,                 /* n, u32 *handles, u32 *events in/out (INF_SEL_*), timeout ms (-1 infinite) -> ready */
    SYS_RESOLVE,                /* name, out u32 addr[], max, out char cname[256] or 0 -> count */
    SYS_PING,                   /* ip, seq, timeout ms, out struct inf_pingreply*, payload bytes, ttl (0 = 128)
                                   -> 0 when an ICMP answer came (echo reply or error), -ERROR_TIMEOUT */
    SYS_NET_INFO,               /* out struct inf_netinfo, size of the caller's struct */
    SYS_SOCK_IOCTL,             /* s, cmd (FIONBIO, FIONREAD, SIOCATMARK), u32 *arg in/out */
    SYS_SOCK_EVENTSELECT,       /* s, event handle (0 = none), FD_* mask (non-zero makes it non-blocking) */
    SYS_SOCK_ENUM_EVENTS,       /* s, event handle to reset or 0, out struct inf_netevents* */
    SYS_SOCK_CLOSE,             /* s: closesocket (honours SO_LINGER) */
    SYS_RESOLVE_ADDR,           /* ip, out char name[], n -> length (reverse lookup) */
    SYS_NET_WAIT_READY,         /* timeout ms -> 0 once the adapter has an address */
    /* DOS virtual machines (see struct vm_shared below) */
    SYS_VM_CREATE = 260,        /* program, args (DOS command tail), cwd or 0, flags VMF_* -> vm handle
                                   (waitable: signalled when the program exits) */
    SYS_VM_INFO,                /* vm -> address of struct vm_shared, mapped read-only in the caller */
    SYS_VM_KEY,                 /* vm, set-1 scancode (make code), flags VMK_* */
    SYS_VM_MOUSE,               /* vm, x, y, buttons (MB_*), flags VMM_* */
    SYS_VM_CONTROL,             /* vm, cmd VMC_*, arg, arg2 */
    SYS_VM_STATE,               /* vm, out u32 exit code or 0 -> VM_STATE_* */
    /* consoles (see the console section below) */
    SYS_CONSOLE_ALLOC = 280,    /* flags: 0 query, 1 create (AllocConsole), 2 create headless -> console id */
    SYS_CONSOLE_WRITE,          /* handle, buf, n -> written (processed per output mode) */
    SYS_CONSOLE_READ,           /* handle, buf, n -> bytes (cooked or raw per input mode) */
    SYS_CONSOLE_CTL,            /* op, args... (CON_*) */
    /* CD-ROM drives (kernel/drivers/cdrom.c). A unit is 0..n-1 (SYS_CD_INFO enumerates them);
     * every call taking a unit also accepts a drive letter 'A'..'Z'. Addresses are LBAs:
     * frame 0 is MSF 00:02:00, 75 frames a second. Results are 0 / counts or -Win32 errors
     * (-ERROR_NOT_READY with no disc in the drive). */
    SYS_CD_INFO = 300,          /* unit, out struct inf_cdinfo (caller sets .size) -> 0,
                                   -ERROR_NO_MORE_ITEMS past the last unit */
    SYS_CD_TOC,                 /* unit, out struct inf_cdtrack[], max -> tracks on the disc */
    SYS_CD_STATUS,              /* unit, out struct inf_cdstatus */
    SYS_CD_CONTROL,             /* unit, op (CDC_*), arg1, arg2 */
    SYS_CD_READ,                /* unit, lba, count (1..32), buf, raw (0: 2048-byte user data,
                                   1: 2352-byte raw sectors, audio or data) -> sectors read */
    SYS_CD_MOUNT,               /* image path (.iso, or .cue with its .bin files), letter (0 = first
                                   free) -> drive letter of a new virtual CD-ROM drive */
    SYS_CD_UNMOUNT,             /* letter of a virtual drive: disc removed, letter released */
    /* floppy disk drives (kernel/drivers/floppy.c): unit 0 is A:, 1 is B:; every call taking a
     * unit also accepts the letter. -ERROR_NOT_READY with no disk in the drive. */
    SYS_FD_INFO = 310,          /* unit, out struct inf_fdinfo (caller sets .size) -> 0,
                                   -ERROR_NO_MORE_ITEMS past the last unit */
    SYS_FD_MOUNT,               /* image path (.ima/.img/.vfd), letter (0 = A: or B:, whichever is free),
                                   flags FDM_* -> letter. On a virtual drive that already has an
                                   image this swaps the disk (the drive sees a disk change) */
    SYS_FD_EJECT,               /* letter of a virtual drive: the disk comes out, the drive stays */
    SYS_FD_UNMOUNT,             /* letter of a virtual drive: disk out, drive and letter gone */
    SYS_FD_SECTOR,              /* letter, lba, count (1..36), buf, write -> sectors transferred */
    SYS_MAX = 320
};

/* ------------------------------------------------------------------ floppy */
#define FDI_VIRTUAL   0x001         /* an image file mounted with SYS_FD_MOUNT */
#define FDI_MEDIA     0x002         /* a disk is in the drive */
#define FDI_READONLY  0x004         /* ... and it is write protected */
#define FDI_FORMATTED 0x008         /* ... and its format is known (geometry below) */
#define FDM_READONLY  0x001         /* SYS_FD_MOUNT: slide the write-protect tab */

struct inf_fdinfo {
    unsigned size;                  /* sizeof(struct inf_fdinfo), set by the caller */
    unsigned unit;
    unsigned letter;
    unsigned flags;                 /* FDI_* */
    unsigned type;                  /* drive type as CMOS: 1 360K, 2 1.2M, 3 720K, 4 1.44M, 5 2.88M */
    unsigned media_gen;             /* incremented on every disk change */
    unsigned cyls, heads, spt;      /* the disk's format */
    unsigned sectors;
    char image[260];                /* virtual drives: the image file */
};

/* ------------------------------------------------------------------ CD-ROM */
#define CDI_MEDIA     0x001         /* a disc is in the drive and readable */
#define CDI_VIRTUAL   0x002         /* an image file mounted with SYS_CD_MOUNT */
#define CDI_DOOR_OPEN 0x004         /* tray open / disc ejected */
#define CDI_LOCKED    0x008         /* medium removal prevented */
#define CDI_AUDIO     0x010         /* the disc has audio tracks */
#define CDI_DATA      0x020         /* an ISO 9660 file system was found */
#define CDI_JOLIET    0x040         /* ... with Joliet long names */
#define CDI_DAE       0x080         /* audio is read digitally and played through the mixer */
#define CDI_ROCKRIDGE 0x100

struct inf_cdinfo {
    unsigned size;                  /* sizeof(struct inf_cdinfo), set by the caller */
    unsigned unit;
    unsigned letter;                /* 'E', 0 when none */
    unsigned flags;                 /* CDI_* */
    unsigned media_gen;             /* incremented on every disc change */
    unsigned sectors;               /* capacity in 2048-byte sectors */
    unsigned serial;                /* volume serial number (as GetVolumeInformation) */
    unsigned first_track, last_track;
    unsigned leadout;               /* LBA of the lead-out */
    unsigned disc_id;               /* CRC of the TOC and the volume descriptor */
    char model[48];
    char label[36];
    char upc[16];                   /* media catalog number, "" if none */
    char image[260];                /* virtual drives: the image file */
};

struct inf_cdtrack {
    unsigned char number;           /* 1..99 */
    unsigned char control;          /* Q control nibble: 4 = data track, 0/1/8/9 = audio */
    unsigned char is_data;
    unsigned char pad;
    unsigned start;                 /* LBA */
    unsigned length;                /* frames */
};

enum { CDS_NO_DISC = 0, CDS_OPEN, CDS_STOPPED, CDS_PLAYING, CDS_PAUSED };
#define CDSF_COMPLETED 1            /* the last play reached its end */
#define CDSF_ERROR     2            /* the last play stopped on a read error */
#define CDSF_DIGITAL   4            /* playback goes through the mixer */

struct inf_cdstatus {
    unsigned mode;                  /* CDS_* */
    unsigned position;              /* LBA being heard (playing / paused) or the stop position */
    unsigned track, index;
    unsigned track_pos;             /* frames since the start of that track */
    unsigned play_from, play_to;    /* the last play request, [from, to) */
    unsigned media_gen;
    unsigned volume;                /* left | right << 16, 0..65535 */
    unsigned flags;                 /* CDSF_* */
    unsigned plays_done;            /* plays that reached their end */
};

/* SYS_CD_CONTROL operations */
enum {
    CDC_PLAY = 1,                   /* from LBA, to LBA (exclusive; 0 = end of the audio) */
    CDC_STOP,
    CDC_PAUSE,
    CDC_RESUME,
    CDC_SEEK,                       /* LBA: stop and move the head */
    CDC_VOLUME,                     /* left, right (0..65535) */
    CDC_EJECT,                      /* open the tray (a virtual drive keeps its image for CDC_LOAD) */
    CDC_LOAD,                       /* close the tray */
    CDC_LOCK,                       /* 1 prevent / 0 allow medium removal */
    CDC_RESET,                      /* reset the drive */
};

/* ------------------------------------------------------------------ Win16
 * Per-process local descriptor table for 16-bit protected-mode code (the
 * Win16 host, WIN16HST.EXE). Numbers are outside the main table and are
 * handled by kernel/win16/ldt.c. Selectors handed out are LDT selectors with
 * RPL 3 (index << 3 | 7). Descriptors are always ring 3, non-system, and
 * base + limit stays below the user/shared boundary (0x80000000).
 *
 * Exceptions: a fault in code running with an LDT CS or SS is delivered like
 * any user exception, but the CONTEXT/EXCEPTION_RECORD are pushed on the flat
 * stack whose top the host stores in TEB[TEB_W16_FLATSTACK] (if SS is not the
 * flat data selector). The CONTEXT carries the real 16-bit segment registers;
 * ExceptionInformation[2] = CPU vector, [3] = CPU error code (NumberParameters
 * = 4). SYS_CONTINUE / SetThreadContext accept LDT selectors that are valid
 * for the process; anything invalid is replaced by the flat selectors.
 */
enum {
    SYS_W16_FIRST = 320,
    SYS_LDT_ALLOC = 320,        /* count -> first selector (contiguous) or -error */
    SYS_LDT_FREE,               /* selector, count */
    SYS_LDT_SET,                /* selector, base, limit (bytes, inclusive), LDT_F_* flags */
    SYS_LDT_GET,                /* selector, out u32[3] = base, limit, flags */
    SYS_W16_LAST = 339
};
#define LDT_F_CODE       0x01   /* code segment (execute/read); else data (read/write) */
#define LDT_F_32BIT      0x02   /* default operand size 32 (D/B bit) */
#define LDT_F_EXPDOWN    0x04   /* data: expand-down (16-bit only) */
#define LDT_F_RDONLY     0x08   /* data: read-only; code: execute-only */
#define LDT_F_NOTPRESENT 0x10   /* descriptor present bit clear (discarded segment) */
#define LDT_MAX_ENTRIES  8192
#define TEB_W16_FLATSTACK 0xF40 /* host: flat ESP to dispatch exceptions on while on a 16-bit stack */

/* ------------------------------------------------------------------ joysticks
 * Game controllers (kernel/drivers/joystick.c): the keypad joystick (the
 * numeric keypad drives a virtual 3-axis, 4-button stick when enabled; off
 * by default) and real controllers behind virtio-input (QEMU passes a host
 * joystick through with -device virtio-input-host-pci,evdev=/dev/input/...).
 * A slot is 0..JOY_MAX_SLOTS-1 and keeps its number while the system runs;
 * axes are calibrated to 0..65535 (32767 centred), buttons are a bitmask
 * (bit 0 = button 1). The numbers sit above the Win16 block so neither the
 * main table nor SYS_MAX moves. */
enum {
    SYS_JOY_FIRST = 340,
    SYS_JOY_INFO = 340,         /* slot, out struct inf_joyinfo (caller sets .size) -> 0,
                                   -ERROR_NO_MORE_ITEMS past the last slot */
    SYS_JOY_STATE,              /* slot, out struct inf_joystate (caller sets .size) -> 0,
                                   -ERROR_DEVICE_NOT_CONNECTED when nothing is plugged in there */
    SYS_JOY_CONTROL,            /* op (JOYC_*), arg1, arg2, arg3 */
    SYS_JOY_LAST = 349
};
#define JOY_MAX_SLOTS 4
#define JOY_MAX_AXES  6             /* X Y Z R U V */
#define JOY_MAX_BUTTONS 32

#define JOYI_PRESENT   0x01         /* the slot holds a controller */
#define JOYI_CONNECTED 0x02         /* ... that is delivering input */
#define JOYI_KEYPAD    0x04         /* the numeric keypad joystick */
#define JOYI_VIRTIO    0x08         /* a virtio-input controller */
#define JOYI_POV       0x10         /* has a point-of-view hat */
#define JOYI_PASSKEYS  0x20         /* keypad joystick: the keys also reach applications */
#define JOYI_CALIBRATED 0x40        /* a user calibration is in effect */

/* axis bits in inf_joyinfo.axes */
#define JOYA_X 0x01
#define JOYA_Y 0x02
#define JOYA_Z 0x04                 /* throttle */
#define JOYA_R 0x08                 /* rudder */
#define JOYA_U 0x10
#define JOYA_V 0x20

struct inf_joyinfo {
    unsigned size;                  /* sizeof(struct inf_joyinfo), set by the caller */
    unsigned slot;
    unsigned flags;                 /* JOYI_* */
    unsigned axes;                  /* JOYA_* */
    unsigned naxes;
    unsigned nbuttons;
    int devid;                      /* Device Manager id, -1 if none */
    unsigned vendor, product;       /* USB-style ids (keypad: 0x045E / 0x0000) */
    char name[64];
    char driver[32];
};

struct inf_joystate {
    unsigned size;                  /* sizeof(struct inf_joystate), set by the caller */
    unsigned flags;                 /* JOYI_CONNECTED */
    unsigned axes[JOY_MAX_AXES];    /* calibrated, 0..65535 */
    unsigned raw[JOY_MAX_AXES];     /* as the device reports them */
    unsigned buttons;
    unsigned pov;                   /* hundredths of a degree clockwise from forward, 0xFFFF centred */
    unsigned seq;                   /* incremented whenever anything changes */
    unsigned time;                  /* ms since boot of the last change */
};

/* calibration of one slot: raw min / centre / max per axis (all zero: device range) */
struct inf_joycal {
    int min[JOY_MAX_AXES], center[JOY_MAX_AXES], max[JOY_MAX_AXES];
};

/* SYS_JOY_CONTROL operations */
enum {
    JOYC_RELOAD = 1,                /* re-read HKLM\System\CurrentControlSet\Control\Joystick */
    JOYC_SET_KEYPAD,                /* enable (0/1), pass keys (0/1): saved in the registry */
    JOYC_CALIBRATE,                 /* slot, struct inf_joycal * (NULL: forget the calibration) */
    JOYC_GET_CALIBRATION,           /* slot, out struct inf_joycal * */
    JOYC_TEST_KEY,                  /* set-1 scancode, flags (JOYK_UP | JOYK_EXT): as if typed */
    JOYC_RANGE,                     /* slot, out struct inf_joycal * with the raw device range */
};
#define JOYK_UP  1
#define JOYK_EXT 2
/* settings under HKEY_LOCAL_MACHINE: KeypadJoystick, KeypadPassKeys, TabletAsJoystick (DWORD),
 * Calibration0..3 (binary struct inf_joycal) */
#define JOY_REG_SUBKEY "System\\CurrentControlSet\\Control\\Joystick"

/* SYS_SOUND_INFO flags */
#define SNDINFO_HARDWARE 1         /* a sound card is playing the mix */
#define SNDINFO_FM       2          /* FM synthesiser (always, in software) */
#define SNDINFO_MIDI     4          /* General MIDI through the FM synthesiser */

/* ------------------------------------------------------------------ DOS VMs
 * A DOS program runs natively in virtual-8086 mode inside its own process.
 * The host (DOSWIN.EXE) creates it with SYS_VM_CREATE, maps the shared
 * status block with SYS_VM_INFO, shows the 32-bpp frames the kernel renders
 * into it (fb[front], width x height, stride pixels per row), and feeds it
 * keyboard (set-1 scancodes) and mouse input. Closing the handle, or the host
 * process ending, ends the VM. */
#define VMF_NOSOUND     0x01    /* no audio output */
#define VMF_TEST        0x80    /* kernel test harness VM (debug port commands) */

#define VMK_UP          0x01    /* key released: the break code is sent */
#define VMK_EXT         0x02    /* E0-prefixed key */
#define VMK_RAW         0x04    /* send the byte exactly as given */

#define VMM_ABS         0x00    /* x, y are pixels of the current frame */
#define VMM_REL         0x01    /* x, y are relative motion in mickeys */

enum {
    VMC_PAUSE = 1,              /* stop running (the virtual clock stops too) */
    VMC_RESUME,
    VMC_CLOSE,                  /* end the program, arg = exit code */
    VMC_REFRESH,                /* render a frame now even if nothing changed */
    VMC_SPEED,                  /* arg = 1..100 percent of the host CPU */
    VMC_CTRL_BREAK,             /* Ctrl+Break */
    VMC_WAIT_FRAME,             /* arg = last seq seen, arg2 = timeout ms -> current seq */
};

enum { VM_STATE_STARTING = 0, VM_STATE_RUNNING, VM_STATE_PAUSED, VM_STATE_EXITED };

#define VM_SHARED_MAGIC 0x35394D56u     /* 'VM95' */
struct vm_shared {
    unsigned magic;
    unsigned size;                      /* bytes mapped, framebuffers included */
    volatile unsigned seq;              /* bumped after every new frame */
    volatile unsigned front;            /* index of the framebuffer holding it */
    volatile unsigned width, height;    /* pixels in that frame */
    unsigned stride;                    /* pixels per framebuffer row */
    unsigned fb_offset[2];              /* byte offsets of the two framebuffers */
    unsigned fb_max_w, fb_max_h;
    volatile unsigned mode;             /* BIOS video mode, 0xFF = register programmed */
    volatile unsigned text;             /* 1 in a text mode */
    volatile unsigned cols, rows;       /* text geometry */
    volatile int cursor_x, cursor_y;    /* text cursor cell, -1 when hidden */
    volatile unsigned aspect_x, aspect_y;   /* display aspect ratio of the frame (4:3) */
    volatile unsigned state;            /* VM_STATE_* */
    volatile unsigned exit_code;
    volatile unsigned mouse_used;       /* the program initialised the mouse driver */
    volatile unsigned mouse_shown;      /* the driver's cursor is being drawn */
    volatile unsigned refresh_hz;       /* the virtual monitor's refresh rate */
    volatile unsigned frames;
    char title[64];                     /* program name for the window title */
    char program[260];                  /* full path of the program */
    unsigned reserved[32];
};

/* ------------------------------------------------------------------ consoles
 * A console is a kernel object: one or more screen buffers (cells of char +
 * attribute, cursor, output mode), an input queue of events, a title and a
 * change counter. Every process attached to it shares it. The console
 * handles a process sees through GetStdHandle are pseudo handles meaning
 * "my console's input / primary output"; CreateConsoleScreenBuffer returns
 * real kernel handles (type KO_CONSOLE) that name one buffer. ReadFile and
 * WriteFile on a real console handle go through SYS_FILE_READ/WRITE.
 *
 * The window is drawn by a host (CONHOST.EXE) that attaches by console id,
 * injects keyboard events with CON_HOST_KEY and reads the cells back with
 * CON_HOST_SNAPSHOT whenever the change event it got from CON_HOST_ATTACH is
 * signalled. With no host the console is headless and every output line is
 * mirrored to the APP log (and the serial port). */
#define INF_CON_IN   0x0F000001u        /* pseudo handles */
#define INF_CON_OUT  0x0F000002u
#define INF_CON_ERR  0x0F000003u
#define INF_CON_PSEUDO(h) ((unsigned)(h) >= INF_CON_IN && (unsigned)(h) <= INF_CON_ERR)

/* SYS_CONSOLE_CTL operations; h is a console handle (pseudo or real) */
enum {
    CON_GET_INFO = 1,           /* h, out struct inf_coninfo */
    CON_SET_CURSOR,             /* h, x, y */
    CON_SET_ATTR,               /* h, attr */
    CON_FILL,                   /* h, ch (-1 keep), attr (-1 keep), x, y, count -> cells filled */
    CON_WRITE_CELLS,            /* h, const u16 cells[] (ch | attr << 8), in/out struct inf_conrect */
    CON_READ_CELLS,             /* h, out u16 cells[], in/out struct inf_conrect */
    CON_READ_INPUT,             /* h, out struct inf_conevent[], max, flags (CONRD_*), timeout -> count */
    CON_INPUT_COUNT,            /* h */
    CON_FLUSH_INPUT,            /* h */
    CON_SET_TITLE,              /* string */
    CON_GET_TITLE,              /* out, n -> length */
    CON_SET_MODE,               /* h, mode (input or output mode, by the kind of handle) */
    CON_GET_MODE,               /* h -> mode */
    CON_SCROLL,                 /* h, const struct inf_conscroll* */
    CON_HOST_ATTACH,            /* console id, hwnd -> handle of an auto-reset event set on every change */
    CON_HOST_KEY,               /* console id, const struct inf_conevent* : keyboard/mouse from the host */
    CON_HOST_SNAPSHOT,          /* console id, out struct inf_consnap, out u16 cells[], max cells -> cells */
    CON_FREE,                   /* detach the calling process (FreeConsole) */
    CON_SET_CURSOR_INFO,        /* h, size (1-100), visible */
    CON_SET_SIZE,               /* h, cols, rows : screen buffer size */
    CON_CTRL_EVENT,             /* event (CTRL_C_EVENT...), process group (0 = whole console) */
    CON_ATTACH,                 /* pid (0xFFFFFFFF = parent) : AttachConsole -> console id */
    CON_WAIT_CHANGE,            /* console id, last seq, timeout -> current seq */
    CON_WRITE_INPUT,            /* h, const struct inf_conevent[], n -> n */
    CON_SET_WINDOW,             /* h, absolute, const struct inf_conrect* */
    CON_CREATE_BUFFER,          /* -> handle of a new screen buffer */
    CON_SET_ACTIVE,             /* h : SetConsoleActiveScreenBuffer */
    CON_SET_CTRL,               /* ctrl dispatcher address (0 keep), ignore Ctrl+C (0, 1, -1 keep) */
    CON_CHILD_STD,              /* const u32 handles[3] or 0 : std handles for the next process this thread creates */
    CON_GET_WINDOW,             /* -> host window handle */
    CON_HOST_CLOSE,             /* console id : host window closed (CTRL_CLOSE_EVENT to every client) */
    CON_HOST_RESIZE,            /* console id, cols, rows : host window resized (window size in cells) */
    CON_HOST_SCROLL,            /* console id, top : host scrolled its view (window top row) */
    CON_LARGEST,                /* h -> largest window (cols | rows << 16) */
    CON_GET_PROCESSES,          /* out u32 pids[], max -> count (GetConsoleProcessList) */
};

#define CONRD_REMOVE 1          /* CON_READ_INPUT: take the events (else peek) */
#define CONRD_WAIT   2          /* block until at least one event (or timeout) */

struct inf_coninfo {
    unsigned short cols, rows;          /* screen buffer size */
    unsigned short cx, cy;              /* cursor */
    unsigned short attr;
    unsigned short cursor_size;         /* 1-100 percent of the cell */
    unsigned char cursor_visible;
    unsigned char active;               /* this buffer is the one displayed */
    short win_left, win_top, win_right, win_bottom;
    unsigned short max_cols, max_rows;  /* largest window for this buffer */
    unsigned id;                        /* console id */
    unsigned mode;                      /* mode of the handle asked about */
};

/* input record: type uses the Win32 EventType values */
#define CONEV_KEY    1
#define CONEV_MOUSE  2
#define CONEV_SIZE   4
#define CONEV_MENU   8
#define CONEV_FOCUS  16
struct inf_conevent {
    unsigned short type;
    unsigned short down;                /* key: pressed; focus: gained */
    unsigned short vk, scan;
    unsigned short ch;                  /* key: character, code page 437 (0 for none) */
    unsigned short repeat;
    unsigned int ctrl;                  /* Win32 control key state (also for mouse) */
    short x, y;                         /* mouse: cell; size: new buffer size */
    unsigned int buttons;               /* mouse button state */
    unsigned int flags;                 /* mouse event flags, menu command id */
};

struct inf_conrect { short left, top, right, bottom; };

struct inf_conscroll {
    struct inf_conrect src;             /* ScrollConsoleScreenBuffer arguments */
    struct inf_conrect clip;
    short has_clip;
    short dest_x, dest_y;
    unsigned short fill;                /* ch | attr << 8 */
};

struct inf_consnap {
    unsigned seq;                       /* change counter */
    unsigned short cols, rows;          /* displayed buffer size (cells returned: cols * rows) */
    unsigned short cx, cy;              /* cursor in buffer coordinates */
    short win_left, win_top;            /* window position in the buffer */
    unsigned short win_cols, win_rows;
    unsigned short cursor_size;
    unsigned char cursor_visible;
    unsigned char alive;                /* 0 once every process has left the console */
    unsigned bell;                      /* incremented by each BEL written */
    unsigned nprocs;
    unsigned in_mode, out_mode;
    char title[128];
};

/* registry */
#define INF_REG_CREATE   1
#define INF_REG_VOLATILE 2
struct inf_reginfo {
    unsigned subkeys, max_subkey_len;       /* lengths in characters, without the NUL */
    unsigned values, max_value_name_len, max_value_len;
    unsigned last_write_lo, last_write_hi;  /* FILETIME */
    unsigned flags;                         /* 1 volatile, 2 hive root */
};

/* shared records */
struct inf_stat {
    unsigned size_lo, size_hi;
    unsigned attr;
    unsigned short wdate, wtime, cdate, ctime, adate;
    unsigned short pad;
    char name[260];
    char short_name[14];
};

struct inf_time {
    unsigned short year, month, dow, day, hour, minute, second, ms;
};

struct inf_procinfo {
    unsigned pid, parent, threads, type;
    unsigned mem_kb;
    unsigned cpu_ms;
    char name[64];
    char path[260];
};

struct inf_memstatus {
    unsigned total_kb, free_kb, heap_kb, committed_kb;
};

/* SYS_KSTATS: what the kernel holds, for leak checks and soak tests */
struct inf_kstats {
    unsigned size;                  /* sizeof(struct inf_kstats), set by the caller */
    unsigned pages_total, pages_free;
    unsigned heap_bytes;            /* kernel heap in use */
    unsigned vmalloc_pages;         /* kernel virtual allocations (stacks, buffers) */
    unsigned commit_pages, commit_limit, commit_peak;
    unsigned procs, threads;        /* threads includes ones not yet reaped */
    unsigned handles;               /* open handles in every process together */
    unsigned objects;               /* kernel objects alive */
    unsigned obj_by_type[16];       /* by type: 1 event 2 mutex 3 semaphore 4 thread 5 process 6 file 7 timer
                                       8 section 9 socket 10 find 11 vm 12 change 13 pipe 14 console 15 regkey */
    unsigned named_objects;
    unsigned sockets;
    unsigned shared_regions, shared_pages;  /* regions in the shared arena, pages committed there */
    unsigned uptime_ms;
    unsigned fixups;                /* kernel accesses to bad user pointers that were recovered */
    unsigned heap_corruptions;
    unsigned other_objects;         /* kernel objects of private subsystem types (sound streams...) */
};

/* SYS_TIMER_STALLS: time the machine did not run. Under an emulator the
 * host can stop the whole guest for tens of milliseconds, and the timer
 * interrupt (every millisecond) then comes late. Each late tick covers the
 * window from when it was due to when it came, and is the host's when the
 * guest provably could have taken it: interrupts were on (the CPU halted in
 * the idle loop, user or DOS code, kernel code) since before it was due or
 * after at most 250 us off, and no other interrupt's handler held them off
 * longer (kernel/arch/time.c). Every other late tick is counted against the
 * system (other_*). Times are on the SYS_PERF_COUNTER clock (microseconds). */
struct inf_stalls {
    unsigned size;                  /* sizeof(struct inf_stalls), set by the caller */
    unsigned from_lo, from_hi;      /* in: the window asked about, from.. */
    unsigned to_lo, to_hi;          /* ..to (32-bit halves: the layout is the same for every compiler) */
    unsigned host_us;               /* out: microseconds of the window the host stalled the machine */
    unsigned other_us;              /* out: microseconds of the window of late ticks not cleared */
    unsigned host_count;            /* since boot: late ticks that were the host's */
    unsigned host_ms;               /* since boot: their total, ms */
    unsigned host_max_us;           /* since boot: the longest */
    unsigned other_count;           /* since boot: late ticks not cleared */
    unsigned other_max_us;
};

struct inf_sysinfo {
    unsigned version;
    unsigned uptime_ms;
    unsigned cpu_mhz;
    unsigned cpu_family, cpu_model;
    char cpu_vendor[16];
    char cpu_brand[52];
    unsigned mem_total_kb, mem_free_kb;
    unsigned nprocs, nthreads;
    unsigned features;
};

struct inf_modinfo {
    unsigned base, size, entry;
    char name[64];
    char path[260];
};

/* SYS_NET_INFO: addresses in network byte order; fields after driver[] were
 * appended, so a caller passes the size of its own copy */
struct inf_netinfo {
    unsigned ip, mask, gateway, dns;
    unsigned char mac[6];
    unsigned char up, dhcp;             /* up: link and address; dhcp: address from a lease */
    unsigned rx_packets, tx_packets, rx_bytes, tx_bytes;
    char driver[64];                    /* adapter description */
    unsigned dns2;
    unsigned dhcp_server;
    unsigned lease_secs;
    unsigned rx_errors, tx_errors, rx_dropped;
    unsigned sockets;                   /* open socket objects, all processes */
    unsigned tcp_conns;                 /* live TCP control blocks (incl. listeners, TIME_WAIT) */
    unsigned tcp_listen, tcp_timewait;
    unsigned udp_pcbs;
    unsigned mtu;
    char hostname[32];
    char domain[64];
    char drvname[16];                   /* "ne2k", "rtl8139", "e1000" */
};

/* SYS_SELECT per-handle event bits */
#define INF_SEL_READ   1
#define INF_SEL_WRITE  2
#define INF_SEL_EXCEPT 4

/* SYS_PING result */
struct inf_pingreply {
    unsigned rtt_us;
    unsigned from;                      /* network byte order */
    unsigned char ttl, type, code, pad; /* ICMP type: 0 echo reply, 3 unreachable, 11 time exceeded */
    unsigned bytes;                     /* payload bytes echoed */
};

/* SYS_SOCK_ENUM_EVENTS result (WSANETWORKEVENTS layout) */
struct inf_netevents {
    unsigned events;                    /* FD_* bits */
    int errors[10];                     /* by FD_*_BIT */
};

/* process environment block (fixed address in every Win32 process) */
/* SYS_INPUT_READ records */
#ifndef INF_INPUT_EVENT
#define INF_INPUT_EVENT
#define INF_IEV_KEY   1
#define INF_IEV_MOUSE 2
#define INF_IEV_THREADEXIT 3     /* a Win32 thread ended (dx = thread id): USER cleans up its windows */

#define INF_IEF_UP       0x01
#define INF_IEF_EXTENDED 0x02
#define INF_IEF_REPEAT   0x04
#define INF_IEF_SETPOS   0x08   /* mouse: the cursor was placed by SetCursorPos (buttons not reported) */

#define INF_MB_LEFT   1
#define INF_MB_RIGHT  2
#define INF_MB_MIDDLE 4

#define INF_MOD_SHIFT 1
#define INF_MOD_CTRL  2
#define INF_MOD_ALT   4
#define INF_MOD_CAPS  8
#define INF_MOD_NUM   16
#define INF_MOD_SCROLL 32

struct input_event {
    unsigned short type;
    unsigned short flags;
    unsigned short vk;
    unsigned short scan;           /* set 1 make code; IEF_EXTENDED means an E0 prefix */
    int x, y;           /* absolute cursor position after the event */
    int dx, dy;
    int wheel;
    unsigned buttons;
    unsigned time;
    unsigned short mods;
    unsigned short pad;
};

#endif

#define INF_PEB_ADDR   0x7FFDF000u
#define INF_TEB_TOP    0x7FFDE000u
#define PEB_MAGIC      0x39424550u      /* 'PEB9' */

struct inf_init_entry {
    unsigned base;
    unsigned entry;
    unsigned flags;                     /* 1 = dll, 2 = shared (system) dll, 4 = has TLS */
    unsigned tls_dir;
};

struct inf_peb {
    unsigned flags;                     /* 0x000 */
    unsigned mutant;
    unsigned image_base;                /* 0x008 */
    unsigned ldr;
    unsigned params;                    /* 0x010 */
    unsigned subsys_data;
    unsigned process_heap;              /* 0x018 */
    unsigned pad0[57];
    unsigned magic;                     /* 0x100 */
    unsigned pid;
    unsigned ninit;
    unsigned init_list;                 /* -> struct inf_init_entry[] */
    unsigned exe_entry;                 /* 0x110 */
    unsigned subsystem;
    unsigned cmdline;
    unsigned env;
    unsigned cwd;                       /* 0x120 */
    unsigned image_path;
    unsigned std_in, std_out, std_err;  /* 0x128 */
    unsigned show_cmd;                  /* 0x134 */
    unsigned parent_pid;
    unsigned user_data[16];             /* 0x13C: user32 / crt private */
    unsigned tls_count;                 /* 0x17C */
    unsigned tls_bitmap[2];             /* 0x180 */
    unsigned console;                   /* 0x188 */
    unsigned startup_flags;
    unsigned pad1[28];
    struct inf_init_entry init[32];     /* 0x200 */
    char cmdline_buf[1024];             /* 0x400 */
    char image_path_buf[260];           /* 0x800 */
    char cwd_buf[260];                  /* 0x904 */
};

#define SYSCALL_ERR(r) ((int)(r) < 0 && (int)(r) > -4096)

#endif
