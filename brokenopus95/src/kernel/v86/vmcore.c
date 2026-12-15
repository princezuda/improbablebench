/*
 * DOS virtual machines: creation and teardown, the per-VM device thread
 * (sound DMA, PC speaker, frame rendering), the status block shared with
 * the host and the SYS_VM_* system calls.
 *
 * Lifetime: a struct vm is reference counted. The VM process holds one
 * (dropped when the process is destroyed), the handle object held by the
 * host holds one, and the device thread holds one. Guest memory is only
 * touched while the process exists; the device thread checks vm->dead
 * under vm->lock before every access.
 */
#include "vm.h"

static u32 next_vm_id = 1;
u32 v86_log_level = 1;
struct thread *thread_create_frame(struct process *p, const struct regs *frame, int prio, bool suspended,
                                   const char *name);

void vm_log(struct vm *vm, const char *fmt, ...)
{
    char buf[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    klog(LOG_DOS, "vm %u %s: %s", vm->id, vm->name, buf);
}

void vmref_get(struct vm *vm) { atomic_add((volatile u32 *)&vm->refs, 1); }

static void vmref_free(struct vm *vm)
{
    vga_free_vm(vm);
    dpmi_free_vm(vm);
    ems_free_vm(vm);
    xms_free_vm(vm);
    if (vm->sh_section)
        kobj_unref(vm->sh_section);
    if (vm->sh_mem)
        vfree(vm->sh_mem);
    klog(LOG_DOS, "vm %u %s: released", vm->id, vm->name);
    kfree(vm);
}

void vmref_put(struct vm *vm)
{
    u32 f = irq_save();
    int r = --vm->refs;
    irq_restore(f);
    if (r == 0)
        vmref_free(vm);
}

/* the VM's process is being destroyed (reaper thread) */
void vm86_destroy(struct vm *vm)
{
    kmutex_lock(&vm->lock);
    vm->dead = true;
    vm->stop_dev = true;
    sb_close_vm(vm);                    /* no stream write can be in progress */
    kmutex_unlock(&vm->lock);
    dos_close_all(vm);
    kmutex_lock(&vm->lock);
    for (int i = 0; i < 160; i++)
        if (vm->conv_fr[i]) pmm_free(vm->conv_fr[i]);
    for (int i = 0; i < 16; i++) {
        if (vm->umb_fr[i]) pmm_free(vm->umb_fr[i]);
        if (vm->hma_fr[i]) pmm_free(vm->hma_fr[i]);
        if (vm->romf_fr[i]) pmm_free(vm->romf_fr[i]);
    }
    for (int i = 0; i < 8; i++)
        if (vm->romc_fr[i]) pmm_free(vm->romc_fr[i]);
    memset(vm->conv_fr, 0, sizeof vm->conv_fr);
    memset(vm->umb_fr, 0, sizeof vm->umb_fr);
    memset(vm->hma_fr, 0, sizeof vm->hma_fr);
    memset(vm->romf_fr, 0, sizeof vm->romf_fr);
    memset(vm->romc_fr, 0, sizeof vm->romc_fr);
    vm->pt = NULL;
    vm->pd = NULL;
    kmutex_unlock(&vm->lock);
    if (vm->sh) {
        vm->sh->state = VM_STATE_EXITED;
        vm->sh->exit_code = vm->exit_code;
    }
    waitq_wake_all(&vm->frame_wq);
    if (vm->proc)
        vm->proc->vm = NULL;
    vm->proc = NULL;
    vmref_put(vm);
}

/* ------------------------------------------------------------------ frames */
void vm_render_frame(struct vm *vm, bool force, bool unlock)
{
    if (vm->dead || !vm->sh)
        return;
    /* one frame at a time into the back buffer: wait for the device thread's */
    while (vm->rendering && !vm->dead) {
        kmutex_unlock(&vm->lock);
        thread_sleep(1);
        kmutex_lock(&vm->lock);
    }
    if (vm->dead)
        return;
    vga_sync_shadows(vm, false);
    /* a start address or panning written earlier reaches the screen at the
     * retrace after it, with no register write to mark the frame dirty */
    u16 ostart = vm->vga.lat_start;
    u8 opel = vm->vga.lat_pel;
    vga_latch(vm);
    if (ostart != vm->vga.lat_start || opel != vm->vga.lat_pel)
        vm->vga.dirty = true;
    bool text = vga_is_text(vm);
    bool blink_change = text && ((vm->blink_phase & 7) == 0);
    /* nothing new on the screen: no register that shows changed, and the
     * program wrote only pages the last frame did not show (a game drawing
     * its next frame into the page that is not displayed) */
    if (!force && !vm->vga.dirty && !blink_change && !vm->refresh_req && !(vm->vga.mem_dirty & vm->vga.shown))
        return;
    vm->refresh_req = false;
    vm->vga.dirty = false;
    vm->vga.mem_dirty = 0;
    struct vm_shared *sh = vm->sh;
    u32 back = sh->front ^ 1;
    u32 *fb = (u32 *)(vm->sh_mem + sh->fb_offset[back]);
    u32 w = 0, h = 0;
    int cols, rows;
    vm->rendering = unlock;
    /* the device thread's frames are drawn at the machine's own priority:
     * drawing takes milliseconds, and a program timing the beam (a retrace
     * poll, a palette split) must not lose them to it; the device thread's
     * sound work keeps its higher priority */
    if (unlock && current == vm->devthread)
        thread_set_prio(current, VM_PRIO);
    vga_render(vm, fb, sh->stride, &w, &h, &cols, &rows, unlock);
    if (unlock && current == vm->devthread)
        thread_set_prio(current, VM_DEV_PRIO);
    vm->rendering = false;
    mouse_overlay(vm, fb, sh->stride, w, h, text, cols, rows);
    sh->width = w;
    sh->height = h;
    sh->text = text;
    sh->cols = text ? cols : 0;
    sh->rows = text ? rows : 0;
    sh->mode = vm->vga.vbe ? vm->vga.vbe_mode : vm_rd8(vm, 0x449);
    if (text) {
        u8 *c = vm->vga.crtc;
        u32 cur = ((u32)c[0x0E] << 8) | c[0x0F];
        u32 start = vm->vga.lat_start;
        if ((c[0x0A] & 0x20) || cur < start || !cols) {
            sh->cursor_x = sh->cursor_y = -1;
        } else {
            sh->cursor_x = (cur - start) % cols;
            sh->cursor_y = (cur - start) / cols;
        }
    } else {
        sh->cursor_x = sh->cursor_y = -1;
    }
    sh->front = back;
    sh->frames++;
    sh->seq = ++vm->frame_seq;
    waitq_wake_all(&vm->frame_wq);
}

static void dev_thread(void *arg)
{
    struct vm *vm = arg;
    u64 last_frame = ticks;
    while (!vm->stop_dev) {
        kmutex_lock(&vm->lock);
        if (vm->dead) {
            kmutex_unlock(&vm->lock);
            break;
        }
        if (!vm->paused) {
            sb_pump(vm);
            spk_pump(vm);
        }
        u32 period = 14;
        if (vm->vga.frame_ticks)
            period = MAX(pit_to_ms(vm->vga.frame_ticks), 10u);
        if (ticks - last_frame >= period) {
            last_frame = ticks;
            vm->blink_phase++;
            vm_render_frame(vm, false, true);
        }
        if (vm->shot_every && ticks >= vm->shot_last + vm->shot_every && vm->shot_n < 100) {
            /* C:\INFINITY\VMSHOTS.ON: the frame shown, every few seconds */
            vm->shot_last = ticks;
            char path[64];
            snprintf(path, sizeof path, "C:\\INFINITY\\LOGS\\V%u_%02u.BMP", vm->id, vm->shot_n++);
            vm_save_bmp(vm, path);
        }
        kmutex_unlock(&vm->lock);
        thread_sleep(4);
    }
    vmref_put(vm);
    thread_exit(0);
}

/* ------------------------------------------------------------------ BMP */
int vm_save_bmp(struct vm *vm, const char *path)
{
    struct vm_shared *sh = vm->sh;
    if (!sh || !sh->width || !sh->height)
        return -1;
    u32 w = sh->width, h = sh->height;
    u32 rowb = ALIGN_UP(w * 3, 4);
    u32 size = 54 + rowb * h;
    u8 *b = vmalloc(size);
    if (!b)
        return -1;
    memset(b, 0, 54);
    b[0] = 'B';
    b[1] = 'M';
    *(u32 *)(b + 2) = size;
    *(u32 *)(b + 10) = 54;
    *(u32 *)(b + 14) = 40;
    *(u32 *)(b + 18) = w;
    *(u32 *)(b + 22) = h;
    *(u16 *)(b + 26) = 1;
    *(u16 *)(b + 28) = 24;
    *(u32 *)(b + 34) = rowb * h;
    const u32 *fb = (const u32 *)(vm->sh_mem + sh->fb_offset[sh->front]);
    for (u32 y = 0; y < h; y++) {
        u8 *d = b + 54 + (h - 1 - y) * rowb;
        for (u32 x = 0; x < w; x++) {
            u32 c = fb[y * sh->stride + x];
            d[x * 3] = c & 0xFF;
            d[x * 3 + 1] = (c >> 8) & 0xFF;
            d[x * 3 + 2] = (c >> 16) & 0xFF;
        }
    }
    int r = vfs_write_file(path, b, size);
    vfree(b);
    vm_log(vm, "frame %ux%u saved to %s (%s)", w, h, path, r < 0 ? "failed" : "ok");
    return r;
}

/* the text screen into the DOS log, one line per row (graphics modes: one
 * line saying which) */
void vm_log_screen(struct vm *vm, const char *what)
{
    char *buf = kmalloc(8192);
    if (!buf)
        return;
    vga_text_snapshot(vm, buf, 8192);
    klog(LOG_DOS, "vm %u %s: %s:", vm->id, vm->name, what);
    char *p = buf;
    while (*p) {
        char *e = strchr(p, '\n');
        if (e)
            *e = 0;
        klog(LOG_DOS, "vm %u %s  |%s", vm->id, vm->name, p);
        if (!e)
            break;
        p = e + 1;
    }
    kfree(buf);
}

/* ------------------------------------------------------------------ debug port E9h */
void vm_debug_port(struct vm *vm, u8 v)
{
    if (v != '\n' && vm->e9_len < sizeof vm->e9_line - 1) {
        if (v != '\r')
            vm->e9_line[vm->e9_len++] = v;
        return;
    }
    vm->e9_line[vm->e9_len] = 0;
    vm->e9_len = 0;
    char *l = vm->e9_line;
    if (l[0] != '!' || !vm->test) {
        vm_log(vm, "debug: %s", l);
        return;
    }
    if (!strncmp(l, "!stall ", 7)) {
        /* the host takes the CPU away for <ms> (at most a second) while the
         * machine's clock runs on, as a busy host does (see VM_CATCHUP_MS):
         * the program resumes at the next instruction, that much later */
        u32 ms = strtoul(l + 7, NULL, 10);
        thread_sleep(ms > 1000 ? 1000 : ms);
        return;
    }
    /* test harness commands. They are not part of the machine, so the
     * machine's clock stands still while one runs (saving a frame writes a
     * file): a program timing the hardware around a "!shot" sees no gap */
    bool froze = !vm->paused;
    if (froze) {
        vm->pause_start = host_pit_now();
        vm->paused = true;
    }
    if (!strncmp(l, "!shot ", 6)) {
        vm_render_frame(vm, true, false);
        vm_save_bmp(vm, l + 6);
    } else if (!strncmp(l, "!mark ", 6)) {
        /* a point in the sound output: the frame being heard now, which the
         * recording analysis uses to find what follows */
        extern u32 snd_output_frames(void);
        vm_log(vm, "mark: %s at frame %u", l + 6, snd_output_frames());
    } else if (!strncmp(l, "!mouse ", 7)) {
        /* relative motion in mickeys and a button state (bit 0 left, 1 right) */
        char *p = l + 7;
        int dx = (int)strtol(p, &p, 10);
        int dy = (int)strtol(p, &p, 10);
        u32 b = strtoul(p, &p, 16);
        mouse_host(vm, dx, dy, b, VMM_REL);
    } else if (!strcmp(l, "!text")) {
        vm_log_screen(vm, "text screen");
    } else if (!strncmp(l, "!hostkeys", 9)) {
        /* set-1 codes through the host keyboard path (E0 prefix, 80h = break),
         * which is where the keypad joystick listens */
        char *p = l + 9;
        bool ext = false;
        while (*p) {
            while (*p == ' ')
                p++;
            if (!*p)
                break;
            u32 b = strtoul(p, &p, 16);
            if (b == 0xE0) {
                ext = true;
                continue;
            }
            extern void input_key(u8 scancode, bool extended, bool up);
            input_key((u8)(b & 0x7F), ext, (b & 0x80) != 0);
            ext = false;
        }
    } else if (!strncmp(l, "!joyemu ", 8)) {
        extern u32 sys_joystick(u32 n, u32 *a);
        u32 a[4] = { JOYC_SET_KEYPAD, l[8] == '1', 0, 0 };
        sys_joystick(SYS_JOY_CONTROL, a);
    } else if (!strncmp(l, "!keys", 5)) {
        char *p = l + 5;
        while (*p) {
            while (*p == ' ')
                p++;
            if (!*p)
                break;
            u32 b = strtoul(p, &p, 16);
            kbd_host_key(vm, (u8)b);
        }
    } else {
        vm_log(vm, "debug: %s", l);
    }
    if (froze) {
        vm->pause_total += host_pit_now() - vm->pause_start;
        vm->paused = false;
    }
}

/* ------------------------------------------------------------------ creation */
static int map_new(struct vm *vm, u32 page, u32 *slot, bool writable, u8 type)
{
    u32 f = pmm_alloc();
    if (!f)
        return -ERROR_NOT_ENOUGH_MEMORY;
    memset(PHYS2VIRT(f), 0, PAGE_SIZE);
    *slot = f;
    vm->ptype[page] = type;
    vm_set_pte(vm, page, f, PTE_U | (writable ? PTE_W : 0));
    return 0;
}

static int build_space(struct vm *vm)
{
    vm->pd = vm->proc->pd;
    vm->pd_phys = vm->proc->pd_phys;
    vm->pt = vmm_pte(vm->pd, 0, true);
    if (!vm->pt)
        return -ERROR_NOT_ENOUGH_MEMORY;
    for (int i = 0; i < 160; i++)
        if (map_new(vm, i, &vm->conv_fr[i], true, PG_RAM))
            return -ERROR_NOT_ENOUGH_MEMORY;
    for (int i = 0; i < 8; i++)
        if (map_new(vm, 0xC0 + i, &vm->romc_fr[i], false, PG_ROM))
            return -ERROR_NOT_ENOUGH_MEMORY;
    for (int i = 0; i < 16; i++) {
        if (map_new(vm, 0xD0 + i, &vm->umb_fr[i], true, PG_UMB))
            return -ERROR_NOT_ENOUGH_MEMORY;
        if (map_new(vm, 0xF0 + i, &vm->romf_fr[i], false, PG_ROM))
            return -ERROR_NOT_ENOUGH_MEMORY;
        vm->ptype[0xE0 + i] = PG_EMS;
        vm->ptype[0x100 + i] = PG_HMA;
    }
    vm_set_a20(vm, false);
    return 0;
}

static int make_shared(struct vm *vm, const char *path)
{
    vm->fb_max_w = 800;
    vm->fb_max_h = 600;
    u32 fb = vm->fb_max_w * vm->fb_max_h * 4;
    vm->sh_size = 4096 + 2 * ALIGN_UP(fb, 4096);
    vm->sh_mem = vmalloc(vm->sh_size);
    if (!vm->sh_mem)
        return -ERROR_NOT_ENOUGH_MEMORY;
    memset(vm->sh_mem, 0, vm->sh_size);
    struct kobj *o = section_create(vm->sh_size, PAGE_READONLY, NULL);
    if (!o)
        return -ERROR_NOT_ENOUGH_MEMORY;
    struct section *s = o->data;
    for (u32 i = 0; i < s->npages; i++) {
        u32 f = vmm_translate(kernel_pd, (u32)vm->sh_mem + i * 4096) & ~0xFFFu;
        pmm_ref(f);
        s->frames[i] = f;
    }
    vm->sh_section = o;
    struct vm_shared *sh = (struct vm_shared *)vm->sh_mem;
    sh->magic = VM_SHARED_MAGIC;
    sh->size = vm->sh_size;
    sh->stride = vm->fb_max_w;
    sh->fb_offset[0] = 4096;
    sh->fb_offset[1] = 4096 + ALIGN_UP(fb, 4096);
    sh->fb_max_w = vm->fb_max_w;
    sh->fb_max_h = vm->fb_max_h;
    sh->aspect_x = 4;
    sh->aspect_y = 3;
    sh->refresh_hz = 70;
    strlcpy(sh->title, vm->name, sizeof sh->title);
    strlcpy(sh->program, path, sizeof sh->program);
    sh->state = VM_STATE_STARTING;
    vm->sh = sh;
    return 0;
}

static int find_program(const char *in, const char *cwd, char *out)
{
    char norm[MAX_PATH];
    if (vfs_normalize(in, cwd && cwd[0] ? cwd : "C:\\", norm) < 0)
        return -ERROR_INVALID_NAME;
    struct vfs_stat st;
    const char *base = strrchr(norm, '\\');
    base = base ? base + 1 : norm;
    if (!strchr(base, '.')) {
        static const char *ext[] = { ".COM", ".EXE" };
        for (int i = 0; i < 2; i++) {
            char t[MAX_PATH];
            snprintf(t, sizeof t, "%s%s", norm, ext[i]);
            if (vfs_stat(t, &st) == 0) {
                strcpy(norm, t);
                break;
            }
        }
    }
    if (vfs_stat(norm, &st) < 0 || (st.attr & FA_DIR))
        return -ERROR_FILE_NOT_FOUND;
    /* DOS sees the 8.3 path */
    if (vfs_short_name(norm, out, MAX_PATH) < 0)
        strlcpy(out, norm, MAX_PATH);
    for (char *p = out; *p; p++)
        *p = toupper(*p);
    return 0;
}

int vm_create(const char *prog, const char *args, const char *cwd, u32 flags, struct vm **out)
{
    char path[MAX_PATH];
    int e = find_program(prog, cwd, path);
    if (e < 0)
        return e;
    struct vm *vm = kzalloc(sizeof *vm);
    if (!vm)
        return -ERROR_NOT_ENOUGH_MEMORY;
    vm->refs = 1;
    u32 f = irq_save();
    vm->id = next_vm_id++;
    irq_restore(f);
    vm->flags = flags;
    vm->test = (flags & VMF_TEST) != 0;
    vm->speed = 100;
    kmutex_init(&vm->lock, "vm");
    waitq_init(&vm->wq);
    waitq_init(&vm->frame_wq);
    const char *base = strrchr(path, '\\');
    strlcpy(vm->name, base ? base + 1 : path, sizeof vm->name);
    char *dot = strrchr(vm->name, '.');
    if (dot)
        *dot = 0;
    vm_cpu_setup(vm);
    struct vfs_stat tst;
    vm->trace_calls = vfs_stat("C:\\INFINITY\\DOSTRACE.ON", &tst) == 0;
    if (vfs_stat("C:\\INFINITY\\VMSHOTS.ON", &tst) == 0) {
        /* the file may hold the period in milliseconds (default 5000), and
         * "@<seconds>" for when the first frame is saved (default: one period
         * after the start) */
        vm->shot_every = 5000;
        vm->shot_last = ticks;
        void *d;
        u32 n;
        if (tst.size && tst.size < 16 && vfs_read_file("C:\\INFINITY\\VMSHOTS.ON", &d, &n) == 0) {
            u32 v = 0, at = 0;
            const char *c = d, *e = (const char *)d + n;
            for (; c < e && *c >= '0' && *c <= '9'; c++)
                v = v * 10 + (u32)(*c - '0');
            if (c < e && *c == '@')
                for (c++; c < e && *c >= '0' && *c <= '9'; c++)
                    at = at * 10 + (u32)(*c - '0');
            if (v >= 100)
                vm->shot_every = v;
            if (at) {
                u64 first = ticks + at * 1000ull;
                vm->shot_last = first > vm->shot_every ? first - vm->shot_every : 0;
            }
            kfree(d);
        }
    }
    vm->proc = proc_create(base ? base + 1 : path, PROC_DOSVM);
    if (!vm->proc) {
        kfree(vm);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    struct process *p = vm->proc;
    p->vm = vm;
    strlcpy(p->path, path, sizeof p->path);
    snprintf(p->cmdline, sizeof p->cmdline, "%s %s", path, args ? args : "");
    vmref_get(vm);                                 /* the process's reference */
    e = build_space(vm);
    if (!e)
        e = vga_init_vm(vm);
    if (!e)
        e = make_shared(vm, path);
    if (e)
        goto fail;
    pic_init_vm(vm);
    pit_init_vm(vm);
    kbd_init_vm(vm);
    cmos_init_vm(vm);
    dma_init_vm(vm);
    sb_init_vm(vm);
    spk_init_vm(vm);
    ems_init_vm(vm);
    bios_init(vm);
    dos_init(vm);
    vga_bios_init(vm);
    mouse_init_vm(vm);
    /* current directory: the one given, else the program's own */
    char dir[MAX_PATH];
    if (cwd && cwd[0]) {
        char n[MAX_PATH];
        vfs_normalize(cwd, "C:\\", n);
        if (vfs_short_name(n, dir, sizeof dir) < 0)
            strlcpy(dir, n, sizeof dir);
    } else {
        strlcpy(dir, path, sizeof dir);
        char *s = strrchr(dir, '\\');
        if (s)
            s[s == dir + 2 ? 1 : 0] = 0;
    }
    for (char *q = dir; *q; q++)
        *q = toupper(*q);
    if (dir[0] >= 'A' && dir[0] <= 'Z' && dir[1] == ':') {
        vm->dos.drive = dir[0] - 'A';
        strlcpy(vm->dos.cwd[vm->dos.drive], strlen(dir) > 3 ? dir + 2 : "", 68);
    }
    strlcpy(p->curdir, dir, sizeof p->curdir);
    struct regs frame;
    memset(&frame, 0, sizeof frame);
    frame.eflags = EFLAGS_VM | EFLAGS_IF | 2;
    e = dos_exec_root(vm, &frame, path, args ? args : "");
    if (e) {
        klog(LOG_DOS, "vm %u: cannot load %s: DOS error %d", vm->id, path, e);
        e = e == 2 ? -ERROR_FILE_NOT_FOUND : e == 8 ? -ERROR_NOT_ENOUGH_MEMORY : -ERROR_BAD_FORMAT;
        goto fail;
    }
    vm->obj = kobj_new(KO_VM, 0);
    if (!vm->obj) {
        e = -ERROR_NOT_ENOUGH_MEMORY;
        goto fail;
    }
    extern void vm_obj_destroy(struct kobj * o);
    vm->obj->data = vm;
    vm->obj->destroy = vm_obj_destroy;
    vmref_get(vm);                                 /* the handle object's reference */
    vm_cpu_calib_start(vm, &frame);
    struct thread *t = thread_create_frame(p, &frame, VM_PRIO, true, vm->name);
    if (!t) {
        e = -ERROR_NOT_ENOUGH_MEMORY;
        goto fail_obj;
    }
    t->vm = vm;
    vm->thread = t;
    vmref_get(vm);                                 /* the device thread's reference */
    char tn[32];
    snprintf(tn, sizeof tn, "vmdev %u", vm->id);
    vm->devthread = thread_create_kernel(tn, dev_thread, vm, VM_DEV_PRIO);
    if (!vm->devthread)
        vmref_put(vm);
    vm->state = VMS_RUNNING;
    vm->sh->state = VM_STATE_RUNNING;
    klog(LOG_DOS, "vm %u: started %s%s%s (PSP %04x, entry %04x:%04x, %u KB free conventional)", vm->id, path,
         args && args[0] ? " " : "", args ? args : "", vm->dos.psp, frame.cs, frame.eip,
         (0xA000 - vm->dos.psp) / 64);
    thread_resume(t);
    *out = vm;
    return 0;
fail_obj:
    kobj_unref(vm->obj);
    vm->obj = NULL;
fail:
    klog(LOG_DOS, "vm %u: creation of %s failed (error %d)", vm->id, path, -e);
    vm->state = VMS_EXITED;
    proc_terminate(p, 255);
    proc_discard(p);            /* the reaper frees it once its threads are gone */
    vmref_put(vm);
    return e;
}

void vm_obj_destroy(struct kobj *o)
{
    struct vm *vm = o->data;
    if (!vm)
        return;
    u32 f = irq_save();
    vm->obj = NULL;
    irq_restore(f);
    if (vm->state != VMS_EXITED && vm->proc)
        vm_terminate(vm, 0, "its window was closed");
    vmref_put(vm);
}

/* ------------------------------------------------------------------ system calls */
#define E(x) ((u32)-(x))

static struct vm *get_vm(u32 h, struct kobj **op)
{
    struct kobj *o = handle_get(current->proc, h, KO_VM);
    if (!o)
        return NULL;
    *op = o;
    return o->data;
}

u32 sys_vm86(u32 n, u32 *a)
{
    struct process *p = current->proc;
    if (n == SYS_VM_CREATE) {
        char prog[MAX_PATH], cwd[MAX_PATH] = "", *args = kmalloc(256);
        if (!args)
            return E(ERROR_NOT_ENOUGH_MEMORY);
        args[0] = 0;
        if (strncpy_from_user(prog, a[0], sizeof prog) < 0) {
            kfree(args);
            return E(ERROR_INVALID_PARAMETER);
        }
        if (a[1])
            strncpy_from_user(args, a[1], 256);
        if (a[2])
            strncpy_from_user(cwd, a[2], sizeof cwd);
        char full[MAX_PATH];
        if (vfs_normalize(prog, p->curdir[0] ? p->curdir : "C:\\", full) < 0) {
            kfree(args);
            return E(ERROR_INVALID_NAME);
        }
        struct vm *vm;
        int e = vm_create(full, args, cwd[0] ? cwd : NULL, a[3], &vm);
        kfree(args);
        if (e < 0)
            return (u32)e;
        u32 h = handle_alloc(p, vm->obj, 0x1F0FFF);
        if (!h) {
            kobj_unref(vm->obj);
            vmref_put(vm);
            return E(ERROR_NOT_ENOUGH_MEMORY);
        }
        vmref_put(vm);
        return h;
    }
    struct kobj *o;
    struct vm *vm = get_vm(a[0], &o);
    if (!vm)
        return E(ERROR_INVALID_HANDLE);
    u32 ret = 0;
    switch (n) {
    case SYS_VM_INFO:
        ret = section_map(p, vm->sh_section, 0, 0, vm->sh_size, PAGE_READONLY);
        if (!ret)
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
        break;
    case SYS_VM_KEY: {
        u8 sc = a[1] & 0xFF;
        u32 fl = a[2];
        if (vm->state == VMS_EXITED)
            break;
        if (fl & VMK_RAW) {
            kbd_host_key(vm, sc);
        } else {
            if (fl & VMK_EXT)
                kbd_host_key(vm, 0xE0);
            kbd_host_key(vm, (sc & 0x7F) | ((fl & VMK_UP) ? 0x80 : 0));
        }
        break;
    }
    case SYS_VM_MOUSE:
        if (vm->state != VMS_EXITED)
            mouse_host(vm, (int)a[1], (int)a[2], a[3], a[4]);
        break;
    case SYS_VM_CONTROL:
        switch (a[1]) {
        case VMC_PAUSE:
            if (!vm->paused) {
                vm->pause_start = host_pit_now();
                vm->paused = true;
                if (vm->sh) vm->sh->state = VM_STATE_PAUSED;
            }
            break;
        case VMC_RESUME:
            if (vm->paused) {
                vm->pause_total += host_pit_now() - vm->pause_start;
                vm->paused = false;
                if (vm->sh && vm->state != VMS_EXITED) vm->sh->state = VM_STATE_RUNNING;
                vm_wake(vm);
            }
            break;
        case VMC_CLOSE:
            if (vm->state != VMS_EXITED)
                vm_terminate(vm, a[2], "closed by its host");
            break;
        case VMC_REFRESH:
            vm->refresh_req = true;
            break;
        case VMC_SPEED:
            vm->speed = a[2] < 1 ? 1 : a[2] > 100 ? 100 : a[2];
            vm_cpu_setup(vm);
            break;
        case VMC_CTRL_BREAK:
            kbd_host_key(vm, 0xE0);
            kbd_host_key(vm, 0x46);
            kbd_host_key(vm, 0xE0);
            kbd_host_key(vm, 0xC6);
            break;
        case VMC_WAIT_FRAME: {
            u32 last = a[2], to = a[3];
            u64 end = ticks + to;
            while (vm->frame_seq == last && vm->state != VMS_EXITED && !vm->dead && ticks < end &&
                   !current->terminate && !p->killed)
                waitq_wait(&vm->frame_wq, MIN((u32)(end - ticks), 50u));
            ret = vm->frame_seq;
            break;
        }
        default:
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        break;
    case SYS_VM_STATE: {
        u32 code = vm->exit_code;
        if (a[1])
            copy_to_user(a[1], &code, 4);
        ret = vm->state == VMS_EXITED ? VM_STATE_EXITED : vm->paused ? VM_STATE_PAUSED : VM_STATE_RUNNING;
        break;
    }
    default:
        ret = E(ERROR_INVALID_FUNCTION);
        break;
    }
    kobj_unref(o);
    return ret;
}

void v86_init(void)
{
    klog(LOG_DOS, "DOS virtual machine monitor ready (VME %s)", cpu.vme ? "present, unused" : "absent");
    vm_cpu_calibrate();
}
