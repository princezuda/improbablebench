/* WIN16HST.EXE "<path of a Win16 program>" [arguments]
 *
 * Started by kernel32's CreateProcess for NE executables. Loads the program
 * and its DLLs, builds the task (PSP, environment, DGROUP, stack) and runs
 * it until it exits through INT 21h/4Ch (or returns), then calls the DLLs'
 * WEPs and exits with the program's exit code. */
#include "w16.h"

struct task16 task;
static void *exit_jb[5];
static u32 exit_mark;
static int exit_code;
static bool running;
int w16_in_exception;

static void show_error(const char *msg)
{
    w16_log("WIN16: %s", msg);
    w16_messagebox(NULL, msg, "Win16 Program", MB_OK | MB_ICONSTOP);
}

void task_exit(int code)
{
    exit_code = code;
    if (!running)
        ExitProcess(code);
    if (w16_in_exception) {
        /* leaving an exception handler without returning: tell the kernel */
        w16_in_exception = 0;
        SYSCALL(SYS_CONTINUE, 0);
    }
    __builtin_longjmp(exit_jb, 1);
}

static u16 make_env(const char *path)
{
    char *env = GetEnvironmentStrings();
    u32 n = 0;
    if (env)
        while (env[n] || env[n + 1])
            n++;
    u32 total = n + 2 + 2 + strlen(path) + 1 + 16;
    u16 sel = GlobalAlloc16(GM_FIXED, total, 0);
    if (!sel)
        return 0;
    u8 *d = sel_lin(sel);
    u32 o = 0;
    if (env && n) {
        memcpy(d, env, n + 1);
        o = n + 1;
    }
    d[o++] = 0;
    *(u16 *)(d + o) = 1;
    o += 2;
    w16_strcpy((char *)d + o, path);
    return sel;
}

