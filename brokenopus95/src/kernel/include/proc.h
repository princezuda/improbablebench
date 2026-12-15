#ifndef INF_PROC_H
#define INF_PROC_H
#include "kernel.h"

enum { PROC_KERNEL = 0, PROC_WIN32 = 1, PROC_DOSVM = 2, PROC_WIN16 = 3 };

/* virtual memory regions (VirtualAlloc / images / mapped files) */
#define MEM_COMMIT      0x1000
#define MEM_RESERVE     0x2000
#define MEM_FREE        0x10000
#define MEM_PRIVATE     0x20000
#define MEM_MAPPED      0x40000
#define MEM_IMAGE       0x1000000
#define PAGE_NOACCESS   0x01
#define PAGE_READONLY   0x02
#define PAGE_READWRITE  0x04
#define PAGE_WRITECOPY  0x08
#define PAGE_EXECUTE    0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_EXECUTE_WRITECOPY 0x80
#define PAGE_GUARD      0x100
#define PAGE_NOCACHE    0x200

struct file;
#define PI_COMMIT 0x8000
#define PI_PROT   0x03FF
struct section;
struct vm_region {
    struct list link;
    u32 base, size;             /* page aligned reservation */
    u32 alloc_prot;
    u32 type;                   /* MEM_PRIVATE / MEM_IMAGE / MEM_MAPPED */
    u16 *pageinfo;              /* per page: PI_COMMIT | protection */
    struct section *section;    /* mapped view of a section */
    u32 section_off;            /* page offset into the section */
    struct file *file;          /* file-backed view (written back on unmap) */
    u32 file_off;
    bool writeback;
    bool stack;                 /* thread stack: reserved pages commit on demand (grows down) */
    u32 owner_pid;              /* shared arena: the process it goes with (0 = the system) */
};

struct section {
    struct kobj *obj;
    u32 npages;
    u32 *frames;                /* physical frames, allocated lazily */
    struct file *file;          /* file mapping source (read at creation) */
    u32 file_off;
    u32 prot;
};

struct handle_entry {
    struct kobj *obj;
    u32 access;
    u32 flags;
};

struct module {
    struct list link;
    char name[64];
    char path[260];
    u32 base, size, entry;
    int refs;
    bool is_dll;
    bool shared;                /* loaded once into the shared arena */
    bool initialized;
    u32 tls_index;
    void *exports;              /* parsed export info for symbolization */
    struct module *fwdeps[8];   /* modules its export forwarders lead to (initialised first) */
    int nfwdeps;
};

struct process {
    u32 pid;
    char name[64];
    char path[260];
    int type;
    u32 *pd;
    u32 pd_phys;
    struct list threads;
    int nthreads;
    struct list all_link;
    struct handle_entry *handles;
    int nhandles;
    struct kobj *kobj;
    volatile bool killed;
    u32 exit_code;
    struct list regions;
    struct kmutex_simple vm_lock;
    struct list modules;
    u32 peb;
    u32 parent_pid;
    struct vm *vm;
    u64 start_ms;
    u64 cpu_ms;
    u32 image_base;
    u32 subsystem;
    u32 console;                /* console handle (opaque) */
    u32 mem_committed;          /* bytes committed in the private address space */
    u32 job;                    /* pid of the process tree's root, for the process quota */
    int pins;                   /* code using this struct across a blocking call (proc_pin) */
    bool destroying;            /* proc_destroy has claimed it */
    bool exiting;
    char cmdline[512];
    char curdir[260];
    u32 env_block;
    int priority_class;
    u32 hinstance;
    u32 user_flags;             /* USER bookkeeping: gui app, etc */
    u32 exc_dispatcher;         /* kernel32 user-mode exception dispatcher */
    u32 thread_start;           /* kernel32 thread trampoline */
    int exc_depth;
    u32 last_crash_eip;
    u32 teb_next;               /* next TEB address to hand out */
    u32 show_cmd;
    u32 console_host;           /* pid of the console window owner */
    u32 std_handles[3];
    struct w16_ldt *ldt;        /* Win16: per-process LDT, NULL until first used (kernel/win16/ldt.c) */
};

/* quotas: one misbehaving program (a fork bomb, a thread bomb, a handle
 * leak) hits these long before the machine runs out of anything */
#define SYS_MAX_PROCS     96        /* processes, all kinds together */
#define JOB_MAX_PROCS     40        /* in one process tree (see struct process.job) */
#define PROC_MAX_THREADS  256
#define SYS_MAX_THREADS   1200
#define PROC_MAX_HANDLES  16384
int proc_count(void);
int proc_count_job(u32 job);
int thread_count_all(void);

extern struct list all_processes;
extern struct process *kernel_process;
struct process *proc_create(const char *name, int type);
void proc_destroy(struct process *p);
void proc_init(void);
struct process *proc_by_pid(u32 pid);       /* existence checks only: do not keep the pointer */
/* Only the reaper frees a process, and never while it is pinned: code that
 * uses a process it found through a handle or a pid across anything that
 * can block pins it first. proc_discard hands a half-built process to the
 * reaper instead of freeing it in place. */
