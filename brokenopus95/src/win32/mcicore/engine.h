/*
 * The MCI digital-video driver engine shared by MCIAVI.DRV and MCIMPEG.DRV.
 * A driver supplies a media source (open/seek/next picture/PCM); the engine
 * does the rest: DriverProc and every MCI command, a worker thread per open
 * device that owns the playback window, audio through waveOut with the
 * wave clock as master clock, frame dropping, and notifications.
 *
 * Included (#include "../mcicore/engine.c") by each driver.
 */
#ifndef INF_MCIENGINE_H
#define INF_MCIENGINE_H

#include <windows.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <digitalv.h>
#include <mciavi.h>
#include "sys.h"
#include "../vidcore/vidcore.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);

typedef struct media media;

typedef struct {
    void (*close)(media *m);
    /* position both streams at `us`; the next picture is the one showing at `us` */
    void (*seek)(media *m, vs64 us);
    /* display time of the next picture; 0 at the end of the video */
    int (*video_peek)(media *m, vs64 *us);
    /* consume the next picture; render: convert it into m->rgb */
    void (*video_take)(media *m, int render);
    /* the clock is far ahead: skip cheaply (key frames, B pictures) towards `us` */
    void (*video_catchup)(media *m, vs64 us);
    /* 16-bit PCM (m->achan channels at m->arate) from the seek point on; 0 at the end */
    int (*audio_read)(media *m, vs16 *out, int frames);
} media_ops;

struct media {
    const media_ops *ops;
    int has_video, has_audio;
    int w, h;
    vu32 *rgb;                  /* w*h top-down 0x00RRGGBB: the current picture */
    int have_picture;
    vs64 length_us;
    vu32 nframes;
    vu32 fps_num, fps_den;      /* frames per second = num / den */
    int arate, achan;
    int bpp;                    /* source depth, for status */
    char info[64];              /* codec names, for the log */
};

void *eng_alloc(size_t n);
void eng_free(void *p);

/* frame <-> time (exact both ways: frame(time(k)) == k) */
vs64 eng_frame_us(const media *m, vs64 k);
vs64 eng_us_frame(const media *m, vs64 us);

/* what a driver provides */
typedef struct {
    const char *product;        /* MCI_INFO_PRODUCT */
    const char *wndclass;       /* the default playback window's class */
    DWORD timefmt;              /* default time format */
    media *(*open)(const char *path, DWORD *err);
} eng_driver;

LRESULT eng_driver_proc(const eng_driver *drv, DWORD_PTR id, HDRVR h, UINT msg, LPARAM p1, LPARAM p2);

#endif
