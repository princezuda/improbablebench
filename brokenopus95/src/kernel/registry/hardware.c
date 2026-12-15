/*
 * The parts of the registry that describe the running machine rather than
 * settings:
 *
 *   HKLM\Enum                     a Plug and Play style tree built from the
 *                                 kernel device list (the Device Manager reads it)
 *   HKLM\System\CurrentControlSet\Services\Class\<class>\NNNN  driver keys
 *   HKLM\Hardware                 volatile: processor description
 *   HKEY_DYN_DATA\PerfStats       live statistics (CPU usage, threads, memory)
 *   HKEY_DYN_DATA\Config Manager\Enum   the devices active this session
 *   HKEY_DYN_DATA\Registry        where each hive was loaded from, save counts
 */
#include "regint.h"
#include "proc.h"
#include "devices.h"

#define CCS "System\\CurrentControlSet"

/* ------------------------------------------------------------------ helpers */
static struct reg_key *mk(struct reg_key *root, const char *path, u32 flags)
{
    struct reg_key *k;
    if (key_create(root, path, flags, &k, NULL) < 0)
        return NULL;
    return k;
}

static void set_sz(struct reg_key *k, const char *name, const char *s)
{
    if (k)
        key_set_value(k, name, REG_SZ, s, strlen(s) + 1);
}

static void set_dw(struct reg_key *k, const char *name, u32 v)
{
    if (k)
        key_set_value(k, name, REG_DWORD, &v, 4);
}

static void set_bin32(struct reg_key *k, const char *name, u32 v)
{
    if (k)
        key_set_value(k, name, REG_BINARY, &v, 4);
}

void reg_refresh(struct reg_key *k)
{
    for (struct reg_key *a = k; a; a = a->parent)
        if (a->refresh)
            a->refresh(a);
}

/* ------------------------------------------------------------------ performance statistics */
static u32 cpu_usage;
static u64 last_idle_ms, last_sample;

void reg_sample_perf(void)
{
    if (!idle_thread)
        return;
    u64 now = ticks, idle = idle_thread->cpu_ms;
    if (last_sample && now - last_sample < 500)
        return;     /* too short an interval to mean anything */
    if (last_sample && now > last_sample) {
        u64 dt = now - last_sample, di = idle - last_idle_ms;
        if (di > dt)
            di = dt;
        cpu_usage = 100 - (u32)udiv64(di * 100, dt, NULL);
    }
    last_sample = now;
    last_idle_ms = idle;
}

static void statdata_refresh(struct reg_key *k)
{
    if (!last_sample || ticks - last_sample > 1500)
        reg_sample_perf();
    u32 nthreads = 0, nprocs = 0;
    u32 f = irq_save();
    struct list *it;
    list_for_each(it, &all_threads) nthreads++;
    list_for_each(it, &all_processes) nprocs++;
    irq_restore(f);
    u32 total = pmm_total_pages(), freep = pmm_free_pages();
    set_bin32(k, "KERNEL\\CPUUsage", cpu_usage);
    set_bin32(k, "KERNEL\\Threads", nthreads);
    set_bin32(k, "KERNEL\\VMs", nprocs);
    set_bin32(k, "VMM\\cpgFree", freep);
    set_bin32(k, "VMM\\cpgLocked", total - freep);
    set_bin32(k, "VMM\\cpgDiskcache", 0);
    set_bin32(k, "VMM\\cpgSwapfile", 0);
    set_bin32(k, "VMM\\cpgSwapfileInUse", 0);
    set_bin32(k, "VMM\\cpgTotal", total);
    set_bin32(k, "Memory\\TotalKB", total * 4);
    set_bin32(k, "Memory\\FreeKB", freep * 4);
    set_bin32(k, "Memory\\HeapKB", heap_used() / 1024);
    set_bin32(k, "KERNEL\\UptimeSeconds", (u32)udiv64(ticks, 1000, NULL));
}

static const char *const stat_names[] = { "KERNEL\\CPUUsage", "KERNEL\\Threads", "KERNEL\\VMs", "VMM\\cpgFree",
                                          "VMM\\cpgLocked", "VMM\\cpgDiskcache", "VMM\\cpgSwapfile",
                                          "VMM\\cpgSwapfileInUse", "VMM\\cpgTotal", "Memory\\TotalKB",
                                          "Memory\\FreeKB", "Memory\\HeapKB", "KERNEL\\UptimeSeconds" };

