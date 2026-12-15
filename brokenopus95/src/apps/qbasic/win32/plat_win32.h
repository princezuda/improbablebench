/* State shared by the Win32 platform layer and the window front-end. */
#ifndef PLAT_WIN32_H
#define PLAT_WIN32_H
#include <windows.h>
#include "../core/qb.h"

#define KEYQ 256
#define SNDQ 512

typedef struct PlatState {
    CRITICAL_SECTION keylock, scrlock, sndlock;
    HANDLE keyevent, sndevent, sndthread;
    int keys[KEYQ];
    volatile int khead, ktail;
    volatile int break_flag, quit_flag;
    volatile int shift_state, last_scan;
    volatile int mode_changed;
    double sfreq[SNDQ], sms[SNDQ];
    volatile int shead, stail, snotes;
    DWORD snd_end;
    DWORD tick_base, last_vsync;
    int tick_base_set;
    double last_secs;
    char exepath[MAX_PATH];
    char cmdargs[256];
} PlatState;

extern PlatState g_plat;
void plat_init(void);
void plat_push_key(int k);
void plat_clear_keys(void);
Prog *plat_embedded_program(void);

/* front-end entry points (frontend.c) */
int fe_run_ide(HINSTANCE inst, const char *file, int show);
int fe_run_program(HINSTANCE inst, Prog *p, const char *title, int show, int pause_at_end);
#endif
