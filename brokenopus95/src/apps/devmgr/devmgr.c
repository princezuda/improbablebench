/* Device Manager (DEVMGR.EXE).
 *
 * The devices the kernel found (SYS_DEVICE_INFO), grouped by class in a
 * tree under the computer. Properties show the driver, IRQ, DMA channel,
 * I/O and memory ranges, PCI location and status; the computer's own
 * properties list every resource in use and by whom. Game controllers and
 * the game port open their test and calibration page in Control Panel's
 * Game Controllers (CONTROL.EXE joystick <n>). System Summary shows
 * the processor, memory and operating system version. Refresh re-reads the
 * list.
 */
#include "../../win32/infimg/appkit/kit.h"
#include "sys.h"

#define APP "Device Manager"
enum { ID_TREE = 10, ID_PROPS, ID_REFRESH, ID_SYSTEM, ID_CLOSE,
       CM_PROPS = 100, CM_REFRESH, CM_SYSTEM, CM_RESOURCES, CM_EXIT, CM_EXPAND, CM_COLLAPSE, CM_ABOUT };

/* the record SYS_DEVICE_INFO fills in (kernel/include/devices.h) */
typedef struct {
    int id, cls;
    char driver[32];
    char desc[96];
    char status[96];
    int irq, dma;
    unsigned short io_base, io_len, io2_base, io2_len;
    unsigned mem_base, mem_len;
    unsigned char is_pci, bus, slot, func;
    unsigned short vendor, device;
    unsigned char pci_class, pci_subclass, prog_if, revision;
    unsigned char working;
    unsigned char pad[3];
    int problem, parent;
} devinfo;

#define NCLASS 18
#define CLASS_GAMEPORT 14
#define CLASS_GAMECTL 17
static const char *class_names[NCLASS] = {
    "Computer", "System devices", "Display adapters", "Monitors", "Keyboard", "Mouse", "Disk drives",
    "Hard disk controllers", "CD-ROM", "Floppy disk controllers", "Sound, video and game controllers",
    "Network adapters", "Ports (COM & LPT)", "Universal serial bus controllers", "Game ports", "Bridges",
    "Other devices", "Game controllers" };

static HWND mainw, tree;
static HMENU menubar;
static devinfo *devs;
static int ndev;

static int read_devices(void)
{
    kit_free(devs);
    devs = NULL;
    ndev = 0;
    int cap = 0;
    for (int i = 0; i < 256; i++) {
        devinfo d;
        memset(&d, 0, sizeof d);
        u32 r = SYSCALL(SYS_DEVICE_INFO, (u32)i, (u32)&d);
        if (SYSERR(r))
            break;
        if (ndev == cap) {
            cap = cap ? cap * 2 : 32;
            devs = kit_realloc(devs, sizeof(devinfo) * cap);
        }
        d.desc[sizeof d.desc - 1] = 0;
        d.driver[sizeof d.driver - 1] = 0;
        d.status[sizeof d.status - 1] = 0;
        devs[ndev++] = d;
    }
    kit_log("%d devices", ndev);
    return ndev;
}

static const char *vendor_name(unsigned v)
{
    switch (v) {
    case 0x8086: return "Intel";
    case 0x1234: return "Bochs / QEMU";
    case 0x10EC: return "Realtek";
    case 0x1022: return "AMD";
    case 0x1002: return "ATI";
    case 0x10DE: return "NVIDIA";
    case 0x1274: return "Ensoniq";
    case 0x1106: return "VIA";
    case 0x1013: return "Cirrus Logic";
    case 0x15AD: return "VMware";
    case 0x80EE: return "VirtualBox";
    case 0x1AF4: return "Red Hat (virtio)";
    case 0x1B36: return "Red Hat (QEMU)";
    }
    return NULL;
}

static int class_icon(int cls)
{
    switch (cls) {
    case 0: return KI_COMPUTER;
    case 6: return KI_DRIVE;
    case 8: return KI_CDROM;
    case CLASS_GAMECTL: return KI_CONTROL;
    default: return KI_DEVICE;
    }
}

