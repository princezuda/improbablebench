/*
 * Sound system calls (SYS_WAVE_OPEN .. SYS_WAVE_VOLUME). A wave stream is a
 * kernel object in the caller's handle table, so it is closed when its last
 * handle goes away, including when the process exits.
 */
#include "snd_int.h"
#include "proc.h"
#include "fs.h"
#include "infsys.h"

#define E(x) ((u32)-(x))
#define KO_WAVE 0x57                /* object type private to the sound subsystem */

struct wave_obj {
    int stream;
    struct kmutex_simple wlock;     /* one writer at a time */
};

static void wave_destroy(struct kobj *o)
{
    struct wave_obj *w = o->data;
    snd_close(w->stream);
}

static struct kobj *wave_get(u32 h, struct wave_obj **wo)
{
    struct kobj *o = handle_get(current->proc, h, KO_WAVE);
    if (o)
        *wo = o->data;
    return o;
}

u32 sys_sound(u32 n, u32 *a)
{
    struct wave_obj *w;
    struct kobj *o;
    switch (n) {
    case SYS_WAVE_OPEN: {
        int s = snd_open(a[0], a[1], a[2]);
        if (s < 0)
            return E(ERROR_BAD_FORMAT);
        o = kobj_new(KO_WAVE, sizeof(struct wave_obj));
        if (!o) {
            snd_close(s);
            return E(ERROR_NOT_ENOUGH_MEMORY);
        }
        w = o->data;
        w->stream = s;
        kmutex_init(&w->wlock, "wave");
        o->destroy = wave_destroy;
        u32 h = handle_alloc(current->proc, o, 0);
        if (!h) {
            kobj_unref(o);
            return E(ERROR_NOT_ENOUGH_MEMORY);
        }
        return h;
    }
    case SYS_WAVE_WRITE: {
        if (!(o = wave_get(a[0], &w)))
            return E(ERROR_INVALID_HANDLE);
        u32 timeout = a[3] == 0 ? 5000 : a[3] == 0xFFFFFFFEu ? 0 : MIN(a[3], 60000u);
        kmutex_lock(&w->wlock);
        int r = snd_write_ex(w->stream, (const void *)a[1], a[2], timeout != 0, timeout, true);
        kmutex_unlock(&w->wlock);
        kobj_unref(o);
        return r == -2 ? E(ERROR_INVALID_PARAMETER) : r < 0 ? E(ERROR_INVALID_HANDLE) : (u32)r;
    }
    case SYS_WAVE_CLOSE:
        if (!(o = wave_get(a[0], &w)))
            return E(ERROR_INVALID_HANDLE);
        kobj_unref(o);
        return handle_close(current->proc, a[0]) < 0 ? E(ERROR_INVALID_HANDLE) : 0;
    case SYS_WAVE_STATUS: {
        if (!(o = wave_get(a[0], &w)))
            return E(ERROR_INVALID_HANDLE);
        u64 played;
        u32 queued, ring, unmixed;
        snd_status(w->stream, &played, &queued, &ring, &unmixed);
        kobj_unref(o);
        u32 out[5] = { (u32)played, queued, (u32)(played >> 32), ring, unmixed };
        u32 words = a[2] >= 2 && a[2] <= 5 ? a[2] : 2;
        if (copy_to_user(a[1], out, words * 4) < 0)
            return E(ERROR_INVALID_PARAMETER);
        return 0;
    }
    case SYS_WAVE_RESET:
        if (!(o = wave_get(a[0], &w)))
            return E(ERROR_INVALID_HANDLE);
        if (a[1] == 1)
            snd_pause(w->stream, true);
        else if (a[1] == 2)
            snd_pause(w->stream, false);
        else
            snd_reset(w->stream);
        kobj_unref(o);
        return 0;
    case SYS_WAVE_VOLUME:
        if (a[0] == 0) {
            snd_master_volume(a[1], a[2]);
            return 0;
        }
        if (!(o = wave_get(a[0], &w)))
            return E(ERROR_INVALID_HANDLE);
        snd_volume(w->stream, a[1], a[2]);
        kobj_unref(o);
        return 0;
    case SYS_OPL_WRITE:
        if (a[0] == 0xFFFFFFFFu)
            return opl_status();
        opl_write(a[0], a[1]);
        return 0;
    case SYS_MIDI_SHORT:
        midi_short(a[0]);
        return 0;
    case SYS_SOUND_INFO: {
        u32 ml, mr;
        snd_get_master(&ml, &mr);
        u32 out[6] = {
            (sound_present() ? SNDINFO_HARDWARE : 0) | SNDINFO_FM | SNDINFO_MIDI,
            snd_output_rate(),
            ml | (mr << 16),
            ((u32)sb16.ver_major << 8) | sb16.ver_minor,
            snd_output_frames(),
            snd_underruns(),
        };
        u32 words = a[1] >= 4 && a[1] <= 6 ? a[1] : 4;
        if (copy_to_user(a[0], out, words * 4) < 0)
            return E(ERROR_INVALID_PARAMETER);
        return 0;
    }
    }
    return E(ERROR_INVALID_FUNCTION);
}
