#include "kernel.h"
#include "display.h"
#include "fs.h"
#include "proc.h"
#include "devices.h"
#include "v86.h"

struct bootinfo *bootinfo;
volatile int system_state;
void tsc_calibrate(void);
void drivers_init(void);
void late_init(void);
void splash_draw(const char *status);

static void banner(void)
{
    klog(LOG_SYS, "%s version %s starting", OS_NAME, OS_VERSION);
    klog(LOG_SYS, "CPU: %s %s family %u model %u stepping %u", cpu.vendor, cpu.brand, cpu.family, cpu.model,
         cpu.stepping);
    klog(LOG_SYS, "CPU features:%s%s%s%s%s%s%s%s%s", cpu.fpu ? " fpu" : "", cpu.tsc ? " tsc" : "",
         cpu.pse ? " pse" : "", cpu.pge ? " pge" : "", cpu.vme ? " vme" : "", cpu.mmx ? " mmx" : "",
         cpu.fxsr ? " fxsr" : "", cpu.sse ? " sse" : "", cpu.sse2 ? " sse2" : "");
}

void kmain(u32 magic, u32 bi_phys)
{
    log_init_early();
    serial_puts("\n" OS_NAME " kernel entered\n");
    if (magic != BOOTINFO_MAGIC) {
        serial_puts("bad boot magic; halting\n");
        for (;;)
            hlt();
    }
    bootinfo = PHYS2VIRT(bi_phys);
    cpu_detect();
    gdt_init();
    idt_init();
    fpu_init();
    banner();
    klog(LOG_SYS, "boot: drive %02x partition LBA %u kernel %u bytes, A20 method %u, boot menu %u",
         bootinfo->boot_drive, bootinfo->part_lba, bootinfo->kernel_size, bootinfo->a20_method,
         bootinfo->menu_choice);
    pmm_init(bootinfo);
    vmm_init();
    heap_init();
    display_init();
    if (bootinfo->flags & BIF_LOGGED) {
        fbcon_clear(0);
        log_screen_echo = 1;
    } else {
        splash_draw("Starting " OS_NAME "...");
    }
    sched_init();
    proc_init();
    pic_init();
    pit_init();
    sti();
    tsc_calibrate();
    klog(LOG_SYS, "TSC: %u MHz", (u32)udiv64(cpu.tsc_hz, 1000000, NULL));
    rtc_init();
    klog(LOG_SYS, "memory: %u KB free of %u KB, kernel heap ready", pmm_free_pages() * 4, pmm_total_pages() * 4);

    drivers_init();
    late_init();

    system_state = 1;
    klog(LOG_SYS, "boot complete in %u ms", (u32)ticks);
    /* the boot thread becomes the system monitor */
    u64 last = 0;
    for (;;) {
        thread_sleep(5000);
        heap_check();
        if (ticks - last >= 60000) {
            last = ticks;
            klog(LOG_SYS, "monitor: uptime %u s, free %u KB, heap %u KB", (u32)(ticks / 1000), pmm_free_pages() * 4,
                 heap_used() / 1024);
        }
    }
}
