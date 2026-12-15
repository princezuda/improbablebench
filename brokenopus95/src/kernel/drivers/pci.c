/* PCI configuration space enumeration (mechanism #1) and the device table
 * that drivers probe and Device Station lists. */
#include "kernel.h"
#include "devices.h"

struct pci_dev pci_devs[64];
int pci_ndevs;

u32 pci_read32(u8 bus, u8 slot, u8 func, u8 off)
{
    outl(0xCF8, 0x80000000u | (bus << 16) | (slot << 11) | (func << 8) | (off & 0xFC));
    return inl(0xCFC);
}
u16 pci_read16(u8 bus, u8 slot, u8 func, u8 off) { return (u16)(pci_read32(bus, slot, func, off) >> ((off & 2) * 8)); }
u8 pci_read8(u8 bus, u8 slot, u8 func, u8 off) { return (u8)(pci_read32(bus, slot, func, off) >> ((off & 3) * 8)); }
void pci_write32(u8 bus, u8 slot, u8 func, u8 off, u32 v)
{
    outl(0xCF8, 0x80000000u | (bus << 16) | (slot << 11) | (func << 8) | (off & 0xFC));
    outl(0xCFC, v);
}
void pci_write16(u8 bus, u8 slot, u8 func, u8 off, u16 v)
{
    u32 o = pci_read32(bus, slot, func, off);
    int sh = (off & 2) * 8;
    o = (o & ~(0xFFFFu << sh)) | ((u32)v << sh);
    pci_write32(bus, slot, func, off, o);
}

struct pci_name { u16 vendor, device; const char *name; int cls; };
static const struct pci_name known[] = {
    { 0x8086, 0x1237, "Intel 82441FX PCI and Memory Controller", DEVCLASS_SYSTEM },
    { 0x8086, 0x7000, "Intel 82371SB PCI to ISA bridge", DEVCLASS_SYSTEM },
    { 0x8086, 0x7010, "Intel 82371SB PCI Bus Master IDE Controller", DEVCLASS_HDC },
    { 0x8086, 0x7020, "Intel 82371SB PCI to USB Universal Host Controller", DEVCLASS_USB },
    { 0x8086, 0x7110, "Intel 82371AB/EB PCI to ISA bridge", DEVCLASS_SYSTEM },
    { 0x8086, 0x7111, "Intel 82371AB/EB PCI Bus Master IDE Controller", DEVCLASS_HDC },
    { 0x8086, 0x7113, "Intel 82371AB/EB Power Management Controller", DEVCLASS_SYSTEM },
    { 0x8086, 0x100E, "Intel PRO/1000 MT Desktop Adapter (82540EM)", DEVCLASS_NET },
    { 0x8086, 0x100F, "Intel PRO/1000 MT Server Adapter (82545EM)", DEVCLASS_NET },
    { 0x8086, 0x2415, "Intel 82801AA AC'97 Audio Controller", DEVCLASS_SOUND },
    { 0x8086, 0x29C0, "Intel 82G33/G31/P35/P31 Express DRAM Controller", DEVCLASS_SYSTEM },
    { 0x8086, 0x2918, "Intel 82801IB (ICH9) LPC Interface Controller", DEVCLASS_SYSTEM },
    { 0x8086, 0x2922, "Intel 82801IR/IO/IH (ICH9) 6 port SATA AHCI Controller", DEVCLASS_HDC },
    { 0x8086, 0x2930, "Intel 82801I (ICH9) SMBus Controller", DEVCLASS_SYSTEM },
    { 0x1234, 0x1111, "Standard VGA Graphics Adapter (Bochs dispi)", DEVCLASS_DISPLAY },
    { 0x1013, 0x00B8, "Cirrus Logic GD 5446", DEVCLASS_DISPLAY },
    { 0x15AD, 0x0405, "VMware SVGA II Adapter", DEVCLASS_DISPLAY },
    { 0x80EE, 0xBEEF, "VirtualBox Graphics Adapter", DEVCLASS_DISPLAY },
    { 0x80EE, 0xCAFE, "VirtualBox Guest Service", DEVCLASS_SYSTEM },
    { 0x10EC, 0x8029, "Realtek RTL8029(AS) PCI Ethernet Adapter (NE2000 compatible)", DEVCLASS_NET },
    { 0x10EC, 0x8139, "Realtek RTL8139 Family PCI Fast Ethernet NIC", DEVCLASS_NET },
    { 0x1022, 0x2000, "AMD PCnet-PCI II (Am79C970A)", DEVCLASS_NET },
    { 0x1AF4, 0x1000, "Virtio network device", DEVCLASS_NET },
    { 0x1274, 0x5000, "Ensoniq AudioPCI ES1370", DEVCLASS_SOUND },
    { 0x1B36, 0x0100, "QXL paravirtual graphic card", DEVCLASS_DISPLAY },
};

static const char *class_name(u8 c, u8 s)
{
    switch (c) {
    case 0x01: return s == 0x01 ? "IDE controller" : s == 0x06 ? "SATA controller" : "Mass storage controller";
    case 0x02: return "Network controller";
    case 0x03: return "VGA compatible display controller";
    case 0x04: return s == 0x01 ? "Multimedia audio controller" : "Multimedia controller";
    case 0x06: return s == 0x00 ? "Host bridge" : s == 0x01 ? "PCI to ISA bridge" : s == 0x04 ? "PCI to PCI bridge" : "Bridge device";
    case 0x0C: return s == 0x03 ? "USB controller" : "Serial bus controller";
    default: return "PCI device";
    }
}

