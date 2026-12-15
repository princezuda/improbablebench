/* Process and thread startup, exit, TLS and structured exception handling. */
#include "k32.h"

typedef struct EXREG {
    struct EXREG *prev;
    PEXCEPTION_ROUTINE handler;
} EXREG;

#ifndef STATUS_UNWIND
#define STATUS_UNWIND ((DWORD)0xC0000027)
#endif
#define EXF_NONCONTINUABLE 1
#define EXF_UNWINDING 2
#define EXF_EXIT_UNWIND 4
#define EXF_STACK_INVALID 8
#define EXF_NESTED_CALL 0x10
#define EXF_TARGET_UNWIND 0x20

void WINAPI InfExceptionDispatcher(EXCEPTION_RECORD *rec, CONTEXT *ctx);
void WINAPI InfThreadStartup(LPTHREAD_START_ROUTINE fn, LPVOID param);

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    return TRUE;
}


/* ------------------------------------------------------------------ TLS */
static void tls_setup_thread(void)
{
    struct inf_peb *peb = inf_peb();
    u32 n = peb->tls_count;
    if (!n)
        return;
    void **arr = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (n + 1) * sizeof(void *));
    TEB_FIELD(TEB_TLSPTR) = (u32)arr;
    for (u32 i = 0; i < peb->ninit; i++) {
        struct inf_init_entry *e = &peb->init[i];
        if (!(e->flags & 4) || !e->tls_dir)
            continue;
        IMAGE_TLS_DIRECTORY32 *td = (IMAGE_TLS_DIRECTORY32 *)e->tls_dir;
        u32 idx = td->AddressOfIndex ? *(u32 *)td->AddressOfIndex : 0;
        u32 raw = td->EndAddressOfRawData - td->StartAddressOfRawData;
        u8 *blk = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, raw + td->SizeOfZeroFill + 16);
        if (raw)
            memcpy(blk, (void *)td->StartAddressOfRawData, raw);
        if (arr && idx < n)
            arr[idx] = blk;
    }
}

static void tls_callbacks(DWORD reason)
{
    struct inf_peb *peb = inf_peb();
    for (u32 i = 0; i < peb->ninit; i++) {
        struct inf_init_entry *e = &peb->init[i];
        if (!(e->flags & 4) || !e->tls_dir)
            continue;
        IMAGE_TLS_DIRECTORY32 *td = (IMAGE_TLS_DIRECTORY32 *)e->tls_dir;
        PIMAGE_TLS_CALLBACK *cb = (PIMAGE_TLS_CALLBACK *)td->AddressOfCallBacks;
        for (int k = 0; cb && cb[k] && k < 32; k++)
            cb[k]((void *)e->base, reason, NULL);
    }
}

static void tls_assign_indices(void)
{
    struct inf_peb *peb = inf_peb();
    u32 idx = 0;
    for (u32 i = 0; i < peb->ninit; i++) {
        struct inf_init_entry *e = &peb->init[i];
        if (!(e->flags & 4) || !e->tls_dir)
            continue;
        IMAGE_TLS_DIRECTORY32 *td = (IMAGE_TLS_DIRECTORY32 *)e->tls_dir;
        if (td->AddressOfIndex)
            *(u32 *)td->AddressOfIndex = idx;
        idx++;
    }
    peb->tls_count = idx;
}

/* ------------------------------------------------------------------ DLL init */
typedef BOOL(WINAPI *DLLMAIN)(HINSTANCE, DWORD, LPVOID);

void k32_init_dll(u32 base, u32 entry, DWORD reason)
{
    if (!entry)
        return;
    ((DLLMAIN)entry)((HINSTANCE)base, reason, (LPVOID)(reason == DLL_PROCESS_ATTACH ? 1 : 0));
}

static void notify_dlls(DWORD reason)
{
    struct inf_peb *peb = inf_peb();
    if (reason == DLL_PROCESS_DETACH || reason == DLL_THREAD_DETACH) {
        for (int i = (int)peb->ninit - 1; i >= 0; i--) {
            struct inf_init_entry *e = &peb->init[i];
            if ((e->flags & 1) && e->entry && !(e->flags & 8 && reason == DLL_THREAD_DETACH))
                k32_init_dll(e->base, e->entry, reason);
        }
    } else {
        for (u32 i = 0; i < peb->ninit; i++) {
            struct inf_init_entry *e = &peb->init[i];
            if ((e->flags & 1) && e->entry && !(e->flags & 8 && reason == DLL_THREAD_ATTACH))
                k32_init_dll(e->base, e->entry, reason);
        }
    }
}

