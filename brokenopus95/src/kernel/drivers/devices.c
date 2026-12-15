/* Device registry: every driver and every enumerated bus device registers
 * here; the Device Station app reads it through the device syscall. */
#include "kernel.h"
#include "devices.h"

#define MAX_DEVICES 96
static struct device devices[MAX_DEVICES];
static int ndev;

const char *devclass_names[DEVCLASS_COUNT] = {
    "Computer", "System devices", "Display adapters", "Monitors", "Keyboard", "Mouse",
    "Disk drives", "Hard disk controllers", "CD-ROM", "Floppy disk controllers", "Sound, video and game controllers",
    "Network adapters", "Ports (COM & LPT)", "Universal serial bus controllers", "Game ports", "Bridges",
    "Other devices", "Game controllers",
};

int device_add(const char *driver, const char *desc, int cls, int irq, int dma, u16 io, u16 iolen, u32 mem,
               u32 memlen)
{
    u32 f = irq_save();
    if (ndev >= MAX_DEVICES) {
        irq_restore(f);
        return -1;
    }
    struct device *d = &devices[ndev];
    memset(d, 0, sizeof *d);
    d->id = ndev++;
    irq_restore(f);
    d->cls = cls;
    strlcpy(d->driver, driver ? driver : "", sizeof d->driver);
    strlcpy(d->desc, desc ? desc : "Unknown device", sizeof d->desc);
    d->irq = irq ? irq : -1;
    d->dma = dma ? dma : -1;
    d->io_base = io;
    d->io_len = iolen;
    d->mem_base = mem;
    d->mem_len = memlen;
    d->working = true;
    d->parent = -1;
    strcpy(d->status, "This device is working properly.");
    klog(LOG_DRV, "device %d: [%s] %s irq %d dma %d io %04x-%04x mem %08x", d->id, devclass_names[cls], d->desc,
         d->irq, d->dma, io, io + (iolen ? iolen - 1 : 0), mem);
    return d->id;
}

struct device *device_get(int id)
{
    if (id < 0 || id >= ndev)
        return NULL;
    return &devices[id];
}

void device_set_status(int id, bool working, int problem, const char *status)
{
    struct device *d = device_get(id);
    if (!d)
        return;
    d->working = working;
    d->problem = problem;
    if (status)
        strlcpy(d->status, status, sizeof d->status);
    klog(LOG_DRV, "device %d (%s): %s", id, d->desc, d->status);
}

int device_count(void) { return ndev; }

int device_find_pci(u8 bus, u8 slot, u8 func)
{
    for (int i = 0; i < ndev; i++)
        if (devices[i].is_pci && devices[i].bus == bus && devices[i].slot == slot && devices[i].func == func)
            return i;
    return -1;
}
