/*
 * DOS virtual machines: private definitions shared by the monitor, the
 * virtual devices and the BIOS/DOS services.
 *
 * A VM is a process whose low 1 MB + 64 KB is the machine's address space,
 * with one thread running in virtual-8086 mode. Guest code runs natively;
 * the monitor only gets control on sensitive instructions (INT, IRET, PUSHF,
 * POPF, CLI, STI, HLT, IN/OUT), on the service stubs in the virtual ROM
 * (ARPL, which is invalid in V86 mode) and on page faults in the trapped
 * parts of the address space (VGA planar memory, unmapped holes, ROM writes).
 * A DPMI client (dpmi.c) runs in the same thread as ring-3 protected-mode
 * code with LDT selectors; its linear memory lies above 4 MB in the same
 * process, and every trap from it goes to the DPMI host instead.
 *
 * Guest memory is never dereferenced through its linear address from kernel
 * code: every access goes through the VM's page table to the backing frame,
 * so a monitor bug can at worst corrupt the VM, never fault the kernel, and
 * the same accessors work from the device thread and the host's syscalls.
 */
#ifndef V86_VM_H
#define V86_VM_H
#include "kernel.h"
#include "proc.h"
#include "fs.h"
#include "v86.h"
#include "infsys.h"
#include "sound.h"
#include "floppy.h"

/* Time a machine did not have (the host stalled the whole guest, the kernel
 * ran other threads) is given back to the program as the events it missed,
 * delivered afterwards in order and faster than they fell due: timer ticks
 * (pit_update), Sound Blaster block interrupts (sb_irq) and vertical
 * retraces (vga_beam_now), so a program counting any of them keeps time,
 * and the clocks it can read (channel 0's count, the RTC) go by the oldest
 * still owed (vm_owed_lag). A busy host takes 15-70 ms at a time, a host out
 * of CPU quota up to ~200 ms; events older than this are dropped, as on a
 * machine held off longer. */
#define VM_CATCHUP_MS 200

/* ------------------------------------------------------------------ layout */
#define VM_NPAGES   0x110           /* linear 0 .. 0x10FFFF, HMA included */
enum { PG_HOLE = 0, PG_RAM, PG_ROM, PG_VGA, PG_EMS, PG_HMA, PG_UMB };

#define VM_PRIO      8              /* the machine's thread (a normal program's) */
#define VM_BEAM_PRIO 9              /* ... while it times the beam (see v86_before_return) */
#define VM_DEV_PRIO  11             /* its device thread (sound DMA, frames) */

#define ROM_SEG     0xF000          /* system BIOS: service stubs, tables, 8x8 font */
#define VGAROM_SEG  0xC000          /* video BIOS: fonts, parameter tables */
#define UMB_SEG     0xD000          /* 64 KB of upper memory */
#define UMB_PARAS   0x1000
#define EMS_SEG     0xE000          /* EMS page frame, four 16 KB pages */
#define DOS_SEG     0x0070          /* DOS data: list of lists, CDS, SDA, devices */
#define EMM_SEG     0x0300          /* EMM "device driver": header + INT 67h entry */
#define ROOT_PSP    0x0311          /* the shell's PSP (parent of the first program) */
#define FIRST_MCB   0x0310
#define STUB_OFF    0x1000          /* F000:1000 + id*4 */
#define STUB_MAX    0x300
#define ROM_IRET    0xFF53          /* F000:FF53 a plain IRET */
#define ROM_CALIB   0xE200          /* F000:E200 the CPU speed measurement loop */
#define CALIB_LOOPS 60000

/* service stub ids: 0..255 are the default interrupt handlers */
enum {
    SV_XMS = 0x100,                 /* XMS driver entry (far call) */
    SV_MOUSE_RET,                   /* return from a mouse event handler */
    SV_INT8_CONT,                   /* INT 08 after the user's INT 1Ch */
    SV_EXIT_VM,                     /* the root shell's INT 22h: the VM ends */
    SV_CALL5,                       /* CP/M style CALL 5 */
    SV_RESET,                       /* FFFF:0000 */
    SV_CASEMAP,                     /* country case map routine (far call) */
    SV_VESA_WIN,                    /* VESA window positioning (far call) */
    SV_INT9_CONT,                   /* INT 09 after INT 15h/4Fh */
    SV_CALLBACK,                    /* generic return from a V86 call */
    SV_EMS,                         /* INT 67h entry (lives in EMM_SEG) */
    SV_INT23_RET,                   /* return from a user Ctrl-C handler */
    SV_CD_STRAT,                    /* MSCDEX CD driver strategy routine (far call) */
    SV_CD_INTR,                     /* MSCDEX CD driver interrupt routine (far call) */
    SV_DPMI_ENTER,                  /* DPMI mode switch entry from INT 2Fh/1687h (far call) */
    SV_DPMI_RMRET,                  /* return from a real-mode call made for a DPMI client */
    SV_DPMI_RAW,                    /* DPMI raw mode switch, real to protected (far jump) */
    SV_DPMI_NOP,                    /* DPMI state save/restore (far call, nothing to save) */
    SV_CALIB,                       /* the CPU speed measurement's marks (far call, see vm_cpu_calib) */
    SV_INT24_RET,                   /* return from the program's critical error (INT 24h) handler */
    SV_DPMI_CB0,                    /* DPMI real-mode callbacks: SV_DPMI_CB0 + 0..DPMI_NCB-1 */
    SV_COUNT = SV_DPMI_CB0 + 32
};
#define DPMI_NCB    32
/* the CD-ROM device driver header (mscdex.c) lives after the EMM header */
#define CDDEV_OFF   0x20            /* EMM_SEG:0020 header "MSCD001" */
#define CDDEV_STRAT 0x40            /* EMM_SEG:0040 strategy entry (trap, RETF) */
#define CDDEV_INTR  0x44            /* EMM_SEG:0044 interrupt entry (trap, RETF) */
#define STUB_LIN(id) ((ROM_SEG << 4) + STUB_OFF + (id) * 4)

