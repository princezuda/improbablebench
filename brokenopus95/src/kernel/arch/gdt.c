#include "kernel.h"

struct tss {
    u32 prev, esp0, ss0, esp1, ss1, esp2, ss2, cr3, eip, eflags;
    u32 eax, ecx, edx, ebx, esp, ebp, esi, edi;
    u32 es, cs, ss, ds, fs, gs, ldt;
    u16 trap, iomap_base;
} PACKED;

/* main TSS followed by the interrupt redirection map and I/O bitmap */
struct tss_full {
    struct tss t;
    u8 intredir[32];
    u32 iomap[2048 + 1];            /* 65536 ports / 32 + terminator */
} PACKED;

static u64 gdt[16] ALIGNED(8);
static struct tss_full main_tss ALIGNED(128);
static struct tss df_tss ALIGNED(128);
static u8 df_stack[8192] ALIGNED(16);
extern void double_fault_task(void);

static u64 make_desc(u32 base, u32 limit, u8 access, u8 flags)
{
    u64 d = 0;
    d |= limit & 0xFFFF;
    d |= (u64)(base & 0xFFFFFF) << 16;
    d |= (u64)access << 40;
    d |= (u64)((limit >> 16) & 0xF) << 48;
    d |= (u64)(flags & 0xF) << 52;
    d |= (u64)((base >> 24) & 0xFF) << 56;
    return d;
}

void gdt_init(void)
{
    gdt[0] = 0;
    gdt[1] = make_desc(0, 0xFFFFF, 0x9A, 0xC);     /* 0x08 kernel code */
    gdt[2] = make_desc(0, 0xFFFFF, 0x92, 0xC);     /* 0x10 kernel data */
    gdt[3] = make_desc(0, 0xFFFFF, 0xFA, 0xC);     /* 0x18 user code */
    gdt[4] = make_desc(0, 0xFFFFF, 0xF2, 0xC);     /* 0x20 user data */
    memset(&main_tss, 0, sizeof main_tss);
    main_tss.t.ss0 = SEL_KDATA;
    main_tss.t.esp0 = 0;
    main_tss.t.iomap_base = offsetof(struct tss_full, iomap);
    memset(main_tss.iomap, 0xFF, sizeof main_tss.iomap);   /* trap every port */
    gdt[5] = make_desc((u32)&main_tss, sizeof main_tss - 1, 0x89, 0x0);
    /* double fault task: fresh stack, kernel page directory */
    memset(&df_tss, 0, sizeof df_tss);
    df_tss.esp0 = df_tss.esp = (u32)df_stack + sizeof df_stack - 16;
    df_tss.ss0 = df_tss.ss = SEL_KDATA;
    df_tss.ds = df_tss.es = df_tss.fs = df_tss.gs = SEL_KDATA;
    df_tss.cs = SEL_KCODE;
    df_tss.eip = (u32)double_fault_task;
    df_tss.eflags = 0x2;
    df_tss.cr3 = read_cr3();
    df_tss.iomap_base = sizeof(struct tss);
    gdt[6] = make_desc((u32)&df_tss, sizeof df_tss - 1, 0x89, 0x0);
    gdt[7] = make_desc(0, 0xFFF, 0xF2, 0x4);        /* 0x38|3 TEB, patched per thread */
    gdt[8] = 0;                                     /* 0x40 LDT (set when used) */
    gdt[9] = make_desc(0, 0xFFFF, 0x9A, 0x0);       /* 0x48 16-bit kernel code */
    gdt[10] = make_desc(0, 0xFFFF, 0x92, 0x0);      /* 0x50 16-bit kernel data */

    struct { u16 limit; u32 base; } PACKED gdtr = { sizeof gdt - 1, (u32)gdt };
    __asm__ volatile("lgdt %0" ::"m"(gdtr));
    __asm__ volatile(
        "ljmp $0x08, $1f\n1:\n"
        "mov $0x10, %%ax\n"
        "mov %%ax, %%ds\n mov %%ax, %%es\n mov %%ax, %%fs\n mov %%ax, %%gs\n mov %%ax, %%ss\n"
        ::: "eax", "memory");
    __asm__ volatile("ltr %%ax" ::"a"(SEL_TSS));
}

void gdt_update_df_cr3(u32 cr3) { df_tss.cr3 = cr3; }

void gdt_set_teb(u32 base)
{
    gdt[7] = make_desc(base, 0xFFF, 0xF2, 0x4);
}

void gdt_set_ldt(u32 base, u32 limit)
{
    if (!base) {
        gdt[8] = 0;
        __asm__ volatile("lldt %%ax" ::"a"(0) : "memory");
        return;
    }
    gdt[8] = make_desc(base, limit, 0x82, 0x0);
    /* Win16: the memory clobber keeps the gdt[8] store ahead of the lldt */
    __asm__ volatile("lldt %%ax" ::"a"(SEL_LDT) : "memory");
}

void tss_set_kstack(u32 esp0) { main_tss.t.esp0 = esp0; }
u32 *tss_iomap(void) { return (u32 *)((u8 *)&main_tss + offsetof(struct tss_full, iomap)); }

/* state of the task interrupted by a double fault */
void tss_get_main_state(u32 *out)
{
    out[0] = main_tss.t.eip;
    out[1] = main_tss.t.esp;
    out[2] = main_tss.t.ebp;
    out[3] = main_tss.t.eax;
    out[4] = main_tss.t.ebx;
    out[5] = main_tss.t.ecx;
    out[6] = main_tss.t.edx;
    out[7] = main_tss.t.esi;
    out[8] = main_tss.t.edi;
    out[9] = main_tss.t.eflags;
    out[10] = main_tss.t.cs;
    out[11] = main_tss.t.cr3;
}
