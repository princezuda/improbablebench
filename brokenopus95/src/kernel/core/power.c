/* Shut down, restart and emergency restart. Every path goes through the
 * file systems so the volumes are marked clean and ScanDisk is not needed. */
#include "kernel.h"
#include "fs.h"
#include "display.h"

void registry_flush(void);

static struct kobj *power_event;
static volatile int power_request;      /* 1 restart, 2 power off */

void system_shutdown(int mode)
{
    klog(LOG_SYS, "system %s requested", mode == 2 ? "shutdown" : "restart");
    system_state = 2;
    registry_flush();       /* the hives go out before the volumes are unmounted */
    log_flush_now();
    vfs_shutdown();
    if (disp.fb) {
        fbcon_panic_begin();
        fbcon_clear(0);
        fbcon_draw_text(disp.width / 2 - 23 * 4, disp.height / 2 - 8,
                        mode == 2 ? "It's now safe to turn off your computer." : "Restarting...", 0xFFA000,
                        0xFFFFFFFF);
    }
    mdelay(300);
    if (mode == 2)
        poweroff();
    reboot();
}

static void power_thread(void *arg)
{
    (void)arg;
    for (;;) {
        kwait_one(power_event, INFINITE);
        if (power_request)
            system_shutdown(power_request);
    }
}

/* callable from interrupt context */
void system_restart_request(void)
{
    power_request = 1;
    if (power_event)
        event_set(power_event);
    else
        reboot();
}

void power_init(void)
{
    power_event = event_create(false, false);
    thread_create_kernel("power", power_thread, NULL, 30);
}