/* ------------------------------------------------------------------ startup */
typedef int(WINAPI *EXEENTRY)(void);

void WINAPI InfProcessStartup(void)
{
    struct inf_peb *peb = inf_peb();
    SYSCALL(SYS_REGISTER_RUNTIME, (u32)InfExceptionDispatcher, (u32)InfThreadStartup);
    k32_heap_init();
    tls_assign_indices();
    tls_setup_thread();
    for (u32 i = 0; i < peb->ninit; i++) {
        struct inf_init_entry *e = &peb->init[i];
        if (!(e->flags & 1) || !e->entry)
            continue;
        BOOL ok = ((DLLMAIN)e->entry)((HINSTANCE)e->base, DLL_PROCESS_ATTACH, (LPVOID)1);
        if (!ok) {
            char name[MAX_PATH];
            GetModuleFileNameA((HMODULE)e->base, name, sizeof name);
            inf_log("initialisation of %s failed", name);
            char msg[400];
            rtl_snprintf(msg, sizeof msg, "Initialization of the dynamic link library %s failed. The process is "
                         "terminating abnormally.", name);
            typedef int(WINAPI * MB)(HWND, LPCSTR, LPCSTR, UINT);
            HMODULE u = GetModuleHandleA("USER32.DLL");
            MB mb = u ? (MB)GetProcAddress(u, "MessageBoxA") : NULL;
            if (mb)
                mb(NULL, msg, "DLL Initialization Failed", MB_OK | MB_ICONSTOP);
            SYSCALL(SYS_EXIT_PROCESS, 0xC0000142);
        }
    }
    tls_callbacks(DLL_PROCESS_ATTACH);
    EXEENTRY entry = (EXEENTRY)peb->exe_entry;
    int code = entry ? entry() : 0;
    ExitProcess(code);
}

void WINAPI InfThreadStartup(LPTHREAD_START_ROUTINE fn, LPVOID param)
{
    tls_setup_thread();
    notify_dlls(DLL_THREAD_ATTACH);
    tls_callbacks(DLL_THREAD_ATTACH);
    DWORD r = fn(param);
    ExitThread(r);
}

void WINAPI ExitProcess(UINT code)
{
    u32 *pd = pdata();
    if (!pd[PD_EXITING]) {
        pd[PD_EXITING] = 1;
        tls_callbacks(DLL_PROCESS_DETACH);
        notify_dlls(DLL_PROCESS_DETACH);
    }
    SYSCALL(SYS_EXIT_PROCESS, code);
    for (;;)
        ;
}

BOOL WINAPI TerminateProcess(HANDLE h, UINT code)
{
    u32 r = SYSCALL(SYS_TERMINATE_PROCESS, (u32)h, code);
    return !K32_ERR(r);
}

void WINAPI ExitThread(DWORD code)
{
    notify_dlls(DLL_THREAD_DETACH);
    tls_callbacks(DLL_THREAD_DETACH);
    SYSCALL(SYS_EXIT_THREAD, code);
    for (;;)
        ;
}

BOOL WINAPI TerminateThread(HANDLE h, DWORD code)
{
    u32 r = SYSCALL(SYS_TERMINATE_THREAD, (u32)h, code);
    return !K32_ERR(r);
}

HANDLE WINAPI CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID param,
                           DWORD flags, LPDWORD tid)
{
    DWORD t = 0;
    u32 r = SYSCALL(SYS_CREATE_THREAD, (u32)fn, (u32)param, stack, (flags & CREATE_SUSPENDED) ? 1 : 0, (u32)&t);
    if (K32_ERR(r))
        return NULL;
    if (tid)
        *tid = t;
    return (HANDLE)r;
}

HANDLE WINAPI CreateRemoteThread(HANDLE p, LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn,
                                 LPVOID param, DWORD flags, LPDWORD tid)
{
    if (p != GetCurrentProcess()) {
        set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
        return NULL;
    }
    return CreateThread(sa, stack, fn, param, flags, tid);
}

