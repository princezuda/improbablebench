#include "kernel.h"
#include "display.h"
#include "fs.h"
#include "devices.h"
#include "joystick.h"
#include "input.h"
#include "proc.h"
#include "cdrom.h"
#include "floppy.h"

void ata_init(void);
void power_init(void);
void sound_init(void);
void net_init(void);
void registry_init(void);
void console_init(void);
void v86_init(void);
void soak_monitor(void *arg);

void splash_draw(const char *status)
{
    if (!disp.fb || disp.text_only)
        return;
    /* sky gradient with the infinity mark, drawn from parameters */
    int w = disp.width, h = disp.height;
    for (int y = 0; y < h; y++) {
        u32 t = y * 255 / h;
        u32 c = ((0x10 + t / 6) << 16) | ((0x30 + t / 3) << 8) | (0x90 + t / 3);
        fb_fill(0, y, w, 1, c);
    }
    /* infinity: two rings drawn with a thick parametric curve */
    int cx = w / 2, cy = h / 2 - 40, R = h / 10;
    for (int a = 0; a < 3600; a++) {
        /* lemniscate of Gerono style figure eight lying on its side */
        int s = a % 3600;
        int x = cx + (int)((s < 1800 ? 1 : -1) * 0);
        (void)x;
    }
    for (int ring = -1; ring <= 1; ring += 2) {
        int rx = cx + ring * R, ry = cy;
        for (int y = -R - 6; y <= R + 6; y++)
            for (int x = -R - 6; x <= R + 6; x++) {
                int d2 = x * x + y * y;
                if (d2 <= (R + 5) * (R + 5) && d2 >= (R - 5) * (R - 5))
                    fb_fill(rx + x, ry + y, 1, 1, ring < 0 ? 0xFFD040 : 0x40E0FF);
            }
    }
    const char *title = OS_NAME;
    fbcon_draw_text(cx - (int)strlen(title) * 4, cy + R + 30, title, 0xFFFFFF, 0xFFFFFFFF);
    if (status)
        fbcon_draw_text(cx - (int)strlen(status) * 4, h - 60, status, 0xE0E0FF, 0xFFFFFFFF);
}

void drivers_init(void)
{
    device_add("acpi", "Standard PC", DEVCLASS_COMPUTER, 0, 0, 0, 0, 0, 0);
    device_add("sys", "System timer", DEVCLASS_SYSTEM, 0, 0, 0x40, 4, 0, 0);
    device_add("sys", "Programmable interrupt controller", DEVCLASS_SYSTEM, 0, 0, 0x20, 2, 0, 0);
    device_add("sys", "System CMOS/real time clock", DEVCLASS_SYSTEM, 8, 0, 0x70, 2, 0, 0);
    device_add("sys", "Direct memory access controller", DEVCLASS_SYSTEM, 0, 0, 0x00, 16, 0, 0);
    device_add("sys", "Numeric data processor", DEVCLASS_SYSTEM, 13, 0, 0xF0, 16, 0, 0);
    device_add("serial", "Communications Port (COM1)", DEVCLASS_PORTS, 4, 0, 0x3F8, 8, 0, 0);
    power_init();
    pci_init();
    ps2_init();
    joy_init();
    ata_init();
    fd_init();
    fs_init();
    fd_start();             /* A: and B: */
    cdrom_start();          /* CD-ROM letters after the hard-disk partitions */
    if (vfs_ready())
        log_start_flusher();
    sound_init();
    net_init();
    console_init();
    v86_init();
}

static void start_program(const char *path, const char *args)
{
    struct process *p;
    u32 tid;
    int r = pe_load_process(path, args, 0, &p, &tid);
    if (r < 0)
        klog(LOG_FAULT, "cannot start %s: error %d", path, -r);
}

static bool file_exists(const char *p)
{
    struct vfs_stat st;
    return vfs_stat(p, &st) >= 0;
}

#define SHELL_PATH "C:\\INFINITY\\SYSTEM\\INFSHELL.EXE"

#define INFSYS_PATH "C:\\INFINITY\\SYSTEM\\INFSYS.EXE"

static u32 start_program_pid(const char *path)
{
    struct process *p = NULL;
    u32 tid;
    int r = pe_load_process(path, NULL, 0, &p, &tid);
    if (r < 0) {
        klog(LOG_FAULT, "cannot start %s: error %d", path, -r);
        return 0;
    }
    return p ? p->pid : 0;
}

/* the window-system process and the shell are restarted if they die, like
 * the original's Explorer */
