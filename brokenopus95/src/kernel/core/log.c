/*
 * Logging is always on. Every message goes to COM1 immediately and into an
 * in-memory ring per channel; a flusher thread appends new text to the log
 * files in C:\INFINITY\LOGS every second, so a crash loses at most a second.
 *
 *   SYSTEM.LOG  every channel, interleaved
 *   FAULT.LOG   exceptions, crash dumps, driver faults, recoveries
 *   DOS.LOG     the DOS virtual machines: programs run, int 21h calls, exits
 *   NET.LOG     network stack
 *   APP.LOG     OutputDebugString and application events
 *   DRIVER.LOG  device drivers and enumeration
 */
#include "kernel.h"
#include "fs.h"
#include "display.h"

#define COM1 0x3F8
#define RING_ALL (256 * 1024)
#define RING_CH  (64 * 1024)

static const char *chan_names[LOG_NCHAN] = { "SYS", "FAULT", "DOS", "NET", "APP", "DRV" };
static const char *chan_files[LOG_NCHAN] = {
    "C:\\INFINITY\\LOGS\\SYSTEM.LOG", "C:\\INFINITY\\LOGS\\FAULT.LOG", "C:\\INFINITY\\LOGS\\DOS.LOG",
    "C:\\INFINITY\\LOGS\\NET.LOG",    "C:\\INFINITY\\LOGS\\APP.LOG",   "C:\\INFINITY\\LOGS\\DRIVER.LOG",
};

struct ring {
    char *buf;
    u32 size;
    u64 head;       /* total bytes ever written */
    u64 flushed;    /* bytes written to disk */
};

static char ring_all_buf[RING_ALL];
static char ring_ch_buf[LOG_NCHAN][RING_CH];
static struct ring rings[LOG_NCHAN + 1];
static bool serial_ok;
volatile int log_screen_echo;
static bool flusher_running;
static struct kmutex_simple flush_lock;

static void serial_init(void)
{
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x01);
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x03);
    serial_ok = true;
}

void serial_putc(char c)
{
    if (!serial_ok)
        return;
    for (int i = 0; i < 100000 && !(inb(COM1 + 5) & 0x20); i++)
        ;
    outb(COM1, (u8)c);
}

void serial_puts(const char *s)
{
    while (*s) {
        if (*s == '\n')
            serial_putc('\r');
        serial_putc(*s++);
    }
}

void log_init_early(void)
{
    serial_init();
    rings[0].buf = ring_all_buf;
    rings[0].size = RING_ALL;
    for (int i = 0; i < LOG_NCHAN; i++) {
        rings[i + 1].buf = ring_ch_buf[i];
        rings[i + 1].size = RING_CH;
    }
    kmutex_init(&flush_lock, "logflush");
}

static void ring_put(struct ring *r, const char *s, u32 n)
{
    for (u32 i = 0; i < n; i++) {
        r->buf[r->head % r->size] = s[i];
        r->head++;
    }
}

void log_raw(int chan, const char *s)
{
    u32 f = irq_save();
    u32 n = strlen(s);
    ring_put(&rings[0], s, n);
    if (chan >= 0 && chan < LOG_NCHAN)
        ring_put(&rings[chan + 1], s, n);
    serial_puts(s);
    irq_restore(f);
    if (log_screen_echo)
        fbcon_puts(s);
}

void kvlog(int chan, const char *fmt, va_list ap)
{
    char line[512];
    u64 ms = ticks;
    u32 sec = (u32)udiv64(ms, 1000, NULL);
    u32 msr = (u32)(ms - (u64)sec * 1000);
    int p = snprintf(line, sizeof line, "[%5u.%03u] %-5s ", sec, msr,
                     (chan >= 0 && chan < LOG_NCHAN) ? chan_names[chan] : "?");
    vsnprintf(line + p, sizeof line - p - 2, fmt, ap);
    size_t l = strlen(line);
    if (l == 0 || line[l - 1] != '\n') {
        line[l++] = '\n';
        line[l] = 0;
    }
    log_raw(chan, line);
}

void klog(int chan, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kvlog(chan, fmt, ap);
    va_end(ap);
}