/* ------------------------------------------------------------------ registers */
#define AX(r) ((u16)(r)->eax)
#define BX(r) ((u16)(r)->ebx)
#define CX(r) ((u16)(r)->ecx)
#define DX(r) ((u16)(r)->edx)
#define SI(r) ((u16)(r)->esi)
#define DI(r) ((u16)(r)->edi)
#define BP(r) ((u16)(r)->ebp)
#define SP(r) ((u16)(r)->useresp)
#define IP(r) ((u16)(r)->eip)
#define AL(r) ((u8)(r)->eax)
#define AH(r) ((u8)((r)->eax >> 8))
#define BL(r) ((u8)(r)->ebx)
#define BH(r) ((u8)((r)->ebx >> 8))
#define CL(r) ((u8)(r)->ecx)
#define CH(r) ((u8)((r)->ecx >> 8))
#define DL(r) ((u8)(r)->edx)
#define DH(r) ((u8)((r)->edx >> 8))
#define DS(r) ((u16)(r)->v86_ds)
#define ES(r) ((u16)(r)->v86_es)
#define CS(r) ((u16)(r)->cs)
#define SS(r) ((u16)(r)->ss)

#define SET16(f, v) ((f) = ((f) & 0xFFFF0000u) | (u16)(v))
#define SETLO(f, v) ((f) = ((f) & 0xFFFFFF00u) | (u8)(v))
#define SETHI(f, v) ((f) = ((f) & 0xFFFF00FFu) | ((u32)(u8)(v) << 8))
#define SET_AX(r, v) SET16((r)->eax, v)
#define SET_BX(r, v) SET16((r)->ebx, v)
#define SET_CX(r, v) SET16((r)->ecx, v)
#define SET_DX(r, v) SET16((r)->edx, v)
#define SET_SI(r, v) SET16((r)->esi, v)
#define SET_DI(r, v) SET16((r)->edi, v)
#define SET_BP(r, v) SET16((r)->ebp, v)
#define SET_SP(r, v) SET16((r)->useresp, v)
#define SET_IP(r, v) ((r)->eip = (u16)(v))
#define SET_AL(r, v) SETLO((r)->eax, v)
#define SET_AH(r, v) SETHI((r)->eax, v)
#define SET_BL(r, v) SETLO((r)->ebx, v)
#define SET_BH(r, v) SETHI((r)->ebx, v)
#define SET_CL(r, v) SETLO((r)->ecx, v)
#define SET_CH(r, v) SETHI((r)->ecx, v)
#define SET_DL(r, v) SETLO((r)->edx, v)
#define SET_DH(r, v) SETHI((r)->edx, v)

static inline void set_cf(struct regs *r, bool c) { if (c) r->eflags |= EFLAGS_CF; else r->eflags &= ~EFLAGS_CF; }
static inline void set_zf(struct regs *r, bool z) { if (z) r->eflags |= EFLAGS_ZF; else r->eflags &= ~EFLAGS_ZF; }
#define ARITH_FLAGS (EFLAGS_CF | EFLAGS_PF | EFLAGS_AF | EFLAGS_ZF | EFLAGS_SF | EFLAGS_OF)

/* ------------------------------------------------------------------ devices */
struct vpic {
    u8 irr, isr, imr;
    u8 base;                        /* vector of IR0 */
    u8 icw_step;                    /* 0 = operational, 2..4 expecting ICWn */
    bool icw4;
    bool single;
    bool auto_eoi;
    bool read_isr;                  /* OCW3 register select */
    bool special_mask;
    bool poll;
    u8 lowest;                      /* rotating priority: lowest priority line */
    u8 elcr;
};

struct pitch {
    u8 mode;
    u8 rw;                          /* 1 lsb, 2 msb, 3 lsb then msb */
    bool bcd;
    u32 reload;                     /* 1..65536 */
    u64 start;                      /* pit clock when counting began */
    bool counting;
    bool gate;
    bool wmsb_next;                 /* lsb/msb write toggle */
    u8 wlsb;
    bool rmsb_next;                 /* lsb/msb read toggle */
    bool latched;
    u16 latch;
    bool latch_msb_next;
    bool status_latched;
    u8 status;
    bool null_count;
    /* a count written to a running square wave or rate generator is loaded
     * at the end of the current half cycle (period), keeping the phase */
    bool pending;
    u32 pend_reload;
    u64 pend_at, pend_start;
};

struct vpit {
    struct pitch ch[3];
    u64 irq0_last;                  /* pit clock of the last IRQ0 edge */
    u32 irq0_backlog;               /* ticks due and not yet raised */
    u64 irq0_raised_at;             /* when the last one was (catch-up is paced) */
    u64 noint_at, noint_time;       /* not taking IRQ 0: last seen so, and for how long (pit_not_taken) */
    u32 irq0_count;
    u32 irq0_caught_up;             /* ticks delivered late after a stall, for the log */
};

struct vkbd {
    u8 q[128];                      /* scancodes from the host */
    u32 qh, qt;
    u8 reply[16];                   /* controller / keyboard replies (take priority) */
    u32 rh, rt;
    u8 obuf;
    bool obf;
    bool aux;                       /* byte in obuf is from the aux port */
    u8 cmdbyte;
    u8 pending64;                   /* controller command waiting for a data byte */
    u8 pending60;                   /* keyboard command waiting for a parameter */
    u8 outport;
    bool kbd_disabled;
    bool scanning;
    u8 leds;
    u64 next_deliver;               /* pit clock before which no new byte is loaded */
    u64 loaded_at;                  /* when the byte in the output buffer came from the queue */
    u64 made_at[256];               /* when each key's make code was loaded (E0 keys at 128+) */
    u8 last_in;                     /* the last byte loaded from the host queue */
    u8 port61;
    u8 last_scan;                   /* for INT 09: E0/E1 prefix state */
    u8 e1_count;
    u32 keys_in;
};

