/* Temporary weak implementations so the kernel links while subsystems are
 * brought up one at a time. Real implementations override these. */
#include "kernel.h"
#include "proc.h"
#include "fs.h"
#include "display.h"
#include "v86.h"

#define WEAK __attribute__((weak))

WEAK struct list all_processes = LIST_INIT(all_processes);
WEAK struct process *kernel_process;
WEAK void proc_init(void) {}
WEAK void proc_destroy(struct process *p) { (void)p; }
WEAK void user_exception(struct regs *r) { panic_regs(r, "user exception with no process support"); }
WEAK void syscall_dispatch(struct regs *r) { r->eax = (u32)-1; }
WEAK bool proc_describe_addr(struct process *p, u32 a, char *b, size_t n) { (void)p; (void)a; (void)b; (void)n; return false; }
WEAK bool vmm_page_fault(struct regs *r) { (void)r; return false; }
WEAK void user_release_locks(struct thread *t) { (void)t; }
WEAK void v86_exception(struct regs *r) { panic_regs(r, "v86 exception"); }
WEAK void v86_before_return(struct regs *r) { (void)r; }
WEAK void v86_enter_kernel(void) {}
WEAK void v86_timer_tick(void) {}
WEAK void v86_thread_exit(struct thread *t) { (void)t; }
WEAK int vfs_ready(void) { return 0; }
WEAK int vfs_append(const char *p, const void *d, u32 l) { (void)p; (void)d; (void)l; return -1; }
WEAK int vfs_mkdir(const char *p) { (void)p; return -1; }
WEAK int vfs_stat(const char *p, struct vfs_stat *s) { (void)p; (void)s; return -1; }
WEAK int vfs_unlink(const char *p) { (void)p; return -1; }
WEAK int vfs_rename(const char *a, const char *b) { (void)a; (void)b; return -1; }
WEAK void fs_panic_flush(void) {}
WEAK void drivers_init(void) {}
WEAK void late_init(void) {}
WEAK void splash_draw(const char *s) { (void)s; }

WEAK void reboot(void)
{
    cli();
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++)
        ;
    outb(0x64, 0xFE);
    outb(0xCF9, 0x06);
    struct { u16 l; u32 b; } PACKED z = { 0, 0 };
    __asm__ volatile("lidt %0; int $3" ::"m"(z));
    for (;;)
        hlt();
}

WEAK void poweroff(void)
{
    cli();
    outw(0x604, 0x2000);    /* QEMU */
    outw(0xB004, 0x2000);   /* Bochs, older QEMU */
    outw(0x4004, 0x3400);   /* VirtualBox */
    for (;;)
        hlt();
}
WEAK bool v86_page_fault(struct regs *r, u32 addr) { (void)r; (void)addr; return false; }

/* subsystems written separately: each real implementation overrides these */
#include "sound.h"
WEAK void sound_init(void) {}
WEAK bool sound_present(void) { return false; }
WEAK int snd_open(u32 rate, u32 ch, u32 bits) { (void)rate; (void)ch; (void)bits; return -1; }
WEAK int snd_write(int s, const void *b, u32 n, bool block) { (void)s; (void)b; (void)block; return (int)n; }
WEAK u32 snd_queued(int s) { (void)s; return 0; }
WEAK u64 snd_played(int s) { (void)s; return 0; }
WEAK void snd_reset(int s) { (void)s; }
WEAK void snd_close(int s) { (void)s; }
WEAK void snd_volume(int s, u32 l, u32 r) { (void)s; (void)l; (void)r; }
WEAK void opl_write(u32 reg, u32 val) { (void)reg; (void)val; }
WEAK u8 opl_status(void) { return 0; }
WEAK void opl_reset(void) {}
WEAK void midi_short(u32 m) { (void)m; }
WEAK void net_init(void) {}
WEAK void registry_init(void) {}
WEAK void registry_flush(void) {}
WEAK void console_init(void) {}
WEAK void v86_init(void) {}