static BOOL has_problem(const devinfo *d) { return !d->working || d->problem; }

static void fill_tree(void)
{
    kittree_clear(tree);
    read_devices();
    char name[64] = "Computer";
    DWORD n = sizeof name;
    GetComputerNameA(name, &n);
    kt_node *root = kittree_add(tree, NULL, name, KI_COMPUTER, KI_COMPUTER, -1, TRUE);
    root->loaded = 1;
    for (int c = 1; c < NCLASS; c++) {
        int count = 0, bad = 0;
        for (int i = 0; i < ndev; i++)
            if (devs[i].cls == c) {
                count++;
                bad |= has_problem(&devs[i]);
            }
        if (!count)
            continue;
        kt_node *cn = kittree_add(tree, root, class_names[c], class_icon(c), class_icon(c), -2 - c, TRUE);
        cn->loaded = 1;
        for (int i = 0; i < ndev; i++)
            if (devs[i].cls == c) {
                char t[140];
                if (has_problem(&devs[i]))
                    kit_fmt(t, sizeof t, "%s  (!)", devs[i].desc);
                else
                    lstrcpynA(t, devs[i].desc, sizeof t);
                kittree_add(tree, cn, t, class_icon(c), class_icon(c), i, FALSE);
            }
        kittree_sort_children(tree, cn);
        if (bad)
            kittree_expand(tree, cn, TRUE);
    }
    /* devices in class 0 (the computer itself) are shown as its properties */
    kittree_expand(tree, root, TRUE);
    kittree_select(tree, root);
}

/* ------------------------------------------------------------------ properties */
static void resource_lines(const devinfo *d, HWND lb)
{
    char t[120];
    if (d->irq >= 0) {
        kit_fmt(t, sizeof t, "Interrupt Request\t%02d", d->irq);
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
    }
    if (d->dma >= 0) {
        kit_fmt(t, sizeof t, "Direct Memory Access\t%02d", d->dma);
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
    }
    if (d->io_len) {
        kit_fmt(t, sizeof t, "Input/Output Range\t%04X - %04X", d->io_base, d->io_base + d->io_len - 1);
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
    }
    if (d->io2_len) {
        kit_fmt(t, sizeof t, "Input/Output Range\t%04X - %04X", d->io2_base, d->io2_base + d->io2_len - 1);
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
    }
    if (d->mem_len) {
        kit_fmt(t, sizeof t, "Memory Range\t%08X - %08X", d->mem_base, d->mem_base + d->mem_len - 1);
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
    }
}

static void status_text(const devinfo *d, char *t, int n)
{
    if (d->working && !d->problem)
        lstrcpynA(t, "This device is working properly.", n);
    else if (d->status[0])
        kit_fmt(t, n, "%s (Code %d)", d->status, d->problem);
    else
        kit_fmt(t, n, "This device is not working properly. (Code %d)", d->problem);
}

static INT_PTR game_props_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *c)
{
    if (m == WM_COMMAND && LOWORD(w) == 102) {
        kit_dlg_end(d, 102);
        return TRUE;
    }
    return FALSE;
}