struct vcmos {
    u8 index;
    u8 ram[128];
    bool nmi_masked;
    u64 pie_last;
    u8 rtc_flags;                   /* pending status C bits */
};

struct dmach {
    u16 base_addr, base_count;
    u16 cur_addr, cur_count;
    u16 rd_hold;                    /* value whose high byte the next read returns */
    u8 page;
    u8 mode;
    bool masked;
    bool request;
};

struct vdma {
    struct dmach ch[8];
    bool ff[2];                     /* byte pointer flip-flop per controller */
    u8 status[2];                   /* TC bits 0-3, request bits 4-7 */
    u8 cmd[2];
    u8 temp[2];
};

struct sbxfer {
    u64 start;                      /* virtual time the transfer (re)started */
    u64 played;                     /* bytes consumed by the virtual clock */
    u64 fetched;                    /* bytes copied to the mixer */
    u64 block_end;                  /* played value of the next block boundary */
    u32 dma_ch;
    u32 dma_bytes;                  /* size of the programmed DMA buffer */
    u32 dma_lin;                    /* its linear start */
    u32 byte_rate;
    bool silence;                   /* command 80h: no DMA */
    bool dir_in;                    /* recording: the card writes memory */
    u64 paused_at;
};

struct vsb {
    struct sbxfer x;
    /* DSP */
    u8 reset_latch;
    bool in_reset;
    u8 out[64];
    u32 out_h, out_n;
    u8 cmd;                         /* 0 = expecting a command */
    u8 args[4];
    u32 nargs, have;
    u8 test_reg;
    bool speaker;
    u8 time_const;
    u32 rate;                       /* samples per second per channel */
    bool rate_from_tc;
    u8 midi_uart;
    /* DMA playback */
    bool active;                    /* a transfer is programmed */
    bool paused;
    bool autoinit;
    bool bits16;
    bool stereo;
    bool is_signed;
    bool highspeed;
    u8 adpcm;                       /* 0 none, 2/3/4 bits */
    u32 block;                      /* bytes per block (DSP count) */
    u32 block_left;                 /* bytes left in the current block */
    u64 pos_time;                   /* pit clock at which block_left was valid */
    u32 frac;                       /* sub-byte accumulator (pit ticks x bytes/s) */
    bool exit_ai;                   /* stop after this auto-init block */
    bool irq8, irq16;               /* interrupt status (mixer 82h) */
    u32 irq_count;
    u32 irq_backlog;                /* block interrupts owed (see sb_irq) */
    u64 irq_raised_at;              /* when the last one was raised */
    u64 irq_due;                    /* when the oldest owed one fell due */
    /* the last single-cycle block: when it ended, and when we noticed and
     * raised its interrupt (later, by up to a host timer tick) */
    bool end_valid;
    u64 end_at, end_raised;
    u8 pbuf[8192];                  /* sample data on its way to the mixer */
    /* direct DAC (command 10h) */
    u8 dac_last;
    u64 dac_time;
    /* mixer */
    u8 mix_idx;
    u8 mix[256];
    /* output stream */
    int stream;
    u32 s_rate, s_ch, s_bits;
    u32 pushed_bytes;
    /* OPL (AdLib) */
    u8 opl_addr[2];
    u8 opl_t1, opl_t2, opl_ctrl;
    u64 opl_t1_start, opl_t2_start;
    u8 opl_flags;                   /* expired timer bits */
    bool opl_used;
};

/* the speaker's inputs at one moment: port 61h bits 0-1 and channel 2 */
struct spkev {
    u64 t;
    u8 bits;
    u8 mode;
    bool counting;
    bool pending;
    u32 reload, pend_reload;
    u64 start, pend_at, pend_start;
};

struct vspk {
    int stream;
    u64 last;                       /* pit clock up to which audio was generated */
    u32 frac;                       /* ... and the fraction of a count beyond it */
    struct spkev cur;               /* the state at "last" */
    struct spkev ring[256];         /* changes since: port 61h bit-banging, new counts */
    u32 rh, rt;
    bool active;
    bool primed;                    /* the silence ahead of a burst is queued */
    u32 idle_ms;
    u8 pbuf[4096];
};

/* ------------------------------------------------------------------ VGA */
enum { MAP_TRAP = 0, MAP_CHAIN4, MAP_ODDEVEN, MAP_PLANE, MAP_SVGA };

