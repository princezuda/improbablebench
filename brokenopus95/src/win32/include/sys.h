/* User-mode side of the Infinity 95 system call interface. */
#ifndef INF_W32_SYS_H
#define INF_W32_SYS_H

#include "infsys.h"
#include <stdbool.h>
#include <stdarg.h>
#include <stddef.h>

typedef unsigned int u32;
typedef int s32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef unsigned long long u64;
typedef long long s64;

static inline u32 inf_sysc(u32 n, const u32 *args)
{
    u32 r;
    __asm__ volatile("int $0x2e" : "=a"(r) : "a"(n), "d"(args) : "memory", "ecx");
    return r;
}

/* the argument array is padded so the kernel can always read ten words */
#define SYSCALL(n, ...)                                                                                              \
    ({                                                                                                               \
        u32 _sa[12] = { __VA_ARGS__ };                                                                               \
        inf_sysc((n), _sa);                                                                                          \
    })
#define SYSCALL0(n)                                                                                                  \
    ({                                                                                                               \
        u32 _sa[12] = { 0 };                                                                                         \
        inf_sysc((n), _sa);                                                                                          \
    })
#define SYSERR(r) ((int)(r) < 0 && (int)(r) > -8192)
#define U(x) ((u32)(x))

static inline struct inf_peb *inf_peb(void) { return (struct inf_peb *)INF_PEB_ADDR; }

static inline u32 inf_teb(void)
{
    u32 t;
    __asm__ volatile("movl %%fs:0x18, %0" : "=r"(t));
    return t;
}

#define TEB_FIELD(off) (*(volatile u32 *)(inf_teb() + (off)))
#define TEB_SEH        0x00
#define TEB_STACKTOP   0x04
#define TEB_STACKLIMIT 0x08
#define TEB_SELF       0x18
#define TEB_PID        0x20
#define TEB_TID        0x24
#define TEB_TLSPTR     0x2C
#define TEB_PEB        0x30
#define TEB_LASTERR    0x34
#define TEB_TLSSLOTS   0xE10
/* Infinity private per-thread slots */
#define TEB_USERQ      0xF00    /* USER message queue */
#define TEB_ERRNO      0xF04    /* msvcrt errno */
#define TEB_GDI        0xF08
#define TEB_USERFLAGS  0xF0C
#define TEB_CRTDATA    0xF10
#define TEB_EXCDEPTH   0xF14
#define TEB_WSAERR     0xF18
#define TEB_STRTOK     0xF1C
#define TEB_HOOK       0xF20

static inline void set_last_error(u32 e) { TEB_FIELD(TEB_LASTERR) = e; }

/* write to APP.LOG */
void inf_log(const char *fmt, ...);

#endif