static int class_to_devclass(u8 c, u8 s)
{
    switch (c) {
    case 0x01: return DEVCLASS_HDC;
    case 0x02: return DEVCLASS_NET;
    case 0x03: return DEVCLASS_DISPLAY;
    case 0x04: return DEVCLASS_SOUND;
    case 0x06: return DEVCLASS_SYSTEM;
    case 0x0C: return s == 0x03 ? DEVCLASS_USB : DEVCLASS_SYSTEM;
    default: return DEVCLASS_OTHER;
    }
}

static void probe_bars(struct pci_dev *d)
{
    for (int i = 0; i < 6; i++) {
        u8 off = 0x10 + i * 4;
        u32 v = pci_read32(d->bus, d->slot, d->func, off);
        d->bar[i] = v;
        if (!v)
            continue;
        pci_write32(d->bus, d->slot, d->func, off, 0xFFFFFFFF);
        u32 sz = pci_read32(d->bus, d->slot, d->func, off);
        pci_write32(d->bus, d->slot, d->func, off, v);
        if (v & 1)
            sz = ~(sz & ~3u) + 1;
        else
            sz = ~(sz & ~15u) + 1;
        d->bar_size[i] = sz & ((v & 1) ? 0xFFFF : 0xFFFFFFFF);
        if (!(v & 1) && ((v >> 1) & 3) == 2)
            i++;    /* 64-bit BAR takes two slots */
    }
}

void pci_init(void)
{
    /* is mechanism #1 there at all? */
    outl(0xCF8, 0x80000000u);
    if (inl(0xCF8) != 0x80000000u) {
        klog(LOG_DRV, "PCI: no configuration mechanism #1, ISA only");
        return;
    }
    device_add("pci", "PCI bus", DEVCLASS_SYSTEM, 0, 0, 0xCF8, 8, 0, 0);
    for (int bus = 0; bus < 8; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            for (int func = 0; func < 8; func++) {
                u16 vendor = pci_read16(bus, slot, func, 0);
                if (vendor == 0xFFFF) {
                    if (func == 0)
                        break;
                    continue;
                }
                if (pci_ndevs >= (int)ARRAY_SIZE(pci_devs))
                    return;
                struct pci_dev *d = &pci_devs[pci_ndevs++];
                memset(d, 0, sizeof *d);
                d->bus = bus;
                d->slot = slot;
                d->func = func;
                d->vendor = vendor;
                d->device = pci_read16(bus, slot, func, 2);
                d->rev = pci_read8(bus, slot, func, 8);
                d->prog_if = pci_read8(bus, slot, func, 9);
                d->subcls = pci_read8(bus, slot, func, 10);
                d->cls = pci_read8(bus, slot, func, 11);
                d->irq = pci_read8(bus, slot, func, 0x3C);
                u8 hdr = pci_read8(bus, slot, func, 0x0E);
                if ((hdr & 0x7F) == 0)
                    probe_bars(d);
                const char *name = NULL;
                int dc = class_to_devclass(d->cls, d->subcls);
                for (u32 k = 0; k < ARRAY_SIZE(known); k++)
                    if (known[k].vendor == d->vendor && known[k].device == d->device) {
                        name = known[k].name;
                        dc = known[k].cls;
                    }
                char desc[96];
                if (!name) {
                    snprintf(desc, sizeof desc, "%s (%04x:%04x)", class_name(d->cls, d->subcls), d->vendor, d->device);
                    name = desc;
                }
                u16 io = 0, iolen = 0;
                u32 mem = 0, memlen = 0;
                for (int b = 0; b < 6; b++) {
                    if (!d->bar[b])
                        continue;
                    if ((d->bar[b] & 1) && !io) {
                        io = d->bar[b] & ~3u;
                        iolen = d->bar_size[b];
                    } else if (!(d->bar[b] & 1) && !mem) {
                        mem = d->bar[b] & ~15u;
                        memlen = d->bar_size[b];
                    }
                }
                /* the display adapter registered itself already */
                if (d->cls == 0x03 && dc == DEVCLASS_DISPLAY) {
                    d->devid = 0;
                } else {
                    d->devid = device_add("pci", name, dc, (d->irq && d->irq < 16) ? d->irq : 0, 0, io, iolen, mem,
                                          memlen);
                }
                struct device *dv = device_get(d->devid);
                if (dv) {
                    dv->is_pci = true;
                    dv->bus = bus;
                    dv->slot = slot;
                    dv->func = func;
                    dv->vendor = d->vendor;
                    dv->device = d->device;
                    dv->pci_class = d->cls;
                    dv->pci_subclass = d->subcls;
                    dv->prog_if = d->prog_if;
                    dv->revision = d->rev;
                }
                if (func == 0 && !(hdr & 0x80))
                    break;
            }
        }
    }
    klog(LOG_DRV, "PCI: %d functions enumerated", pci_ndevs);
}

struct pci_dev *pci_find(u16 vendor, u16 device, int index)
{
    for (int i = 0; i < pci_ndevs; i++)
        if (pci_devs[i].vendor == vendor && pci_devs[i].device == device && index-- == 0)
            return &pci_devs[i];
    return NULL;
}

struct pci_dev *pci_find_class(u8 cls, u8 subcls, int index)
{
    for (int i = 0; i < pci_ndevs; i++)
        if (pci_devs[i].cls == cls && pci_devs[i].subcls == subcls && index-- == 0)
            return &pci_devs[i];
    return NULL;
}

void pci_enable_busmaster(struct pci_dev *d)
{
    u16 cmd = pci_read16(d->bus, d->slot, d->func, 4);
    cmd |= 0x7;     /* io, memory, bus master */
    pci_write16(d->bus, d->slot, d->func, 4, cmd);
}