/* ------------------------------------------------------------------ hive status */
static void status_refresh(struct reg_key *k)
{
    struct list *it;
    list_for_each(it, &reg_hives) {
        struct hive *h = container_of(it, struct hive, link);
        if (!h->persistent)
            continue;
        struct reg_key *c = mk(k, h->label, RK_VOLATILE);
        if (!c)
            continue;
        char file[MAX_PATH];
        snprintf(file, sizeof file, "%s%s", h->base, h->main ? ".DAT" : "");
        set_sz(c, "File", file);
        set_sz(c, "Source", h->source);
        set_dw(c, "Generation", h->generation);
        set_dw(c, "Saves", h->saves);
        set_dw(c, "Dirty", h->dirty ? 1 : 0);
        set_dw(c, "Failures", h->fails);
    }
}

void reg_publish_status(void)
{
    REG_LOCK();
    struct reg_key *k = mk(reg_dyn, "Registry", RK_VOLATILE);
    if (k) {
        k->refresh = status_refresh;
        status_refresh(k);
    }
    REG_UNLOCK();
}

/* ------------------------------------------------------------------ processor */
static void hardware_keys(void)
{
    char s[96];
    struct reg_key *k = mk(reg_hklm, "Hardware\\Description\\System", RK_VOLATILE);
    set_sz(k, "Identifier", "AT/AT COMPATIBLE");
    k = mk(reg_hklm, "Hardware\\Description\\System\\CentralProcessor\\0", RK_VOLATILE);
    snprintf(s, sizeof s, "x86 Family %u Model %u Stepping %u", cpu.family, cpu.model, cpu.stepping);
    set_sz(k, "Identifier", s);
    set_sz(k, "VendorIdentifier", cpu.vendor);
    const char *b = cpu.brand;
    while (*b == ' ')
        b++;
    set_sz(k, "ProcessorNameString", *b ? b : cpu.vendor);
    set_dw(k, "~MHz", (u32)udiv64(cpu.tsc_hz, 1000000, NULL));
    set_dw(k, "FeatureSet", (cpu.fpu ? 1 : 0) | (cpu.tsc ? 2 : 0) | (cpu.mmx ? 4 : 0) | (cpu.sse ? 8 : 0) |
                                (cpu.sse2 ? 16 : 0) | (cpu.cmov ? 32 : 0));
    if (cpu.fpu) {
        k = mk(reg_hklm, "Hardware\\Description\\System\\FloatingPointProcessor\\0", RK_VOLATILE);
        snprintf(s, sizeof s, "x86 Family %u Model %u Stepping %u", cpu.family, cpu.model, cpu.stepping);
        set_sz(k, "Identifier", s);
    }
}

void reg_build_volatile(void)
{
    REG_LOCK();
    hardware_keys();
    static const char *const sets[] = { "PerfStats\\StartStat", "PerfStats\\StopStat", "PerfStats\\StartSrv",
                                        "PerfStats\\StopSrv" };
    for (u32 i = 0; i < ARRAY_SIZE(sets); i++) {
        struct reg_key *k = mk(reg_dyn, sets[i], RK_VOLATILE);
        for (u32 j = 0; j < ARRAY_SIZE(stat_names); j++)
            set_bin32(k, stat_names[j], 0);
    }
    struct reg_key *sd = mk(reg_dyn, "PerfStats\\StatData", RK_VOLATILE);
    if (sd) {
        sd->refresh = statdata_refresh;
        statdata_refresh(sd);
    }
    mk(reg_dyn, "Config Manager\\Enum", RK_VOLATILE);
    REG_UNLOCK();
}

/* ------------------------------------------------------------------ device tree */
static const char *const class_keys[DEVCLASS_COUNT] = {
    "System", "System", "Display", "Monitor", "Keyboard", "Mouse", "DiskDrive", "hdc", "CDROM", "fdc", "MEDIA",
    "Net", "Ports", "USB", "MEDIA", "System", "Unknown", "MEDIA",
};

static const struct { u16 id; const char *name; } pci_vendors[] = {
    { 0x8086, "Intel" }, { 0x1022, "AMD" }, { 0x10EC, "Realtek" }, { 0x1013, "Cirrus Logic" },
    { 0x1234, "Bochs/QEMU" }, { 0x1AF4, "Red Hat" }, { 0x1106, "VIA Technologies" }, { 0x10DE, "NVIDIA" },
    { 0x1002, "ATI Technologies" }, { 0x5333, "S3" }, { 0x1274, "Ensoniq" }, { 0x80EE, "InnoTek" },
    { 0x15AD, "VMware" }, { 0x1B36, "Red Hat" },
};