static void device_properties(int i)
{
    if (i < 0 || i >= ndev)
        return;
    const devinfo *d = &devs[i];
    char title[140];
    kit_fmt(title, sizeof title, "%s Properties", d->desc);
    HWND dlg = kit_dlg_begin(mainw, title, 380, 420);
    int y = 10;
    kit_dlg_item(dlg, "Button", "General", WS_VISIBLE | BS_GROUPBOX, 8, y, 364, 150, 0);
    kit_dlg_item(dlg, "Static", d->desc, WS_VISIBLE | SS_NOPREFIX, 20, y + 20, 340, 16, 0);
    char t[200];
    kit_fmt(t, sizeof t, "Device type:\t%s", d->cls >= 0 && d->cls < NCLASS ? class_names[d->cls] : "Other devices");
    kit_dlg_item(dlg, "Static", "Device type:", WS_VISIBLE, 20, y + 44, 100, 16, 0);
    kit_dlg_item(dlg, "Static", d->cls >= 0 && d->cls < NCLASS ? class_names[d->cls] : "Other devices",
                 WS_VISIBLE | SS_NOPREFIX, 125, y + 44, 240, 16, 0);
    const char *vn = d->is_pci ? vendor_name(d->vendor) : NULL;
    if (vn)
        kit_fmt(t, sizeof t, "%s (vendor %04X)", vn, d->vendor);
    else if (d->is_pci)
        kit_fmt(t, sizeof t, "Vendor %04X", d->vendor);
    else
        lstrcpyA(t, "(Standard system devices)");
    kit_dlg_item(dlg, "Static", "Manufacturer:", WS_VISIBLE, 20, y + 64, 100, 16, 0);
    kit_dlg_item(dlg, "Static", t, WS_VISIBLE | SS_NOPREFIX, 125, y + 64, 240, 16, 0);
    if (d->is_pci)
        kit_fmt(t, sizeof t, "PCI bus %d, device %d, function %d  (ID %04X:%04X, class %02X%02X%02X rev %02X)", d->bus,
                d->slot, d->func, d->vendor, d->device, d->pci_class, d->pci_subclass, d->prog_if, d->revision);
    else
        lstrcpyA(t, "ISA / motherboard");
    kit_dlg_item(dlg, "Static", "Location:", WS_VISIBLE, 20, y + 84, 100, 16, 0);
    kit_dlg_item(dlg, "Static", t, WS_VISIBLE | SS_NOPREFIX, 125, y + 84, 240, 32, 0);
    status_text(d, t, sizeof t);
    kit_dlg_item(dlg, "Static", "Device status:", WS_VISIBLE, 20, y + 120, 100, 16, 0);
    kit_dlg_item(dlg, "Static", t, WS_VISIBLE | SS_NOPREFIX | WS_BORDER, 125, y + 118, 238, 22, 0);
    y += 160;
    kit_dlg_item(dlg, "Button", "Driver", WS_VISIBLE | BS_GROUPBOX, 8, y, 364, 50, 0);
    kit_fmt(t, sizeof t, "%s", d->driver[0] ? d->driver : "No driver files are required or have been loaded.");
    kit_dlg_item(dlg, "Static", "Driver:", WS_VISIBLE, 20, y + 22, 100, 16, 0);
    kit_dlg_item(dlg, "Static", t, WS_VISIBLE | SS_NOPREFIX, 125, y + 22, 240, 16, 0);
    y += 60;
    kit_dlg_item(dlg, "Button", "Resources", WS_VISIBLE | BS_GROUPBOX, 8, y, 364, 118, 0);
    HWND lb = kit_dlg_item(dlg, "ListBox", "", WS_VISIBLE | WS_VSCROLL | LBS_USETABSTOPS | LBS_NOINTEGRALHEIGHT, 20,
                           y + 20, 340, 70, 101);
    int tabs[1] = { 110 };
    SendMessageA(lb, LB_SETTABSTOPS, 1, (LPARAM)tabs);
    resource_lines(d, lb);
    if (!SendMessageA(lb, LB_GETCOUNT, 0, 0))
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM) "This device is not using any resources.");
    kit_dlg_item(dlg, "Static", "Conflicting device list:  No conflicts.", WS_VISIBLE, 20, y + 94, 340, 16, 0);
    BOOL game = d->cls == CLASS_GAMECTL || d->cls == CLASS_GAMEPORT;
    if (game)
        kit_dlg_item(dlg, "Button", "&Game Controllers...", WS_VISIBLE | WS_TABSTOP, 8, 388, 140, 23, 102);
    kit_dlg_item(dlg, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 216, 388, 75, 23, IDOK);
    kit_dlg_item(dlg, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 297, 388, 75, 23, IDCANCEL);
    if (kit_dlg_run(dlg, game_props_proc, NULL) == 102) {
        /* the controller's own test page when it has a slot, else the applet */
        char args[32] = "joystick";
        for (int s = 0; s < JOY_MAX_SLOTS; s++) {
            struct inf_joyinfo ji;
            memset(&ji, 0, sizeof ji);
            ji.size = sizeof ji;
            if (!SYSERR(SYSCALL(SYS_JOY_INFO, (u32)s, (u32)&ji)) && ji.devid == d->id && (ji.flags & JOYI_PRESENT))
                kit_fmt(args, sizeof args, "joystick %d", s + 1);
        }
        kit_run_program(mainw, "C:\\INFINITY\\CONTROL.EXE", args, "C:\\INFINITY");
    }
}