struct vvga {
    u8 misc;
    u8 seq_idx, seq[8];
    u8 crtc_idx, crtc[32];
    u8 gc_idx, gc[16];
    u8 attr_idx;
    bool attr_ff;                   /* false = next 3C0 write is an index */
    u8 attr[32];
    u8 dac[256][3];
    u8 dac_widx, dac_ridx, dac_wc, dac_rc, dac_state;
    u8 dac_wtmp[3];
    u8 pel_mask;
    u8 latch[4];
    u8 feature;
    u8 vga_enable;
    /* video memory: four 64 KB planes, plane-major */
    u8 *planes;
    u32 plane_fr[64];
    /* linear shadows mapped straight into the VM for the common layouts */
    u8 *c4;                         /* chain-4: byte x = plane x&3, offset x>>2 */
    u32 c4_fr[16];
    u8 *oe;                         /* odd/even: byte a = plane a&1, offset a&~1 */
    u32 oe_fr[16];
    volatile u32 kdirty_c4, kdirty_oe;  /* shadow pages written by the kernel (no PTE dirty bit) */
    bool c4_live, oe_live;          /* shadow holds data newer than the planes */
    int map;                        /* MAP_* in force */
    int map_plane;
    u32 map_bank;
    u32 win_lin, win_len;           /* decoded window */
    bool dirty;                     /* registers changed: the next frame is rendered */
    volatile u32 mem_dirty;         /* 4 KB pages of plane memory (by plane offset) written since */
    u32 shown;                      /* ... and the pages the last frame showed */
    bool pal_dirty;
    u32 pal[256];                   /* final RGB for the attribute/DAC path */
    bool mapmask_newer;             /* map mask written after read map select */
    /* timing */
    u64 frame_ticks;                /* pit ticks per frame */
    u32 line_ticks_x256;            /* pit ticks per scanline, 24.8 */
    u32 vtotal, vrs, vre, vde;
    u32 vr_caught_up;               /* pulses shown well after they happened, for the log */
    bool vr_last;                   /* the retrace bit as last read */
    /* the beam as the polling program sees it (input_status1): behind the
     * real one by beam_lag after a poll that would have missed an event */
    u64 beam_lag, beam_prev, beam_at;   /* the lag, the time last shown, when (real time) */
    u32 beam_ip;                        /* ... and by which read */
    bool beam_polling;                  /* that read was one of a loop polling on and on */
    u32 poll_ip, poll_n;
    /* what the CRTC is scanning out: the start address as latched at the
     * last vertical retrace and the pel panning as of the last frame start
     * (see vga_latch) */
    u16 lat_start;
    u8 lat_pel;
    u64 lat_ks, lat_kp;
    /* SVGA (VESA) */
    u8 *svga;
    u32 *svga_fr;
    u32 svga_pages;
    /* Tandy / PCjr 16-colour mode (INT 10h mode 09h): the gate array's
     * palette registers (port 3DAh selects, 3DEh writes) */
    bool tandy;
    u8 tandy_idx, tandy_pal[16];
    bool vbe;
    u16 vbe_mode;
    u32 vbe_w, vbe_h, vbe_bpp, vbe_pitch;
    u32 vbe_bank;
    u32 vbe_start;
    /* palette entries written while the beam is in the picture (a raster
     * split: one palette above a line, another below it). The frame being
     * scanned logs them; the last complete frame's log is what is shown */
    struct vraster *rast;
    u64 rast_f0, rast_fn, rast_ft;  /* the frame now being scanned: its start, number, length */
};

#define RAST_MAX 512
struct rastev {
    u16 line;                       /* scanline the change was made on */
    u8 idx, rgb[3];
};
struct vraster {
    u64 frame;                      /* frame the log is for */
    u8 start[256][3];               /* the DAC as that frame began */
    u32 n;                          /* changes; RAST_MAX + 1: too many */
    struct rastev ev[RAST_MAX];
    u64 done_frame;                 /* the last complete frame with changes */
    bool done_split;                /* ... and the frame before it had changes too */
    bool done_same;                 /* ... the same ones */
    u8 done_start[256][3];
    u32 done_n;
    struct rastev done_ev[RAST_MAX];
};

/* ------------------------------------------------------------------ mouse */
struct vmouse {
    bool reset_done;
    int shown;                      /* >= 0 visible (0), < 0 hidden */
    int x, y;                       /* virtual coordinates */
    int minx, maxx, miny, maxy;
    bool set_x, set_y;              /* the program limited the pointer (07h / 08h) */
    u32 fx, fy;                     /* 16.16 fractional mickey accumulators */
    u16 buttons;
    u16 press_n[3], rel_n[3];
    int press_x[3], press_y[3], rel_x[3], rel_y[3];
    s32 mick_x, mick_y;             /* for function 0Bh */
    u16 ratio_x, ratio_y;           /* mickeys per 8 pixels */
    u16 dspeed;
    u16 hmask;                      /* event handler mask */
    u16 hseg, hoff;
    u16 pending;                    /* events waiting for the handler */
    /* ... one handler call each, in order, with the state of their moment:
     * a press and its release never reach the handler as one call */
    struct { u16 ev; u16 buttons; s16 x, y; } q[16];
    u32 qn;
    bool in_handler;
    u16 hot_x, hot_y;
    u16 gmask[32];                  /* screen mask, cursor mask */
    u16 ttype, tsmask, tcmask;
    bool cond_off;
    int cx1, cy1, cx2, cy2;
    u16 page;
    struct regs saved;              /* interrupted context around a handler call */
    u32 saved_vif;
    bool host_abs;                  /* last host input was absolute */
    int hx, hy;                     /* ... at this pixel of the frame */
};

/* ------------------------------------------------------------------ DOS */
#define DOS_SFT_MAX  96
#define DOS_FIND_MAX 24
enum { DF_FREE = 0, DF_FILE, DF_CON, DF_NUL, DF_PRN, DF_AUX, DF_CLOCK, DF_EMM, DF_XMS };

struct dosfile {
    int type;
    int refs;
    struct file *f;
    u16 mode;                       /* open mode byte (access + sharing + inherit) */
    u16 devinfo;
    char name[13];                  /* 8.3 */
    char path[MAX_PATH];
    u32 pos;
    u16 owner_psp;
};

struct dosfind {
    bool used;
    u32 id;
    u32 lru;
    struct vfs_dir d;
    char pat[11];                   /* FCB-style name pattern */
    u8 attr;
    bool label_only;
    bool fcb;
};

struct vdos {
    u16 psp;                        /* current PSP */
    u16 dta_seg, dta_off;
    u8 drive;                       /* 0 = A: */
    char cwd[26][68];               /* per drive, without the drive letter: "\\DIR" or "" */
    struct dosfile sft[DOS_SFT_MAX];
    struct dosfind find[DOS_FIND_MAX];
    u32 find_seq, find_lru;
    u16 err, err_class, err_action, err_locus;
    u8 ret_code, ret_type;
    u8 strategy;
    bool umb_link;
    bool brk;
    bool verify;
    bool raw_con;
    /* buffered keyboard line input in progress (AH=0Ah / read from CON) */
    bool line_active;
    u16 line_seg, line_off;
    u8 line_buf[256];
    u32 line_len, line_max;
    u8 line_pending[256];           /* cooked CON input waiting to be read */
    u32 lp_len, lp_pos;
    u8 ext_key;                     /* second half of an extended key for AH=06/07/08 */
    bool ext_pending;
    u32 calls;
    u16 exec_depth;
    char prog_path[MAX_PATH];       /* top level program */
    u64 time_offset_ms;             /* guest set-time adjustment */
    s64 time_adjust_s;
    /* INT 24h: a call failed on a floppy drive (not ready, write protected) */
    u8 crit_drive;                  /* the drive the call was about, 0 = A: */
    u8 crit_code;                   /* INT 24h error code (DI): 0 write protect, 2 not ready, ... */
    bool crit_write;
    bool crit_wait;                 /* the built-in handler waits for Abort / Retry / Fail */
    bool crit_handler;              /* the program's INT 24h handler is running */
    u8 crit_err;                    /* the DOS error the call returns on Fail */
    struct regs crit_regs;          /* the call, to restart on Retry */
    u8 crit_mode, crit_len;         /* its HLE mode and instruction length */
    u32 crit_count;                 /* critical errors raised (the log takes the first few) */
};

