#ifndef INF_DEVICES_H
#define INF_DEVICES_H
#include "types.h"

enum {
    DEVCLASS_COMPUTER, DEVCLASS_SYSTEM, DEVCLASS_DISPLAY, DEVCLASS_MONITOR, DEVCLASS_KEYBOARD, DEVCLASS_MOUSE,
    DEVCLASS_DISK, DEVCLASS_HDC, DEVCLASS_CDROM, DEVCLASS_FLOPPY, DEVCLASS_SOUND, DEVCLASS_NET, DEVCLASS_PORTS,
    DEVCLASS_USB, DEVCLASS_GAMEPORT, DEVCLASS_BRIDGE, DEVCLASS_OTHER, DEVCLASS_GAMECTL, DEVCLASS_COUNT
};

struct device {
    int id;
    int cls;
    char driver[32];
    char desc[96];
    char status[96];
    int irq;                    /* -1 none */
    int dma;                    /* -1 none */
    u16 io_base, io_len;
    u16 io2_base, io2_len;
    u32 mem_base, mem_len;
    bool is_pci;
    u8 bus, slot, func;
    u16 vendor, device;
    u8 pci_class, pci_subclass, prog_if, revision;
    bool working;
    int problem;                /* 0 = none, else Windows-style problem code */
    int parent;
};

/* the exact record user mode receives from the device syscall */
struct device_info {
    int id, cls;
    char driver[32];
    char desc[96];
    char status[96];
    int irq, dma;
    u16 io_base, io_len, io2_base, io2_len;
    u32 mem_base, mem_len;
    u8 is_pci, bus, slot, func;
    u16 vendor, device;
    u8 pci_class, pci_subclass, prog_if, revision;
    u8 working;
    u8 pad[3];
    int problem, parent;
};

int device_add(const char *driver, const char *desc, int cls, int irq, int dma, u16 io, u16 iolen, u32 mem,
               u32 memlen);
struct device *device_get(int id);
void device_set_status(int id, bool working, int problem, const char *status);
int device_count(void);
int device_find_pci(u8 bus, u8 slot, u8 func);
extern const char *devclass_names[DEVCLASS_COUNT];

/* PCI */
struct pci_dev {
    u8 bus, slot, func;
    u16 vendor, device;
    u8 cls, subcls, prog_if, rev;
    u8 irq;
    u32 bar[6];
    u32 bar_size[6];
    int devid;                  /* device manager id */
    bool claimed;
};
void pci_init(void);
u32 pci_read32(u8 bus, u8 slot, u8 func, u8 off);
u16 pci_read16(u8 bus, u8 slot, u8 func, u8 off);
u8 pci_read8(u8 bus, u8 slot, u8 func, u8 off);
void pci_write32(u8 bus, u8 slot, u8 func, u8 off, u32 v);
void pci_write16(u8 bus, u8 slot, u8 func, u8 off, u16 v);
struct pci_dev *pci_find(u16 vendor, u16 device, int index);
struct pci_dev *pci_find_class(u8 cls, u8 subcls, int index);
void pci_enable_busmaster(struct pci_dev *d);
extern struct pci_dev pci_devs[64];
extern int pci_ndevs;

#endif