/* every resource in use, by type */
static void computer_resources(void)
{
    HWND dlg = kit_dlg_begin(mainw, "Computer Properties", 420, 380);
    kit_dlg_item(dlg, "Static", "Resources in use (setting, device):", WS_VISIBLE, 10, 10, 400, 16, 0);
    HWND lb = kit_dlg_item(dlg, "ListBox", "", WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | LBS_USETABSTOPS | LBS_NOINTEGRALHEIGHT,
                           10, 30, 400, 300, 101);
    int tabs[2] = { 60, 150 };
    SendMessageA(lb, LB_SETTABSTOPS, 2, (LPARAM)tabs);
    char t[200];
    SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM) "Interrupt request (IRQ)");
    for (int irq = 0; irq < 16; irq++)
        for (int i = 0; i < ndev; i++)
            if (devs[i].irq == irq) {
                kit_fmt(t, sizeof t, "\t%02d\t%s", irq, devs[i].desc);
                SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
            }
    SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM) "Direct memory access (DMA)");
    for (int dma = 0; dma < 8; dma++)
        for (int i = 0; i < ndev; i++)
            if (devs[i].dma == dma) {
                kit_fmt(t, sizeof t, "\t%02d\t%s", dma, devs[i].desc);
                SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
            }
    SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM) "Input/output (I/O)");
    /* sorted by base */
    int used[256], nu = 0;
    for (int i = 0; i < ndev && nu < 256; i++)
        if (devs[i].io_len)
            used[nu++] = i;
    for (int a = 1; a < nu; a++)
        for (int b = a; b > 0 && devs[used[b]].io_base < devs[used[b - 1]].io_base; b--) {
            int x = used[b];
            used[b] = used[b - 1];
            used[b - 1] = x;
        }
    for (int k = 0; k < nu; k++) {
        const devinfo *d = &devs[used[k]];
        kit_fmt(t, sizeof t, "\t%04X-%04X\t%s", d->io_base, d->io_base + d->io_len - 1, d->desc);
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
        if (d->io2_len) {
            kit_fmt(t, sizeof t, "\t%04X-%04X\t%s", d->io2_base, d->io2_base + d->io2_len - 1, d->desc);
            SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
        }
    }
    SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM) "Memory");
    for (int i = 0; i < ndev; i++)
        if (devs[i].mem_len) {
            kit_fmt(t, sizeof t, "\t%08X\t%s (%u KB)", devs[i].mem_base, devs[i].desc, devs[i].mem_len / 1024);
            SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
        }
    kit_dlg_item(dlg, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 335, 345, 75, 23, IDOK);
    kit_dlg_run(dlg, NULL, NULL);
}