DWORD WINAPI SuspendThread(HANDLE h)
{
    u32 r = SYSCALL(SYS_SUSPEND_THREAD, (u32)h);
    return K32_ERR(r) ? (DWORD)-1 : r;
}

DWORD WINAPI ResumeThread(HANDLE h)
{
    u32 r = SYSCALL(SYS_RESUME_THREAD, (u32)h);
    return K32_ERR(r) ? (DWORD)-1 : r;
}

BOOL WINAPI SetThreadPriority(HANDLE h, int prio)
{
    return !K32_ERR(SYSCALL(SYS_SET_PRIORITY, (u32)h, (u32)prio));
}

int WINAPI GetThreadPriority(HANDLE h)
{
    u32 r = SYSCALL(SYS_GET_PRIORITY, (u32)h);
    return SYSERR(r) ? THREAD_PRIORITY_ERROR_RETURN : (int)r;
}

BOOL WINAPI SetPriorityClass(HANDLE h, DWORD c) { return TRUE; }
DWORD WINAPI GetPriorityClass(HANDLE h) { return NORMAL_PRIORITY_CLASS; }
BOOL WINAPI SetThreadPriorityBoost(HANDLE h, BOOL b) { return TRUE; }
DWORD_PTR WINAPI SetThreadAffinityMask(HANDLE h, DWORD_PTR m) { return 1; }
BOOL WINAPI SetProcessAffinityMask(HANDLE h, DWORD_PTR m) { return TRUE; }
BOOL WINAPI GetProcessAffinityMask(HANDLE h, PDWORD_PTR p, PDWORD_PTR s)
{
    if (p) *p = 1;
    if (s) *s = 1;
    return TRUE;
}

BOOL WINAPI GetExitCodeThread(HANDLE h, LPDWORD code)
{
    return !K32_ERR(SYSCALL(SYS_GET_EXIT_CODE, (u32)h, (u32)code));
}

BOOL WINAPI GetExitCodeProcess(HANDLE h, LPDWORD code)
{
    return !K32_ERR(SYSCALL(SYS_GET_EXIT_CODE, (u32)h, (u32)code));
}

HANDLE WINAPI GetCurrentProcess(void) { return (HANDLE)-1; }
HANDLE WINAPI GetCurrentThread(void) { return (HANDLE)-2; }
DWORD WINAPI GetCurrentProcessId(void) { return TEB_FIELD(TEB_PID); }
DWORD WINAPI GetCurrentThreadId(void) { return TEB_FIELD(TEB_TID); }

