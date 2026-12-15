/* KERNEL32 internal definitions.
 *
 * KERNEL32 lives once in the shared arena and its .data is shared by every
 * process, exactly as on Windows 95. Anything per-process therefore lives in
 * the PEB (fixed address in each process) and anything per-thread in the TEB;
 * globals here are only for genuinely system-wide state (the global atom
 * table). The build refuses a KERNEL32 with more than 64 KB of writable data.
 */
#ifndef K32_H
#define K32_H

#include <windows.h>
#include <winternl.h>
#include "sys.h"

#define K32_ERR(r) (SYSERR(r) ? (set_last_error((u32) - (int)(r)), 1) : 0)

/* per-process kernel32 data lives in peb->user_data */
#define PD_PRIVATE     0   /* struct k32_private * (KERNEL32 is one shared image: per-process state lives here) */
#define PD_TOPFILTER   1   /* SetUnhandledExceptionFilter */
#define PD_CONSOLE_IN  2
#define PD_CONSOLE_OUT 3
#define PD_ERRMODE     4
#define PD_CTRL_HANDLER 5
#define PD_EXITING     6
#define PD_LOCAL_ATOMS 7
#define PD_ENVA        8   /* cached ANSI environment copy */
#define PD_CMDW        9   /* wide command line */
#define PD_ENVW        10
#define PD_STARTINFO   11
#define PD_USER32      12  /* user32 per-process state */
#define PD_CRASH_HOOK  13
#define PD_CONSOLE_WIN 14
#define PD_FLAGS       15

static inline u32 *pdata(void) { return inf_peb()->user_data; }

/* heap.c */
HANDLE k32_heap_create(DWORD flags, SIZE_T initial, SIZE_T max);
void k32_heap_init(void);

/* string helpers */
int k32_a2w(const char *a, WCHAR *w, int n);
int k32_w2a(const WCHAR *w, char *a, int n);
char *k32_w2a_alloc(const WCHAR *w);
WCHAR *k32_a2w_alloc(const char *a);
void k32_free(void *p);
void *k32_alloc(size_t n);

/* time helpers */
void k32_dos_to_filetime(WORD date, WORD time, FILETIME *ft);
void k32_filetime_to_dos(const FILETIME *ft, WORD *date, WORD *time);

/* module helpers */
IMAGE_NT_HEADERS *k32_nt(HMODULE m);
void k32_init_dll(u32 base, u32 entry, DWORD reason);

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

/* strings without the C runtime */
static inline int k_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static inline int k_wcslen(const WCHAR *s) { int n = 0; while (s[n]) n++; return n; }
static inline int k_toupper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
static inline int k_tolower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static inline int k_stricmp(const char *a, const char *b)
{
    while (*a && k_toupper((u8)*a) == k_toupper((u8)*b)) a++, b++;
    return k_toupper((u8)*a) - k_toupper((u8)*b);
}
static inline int k_strnicmp(const char *a, const char *b, int n)
{
    for (; n > 0; n--, a++, b++) {
        int x = k_toupper((u8)*a), y = k_toupper((u8)*b);
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}
static inline void k_strcpy(char *d, const char *s) { while ((*d++ = *s++)); }
static inline void k_strncpy0(char *d, const char *s, int n)
{
    int i = 0;
    for (; i + 1 < n && s[i]; i++) d[i] = s[i];
    if (n) d[i] = 0;
}

void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
void *memmove(void *, const void *, size_t);
int memcmp(const void *, const void *, size_t);

/* console */
BOOL k32_console_write(HANDLE h, const void *buf, DWORD n, DWORD *written);
BOOL k32_is_console_handle(HANDLE h);
BOOL k32_console_child_std(const STARTUPINFOA *si);     /* CreateProcess: STARTF_USESTDHANDLES */
DWORD k32_console_wait(HANDLE h, DWORD ms);             /* WaitForSingleObject on a console handle */

/* crash dialog hook exported by user32 */
typedef int(WINAPI *CRASHDLG)(const char *app, const char *details);

#define CONSOLE_HANDLE_IN  ((HANDLE)0x0F000001)
#define CONSOLE_HANDLE_OUT ((HANDLE)0x0F000002)
#define CONSOLE_HANDLE_ERR ((HANDLE)0x0F000003)

#endif
