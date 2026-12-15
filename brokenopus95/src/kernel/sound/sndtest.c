/*
 * Opt-in sound self test, run at boot when C:\INFINITY\SNDTEST.CFG exists.
 * It plays a fixed sequence so a recording of the output can be checked
 * (tools/sndcheck.py): PCM through the kernel stream API, PCM through the
 * DOS-facing 22 kHz 8-bit mono path, an FM note on the AdLib register file,
 * a General MIDI phrase, then starts SNDTEST.EXE for the Win32 side.
 * Every step is logged with the output frame index at which it starts.
 */
#include "snd_int.h"
#include "fs.h"
#include "proc.h"

#define CFG_PATH "C:\\INFINITY\\SNDTEST.CFG"
#define APP_PATH "C:\\INFINITY\\SNDTEST.EXE"

static void mark(const char *what)
{
    klog(LOG_DRV, "sndtest: %s at frame %u (t=%u ms)", what, snd_output_frames(), (u32)ticks);
}

/* wait until everything written to the stream has been heard */
static u32 drain(int s, u32 limit_ms)
{
    u64 t0 = ticks;
    while (snd_queued(s) && ticks - t0 < limit_ms)
        thread_sleep(5);
    return (u32)(ticks - t0);
}

static void pcm_sine16(u32 freq, u32 ms)
{
    int s = snd_open(44100, 2, 16);
    if (s < 0) {
        klog(LOG_DRV, "sndtest: snd_open(44100, 2, 16) FAILED");
        return;
    }
    u32 frames = 44100 * ms / 1000;
    u32 inc = (u32)(((u64)freq << 32) / 44100), ph = 0;
    s16 buf[512 * 2];
    mark("pcm16 440Hz start");
    u64 t0 = ticks;
    for (u32 done = 0; done < frames;) {
        u32 n = MIN(512u, frames - done);
        for (u32 i = 0; i < n; i++) {
            s16 v = snd_sine[ph >> 22] / 2;         /* -6 dBFS */
            buf[i * 2] = buf[i * 2 + 1] = v;
            ph += inc;
        }
        int w = snd_write(s, buf, n * 4, true);
        if (w != (int)(n * 4))
            klog(LOG_DRV, "sndtest: short blocking write %d of %u", w, n * 4);
        done += n;
    }
    u32 wrote_ms = (u32)(ticks - t0);
    u32 drain_ms = drain(s, 3000);
    klog(LOG_DRV, "sndtest: pcm16 wrote %u frames in %u ms, drained after %u ms more, played %u bytes", frames,
         wrote_ms, drain_ms, (u32)snd_played(s));
    snd_close(s);
}

/* the way a DOS machine's virtual Sound Blaster feeds us: never blocking */
static void pcm_dos8(u32 freq, u32 ms)
{
    int s = snd_open(22050, 1, 8);
    if (s < 0) {
        klog(LOG_DRV, "sndtest: snd_open(22050, 1, 8) FAILED");
        return;
    }
    u32 total = 22050 * ms / 1000;
    u32 inc = (u32)(((u64)freq << 32) / 22050), ph = 0;
    u8 buf[1024];
    u32 done = 0, calls = 0, partial = 0;
    mark("dos8 550Hz start");
    while (done < total) {
        u32 room = snd_free(s);
        u32 n = MIN(MIN(room, (u32)sizeof buf), total - done);
        if (!n) {
            thread_sleep(5);
            continue;
        }
        for (u32 i = 0; i < n; i++) {
            buf[i] = (u8)(128 + (snd_sine[(ph + i * inc) >> 22] >> 9));
        }
        int w = snd_write(s, buf, n, false);
        calls++;
        if (w < (int)n)
            partial++;
        if (w > 0) {
            ph += inc * (u32)w;
            done += (u32)w;
        }
    }
    u32 drain_ms = drain(s, 3000);
    klog(LOG_DRV, "sndtest: dos8 wrote %u bytes in %u non-blocking calls (%u partial), drained in %u ms", done,
         calls, partial, drain_ms);
    snd_close(s);
}

static void adlib_detect(void)
{
    /* the classic AdLib detection sequence */
    opl_write(0x04, 0x60);
    opl_write(0x04, 0x80);
    u8 s1 = opl_status();
    opl_write(0x02, 0xFF);
    opl_write(0x04, 0x21);
    udelay(100);
    u8 s2 = opl_status();
    opl_write(0x04, 0x60);
    opl_write(0x04, 0x80);
    u8 s3 = opl_status();
    bool ok = (s1 & 0xE0) == 0 && (s2 & 0xE0) == 0xC0 && (s3 & 0xE0) == 0;
    klog(LOG_DRV, "sndtest: AdLib detection status %02x -> %02x -> %02x: %s", s1, s2, s3, ok ? "ok" : "FAILED");
    /* timer 2 (320 us units) with timer 1 masked */
    opl_write(0x03, 0xFE);
    opl_write(0x04, 0x42);
    udelay(200);
    u8 t2a = opl_status();
    udelay(600);
    u8 t2b = opl_status();
    opl_write(0x04, 0x60);
    opl_write(0x04, 0x80);
    klog(LOG_DRV, "sndtest: timer 2 (640 us) status after 200 us %02x, after 800 us %02x: %s", t2a, t2b,
         ((t2a & 0xE0) == 0 && (t2b & 0xE0) == 0xA0) ? "ok" : "FAILED");
}

