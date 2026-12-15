#include "kernel.h"

struct cpu_features cpu;
u8 fpu_default_state[512] ALIGNED(16);

void cpu_detect(void)
{
    u32 a, b, c, d;
    memset(&cpu, 0, sizeof cpu);
    /* CPUID exists if EFLAGS.ID can be toggled */
    u32 f1 = read_eflags();
    __asm__ volatile("pushl %0; popfl" ::"r"(f1 ^ EFLAGS_ID));
    u32 f2 = read_eflags();
    __asm__ volatile("pushl %0; popfl" ::"r"(f1));
    if (!((f1 ^ f2) & EFLAGS_ID)) {
        strcpy(cpu.vendor, "i486");
        cpu.fpu = true;
        return;
    }
    cpuid(0, &a, &b, &c, &d);
    u32 maxleaf = a;
    memcpy(cpu.vendor, &b, 4);
    memcpy(cpu.vendor + 4, &d, 4);
    memcpy(cpu.vendor + 8, &c, 4);
    if (maxleaf >= 1) {
        cpuid(1, &a, &b, &c, &d);
        cpu.stepping = a & 15;
        cpu.model = (a >> 4) & 15;
        cpu.family = (a >> 8) & 15;
        if (cpu.family == 15)
            cpu.family += (a >> 20) & 0xFF;
        if (cpu.family >= 6)
            cpu.model |= ((a >> 16) & 15) << 4;
        cpu.fpu = d & 1;
        cpu.vme = (d >> 1) & 1;
        cpu.pse = (d >> 3) & 1;
        cpu.tsc = (d >> 4) & 1;
        cpu.pae = (d >> 6) & 1;
        cpu.apic = (d >> 9) & 1;
        cpu.pge = (d >> 13) & 1;
        cpu.cmov = (d >> 15) & 1;
        cpu.mmx = (d >> 23) & 1;
        cpu.fxsr = (d >> 24) & 1;
        cpu.sse = (d >> 25) & 1;
        cpu.sse2 = (d >> 26) & 1;
    }
    cpuid(0x80000000, &a, &b, &c, &d);
    if (a >= 0x80000004) {
        u32 *br = (u32 *)cpu.brand;
        cpuid(0x80000002, &br[0], &br[1], &br[2], &br[3]);
        cpuid(0x80000003, &br[4], &br[5], &br[6], &br[7]);
        cpuid(0x80000004, &br[8], &br[9], &br[10], &br[11]);
        cpu.brand[48] = 0;
    }
}

void fpu_init(void)
{
    u32 cr0 = read_cr0();
    cr0 &= ~(1u << 2);      /* EM */
    cr0 |= (1u << 1) | (1u << 5); /* MP, NE */
    /* WP: the kernel honours read-only user pages too, so a system call
     * handed a pointer into code (or a shared DLL) fails instead of
     * writing there for every process */
    cr0 |= 1u << 16;
    cr0 &= ~(1u << 3);      /* TS */
    write_cr0(cr0);
    if (cpu.fxsr) {
        u32 cr4 = read_cr4();
        cr4 |= (1u << 9);   /* OSFXSR */
        if (cpu.sse)
            cr4 |= (1u << 10); /* OSXMMEXCPT */
        write_cr4(cr4);
    }
    __asm__ volatile("fninit");
    fpu_save(fpu_default_state);
    fpu_restore(fpu_default_state);
}

void fpu_save(void *area)
{
    if (cpu.fxsr)
        __asm__ volatile("fxsave (%0)" ::"r"(area) : "memory");
    else
        __asm__ volatile("fnsave (%0); frstor (%0)" ::"r"(area) : "memory");
}

void fpu_restore(void *area)
{
    if (cpu.fxsr)
        __asm__ volatile("fxrstor (%0)" ::"r"(area) : "memory");
    else
        __asm__ volatile("frstor (%0)" ::"r"(area) : "memory");
}