static u16 make_psp(u16 envsel, const char *args)
{
    u16 sel = GlobalAlloc16(GM_FIXED, 256, 0);
    if (!sel)
        return 0;
    u8 *p = sel_lin(sel);
    p[0] = 0xCD;
    p[1] = 0x20;
    *(u16 *)(p + 2) = 0x9FFF;
    *(u16 *)(p + 0x2C) = envsel;
    /* job file table */
    memset(p + 0x18, 0xFF, 20);
    p[0x18] = 1;
    p[0x19] = 1;
    p[0x1A] = 1;
    p[0x1B] = 0;
    p[0x1C] = 2;
    *(u16 *)(p + 0x32) = 20;
    *(u32 *)(p + 0x34) = MAKESEG(sel, 0x18);
    p[0x50] = 0xCD;
    p[0x51] = 0x21;
    p[0x52] = 0xCB;
    int l = (int)strlen(args);
    if (l > 126)
        l = 126;
    p[0x80] = (u8)l;
    memcpy(p + 0x81, args, l);
    p[0x81 + l] = 0x0D;
    return sel;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    char path[MAX_PATH];
    const char *p = GetCommandLineA();
    /* skip our own name */
    if (*p == '"') {
        p++;
        while (*p && *p != '"')
            p++;
        if (*p)
            p++;
    } else
        while (*p && *p != ' ')
            p++;
    while (*p == ' ')
        p++;
    int i = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && i < MAX_PATH - 1)
            path[i++] = *p++;
        if (*p)
            p++;
    } else
        while (*p && *p != ' ' && i < MAX_PATH - 1)
            path[i++] = *p++;
    path[i] = 0;
    while (*p == ' ')
        p++;
    const char *args = p;
    if (!path[0]) {
        show_error("WIN16HST: no program given.\r\nUsage: WIN16HST <program.exe> [arguments]");
        return 1;
    }
    char full[MAX_PATH];
    if (!GetFullPathNameA(path, MAX_PATH, full, NULL))
        w16_strncpy(full, path, MAX_PATH);
    task.show = show;
    /* USER32 is a shared image and caches WINMM's PlaySoundA address in its
     * shared data the first time any process beeps. Map WINMM here too so
     * that pointer is valid in this address space when a MessageBox (for
     * example the fault dialog) plays its sound. */
    LoadLibraryA("WINMM.DLL");
    builtins_init();
    thunks_init();
    dos_init();

    /* a 16-bit stack for DLL initialisation until the task's own exists */
    u16 boot_ss = alloc_segment(0x4000, false, 0);
    cur_ss = boot_ss;
    cur_sp = 0x3FF0;

    /* the SEH frame covering everything 16-bit (and our own code on its behalf) */
    struct { void *prev; void *handler; } reg;
    __asm__ volatile("movl %%fs:0, %0" : "=r"(reg.prev));
    reg.handler = (void *)w16_seh;
    __asm__ volatile("movl %0, %%fs:0" ::"r"(&reg) : "memory");
    __asm__ volatile("movl %%fs:0xF40, %0" : "=r"(exit_mark));

    running = true;
    if (__builtin_setjmp(exit_jb)) {
        /* task_exit() */
        __asm__ volatile("movl %0, %%fs:0" ::"r"(&reg) : "memory");
        __asm__ volatile("movl %0, %%fs:0xF40" ::"r"(exit_mark) : "memory");
        running = false;
        cur_ss = boot_ss;
        cur_sp = 0x3FF0;
        w16_log("WIN16: %s exited with code %d", task.appname[0] ? task.appname : "program", exit_code);
        modules_exit();
        __asm__ volatile("movl %0, %%fs:0" ::"r"(reg.prev) : "memory");
        ExitProcess(exit_code);
    }

    int err = 0;
    extern char w16_task_dir[MAX_PATH];
    w16_strncpy(w16_task_dir, full, MAX_PATH);
    char *sl = w16_strrchr(w16_task_dir, '\\');
    if (sl)
        *sl = 0;
    struct module16 *m = module_load(full, &err);
    if (!m) {
        char msg[400];
        rtl_snprintf(msg, sizeof msg, "Cannot run %s:\r\n%s", full,
                     err == 2 ? "the file (or a DLL it needs) was not found." :
                     err == 11 ? "it is not a Windows 3.x program this host can load." :
                     "the program could not be loaded.");
        show_error(msg);
        return 2;
    }
    if (m->dll) {
        show_error("This file is a Windows library (DLL), not a program.");
        return 3;
    }
    task_module = m;
    task.mod = m;
    w16_strncpy(task.appname, m->name, sizeof task.appname);
    task.hinst = m->hinstance;
    task.htask = alloc_segment(256, false, 0);
    task.envsel = make_env(full);
    task.psp = make_psp(task.envsel, args);
    w16_strncpy(task.cmdline, args, sizeof task.cmdline);
    task.dta_sel = task.psp;
    task.dta_off = 0x80;

    /* stack */
    u8 *ne = m->ne;
    u16 ssidx = *(u16 *)(ne + 0x1A), spv = *(u16 *)(ne + 0x18);
    u16 csidx = *(u16 *)(ne + 0x16), ipv = *(u16 *)(ne + 0x14);
    if (!ssidx || ssidx > m->nseg || !csidx || csidx > m->nseg) {
        show_error("The program has no valid entry point or stack.");
        return 4;
    }
    u16 ss = m->seg[ssidx - 1].sel;
    if (spv == 0) {
        u32 top = m->seg[ssidx - 1].minalloc;
        if (m->seg[ssidx - 1].flen > top)
            top = m->seg[ssidx - 1].flen;
        top += m->stack;
        if (top > 0xFFFE)
            top = 0xFFFE;
        spv = (u16)(top & ~1u);
    }
    task.ss = ss;
    task.sp = spv;
    task.stack_bottom = spv;
    task.stack_top = spv > m->stack ? spv - m->stack : 16;
    if (ss == m->dgroup) {
        u8 *d = sel_lin(ss);
        *(u16 *)(d + 0x0A) = task.stack_top + 0x96;   /* pStackTop */
        *(u16 *)(d + 0x0C) = spv;                     /* pStackMin */
        *(u16 *)(d + 0x0E) = spv;                     /* pStackBot */
    }
    cur_ss = ss;
    cur_sp = spv;
    w16_log("WIN16: starting %s: CS:IP %04x:%04x SS:SP %04x:%04x DS %04x heap %u stack %u", m->name,
            m->seg[csidx - 1].sel, ipv, ss, spv, m->dgroup, m->heap, m->stack);

    struct regs16 r;
    memset(&r, 0, sizeof r);
    r.bx = m->stack;
    r.cx = m->heap;
    r.di = task.hinst;
    r.si = 0;
    r.es = task.psp;
    r.ds = m->dgroup;
    r.dx = (u16)show;
    u32 ret = call16(MAKESEG(m->seg[csidx - 1].sel, ipv), &r, NULL, 0);
    task_exit(ret & 0xFF);
    return 0;
}