HANDLE WINAPI OpenProcess(DWORD access, BOOL inherit, DWORD pid)
{
    u32 r = SYSCALL(SYS_OPEN_PROCESS, pid);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

HANDLE WINAPI OpenThread(DWORD access, BOOL inherit, DWORD tid)
{
    u32 r = SYSCALL(SYS_OPEN_THREAD, tid);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

BOOL WINAPI GetThreadContext(HANDLE h, LPCONTEXT c)
{
    return !K32_ERR(SYSCALL(SYS_GET_THREAD_CONTEXT, (u32)h, (u32)c));
}

BOOL WINAPI SetThreadContext(HANDLE h, const CONTEXT *c)
{
    return !K32_ERR(SYSCALL(SYS_SET_THREAD_CONTEXT, (u32)h, (u32)c));
}

BOOL WINAPI DisableThreadLibraryCalls(HMODULE m)
{
    struct inf_peb *peb = inf_peb();
    for (u32 i = 0; i < peb->ninit; i++)
        if (peb->init[i].base == (u32)m)
            peb->init[i].flags |= 8;
    return TRUE;
}

/* ------------------------------------------------------------------ TLS API */
DWORD WINAPI TlsAlloc(void)
{
    struct inf_peb *peb = inf_peb();
    for (int i = 0; i < 64; i++) {
        u32 *w = &peb->tls_bitmap[i / 32];
        if (!(*w & (1u << (i % 32)))) {
            *w |= 1u << (i % 32);
            ((u32 *)(inf_teb() + TEB_TLSSLOTS))[i] = 0;
            return i;
        }
    }
    set_last_error(ERROR_NO_MORE_ITEMS);
    return TLS_OUT_OF_INDEXES;
}

BOOL WINAPI TlsFree(DWORD i)
{
    if (i >= 64)
        return FALSE;
    inf_peb()->tls_bitmap[i / 32] &= ~(1u << (i % 32));
    return TRUE;
}

LPVOID WINAPI TlsGetValue(DWORD i)
{
    if (i >= 64) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    set_last_error(0);
    return (LPVOID)((u32 *)(inf_teb() + TEB_TLSSLOTS))[i];
}

BOOL WINAPI TlsSetValue(DWORD i, LPVOID v)
{
    if (i >= 64)
        return FALSE;
    ((u32 *)(inf_teb() + TEB_TLSSLOTS))[i] = (u32)v;
    return TRUE;
}

/* ------------------------------------------------------------------ errors */
DWORD WINAPI GetLastError(void) { return TEB_FIELD(TEB_LASTERR); }
void WINAPI SetLastError(DWORD e) { TEB_FIELD(TEB_LASTERR) = e; }
void WINAPI SetLastErrorEx(DWORD e, DWORD t) { TEB_FIELD(TEB_LASTERR) = e; }
UINT WINAPI SetErrorMode(UINT m)
{
    UINT old = pdata()[PD_ERRMODE];
    pdata()[PD_ERRMODE] = m;
    return old;
}

/* ------------------------------------------------------------------ SEH */
static u32 call_handler(EXCEPTION_RECORD *rec, EXREG *frame, CONTEXT *ctx, void *dc, PEXCEPTION_ROUTINE h)
{
    typedef u32(__cdecl * H)(EXCEPTION_RECORD *, void *, CONTEXT *, void *);
    u32 r;
    /* call with the frame pointer saved: some handlers clobber EBX/ESI/EDI */
    __asm__ volatile("pushl %%ebx\n\tpushl %%esi\n\tpushl %%edi\n\tpushl %%ebp\n\t"
                     "pushl %5\n\tpushl %4\n\tpushl %3\n\tpushl %2\n\t"
                     "call *%1\n\t"
                     "addl $16, %%esp\n\t"
                     "popl %%ebp\n\tpopl %%edi\n\tpopl %%esi\n\tpopl %%ebx\n\t"
                     : "=a"(r)
                     : "r"(h), "g"(rec), "g"(frame), "g"(ctx), "g"(dc)
                     : "ecx", "edx", "memory");
    return r;
}

static bool frame_ok(EXREG *reg)
{
    u32 lo = TEB_FIELD(TEB_STACKLIMIT), hi = TEB_FIELD(TEB_STACKTOP);
    u32 a = (u32)reg;
    if (a & 3)
        return false;
    if (lo && hi && (a < lo - 0x100000 || a + 8 > hi))
        return false;
    return true;
}

static int dispatch(EXCEPTION_RECORD *rec, CONTEXT *ctx)
{
    EXREG *reg = (EXREG *)TEB_FIELD(TEB_SEH);
    for (int guard = 0; reg != (EXREG *)-1 && reg && guard < 4096; guard++) {
        if (!frame_ok(reg)) {
            rec->ExceptionFlags |= EXF_STACK_INVALID;
            return 0;
        }
        void *dc = NULL;
        u32 d = call_handler(rec, reg, ctx, &dc, reg->handler);
        if (d == ExceptionContinueExecution) {
            if (rec->ExceptionFlags & EXF_NONCONTINUABLE) {
                EXCEPTION_RECORD nr;
                memset(&nr, 0, sizeof nr);
                nr.ExceptionCode = STATUS_NONCONTINUABLE_EXCEPTION;
                nr.ExceptionFlags = EXF_NONCONTINUABLE;
                nr.ExceptionRecord = rec;
                RaiseException(nr.ExceptionCode, EXF_NONCONTINUABLE, 0, NULL);
            }
            return 1;
        }
        if (d == ExceptionNestedException) {
            rec->ExceptionFlags |= EXF_NESTED_CALL;
        }
        reg = reg->prev;
    }
    return 0;
}

static const char *exc_text(DWORD code)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "an invalid page fault";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "a divide error";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "an invalid instruction";
    case EXCEPTION_PRIV_INSTRUCTION: return "a general protection fault";
    case EXCEPTION_STACK_OVERFLOW: return "a stack fault";
    case EXCEPTION_BREAKPOINT: return "a breakpoint";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_INVALID_OPERATION:
    case EXCEPTION_FLT_OVERFLOW: return "a floating point exception";
    default: return "an exception";
    }
}