static const char *pnp_id(const struct device *d)
{
    switch (d->cls) {
    case DEVCLASS_COMPUTER: return "*PNP0C01";
    case DEVCLASS_KEYBOARD: return "*PNP0303";
    case DEVCLASS_MOUSE: return "*PNP0F13";
    case DEVCLASS_HDC: return "*PNP0600";
    case DEVCLASS_FLOPPY: return "*PNP0700";
    case DEVCLASS_DISPLAY: return "*PNP0900";
    case DEVCLASS_SOUND: return stristr(d->desc, "FM") || stristr(d->desc, "OPL") || stristr(d->desc, "AdLib")
                                    ? "*PNPB020" : "*PNPB003";
    case DEVCLASS_GAMEPORT: return "*PNPB02F";
    case DEVCLASS_GAMECTL: return "MSJSTICK";
    case DEVCLASS_NET: return "*PNP8000";
    case DEVCLASS_PORTS: return stristr(d->desc, "LPT") || stristr(d->desc, "Printer") ? "*PNP0400" : "*PNP0501";
    case DEVCLASS_SYSTEM:
        if (stristr(d->desc, "timer")) return "*PNP0100";
        if (stristr(d->desc, "interrupt")) return "*PNP0000";
        if (stristr(d->desc, "clock") || stristr(d->desc, "CMOS")) return "*PNP0B00";
        if (stristr(d->desc, "memory access") || stristr(d->desc, "DMA")) return "*PNP0200";
        if (stristr(d->desc, "numeric") || stristr(d->desc, "coprocessor")) return "*PNP0C04";
        if (stristr(d->desc, "speaker")) return "*PNP0800";
        if (stristr(d->desc, "keyboard controller")) return "*PNP0303";
        return "*PNP0C02";
    default: return "*PNP0C02";
    }
}

/* a device name usable as one key name component */
static void key_safe(char *out, u32 n, const char *s)
{
    u32 i = 0;
    for (; *s && i + 1 < n; s++) {
        char c = *s;
        if (c == '\\' || c == ' ' || (u8)c < 0x20)
            c = '_';
        out[i++] = toupper(c);
    }
    out[i] = 0;
    if (!i)
        strlcpy(out, "UNKNOWN", n);
}

#define MAX_SEEN 256
static struct reg_key *seen[MAX_SEEN];
static u32 nseen;

static bool was_seen(struct reg_key *k)
{
    for (u32 i = 0; i < nseen; i++)
        if (seen[i] == k)
            return true;
    return false;
}

/* remove device and driver keys this code made on an earlier boot for
 * hardware that is no longer present; anything else in the tree is left */
static void prune(struct reg_key *top, int levels)
{
    if (!top)
        return;
    for (u32 i = top->nkids; i-- > 0;) {
        struct reg_key *c = top->kids[i];
        if (levels > 1) {
            u32 had = c->nkids;
            prune(c, levels - 1);
            if (had && !c->nkids && !c->nvals)
                key_delete_tree(c);
        } else if (key_value(c, "InfinityDevice") && !was_seen(c)) {
            key_delete_tree(c);
        }
    }
}

