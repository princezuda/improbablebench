/* Platform interface of the Infinity BASIC core.
 *
 * Implemented twice: host_linux/plat_linux.c (headless test harness) and
 * win32/plat_win32.c (the Infinity 95 front-end). The core never calls
 * anything else outside itself.
 */
#ifndef QBPLAT_H
#define QBPLAT_H

#include <stddef.h>
#include <stdint.h>

/* memory: qb_alloc returns zeroed memory */
void *qb_alloc(size_t n);
void *qb_realloc(void *p, size_t n);
void qb_free(void *p);

/* time */
double plat_timer(void);                 /* seconds since midnight */
void plat_date(int *y, int *m, int *d);
void plat_time(int *h, int *m, int *s);
void plat_set_date(int y, int m, int d);
void plat_set_time(int h, int m, int s);
void plat_sleep(double seconds);         /* returns early when a key arrives if wake_on_key */
void plat_sleep_key(double seconds);

/* keyboard. Codes: 1..255 ASCII; 0x100 + scan code for extended keys. */
#define KEY_EXT(scan) (0x100 | (scan))
#define KEY_BREAK (-2)                   /* the user wants the program stopped */
int plat_key_poll(void);                 /* next key or -1 */
int plat_key_wait(void);                 /* blocks; may return KEY_BREAK */
int plat_key_peek(void);                 /* next key without removing it, or -1 */
int plat_shift_state(void);              /* bit0 RShift, 1 LShift, 2 Ctrl, 3 Alt, 4 Scroll, 5 Num, 6 Caps, 7 Ins */
int plat_last_scancode(void);            /* for INP(&H60) */
int plat_break_requested(void);

/* display: the core owns the Screen; the front-end renders it */
void plat_screen_lock(void);
void plat_screen_unlock(void);
void plat_screen_mode_changed(int mode);
void plat_vsync(void);                   /* wait for the next display frame */

/* sound */
void plat_tone(double freq, double ms);  /* queue a tone; freq 0 = rest */
double plat_sound_queued_ms(void);       /* milliseconds of sound still queued */
int plat_sound_queued_notes(void);
void plat_sound_stop(void);

/* files */
#define PF_READ 1
#define PF_WRITE 2
#define PF_CREATE 4     /* create, truncate */
#define PF_APPEND 8
void *plat_fopen(const char *name, int flags, int *err);
int plat_fread(void *h, void *buf, int n);
int plat_fwrite(void *h, const void *buf, int n);
int plat_fseek(void *h, int64_t pos);
int64_t plat_fsize(void *h);
void plat_fclose(void *h);
int plat_fexists(const char *name);
int plat_remove(const char *name);       /* 0 ok, else QB error code */
int plat_rename(const char *from, const char *to);
int plat_mkdir(const char *name);
int plat_rmdir(const char *name);
int plat_chdir(const char *name);
int plat_curdir(char *buf, int n);
/* directory listing for FILES and the IDE open dialog */
typedef struct PlatDirEnt { char name[64]; int isdir; uint32_t size; } PlatDirEnt;
int plat_list_dir(const char *pattern, PlatDirEnt *ents, int max);

/* process */
int plat_shell(const char *cmd);
const char *plat_command_line(void);
const char *plat_getenv(const char *name);
const char *plat_getenv_index(int n);
int plat_setenv(const char *assign);
void plat_debug(const char *msg);
int plat_clipboard_set(const char *text, int n);
char *plat_clipboard_get(void);          /* qb_alloc'd, caller frees */

/* compiler back end: write a standalone executable for the program.
 * outname may be empty (the platform picks C:\APPS\<name>.EXE); the final
 * path or an error text is returned in msg. Returns 1 on success. */
struct Prog;
int plat_make_exe(struct Prog *p, const char *srcname, const char *outname, char *msg, int msglen);

#endif