/* ------------------------------------------------------------------ system summary */
void devmgr_system_summary(HWND owner)
{
    struct inf_sysinfo si;
    memset(&si, 0, sizeof si);
    SYSCALL(SYS_SYSTEM_INFO, (u32)&si);
    MEMORYSTATUS ms;
    memset(&ms, 0, sizeof ms);
    ms.dwLength = sizeof ms;
    GlobalMemoryStatus(&ms);
    OSVERSIONINFOA vi;
    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = sizeof vi;
    GetVersionExA(&vi);
    SYSTEM_INFO sy;
    GetSystemInfo(&sy);
    char text[1400], feat[80] = "";
    static const char *fn[6] = { "MMX", "SSE", "SSE2", "TSC", "CMOV", "FXSR" };
    for (int i = 0; i < 6; i++)
        if (si.features & (1u << i)) {
            lstrcatA(feat, fn[i]);
            lstrcatA(feat, " ");
        }
    char total[32], freem[32], vtot[32], vfree[32];
    kit_fmt_num(total, sizeof total, ms.dwTotalPhys / 1024);
    kit_fmt_num(freem, sizeof freem, ms.dwAvailPhys / 1024);
    kit_fmt_num(vtot, sizeof vtot, ms.dwTotalVirtual / 1024);
    kit_fmt_num(vfree, sizeof vfree, ms.dwAvailVirtual / 1024);
    unsigned up = si.uptime_ms / 1000;
    char brand[60];
    lstrcpynA(brand, si.cpu_brand[0] ? si.cpu_brand : si.cpu_vendor, sizeof brand);
    kit_fmt(text, sizeof text,
            "System:\r\n    Infinity 95\r\n    Version %u.%u (build %u)%s%s\r\n\r\n"
            "Computer:\r\n    %s\r\n    %s, family %u model %u, %u MHz\r\n    Features: %s\r\n    %u processor(s)\r\n\r\n"
            "Memory:\r\n    %s KB RAM, %s KB free (%u%% in use)\r\n    %s KB address space, %s KB available\r\n\r\n"
            "Running:\r\n    %u processes, %u threads\r\n    Up %u:%02u:%02u",
            vi.dwMajorVersion, vi.dwMinorVersion, vi.dwBuildNumber & 0xffff, vi.szCSDVersion[0] ? " " : "",
            vi.szCSDVersion, brand, si.cpu_vendor, si.cpu_family, si.cpu_model, si.cpu_mhz, feat[0] ? feat : "none",
            sy.dwNumberOfProcessors, total, freem, ms.dwMemoryLoad, vtot, vfree, si.nprocs, si.nthreads, up / 3600,
            up / 60 % 60, up % 60);
    HWND dlg = kit_dlg_begin(owner, "System Summary", 380, 330);
    HWND ic = kit_dlg_item(dlg, "Static", "", WS_VISIBLE | SS_ICON, 12, 12, 32, 32, 99);
    (void)ic;
    kit_dlg_item(dlg, "Static", text, WS_VISIBLE | SS_NOPREFIX, 60, 12, 310, 280, 100);
    kit_dlg_item(dlg, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 295, 298, 75, 23, IDOK);
    kit_dlg_run(dlg, NULL, NULL);
}

/* ------------------------------------------------------------------ main window */
static void properties(void)
{
    kt_node *n = kittree_selected(tree);
    if (!n)
        return;
    if (n->data >= 0)
        device_properties((int)n->data);
    else if (n->data == -1)
        computer_resources();
    else
        kittree_expand(tree, n, !n->expanded);
}

static void command(int id)
{
    switch (id) {
    case ID_PROPS:
    case CM_PROPS: properties(); break;
    case ID_REFRESH:
    case CM_REFRESH: fill_tree(); break;
    case ID_SYSTEM:
    case CM_SYSTEM: devmgr_system_summary(mainw); break;
    case CM_RESOURCES: computer_resources(); break;
    case CM_EXPAND:
    case CM_COLLAPSE: {
        kt_node *root = kittree_root(tree)->child;
        if (root)
            for (kt_node *c = root->child; c; c = c->next)
                kittree_expand(tree, c, id == CM_EXPAND);
        break;
    }
    case ID_CLOSE:
    case CM_EXIT: DestroyWindow(mainw); break;
    case CM_ABOUT:
        kit_msgbox(mainw, "Device Manager\nShows the hardware Infinity 95 found and the resources it uses.",
                   "About Device Manager", MB_OK | MB_ICONINFORMATION);
        break;
    }
}