/* ------------------------------------------------------------------ diskette BIOS */
struct vfloppy {
    u32 gen;                        /* the drive's change count this machine last saw */
    bool fmt_set;                   /* INT 13h AH=17h/18h chose a format for FORMAT */
    struct fd_geom fmt;
};

/* ------------------------------------------------------------------ MSCDEX */
struct vmscdex {
    u32 req;                        /* request header handed to the strategy routine (linear) */
    u32 gen[8];                     /* media generation last reported, per CD unit */
    bool seen[8];
    bool stop_paused[8];            /* a STOP paused play: the next STOP resets */
    u16 vd_pref[8];                 /* 150Eh volume descriptor preference */
};

/* ------------------------------------------------------------------ DPMI (dpmi.c) */
struct dpmi;

/* ------------------------------------------------------------------ EMS / XMS */
#define EMS_HANDLES 64
#define EMS_MAX_PAGES 1024          /* 16 MB */
struct emshandle {
    bool used;
    u16 npages;
    u32 *frames;                    /* 4 host frames per 16 KB page */
    char name[8];
};

#define XMS_HANDLES 64
struct xmsblock {
    bool used;
    u32 kb;
    u8 *mem;
    u8 locks;
};

/* ------------------------------------------------------------------ the VM */
enum { VMS_STARTING = 0, VMS_RUNNING, VMS_PAUSED, VMS_EXITED };
enum { HLE_RET = 0, HLE_RETRY, HLE_NORET };
enum { MODE_DIRECT = 0, MODE_STUB };

struct vm {
    volatile int refs;
    u32 id;
    struct process *proc;
    struct thread *thread;
    struct thread *devthread;
    struct kobj *obj;               /* KO_VM, waitable: signalled at exit */
    struct kmutex_simple lock;      /* device state */
    struct waitq wq;                /* the V86 thread idles here */
    struct waitq frame_wq;          /* hosts waiting for a new frame */
    volatile int state;
    volatile bool dead;             /* the VM process is gone */
    volatile bool paused;
    volatile bool stop_dev;
    u32 exit_code;
    bool test;                      /* created by the kernel test runner */
    u32 flags;
    u32 speed;                      /* 1..100 percent of the host CPU at most */
    /* CPU speed (vm_cpu_throttle): the share of the host CPU the program's
     * own code may use (16.16), the CPU time it has used since it last
     * entered the kernel began, and its balance against the share */
    bool trace_calls;               /* C:\INFINITY\DOSTRACE.ON: log INT 21h calls */
    u32 shot_every, shot_n;         /* C:\INFINITY\VMSHOTS.ON: save the frame every 5 s */
    u64 shot_last;
    u32 traced, vga_traced;
    u32 int_count[256];             /* INT n instructions per vector */
    u64 halted_ms, throttled_ms, pollslept_ms;
    u32 outs, vga_faults, batched;
    /* DOSTRACE.ON: a line of rates every 5 seconds (vm_trace_rates) */
    u32 retraces;                   /* retrace pulses a status poll saw */
    u32 flips;                      /* start addresses the CRTC latched that changed */
    u64 rate_tick;
    u32 gp_ops[256];                /* traps by the opcode that caused them */
    u32 burst_stop[256];            /* interpreted bursts by the opcode they stopped at */
    u64 rate_prev[14];
    u64 native_tsc, burst_tsc;
    u32 rate_tid[16];               /* other threads' CPU time at the last rates line */
    u64 rate_tcpu[16];      /* time in the program's own code, and interpreting it */
    u32 in_count[0x400];            /* port reads per port */
    u32 out_count[0x400];           /* port writes per port */
    u32 irq_count[16];              /* hardware interrupts delivered per line */
    /* DOSTRACE.ON: where the program was, sampled once a millisecond */
    u64 samp_tick;
    u32 samp_ip[128], samp_n[128], samp_isr[128];
    u32 cpu_share;
    u64 run_since;
    s64 cpu_credit;
    u64 credit_at;
    u64 work_min;                   /* shorter stretches between traps are polling: free */
    struct regs calib_regs;         /* the program's start, while the speed measurement runs */
    u64 calib_t0;
    bool calibrating;
    u64 beam_tick;                  /* when the program last read the display status (3DAh) */
    char name[64];

    /* address space */
    u32 *pd;
    u32 *pt;                        /* page table for 0..4 MB */
    u32 pd_phys;
    u8 ptype[VM_NPAGES];
    u32 conv_fr[160];
    u32 umb_fr[16];
    u32 hma_fr[16];
    u32 romc_fr[8];
    u32 romf_fr[16];
    u32 zero_fr;                    /* a page of 0xFF for unmapped reads */
    bool a20;
    int a20_local;
    bool a20_global;

