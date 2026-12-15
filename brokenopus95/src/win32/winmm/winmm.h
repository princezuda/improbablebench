/* WINMM internals shared by the multimedia modules. */
#ifndef INF_WINMM_H
#define INF_WINMM_H

#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

/* ------------------------------------------------------------------ memory, strings */
void *mm_alloc(size_t n);                       /* zero filled */
void *mm_realloc(void *p, size_t n);
void mm_free(void *p);
char *mm_strdup(const char *s);
int mm_stricmp(const char *a, const char *b);
int mm_strnicmp(const char *a, const char *b, int n);
void mm_strlcpy(char *d, const char *s, int n);
void mm_w2a(LPCWSTR w, char *a, int n);
void mm_a2w(const char *a, LPWSTR w, int n);
char *mm_w2a_dup(LPCWSTR w);                    /* NULL stays NULL */
void mm_lock(void);                             /* global lock for the handle lists */
void mm_unlock(void);

/* ------------------------------------------------------------------ callbacks */
/* dwFlags as passed to the *Open functions (CALLBACK_* in the high word) */
void mm_notify(DWORD open_flags, DWORD_PTR cb, HANDLE dev, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR p2);
BOOL mm_post_message(HWND h, UINT msg, WPARAM wp, LPARAM lp);
BOOL mm_post_thread_message(DWORD tid, UINT msg, WPARAM wp, LPARAM lp);

/* ------------------------------------------------------------------ kernel sound */
static inline u32 ks_master(void)
{
    u32 info[4] = { 0 };
    SYSCALL(SYS_SOUND_INFO, (u32)info);
    return info[2];                             /* left | right << 16, 0..65535 each */
}
static inline void ks_set_master(u32 l, u32 r) { SYSCALL(SYS_WAVE_VOLUME, 0, l, r); }

/* ------------------------------------------------------------------ wave files */
/* find the format and the sample data of a RIFF WAVE image in memory */
BOOL mm_parse_wave(const BYTE *data, DWORD size, const WAVEFORMATEX **fmt, DWORD *fmt_len, const BYTE **pcm,
                   DWORD *pcm_len);
BOOL mm_read_file(const char *path, BYTE **data, DWORD *size);   /* whole file, mm_free it */
BOOL mm_format_supported(const WAVEFORMATEX *f);
UINT mm_midi_volume(void);                      /* last midiOutSetVolume value */
void mm_all_notes_off(void);
#ifndef DCB_TYPEMASK
#define DCB_NULL     0x0000             /* DriverCallback kinds (dwFlags & DCB_TYPEMASK) */
#define DCB_WINDOW   0x0001
#define DCB_TASK     0x0002
#define DCB_FUNCTION 0x0003
#define DCB_EVENT    0x0005
#define DCB_TYPEMASK 0x0007
#endif
/* installable drivers (driver.c) */
HDRVR mm_open_driver_file(const char *file, LPCWSTR params, LPARAM lp2);
LRESULT mm_driver_message(HDRVR h, UINT msg, LPARAM p1, LPARAM p2);
void mm_close_driver(HDRVR h, LPARAM p1, LPARAM p2);
BOOL mm_reg_string(HKEY root, const char *key, const char *value, char *out, DWORD n);
#define WHDR_FINAL 0x80000000u
/* built-in cdaudio MCI device and the CD aux device (mcicda.c) */
MCIERROR mcicda_open(void **out, UINT id, const char *element);
void mcicda_close(void *p);
MCIERROR mcicda_command(void *p, UINT msg, DWORD flags, DWORD_PTR parm);
MCIERROR mcicda_string(void *p, UINT id, char (*tok)[MAX_PATH], int n, DWORD flags, LPSTR ret, UINT retlen, HWND cb);
int mm_cd_letter(void);                         /* first CD-ROM drive letter, 0 if none */
MMRESULT mm_cd_aux_volume(BOOL set, DWORD *vol);                  /* private: every pass of the buffer has been queued */

#endif