LONG WINAPI UnhandledExceptionFilter(EXCEPTION_POINTERS *ep)
{
    char details[1024];
    details[0] = 0;
    SYSCALL(SYS_REPORT_CRASH, (u32)ep->ExceptionRecord, (u32)ep->ContextRecord, (u32)details, sizeof details);
    if (pdata()[PD_ERRMODE] & SEM_NOGPFAULTERRORBOX)
        return EXCEPTION_EXECUTE_HANDLER;
    char app[MAX_PATH];
    GetModuleFileNameA(NULL, app, sizeof app);
    char *b = app;
    for (char *p = app; *p; p++)
        if (*p == '\\')
            b = p + 1;
    HMODULE u = GetModuleHandleA("USER32.DLL");
    CRASHDLG dlg = u ? (CRASHDLG)GetProcAddress(u, "InfCrashDialog") : NULL;
    if (dlg) {
        char full[1400];
        rtl_snprintf(full, sizeof full, "%s\r\nException code %08X (%s)", details,
                     (unsigned)ep->ExceptionRecord->ExceptionCode, exc_text(ep->ExceptionRecord->ExceptionCode));
        dlg(b, full);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

LPTOP_LEVEL_EXCEPTION_FILTER WINAPI SetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER f)
{
    LPTOP_LEVEL_EXCEPTION_FILTER old = (LPTOP_LEVEL_EXCEPTION_FILTER)pdata()[PD_TOPFILTER];
    pdata()[PD_TOPFILTER] = (u32)f;
    return old;
}

static void unhandled(EXCEPTION_RECORD *rec, CONTEXT *ctx)
{
    EXCEPTION_POINTERS ep = { rec, ctx };
    LONG r = EXCEPTION_CONTINUE_SEARCH;
    LPTOP_LEVEL_EXCEPTION_FILTER f = (LPTOP_LEVEL_EXCEPTION_FILTER)pdata()[PD_TOPFILTER];
    if (f)
        r = f(&ep);
    if (r == EXCEPTION_CONTINUE_EXECUTION)
        SYSCALL(SYS_CONTINUE, (u32)ctx);
    if (r == EXCEPTION_CONTINUE_SEARCH)
        UnhandledExceptionFilter(&ep);
    else {
        char details[1024];
        SYSCALL(SYS_REPORT_CRASH, (u32)rec, (u32)ctx, (u32)details, sizeof details);
    }
    SYSCALL(SYS_EXIT_PROCESS, rec->ExceptionCode);
}

void WINAPI InfExceptionDispatcher(EXCEPTION_RECORD *rec, CONTEXT *ctx)
{
    if (dispatch(rec, ctx))
        SYSCALL(SYS_CONTINUE, (u32)ctx);
    unhandled(rec, ctx);
}

void WINAPI RaiseException(DWORD code, DWORD flags, DWORD nargs, const ULONG_PTR *args)
{
    EXCEPTION_RECORD rec;
    CONTEXT ctx;
    memset(&rec, 0, sizeof rec);
    memset(&ctx, 0, sizeof ctx);
    rec.ExceptionCode = code;
    rec.ExceptionFlags = flags & EXF_NONCONTINUABLE;
    rec.ExceptionAddress = __builtin_return_address(0);
    if (nargs > EXCEPTION_MAXIMUM_PARAMETERS)
        nargs = EXCEPTION_MAXIMUM_PARAMETERS;
    rec.NumberParameters = nargs;
    for (DWORD i = 0; i < nargs; i++)
        rec.ExceptionInformation[i] = args[i];
    /* context: resume right after the call to RaiseException */
    ctx.ContextFlags = CONTEXT_FULL;
    ctx.Eip = (DWORD)__builtin_return_address(0);
    ctx.Ebp = *(DWORD *)__builtin_frame_address(0);
    ctx.Esp = (DWORD)__builtin_frame_address(0) + 8 + 16;
    __asm__ volatile("movl %%ebx, %0\n\tmovl %%esi, %1\n\tmovl %%edi, %2"
                     : "=m"(ctx.Ebx), "=m"(ctx.Esi), "=m"(ctx.Edi));
    __asm__ volatile("movw %%cs, %w0" : "=r"(ctx.SegCs));
    __asm__ volatile("movw %%ss, %w0" : "=r"(ctx.SegSs));
    ctx.SegDs = ctx.SegEs = ctx.SegGs = ctx.SegSs;
    __asm__ volatile("movw %%fs, %w0" : "=r"(ctx.SegFs));
    ctx.EFlags = 0x202;
    if (dispatch(&rec, &ctx)) {
        if (!(flags & EXF_NONCONTINUABLE))
            return;
    }
    unhandled(&rec, &ctx);
}

/* RtlUnwind: call every handler between the top of the chain and TargetFrame
 * with the unwinding flag, removing each frame, then return ReturnValue. */
PVOID WINAPI RtlUnwind_impl(PVOID target, PVOID ip, PEXCEPTION_RECORD rec, PVOID retval)
{
    EXCEPTION_RECORD local;
    if (!rec) {
        memset(&local, 0, sizeof local);
        local.ExceptionCode = STATUS_UNWIND;
        local.ExceptionAddress = __builtin_return_address(0);
        rec = &local;
    }
    rec->ExceptionFlags |= EXF_UNWINDING;
    if (!target)
        rec->ExceptionFlags |= EXF_EXIT_UNWIND;
    CONTEXT ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.ContextFlags = CONTEXT_FULL;
    ctx.Eax = (DWORD)retval;
    EXREG *reg = (EXREG *)TEB_FIELD(TEB_SEH);
    for (int guard = 0; reg != (EXREG *)-1 && reg && guard < 4096; guard++) {
        if (reg == (EXREG *)target)
            break;
        if (target && (u32)target < (u32)reg) {
            /* target is below the current frame: invalid unwind */
            break;
        }
        if (!frame_ok(reg))
            break;
        void *dc = NULL;
        call_handler(rec, reg, &ctx, &dc, reg->handler);
        EXREG *prev = reg->prev;
        TEB_FIELD(TEB_SEH) = (u32)prev;
        reg = prev;
    }
    /* tell the kernel the exception has been dealt with */
    SYSCALL(SYS_CONTINUE, 0);
    return retval;
}

__asm__(".globl _RtlUnwind@16\n"
        "_RtlUnwind@16:\n"
        "  pushl %ebp\n"
        "  movl %esp, %ebp\n"
        "  pushl %ebx\n"
        "  pushl %esi\n"
        "  pushl %edi\n"
        "  pushl 20(%ebp)\n"
        "  pushl 16(%ebp)\n"
        "  pushl 12(%ebp)\n"
        "  pushl 8(%ebp)\n"
        "  call _RtlUnwind_impl@16\n"
        "  popl %edi\n"
        "  popl %esi\n"
        "  popl %ebx\n"
        "  popl %ebp\n"
        "  ret $16\n");

void WINAPI DebugBreak(void) { __asm__ volatile("int3"); }
void WINAPI OutputDebugStringA(LPCSTR s) { if (s) SYSCALL(SYS_DEBUG_PRINT, 4, (u32)s); }
void WINAPI OutputDebugStringW(LPCWSTR s)
{
    char buf[512];
    if (!s)
        return;
    k32_w2a(s, buf, sizeof buf);
    SYSCALL(SYS_DEBUG_PRINT, 4, (u32)buf);
}
BOOL WINAPI IsDebuggerPresent(void) { return FALSE; }
void WINAPI FatalAppExitA(UINT a, LPCSTR msg)
{
    typedef int(WINAPI * MB)(HWND, LPCSTR, LPCSTR, UINT);
    HMODULE u = GetModuleHandleA("USER32.DLL");
    MB mb = u ? (MB)GetProcAddress(u, "MessageBoxA") : NULL;
    inf_log("FatalAppExit: %s", msg ? msg : "");
    if (mb)
        mb(NULL, msg, "Program Error", MB_OK | MB_ICONSTOP);
    ExitProcess(0xC0000409);
}
void WINAPI FatalAppExitW(UINT a, LPCWSTR msg)
{
    char buf[256];
    k32_w2a(msg ? msg : L"", buf, sizeof buf);
    FatalAppExitA(a, buf);
}
void WINAPI FatalExit(int code) { ExitProcess(code); }