    /* virtual cpu */
    bool vif;
    u32 vflags;                     /* guest's view of IOPL, NT, AC, ID */
    int hle_mode;                   /* MODE_DIRECT / MODE_STUB during a service */
    u8 hle_len;                     /* length of the trapping INT instruction */
    u8 hle_vec;                     /* vector being serviced */
    u32 traps, ints, irqs_delivered;
    u32 gp_unknown;
    u32 io_lin;                     /* linear CS:IP of the port instruction being emulated */
    u32 io_len;                     /* ... and its length */
    u32 io_sleep;                   /* ms to sleep after it (status polling) */
    bool cpu_bound;                 /* the program ran its own code for a while before this trap */
    bool emu_touch;                 /* the instruction interpreted touched a port or trapped memory */
    bool emu_stop;                  /* ... and the burst must end after it (an interrupt is due, TF) */
    u64 io_last, tsc_per_us;        /* interpreted port accesses keep the ISA bus's pace */
    bool no_burst;                  /* never interpret on after a trap */
    u64 last_host_ms;
    u64 pause_start, pause_total;   /* pit ticks */
    bool halted;
    u64 wait_deadline;              /* INT 15h/86h in progress */
    char e9_line[160];              /* debug port E9 line buffer */
    u32 e9_len;

    /* devices */
    struct vpic pic[2];
    struct vpit pit;
    struct vkbd kbd;
    struct vcmos cmos;
    struct vdma dma;
    struct vsb sb;
    struct vspk spk;
    struct vvga vga;
    struct vmouse mouse;
    u8 port92;
    /* game port (201h): a write fires the four one-shots; each stays high for
     * a time set by its axis (nothing connected: as if centred) */
    bool joy_fired;
    u64 joy_fire_time;
    u32 joy_dur[4];
    /* MPU-401 in UART mode, forwarded to the General MIDI synth */
    bool mpu_uart;
    u8 mpu_ack;
    bool mpu_ack_pending;
    u8 midi_status, midi_d[2], midi_n;
    bool midi_sysex;
    u64 rtc_base_us;                /* host time at VM start */
    u64 rtc_last_us;                /* the clock as last read (it never steps back) */
    u64 rtc_base_unix;
    char dbg_line[160];
    u32 dbg_len;
    u32 unhandled_ports;
    u16 last_bad_port;

    /* DOS, EMS, XMS */
    struct vdos dos;
    struct vmscdex cd;
    struct vfloppy fdb[2];          /* INT 13h diskette state per drive (diskbios.c) */
    struct dpmi *dpmi;              /* DPMI host state, NULL until INT 2Fh/1687h entry is used */
    struct emshandle ems[EMS_HANDLES];
    u16 ems_map_h[4], ems_map_p[4];
    u32 ems_used_pages;
    u8 ems_saved[EMS_HANDLES][16];
    bool ems_saved_valid[EMS_HANDLES];
    struct xmsblock xms[XMS_HANDLES];
    u32 xms_used_kb;
    bool hma_used;

    /* shared with the host */
    struct vm_shared *sh;
    u8 *sh_mem;
    u32 sh_size;
    struct kobj *sh_section;
    u32 fb_max_w, fb_max_h;
    u32 frame_seq;
    u64 last_render;
    u32 blink_phase;
    bool refresh_req;
    bool rendering;                 /* the device thread is drawing a frame without the lock */
};

/* ------------------------------------------------------------------ memory */
u8 *vm_ptr(struct vm *vm, u32 lin);                 /* RAM/ROM page -> kernel pointer, else NULL */
u8 *vm_ptr_w(struct vm *vm, u32 lin);               /* writable RAM only */
u8 vm_rd8(struct vm *vm, u32 lin);
u16 vm_rd16(struct vm *vm, u32 lin);
u32 vm_rd32(struct vm *vm, u32 lin);
void vm_wr8(struct vm *vm, u32 lin, u8 v);
void vm_wr16(struct vm *vm, u32 lin, u16 v);
void vm_wr32(struct vm *vm, u32 lin, u32 v);
void vm_read(struct vm *vm, u32 lin, void *buf, u32 n);
u32 mscdex_init(struct vm *vm);                         /* -> far pointer of the CD driver header */
void mscdex_driver(struct vm *vm, struct regs *r, int id); /* SV_CD_STRAT / SV_CD_INTR */
bool vm_mscdex(struct vm *vm, struct regs *r);
void vm_write(struct vm *vm, u32 lin, const void *buf, u32 n);
int vm_strget(struct vm *vm, u32 lin, char *buf, u32 n);  /* ASCIIZ, returns length or -1 */
static inline u32 LIN(u16 seg, u16 off) { return ((u32)seg << 4) + off; }
void vm_set_pte(struct vm *vm, u32 page, u32 frame, u32 flags);
void vm_set_a20(struct vm *vm, bool on);
void vm_map_ems(struct vm *vm, int phys);
bool vm_should_stop(struct vm *vm);

/* stack helpers on SS:SP (16-bit, wrapping) */
void vpush16(struct vm *vm, struct regs *r, u16 v);
u16 vpop16(struct vm *vm, struct regs *r);

/* ------------------------------------------------------------------ monitor */
u32 vm_get_flags(struct vm *vm, struct regs *r);            /* guest-visible FLAGS */
void vm_set_flags(struct vm *vm, struct regs *r, u32 f, bool full32);
void vm_soft_int(struct vm *vm, struct regs *r, u8 vec, u16 ret_ip);   /* reflect through the IVT */
void vm_hle_return(struct vm *vm, struct regs *r);          /* finish a stub-mode service (IRET) */
void vm_make_frame(struct vm *vm, struct regs *r);          /* direct-mode service -> stub mode */
void vm_far_call(struct vm *vm, struct regs *r, u16 seg, u16 off, int ret_id);
void vm_raise_irq(struct vm *vm, int irq);
void vm_lower_irq(struct vm *vm, int irq);
void vm_wake(struct vm *vm);
void vm_wait(struct vm *vm, u32 max_ms);
void vm_terminate(struct vm *vm, u32 code, const char *why);
void vm_crash(struct vm *vm, struct regs *r, const char *why);
bool vm_ivt_is_stub(struct vm *vm, u8 vec);
u8 vm_in(struct vm *vm, u16 port);
void vm_out(struct vm *vm, u16 port, u8 val);
extern struct vm *vm_current(void);