static void opl_note(u32 freq, u32 ms)
{
    opl_reset();
    opl_write(0x01, 0x20);
    /* channel 0: silent modulator, carrier a plain sine that sustains */
    opl_write(0x20, 0x21);
    opl_write(0x40, 0x3F);
    opl_write(0x60, 0xF0);
    opl_write(0x80, 0x0F);
    opl_write(0xE0, 0x00);
    opl_write(0x23, 0x21);
    opl_write(0x43, 0x00);
    opl_write(0x63, 0xF0);
    opl_write(0x83, 0x0F);
    opl_write(0xE3, 0x00);
    opl_write(0xC0, 0x01);          /* additive, so only the carrier is heard */
    u32 block = 4;
    u32 fnum = (u32)(((u64)freq << (20 - block)) / 49716);
    mark("opl 660Hz start");
    opl_write(0xA0, fnum & 0xFF);
    opl_write(0xB0, 0x20 | (block << 2) | (fnum >> 8));
    thread_sleep(ms);
    opl_write(0xB0, (block << 2) | (fnum >> 8));
    klog(LOG_DRV, "sndtest: opl note fnum %u block %u (%u.%02u Hz requested %u)", fnum, block,
         (u32)(((u64)fnum * 49716 >> (20 - block))), (u32)((((u64)fnum * 49716 * 100) >> (20 - block)) % 100), freq);
}

static void midi_phrase(void)
{
    midi_short(0xFF);                       /* reset */
    midi_short(0x0079B0);                   /* reset controllers */
    midi_short(0x7F07B0);                   /* volume 127 */
    midi_short(0x0049C0);                   /* program 73: flute */
    static const u8 notes[4] = { 72, 76, 79, 84 };
    for (int i = 0; i < 4; i++) {
        char what[48];
        snprintf(what, sizeof what, "midi note %u start", notes[i]);
        mark(what);
        midi_short(0x90 | (notes[i] << 8) | (110 << 16));
        thread_sleep(i == 3 ? 600 : 400);
        midi_short(0x80 | (notes[i] << 8));
        thread_sleep(100);
    }
    thread_sleep(300);
    /* a piano chord with the sustain pedal, then a drum bar */
    midi_short(0x0000C1);
    midi_short(0x7F07B1);
    mark("midi chord start");
    midi_short(0x7F40B1);
    midi_short(0x643C91);
    midi_short(0x644091);
    midi_short(0x644391);
    thread_sleep(200);
    midi_short(0x003C81);
    midi_short(0x004081);
    midi_short(0x004381);
    thread_sleep(800);
    midi_short(0x0040B1);                   /* pedal up: the chord releases */
    thread_sleep(500);
    mark("midi drums start");
    for (int beat = 0; beat < 8; beat++) {
        if (!(beat & 3))
            midi_short(0x7F2499);           /* kick */
        if ((beat & 3) == 2)
            midi_short(0x7F2699);           /* snare */
        midi_short(0x642A99);               /* closed hat */
        thread_sleep(125);
    }
    thread_sleep(400);
    midi_short(0x007BB0);
}

static void sndtest_thread(void *arg)
{
    (void)arg;
    thread_sleep(1500);
    klog(LOG_DRV, "sndtest: begin (hardware %s, output rate %u)", sound_present() ? "present" : "absent",
         snd_output_rate());
    pcm_sine16(440, 1000);
    thread_sleep(500);
    pcm_dos8(550, 1000);
    thread_sleep(500);
    adlib_detect();
    opl_note(660, 1000);
    thread_sleep(500);
    midi_phrase();
    mark("kernel part done");
    klog(LOG_DRV, "sndtest: kernel part done, %u output underruns", snd_underruns());
    struct vfs_stat st;
    if (vfs_stat(APP_PATH, &st) == 0) {
        struct process *p;
        u32 tid;
        int r = pe_load_process(APP_PATH, NULL, 0, &p, &tid);
        if (r < 0)
            klog(LOG_DRV, "sndtest: cannot start %s: %d", APP_PATH, r);
    }
}

void sound_selftest_start(void)
{
    struct vfs_stat st;
    if (vfs_stat(CFG_PATH, &st) != 0)
        return;
    thread_create_kernel("sound test", sndtest_thread, NULL, 16);
}