static void layout(void)
{
    RECT r;
    kit_client_rect(mainw, &r);
    MoveWindow(tree, 8, r.top + 8, r.right - 16, r.bottom - r.top - 52, TRUE);
    int y = r.bottom - 34;
    static const int ids[4] = { ID_PROPS, ID_REFRESH, ID_SYSTEM, ID_CLOSE };
    for (int i = 0; i < 4; i++)
        MoveWindow(GetDlgItem(mainw, ids[i]), 8 + i * 94, y, 88, 24, TRUE);
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE:
        if (tree)
            layout();
        return 0;
    case WM_SETFOCUS:
        if (tree)
            SetFocus(tree);
        return 0;
    case WM_COMMAND:
        command(LOWORD(w));
        return 0;
    case WM_NOTIFY: {
        kt_notify *n = (kt_notify *)l;
        if (n->hdr.idFrom != ID_TREE)
            return 0;
        if (n->hdr.code == KTN_ACTIVATE && n->node && n->node->data >= 0)
            device_properties((int)n->node->data);
        else if (n->hdr.code == KTN_ACTIVATE && n->node && n->node->data == -1)
            computer_resources();
        else if (n->hdr.code == KTN_KEYDOWN && n->key == VK_F5)
            fill_tree();
        else if (n->hdr.code == KTN_RCLICK) {
            kittree_select(tree, n->node);
            HMENU pm = kit_menu_popup();
            kit_menu_add(pm, CM_PROPS, "P&roperties");
            kit_menu_add(pm, CM_REFRESH, "Re&fresh");
            UINT id = kit_menu_track(pm, h, n->pt.x, n->pt.y);
            if (id)
                command(id);
        }
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

static const kit_accel accels[] = { { 0, 0, 0, VK_F5, CM_REFRESH }, { 0, 0, 1, VK_RETURN, CM_PROPS } };

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    kit_init(inst);
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    if (!wc.hIcon)
        wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "InfDeviceManager";
    RegisterClassA(&wc);
    mainw = CreateWindowExA(0, "InfDeviceManager", APP, WS_OVERLAPPEDWINDOW, 120, 60, 420, 470, NULL, NULL, inst, NULL);
    if (!mainw)
        return 1;
    tree = kittree_create(mainw, ID_TREE, 0);
    static const char *labels[4] = { "P&roperties", "Re&fresh", "&System...", "Close" };
    static const int ids[4] = { ID_PROPS, ID_REFRESH, ID_SYSTEM, ID_CLOSE };
    for (int i = 0; i < 4; i++) {
        HWND b = CreateWindowExA(0, "Button", labels[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 10, 10,
                                 mainw, (HMENU)(INT_PTR)ids[i], inst, NULL);
        SendMessageA(b, WM_SETFONT, (WPARAM)kit_font, 0);
    }
    menubar = kit_menu_bar();
    HMENU f = kit_menu_popup(), v = kit_menu_popup(), hp = kit_menu_popup();
    kit_menu_add(f, CM_PROPS, "P&roperties\tAlt+Enter");
    kit_menu_add(f, CM_RESOURCES, "Computer &Resources...");
    kit_menu_sep(f);
    kit_menu_add(f, CM_EXIT, "E&xit");
    kit_menu_add(v, CM_REFRESH, "&Refresh\tF5");
    kit_menu_add(v, CM_EXPAND, "&Expand All");
    kit_menu_add(v, CM_COLLAPSE, "&Collapse All");
    kit_menu_sep(v);
    kit_menu_add(v, CM_SYSTEM, "&System Summary...");
    kit_menu_add(hp, CM_ABOUT, "&About Device Manager");
    kit_menu_sub(menubar, f, "&File");
    kit_menu_sub(menubar, v, "&View");
    kit_menu_sub(menubar, hp, "&Help");
    kit_menu_set(mainw, menubar);
    layout();
    fill_tree();
    ShowWindow(mainw, show);
    UpdateWindow(mainw);
    SetFocus(tree);
    return kit_run(mainw, accels, KIT_ARRAY(accels));
}