/* ------------------------------------------------------------------ time */
u64 host_pit_now(void);                                      /* 1.193182 MHz host clock */
u64 vm_now(struct vm *vm);                                   /* same, stopped while paused */
#define PIT_HZ 1193182u
u32 pit_to_ms(u64 t);
u64 ms_to_pit(u32 ms);
u64 us_to_pit(u32 us);
u8 gameport_read(struct vm *vm);
void gameport_write(struct vm *vm);
void gameport_bios(struct vm *vm, int which, u16 *out);

/* ------------------------------------------------------------------ devices */
void pic_init_vm(struct vm *vm);
u8 pic_read(struct vm *vm, u16 port);
void pic_write(struct vm *vm, u16 port, u8 v);
int pic_pending(struct vm *vm);                              /* irq number or -1 */
void pic_ack(struct vm *vm, int irq);                        /* delivered: IRR -> ISR */
void vpic_eoi(struct vm *vm, int irq);
u8 pic_vector(struct vm *vm, int irq);

void pit_init_vm(struct vm *vm);
u8 pit_read(struct vm *vm, u16 port);
void pit_write(struct vm *vm, u16 port, u8 v);
void pit_update(struct vm *vm);                              /* raise IRQ0 when due */
u64 pit_next_event(struct vm *vm);
u64 vm_owed_lag(struct vm *vm, u64 now);                     /* age of the oldest event owed to the program */
u64 vm_timer_now(struct vm *vm, u64 now);                    /* now, less the timer ticks still owed */
bool pit_out2(struct vm *vm);
u32 pit_freq2(struct vm *vm);

void kbd_init_vm(struct vm *vm);
u8 kbd_read(struct vm *vm, u16 port);
void kbd_write(struct vm *vm, u16 port, u8 v);
void kbd_update(struct vm *vm);
void kbd_host_key(struct vm *vm, u8 scan);
u64 kbd_next_event(struct vm *vm);

void cmos_init_vm(struct vm *vm);
u8 cmos_read(struct vm *vm, u16 port);
void cmos_write(struct vm *vm, u16 port, u8 v);
void cmos_update(struct vm *vm);

void dma_init_vm(struct vm *vm);
u8 dma_read(struct vm *vm, u16 port);
void dma_write(struct vm *vm, u16 port, u8 v);
u32 dma_transfer(struct vm *vm, int ch, u8 *buf, u32 n, bool *tc);  /* device read from memory */
u32 dma_remaining(struct vm *vm, int ch);

void sb_init_vm(struct vm *vm);
u8 sb_read(struct vm *vm, u16 port);
void sb_write(struct vm *vm, u16 port, u8 v);
void sb_update(struct vm *vm);                               /* raise the IRQ at block ends */
u64 sb_owed_lag(struct vm *vm, u64 now);
void sb_pump(struct vm *vm);                                 /* device thread: move audio */
u64 sb_next_event(struct vm *vm);
u8 opl_read(struct vm *vm, u16 port);
void opl_port_write(struct vm *vm, u16 port, u8 v);
void sb_close_vm(struct vm *vm);

void spk_init_vm(struct vm *vm);
void spk_port61(struct vm *vm, u8 old, u8 nv);
void spk_event(struct vm *vm);
void spk_pump(struct vm *vm);

/* ------------------------------------------------------------------ VGA */
int vga_init_vm(struct vm *vm);
void vga_free_vm(struct vm *vm);
u8 vga_read_port(struct vm *vm, u16 port);
void vga_write_port(struct vm *vm, u16 port, u8 v);
u8 vga_mem_read(struct vm *vm, u32 lin);
void vga_mem_write(struct vm *vm, u32 lin, u8 v);
bool vga_mem_decoded(struct vm *vm, u32 lin);
void vga_update_map(struct vm *vm);
bool vga_plane_fault(struct vm *vm, u32 addr);
void vga_sync_shadows(struct vm *vm, bool all);
void vga_timing(struct vm *vm);
void vga_latch(struct vm *vm);
u64 vga_owed_lag(struct vm *vm, u64 now);
u64 vga_beam_now(struct vm *vm);                             /* the beam the polling program sees */
void vga_mark_dirty(struct vm *vm);
void vga_set_mode_regs(struct vm *vm, const u8 *tbl);        /* 64-byte parameter table */
void vga_render(struct vm *vm, u32 *fb, u32 stride, u32 *w, u32 *h, int *text_cols, int *text_rows, bool unlock);
void vga_bios_init(struct vm *vm);
int vga_int10(struct vm *vm, struct regs *r);
void vga_tty_out(struct vm *vm, u8 ch, u8 attr, bool use_attr);
void vga_write_font_rom(struct vm *vm);
u32 vga_text_snapshot(struct vm *vm, char *out, u32 max);
void vm_log_screen(struct vm *vm, const char *what);
/* INT 2Fh AH=15h (MSCDEX); weak default in mscdex.c, true = handled */
bool vm_mscdex(struct vm *vm, struct regs *r);
bool vga_is_text(struct vm *vm);
u8 vga_bda_mode(struct vm *vm);

/* ------------------------------------------------------------------ instruction emulation */
u32 vga_raster(struct vm *vm, u8 (*start)[3], struct rastev *ev);  /* mid-frame palette changes to show */
bool emu_mem_insn(struct vm *vm, struct regs *r);            /* faulting memory instruction */
void emu_burst(struct vm *vm, struct regs *r);               /* ... and on, after a trap */
void vm_update_devices(struct vm *vm);
void vm_idle_sleep(struct vm *vm, u32 ms);                   /* sleep as a waiting program */                       /* virtual devices up to now */
bool vm_irq_due(struct vm *vm);                              /* an interrupt the program would take now */