void registry_sync_devices(void)
{
    if (!reg_ready)
        return;
    REG_LOCK();
    nseen = 0;
    u32 class_count[DEVCLASS_COUNT];
    memset(class_count, 0, sizeof class_count);
    struct reg_key *cm;
    if (key_lookup(reg_dyn, "Config Manager\\Enum", &cm) == 0)
        key_delete_tree(cm);
    cm = mk(reg_dyn, "Config Manager\\Enum", RK_VOLATILE);
    int ndev = device_count();
    char path[256], hw[160], tmp[96], id[64];
    for (int i = 0; i < ndev; i++) {
        struct device *d = device_get(i);
        if (!d)
            continue;
        int cls = d->cls >= 0 && d->cls < DEVCLASS_COUNT ? d->cls : DEVCLASS_OTHER;
        const char *mfg = "(Standard system devices)";
        char vend[32];
        if (d->is_pci) {
            snprintf(hw, sizeof hw, "PCI\\VEN_%04X&DEV_%04X\\BUS_%02X&DEV_%02X&FUNC_%02X", d->vendor, d->device,
                     d->bus, d->slot, d->func);
            snprintf(id, sizeof id, "PCI\\VEN_%04X&DEV_%04X", d->vendor, d->device);
            snprintf(vend, sizeof vend, "Vendor %04X", d->vendor);
            mfg = vend;
            for (u32 v = 0; v < ARRAY_SIZE(pci_vendors); v++)
                if (pci_vendors[v].id == d->vendor)
                    mfg = pci_vendors[v].name;
        } else if (cls == DEVCLASS_DISK || cls == DEVCLASS_CDROM) {
            key_safe(tmp, 48, d->desc);
            snprintf(id, sizeof id, "%s\\%s", cls == DEVCLASS_DISK ? "ESDI" : "SCSI", tmp);
            snprintf(hw, sizeof hw, "%s\\%04u", id, (u32)d->id);
            mfg = cls == DEVCLASS_DISK ? "(Standard disk drives)" : "(Standard CD-ROM drives)";
        } else if (cls == DEVCLASS_MONITOR) {
            snprintf(id, sizeof id, "MONITOR\\DEFAULT_MONITOR");
            snprintf(hw, sizeof hw, "%s\\%04u", id, (u32)d->id);
            mfg = "(Standard monitor types)";
        } else {
            snprintf(id, sizeof id, "ROOT\\%s", pnp_id(d));
            snprintf(hw, sizeof hw, "%s\\%04u", id, (u32)d->id);
        }
        snprintf(path, sizeof path, "Enum\\%s", hw);
        struct reg_key *k = mk(reg_hklm, path, 0);
        if (!k)
            continue;
        char drvkey[64];
        /* several device classes share one driver class key ("System"): number per key */
        int slot = cls;
        for (int c = 0; c < cls; c++)
            if (!strcmp(class_keys[c], class_keys[cls])) {
                slot = c;
                break;
            }
        snprintf(drvkey, sizeof drvkey, "%s\\%04u", class_keys[cls], class_count[slot]++);
        const char *hid = strchr(id, '\\') ? strchr(id, '\\') + 1 : id;
        set_sz(k, "DeviceDesc", d->desc);
        set_sz(k, "Class", class_keys[cls]);
        set_sz(k, "HardwareID", d->is_pci ? id : hid);
        set_sz(k, "Mfg", mfg);
        set_sz(k, "Driver", drvkey);
        if (!key_value(k, "ConfigFlags"))
            set_bin32(k, "ConfigFlags", 0);
        set_dw(k, "InfinityDevice", 1);
        set_dw(k, "DeviceID", d->id);
        set_sz(k, "KernelDriver", d->driver);
        set_sz(k, "Status", d->status);
        set_dw(k, "Problem", d->problem);
        set_dw(k, "Working", d->working ? 1 : 0);
        if (d->irq >= 0)
            set_dw(k, "IRQ", d->irq);
        else
            key_delete_value(k, "IRQ");
        if (d->dma >= 0)
            set_dw(k, "DMA", d->dma);
        else
            key_delete_value(k, "DMA");
        if (d->io_len) {
            snprintf(tmp, sizeof tmp, "%04X-%04X", d->io_base, d->io_base + d->io_len - 1);
            set_sz(k, "IOPort", tmp);
        }
        if (d->io2_len) {
            snprintf(tmp, sizeof tmp, "%04X-%04X", d->io2_base, d->io2_base + d->io2_len - 1);
            set_sz(k, "IOPort2", tmp);
        }
        if (d->mem_len) {
            snprintf(tmp, sizeof tmp, "%08X-%08X", d->mem_base, d->mem_base + d->mem_len - 1);
            set_sz(k, "Memory", tmp);
        }
        if (d->parent >= 0)
            set_dw(k, "Parent", d->parent);
        if (cls == DEVCLASS_CDROM) {
            /* what Windows 95 setup programs read to find the CD-ROM drive */
            extern char cdrom_letter_for_devid(int devid);
            char l[2] = { cdrom_letter_for_devid(d->id), 0 };
            if (l[0]) {
                set_sz(k, "CurrentDriveLetterAssignment", l);
                set_sz(k, "UserDriveLetterAssignment", l);
            }
            set_bin32(k, "Removable", 1);
            set_bin32(k, "Int13", 0);
        }
        if (nseen < MAX_SEEN)
            seen[nseen++] = k;

        /* the driver key */
        snprintf(path, sizeof path, CCS "\\Services\\Class\\%s", class_keys[cls]);
        struct reg_key *ck = mk(reg_hklm, path, 0);
        if (ck && !key_value(ck, ""))
            set_sz(ck, "", devclass_names[cls]);
        snprintf(path, sizeof path, CCS "\\Services\\Class\\%s", drvkey);
        struct reg_key *dk = mk(reg_hklm, path, 0);
        set_sz(dk, "DriverDesc", d->desc);
        set_sz(dk, "KernelDriver", d->driver);
        set_sz(dk, "ProviderName", OS_NAME);
        set_dw(dk, "InfinityDevice", 1);
        if (dk && nseen < MAX_SEEN)
            seen[nseen++] = dk;

        /* this session's device node */
        snprintf(tmp, sizeof tmp, "C29A%04X", (u32)d->id);
        struct reg_key *dn = mk(cm, tmp, RK_VOLATILE);
        set_sz(dn, "HardWareKey", hw);
        set_bin32(dn, "Problem", d->problem);
        set_bin32(dn, "Status", 0x0000000Eu | (d->working ? 0 : 0x400));
        set_sz(dn, "Class", class_keys[cls]);
    }
    struct reg_key *en, *cl;
    if (key_lookup(reg_hklm, "Enum", &en) == 0)
        prune(en, 3);
    if (key_lookup(reg_hklm, CCS "\\Services\\Class", &cl) == 0)
        prune(cl, 2);
    REG_UNLOCK();
    klog(LOG_DRV, "registry: HKLM\\Enum describes %d devices", ndev);
}