struct process *proc_pin(struct kobj *o);   /* KO_PROCESS object -> pinned process or NULL */
struct process *proc_pin_pid(u32 pid);
void proc_unpin(struct process *p);
void proc_discard(struct process *p);
void reaper_kick(void);
void proc_terminate(struct process *p, u32 code);
bool proc_describe_addr(struct process *p, u32 addr, char *buf, size_t n);
void user_exception(struct regs *r);
void syscall_dispatch(struct regs *r);

/* handles */
u32 handle_alloc(struct process *p, struct kobj *o, u32 access);
struct kobj *handle_get(struct process *p, u32 h, int type);   /* adds a reference */
int handle_close(struct process *p, u32 h);
u32 handle_dup(struct process *src, u32 h, struct process *dst, u32 access, bool close_src);
#define CURRENT_PROCESS_HANDLE 0xFFFFFFFF
#define CURRENT_THREAD_HANDLE  0xFFFFFFFE

/* address space */
u32 vm_alloc(struct process *p, u32 addr, u32 size, u32 type, u32 prot);  /* VirtualAlloc */
int vm_free(struct process *p, u32 addr, u32 size, u32 type);
bool vm_region_of(struct process *p, u32 addr, u32 *base, struct kobj **section);
int vm_protect(struct process *p, u32 addr, u32 size, u32 prot, u32 *old);
int vm_query(struct process *p, u32 addr, void *mbi);
struct vm_region *vm_find(struct process *p, u32 addr);
u32 vm_map_file(struct process *p, u32 addr, u32 size, struct file *f, u32 off, u32 flen, u32 prot, u32 type);
bool vm_fault(struct process *p, u32 addr, u32 err);
void vm_destroy_all(struct process *p);
enum { VM_CHANGE_RELEASE, VM_CHANGE_MODIFY };
bool vm_user_may_change(struct process *p, u32 addr, int op);   /* VirtualFree/Protect/commit from user mode */
void vm_mark_stack(struct process *p, u32 base);
void vm_set_image_prot(struct process *p, u32 base, u32 npages, const u8 *prot, bool shared_arena);
extern u32 vm_commit_pages, vm_commit_limit, vm_commit_peak;
int vm_read_user_remote(struct process *p, u32 va, void *dst, u32 n);    /* ReadProcessMemory */
int vm_write_user_remote(struct process *p, u32 va, const void *src, u32 n);  /* WriteProcessMemory */
u32 vm_find_free(struct process *p, u32 size, u32 lo, u32 hi);

/* user memory access (fault safe) */
int copy_from_user(void *dst, u32 src, u32 n);
int copy_to_user(u32 dst, const void *src, u32 n);
int strncpy_from_user(char *dst, u32 src, u32 n);
bool user_range_ok(u32 addr, u32 n);

/* program loading */
int pe_load_process(const char *path, const char *cmdline, u32 flags, struct process **out, u32 *main_tid);
int pe_load_shared_dll(const char *path);
int pe_create_process(const char *path, const char *cmdline, u32 flags, const char *cwd, const char *env,
                      u32 envlen, u32 show, u32 parent, struct process **out, u32 *main_tid);
struct inf_init_entry;
int pe_load_library(struct process *p, const char *name, u32 *base, struct inf_init_entry *newmods, int max,
                    int *nnew);
struct thread *win32_thread_create(struct process *p, u32 entry, const u32 *args, int nargs, u32 stack_size,
                                   bool suspended);
struct kobj *section_create(u32 size, u32 prot, struct file *f);
u32 section_map(struct process *p, struct kobj *o, u32 addr, u32 off, u32 size, u32 prot);
int section_flush(struct kobj *o);
void regs_to_context(struct regs *r, void *out);
void context_to_regs(const void *in, struct regs *r);
void user_crash_report(struct regs *r, u32 code, u32 addr, const char *why);
struct module *module_find(struct process *p, const char *name);
u32 module_proc_address(struct process *p, struct module *m, const char *name, u32 ordinal);
void shared_modules_init(void);
extern struct list shared_modules;

/* Win16 LDT support (kernel/win16/ldt.c) */
struct w16_ldt;
void ldt_switch(struct thread *next);                       /* scheduler: load next's LDT */
void ldt_destroy(struct process *p);                        /* process teardown */
void w16_check_return(struct regs *r);                      /* last check before iret to user mode */
bool w16_frame_is_16(struct regs *r);                       /* CS or SS is an LDT selector */
u32 w16_linear(struct process *p, u32 sel, u32 off);        /* seg:off -> linear (flat selectors: off) */
void w16_context_segs(const u32 *segs, struct regs *r);     /* gs,fs,es,ds,cs,ss from a CONTEXT */
/* the same table for the DOS machines' DPMI host (kernel/v86/dpmi.c) */
bool ldt_k_create(struct process *p);
int ldt_k_alloc(struct process *p, u32 count);             /* -> first selector (RPL 3) or < 0 */
int ldt_k_free(struct process *p, u32 sel);
bool ldt_k_valid(struct process *p, u32 sel);
bool ldt_k_get(struct process *p, u32 sel, u64 *d);
int ldt_k_put(struct process *p, u32 sel, u64 d);           /* checked, limits clamped below USER_END */
bool ldt_k_frame_ok(struct process *p, struct regs *r);     /* nulls bad data selectors; CS/SS/EIP ok? */

#endif