size_t log_snapshot(int chan, char *buf, size_t n)
{
    if (!n)
        return 0;
    if (chan >= LOG_NCHAN)
        chan = -1;
    struct ring *r = &rings[chan < 0 ? 0 : chan + 1];
    u32 f = irq_save();
    u64 avail = r->head < r->size ? r->head : r->size;
    if (avail > n - 1)
        avail = n - 1;
    u64 start = r->head - avail;
    for (u64 i = 0; i < avail; i++)
        buf[i] = r->buf[(start + i) % r->size];
    buf[avail] = 0;
    irq_restore(f);
    return (size_t)avail;
}

/* A log file that passes LOG_FILE_MAX while the system runs is moved to
 * NAME.OLD (replacing the previous one) and a fresh file is started, so a
 * week of uptime, or a program that crashes in a loop, cannot fill the disk */
#define LOG_FILE_MAX (2u * 1024 * 1024)
static u32 file_bytes[LOG_NCHAN + 1];
static bool file_size_known[LOG_NCHAN + 1];

static void rotate_if_big(int idx, const char *path)
{
    if (!file_size_known[idx]) {
        struct vfs_stat st;
        file_bytes[idx] = vfs_stat(path, &st) == 0 ? st.size : 0;
        file_size_known[idx] = true;
    }
    if (file_bytes[idx] < LOG_FILE_MAX)
        return;
    char old[64];
    strlcpy(old, path, sizeof old);
    char *dot = strrchr(old, '.');
    if (dot)
        strcpy(dot, ".OLD");
    vfs_unlink(old);
    vfs_rename(path, old);
    file_bytes[idx] = 0;
    static const char note[] = "===== log continued: the previous part is in the .OLD file =====\n";
    vfs_append(path, note, sizeof note - 1);
}

static void flush_ring(int idx, const char *path)
{
    struct ring *r = &rings[idx];
    rotate_if_big(idx, path);
    static char tmp[16384];
    for (;;) {
        u32 f = irq_save();
        if (r->head - r->flushed > r->size) {
            /* overran: skip what was lost */
            r->flushed = r->head - r->size;
        }
        u64 avail = r->head - r->flushed;
        if (avail > sizeof tmp)
            avail = sizeof tmp;
        for (u64 i = 0; i < avail; i++)
            tmp[i] = r->buf[(r->flushed + i) % r->size];
        irq_restore(f);
        if (!avail)
            return;
        if (vfs_append(path, tmp, (u32)avail) < 0)
            return;
        f = irq_save();
        r->flushed += avail;
        irq_restore(f);
        file_bytes[idx] += (u32)avail;
    }
}

void log_flush_now(void)
{
    if (!vfs_ready())
        return;
    kmutex_lock(&flush_lock);
    flush_ring(0, chan_files[0]);
    for (int i = 1; i < LOG_NCHAN; i++)
        flush_ring(i + 1, chan_files[i]);
    kmutex_unlock(&flush_lock);
}

static void flusher(void *arg)
{
    (void)arg;
    for (;;) {
        thread_sleep(1000);
        log_flush_now();
    }
}

void log_start_flusher(void)
{
    if (flusher_running)
        return;
    flusher_running = true;
    /* start a fresh session marker in every file */
    vfs_mkdir("C:\\INFINITY");
    vfs_mkdir("C:\\INFINITY\\LOGS");
    for (int i = 0; i < LOG_NCHAN; i++) {
        char hdr[128];
        struct datetime dt;
        rtc_now(&dt);
        snprintf(hdr, sizeof hdr, "\n===== %s %s session %04u-%02u-%02u %02u:%02u:%02u =====\n",
                 OS_NAME, chan_names[i], dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
        /* trim files that grew past 1 MB so the disk never fills */
        struct vfs_stat st;
        if (vfs_stat(chan_files[i], &st) == 0 && st.size > 1024 * 1024) {
            char old[64];
            strlcpy(old, chan_files[i], sizeof old);
            char *dot = strrchr(old, '.');
            if (dot)
                strcpy(dot, ".OLD");
            vfs_unlink(old);
            vfs_rename(chan_files[i], old);
        }
        vfs_append(chan_files[i], hdr, strlen(hdr));
    }
    thread_create_kernel("logflush", flusher, NULL, 14);
}