static void shell_watchdog(void *arg)
{
    extern u32 shell_pid;
    static u32 infsys_pid;
    u32 restarts = 0;
    bool have_infsys = file_exists(INFSYS_PATH);
    if (have_infsys)
        infsys_pid = start_program_pid(INFSYS_PATH);
    thread_sleep(300);
    /* without a shell the window system still runs, so GUI programs work */
    bool have_shell = file_exists(SHELL_PATH);
    if (have_shell)
        start_program(SHELL_PATH, NULL);
    for (;;) {
        thread_sleep(2000);
        if (have_infsys && infsys_pid && !proc_by_pid(infsys_pid)) {
            klog(LOG_FAULT, "the window system process (pid %u) is gone; restarting it", infsys_pid);
            infsys_pid = start_program_pid(INFSYS_PATH);
        }
        if (!have_shell || !shell_pid || proc_by_pid(shell_pid))
            continue;
        klog(LOG_FAULT, "the shell (pid %u) is gone; restarting it", shell_pid);
        shell_pid = 0;
        if (++restarts > 20) {
            klog(LOG_FAULT, "the shell keeps dying; giving up on restarts");
            return;
        }
        start_program(SHELL_PATH, NULL);
    }
}

void late_init(void)
{
    compositor_start();
    if (!vfs_ready())
        return;
    registry_init();
    joy_late_init();
    shared_modules_init();
    /* opt-in test programs: C:\INFINITY\<NAME>.CFG runs C:\INFINITY\SYSTEM\<NAME>.EXE */
    static const char *const tests[] = { "SELFTEST", "REGTEST", "NETTEST", "VIDTEST", "SNDTEST", "DOSTEST",
                                         "W16TEST", "CRTTEST", "STRESS", "UITEST", "DDTEST",
                                         "QBTEST", "SHTEST", "CCTEST", "APPTEST", "CDTEST", "WEBTEST",
                                         "JOYTEST", "WMTEST", "GAMETEST", "FAULTTEST", "FLOPPYTEST" };
    for (unsigned i = 0; i < sizeof tests / sizeof *tests; i++) {
        char cfg[64], exe[64];
        snprintf(cfg, sizeof cfg, "C:\\INFINITY\\%s.CFG", tests[i]);
        snprintf(exe, sizeof exe, "C:\\INFINITY\\SYSTEM\\%s.EXE", tests[i]);
        if (file_exists(cfg) && file_exists(exe))
            start_program(exe, NULL);
    }
    /* the UI and window-manager tests drive the window system themselves; otherwise the shell runs */
    if (!file_exists("C:\\INFINITY\\UITEST.CFG") && !file_exists("C:\\INFINITY\\WMTEST.CFG") &&
        (file_exists(SHELL_PATH) || file_exists(INFSYS_PATH)))
        thread_create_kernel("shellwatch", shell_watchdog, NULL, 14);
    /* opt-in sound self test: runs only when C:\INFINITY\SNDTEST.CFG exists */
    extern void sound_selftest_start(void);
    sound_selftest_start();
    /* opt-in soak monitor: with C:\INFINITY\SOAK.CFG it prints one line of
     * resource counts a minute, so a long run's trend can be read straight
     * from the log */
    if (file_exists("C:\\INFINITY\\SOAK.CFG"))
        thread_create_kernel("soakmon", soak_monitor, NULL, 14);
}

/* a flat line here over hours is the whole point: free memory, kernel heap,
 * committed pages, processes, threads, open handles and live kernel objects */
void soak_monitor(void *arg)
{
    extern u32 vm_commit_pages, vm_commit_peak;
    extern int thread_count_all(void);
    (void)arg;
    u32 min = 0;
    for (;;) {
        u32 handles = 0, objects = 0;
        u32 f = irq_save();
        struct list *it;
        list_for_each(it, &all_processes) {
            struct process *q = container_of(it, struct process, all_link);
            for (int i = 0; i < q->nhandles; i++)
                if (q->handles[i].obj)
                    handles++;
        }
        irq_restore(f);
        extern volatile int kobj_live[128];
        for (int i = 0; i < 128; i++)
            objects += kobj_live[i];
        int procs = proc_count();
        klog(LOG_SYS,
             "SOAK min %u: free %u KB, heap %u KB, commit %u KB (peak %u), procs %d, threads %d, handles %u, "
             "objects %u",
             min, pmm_free_pages() * 4, (u32)(heap_used() / 1024), vm_commit_pages * 4, vm_commit_peak * 4, procs,
             thread_count_all(), handles, objects);
        min++;
        thread_sleep(60000);
    }
}