/* ------------------------------------------------------------------ BIOS */
void bios_init(struct vm *vm);
int bios_int(struct vm *vm, struct regs *r, u8 vec);         /* default handlers 00-1Fh, 70-77h */
void diskbios_init(struct vm *vm);                            /* diskbios.c: INT 13h diskettes, INT 1Eh */
int bios_int13_floppy(struct vm *vm, struct regs *r);
int dos_absdisk(struct vm *vm, struct regs *r, bool write);   /* INT 25h / 26h */
int dos_int24_ret(struct vm *vm, struct regs *r);             /* SV_INT24_RET */
void bios_irq_fast(struct vm *vm, struct regs *r, int irq);   /* default IRQ handler, no V86 frame */
bool bios_irq_can_fast(struct vm *vm, int irq);
u16 bios_key_peek(struct vm *vm, bool remove);               /* 0 when the buffer is empty */
bool bios_key_push(struct vm *vm, u16 code);
void bios_tick(struct vm *vm);
void bios_int09_work(struct vm *vm);
int bios_int8_cont(struct vm *vm, struct regs *r);

/* ------------------------------------------------------------------ DOS */
void dos_init(struct vm *vm);
int dos_int(struct vm *vm, struct regs *r, u8 vec);          /* 20h..2Fh */
int dos_int21(struct vm *vm, struct regs *r);
int dos_exit_vm(struct vm *vm, struct regs *r);
void dos_close_all(struct vm *vm);
int dos_call5(struct vm *vm, struct regs *r);
int dos_casemap(struct vm *vm, struct regs *r);
/* files (dosfile.c) */
int dosf_int21(struct vm *vm, struct regs *r, bool *handled);
void dosf_init(struct vm *vm);
void dosf_close_psp(struct vm *vm, u16 psp);
void dosf_inherit(struct vm *vm, u16 parent, u16 child, bool copy);
int dos_resolve(struct vm *vm, const char *in, char *out, bool *isdev, int *dev);  /* DOS path -> vfs path */
int dos_err(int vfs_err);
u16 dos_psp_handle(struct vm *vm, u16 h);                   /* JFT lookup: sft index or 0xFF */
int dos_con_write(struct vm *vm, const u8 *buf, u32 n);
int dos_con_read(struct vm *vm, struct regs *r, u8 *buf, u32 n, u32 *got);
/* processes and memory (dosproc.c) */
int dosp_int21(struct vm *vm, struct regs *r, bool *handled);
void dosp_init(struct vm *vm);
int dos_mcb_alloc(struct vm *vm, u16 paras, u16 owner, u16 *seg, u16 *largest);
int dos_mcb_free(struct vm *vm, u16 seg);
int dos_mcb_resize(struct vm *vm, u16 seg, u16 paras, u16 *largest);
void dos_mcb_free_owner(struct vm *vm, u16 owner);
int dos_exec_root(struct vm *vm, struct regs *r, const char *path, const char *tail);
int dos_terminate(struct vm *vm, struct regs *r, u8 code, u8 type, u16 keep_paras);
void dos_set_error(struct vm *vm, u16 code);
u32 dos_umb_free_paras(struct vm *vm);
int dos_umb_alloc(struct vm *vm, u16 paras, u16 *seg, u16 *largest);
int dos_umb_free(struct vm *vm, u16 seg);

/* ------------------------------------------------------------------ mouse, EMS, XMS */
void mouse_init_vm(struct vm *vm);
int mouse_int33(struct vm *vm, struct regs *r);
void mouse_host(struct vm *vm, int x, int y, u32 buttons, u32 flags);
bool mouse_try_callback(struct vm *vm, struct regs *r);
int mouse_callback_ret(struct vm *vm, struct regs *r);
void mouse_overlay(struct vm *vm, u32 *fb, u32 stride, u32 w, u32 h, bool text, int cols, int rows);
void mouse_mode_changed(struct vm *vm);

void ems_init_vm(struct vm *vm);
int ems_int67(struct vm *vm, struct regs *r);
void ems_free_vm(struct vm *vm);
int xms_call(struct vm *vm, struct regs *r);
void xms_free_vm(struct vm *vm);

/* ------------------------------------------------------------------ DPMI host (dpmi.c) */
void dpmi_int2f_1687(struct vm *vm, struct regs *r);         /* installation check */
int dpmi_service(struct vm *vm, struct regs *r, int id);     /* SV_DPMI_* stubs (real mode) */
void dpmi_exception(struct vm *vm, struct regs *r);          /* any trap from protected mode */
bool dpmi_page_fault(struct vm *vm, struct regs *r, u32 addr);  /* trapped memory from protected mode */
void dpmi_before_return(struct vm *vm, struct regs *r);      /* protected mode: virtual IRQs, frame check */
bool dpmi_rm_irq(struct vm *vm, struct regs *r, int irq, u8 vec);  /* V86: IRQ owned by a PM handler? */
void dpmi_psp_exit(struct vm *vm, u16 psp);                  /* DOS is terminating this PSP */
void dpmi_free_vm(struct vm *vm);
bool dpmi_read(struct vm *vm, u32 lin, void *buf, u32 n);     /* any linear address of the VM process */
bool dpmi_write(struct vm *vm, u32 lin, const void *buf, u32 n);
bool emu_mem_insn_pm(struct vm *vm, struct regs *r, const u32 *base, bool cs32);  /* bases ES CS SS DS FS GS */

/* ------------------------------------------------------------------ host interface */
void vmref_get(struct vm *vm);
void vmref_put(struct vm *vm);
int vm_create(const char *path, const char *args, const char *cwd, u32 flags, struct vm **out);
void vm_render_frame(struct vm *vm, bool force, bool unlock);
void vm_cpu_calibrate(void);
void vm_cpu_setup(struct vm *vm);
bool vm_cpu_calib_start(struct vm *vm, struct regs *frame);  /* run the speed measurement before the program */
int vm_cpu_calib(struct vm *vm, struct regs *r);             /* SV_CALIB */
void vm_cpu_throttle(struct vm *vm);
int vm_save_bmp(struct vm *vm, const char *path);
void vm_debug_port(struct vm *vm, u8 v);
void vm_log(struct vm *vm, const char *fmt, ...);
void v86_test_start(void);

extern u32 v86_log_level;
#define VLOG(vm, ...) vm_log(vm, __VA_ARGS__)

#endif
