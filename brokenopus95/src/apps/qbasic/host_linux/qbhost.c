/* Headless test harness for the Infinity BASIC core (Linux, host gcc).
 *
 *   qbhost [options] prog.bas
 *     --keys "text{ENTER}{WAIT 0.5}{UP}"   scripted keyboard (virtual time)
 *     --max-stmts N     stop after about N statements (games)
 *     --text            dump the text screen at the end
 *     --ppm FILE        render the visible screen to a PPM image
 *     --notes           print every tone queued by SOUND/PLAY/BEEP
 *     --transcript      print everything PRINTed to the screen (default on)
 *     --quiet           no transcript
 *     --make OUT --stub STUB   compile and write STUB + image + trailer to OUT
 *     --run-exe FILE    run the program embedded in FILE (as QBRUN does)
 *     --check-line TEXT syntax-check one line and print the capitalised form
 *
 * Time is virtual: TIMER advances as the program polls it, so runs are
 * deterministic. The last line of output is a status line starting "@@".
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include "../core/qb.h"
#include "../core/vmint.h"
#include "../core/qbexe.h"
#include "../core/ide.h"

/* ------------------------------------------------------------ memory */
void *qb_alloc(size_t n) { return calloc(1, n ? n : 1); }
void *qb_realloc(void *p, size_t n) { return realloc(p, n ? n : 1); }
void qb_free(void *p) { free(p); }

/* ------------------------------------------------------------ time */
static double vclock = 36000.0;     /* 10:00:00 */
static long long stmt_budget = 200000000, stmt_count;   /* safety net for runaway tests */
static int want_notes;

double plat_timer(void)
{
    vclock += 0.00002;
    return vclock;
}
void plat_date(int *y, int *m, int *d) { *y = 2026, *m = 9, *d = 24; }
void plat_time(int *h, int *m, int *s)
{
    int t = (int)vclock;
    *h = (t / 3600) % 24, *m = (t / 60) % 60, *s = t % 60;
}
void plat_set_date(int y, int m, int d) {}
void plat_set_time(int h, int m, int s) {}

/* ------------------------------------------------------------ keys */
typedef struct { double t; int key, mods; } KeyEv;
static KeyEv keys[4096];
static int nkeys, keypos, last_scan;

static void parse_keys(const char *s)
{
    double t = vclock;
    while (*s && nkeys < 4096) {
        if (*s == '{') {
            const char *e = strchr(s, '}');
            if (!e)
                break;
            char name[32];
            int n = (int)(e - s - 1);
            if (n > 31)
                n = 31;
            memcpy(name, s + 1, n);
            name[n] = 0;
            s = e + 1;
            int k = 0, mods = 0;
            if (!strncmp(name, "S-", 2) && strlen(name) > 2) {
                mods = 1;
                memmove(name, name + 2, strlen(name) - 1);
            }
            if (!strcmp(name, "ALT")) {
                keys[nkeys].t = t;
                keys[nkeys].key = IDE_KEY_ALT;
                keys[nkeys].mods = 0;
                nkeys++;
                continue;
            }
            if (!strncmp(name, "WAIT ", 5)) {
                t += atof(name + 5);
                continue;
            }
            if (!strcmp(name, "ENTER")) k = 13;
            else if (!strcmp(name, "ESC")) k = 27;
            else if (!strcmp(name, "BS")) k = 8;
            else if (!strcmp(name, "TAB")) k = 9;
            else if (!strcmp(name, "SPACE")) k = ' ';
            else if (!strcmp(name, "UP")) k = KEY_EXT(72);
            else if (!strcmp(name, "DOWN")) k = KEY_EXT(80);
            else if (!strcmp(name, "LEFT")) k = KEY_EXT(75);
            else if (!strcmp(name, "RIGHT")) k = KEY_EXT(77);
            else if (!strcmp(name, "HOME")) k = KEY_EXT(71);
            else if (!strcmp(name, "END")) k = KEY_EXT(79);
            else if (!strcmp(name, "PGUP")) k = KEY_EXT(73);
            else if (!strcmp(name, "PGDN")) k = KEY_EXT(81);
            else if (!strcmp(name, "INS")) k = KEY_EXT(82);
            else if (!strcmp(name, "DEL")) k = KEY_EXT(83);
            else if (name[0] == 'F' && atoi(name + 1) >= 1 && atoi(name + 1) <= 10) k = KEY_EXT(58 + atoi(name + 1));
            else if (name[0] == 'C' && name[1] == '-') k = name[2] & 31;
            else if (name[0] == 'A' && name[1] == '-') {
                /* Alt+letter arrives as the letter's scan code */
                static const char *const rows[] = { "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" };
                static const int first[] = { 16, 30, 44 };
                for (int r = 0; r < 3 && !k; r++) {
                    const char *p = strchr(rows[r], qb_toupper((unsigned char)name[2]));
                    if (p && name[2])
                        k = KEY_EXT(first[r] + (int)(p - rows[r]));
                }
            }
            if (k) {
                keys[nkeys].t = t;
                keys[nkeys].key = k;
                keys[nkeys].mods = mods;
                nkeys++;
            }
            continue;
        }
        keys[nkeys].t = t;
        keys[nkeys].mods = 0;
        keys[nkeys].key = (unsigned char)*s++;
        nkeys++;
    }
}

int plat_key_poll(void)
{
    vclock += 0.0005;
    if (keypos < nkeys && keys[keypos].t <= vclock) {
        int k = keys[keypos++].key;
        last_scan = k >= 0x100 ? k & 0xFF : 0x1C;
        return k;
    }
    return -1;
}

int plat_key_peek(void)
{
    if (keypos < nkeys && keys[keypos].t <= vclock)
        return keys[keypos].key;
    return -1;
}

static int waiting_for_input;
int plat_key_wait(void)
{
    if (keypos >= nkeys) {
        waiting_for_input = 1;
        return KEY_BREAK;
    }
    if (keys[keypos].t > vclock)
        vclock = keys[keypos].t;
    int k = keys[keypos++].key;
    last_scan = k >= 0x100 ? k & 0xFF : 0x1C;
    return k;
}

int plat_shift_state(void) { return 0; }
int plat_last_scancode(void) { return last_scan; }

int plat_break_requested(void)
{
    stmt_count += 512;
    return stmt_budget >= 0 && stmt_count >= stmt_budget;
}

void plat_sleep(double s)
{
    if (s > 0)
        vclock += s;
}

void plat_sleep_key(double s)
{
    if (s < 0) {
        /* until a key: jump to the next scripted key, if any */
        if (keypos < nkeys) {
            if (keys[keypos].t > vclock)
                vclock = keys[keypos].t;
        } else
            waiting_for_input = 1;
        return;
    }
    double until = vclock + s;
    if (keypos < nkeys && keys[keypos].t < until)
        until = keys[keypos].t > vclock ? keys[keypos].t : vclock;
    vclock = until;
}

void plat_vsync(void) { vclock += 1.0 / 70.0; }

/* ------------------------------------------------------------ display */
void plat_screen_lock(void) {}
void plat_screen_unlock(void) {}
void plat_screen_mode_changed(int mode) {}

/* ------------------------------------------------------------ sound */
static double snd_end;
static int snd_notes;
void plat_tone(double f, double ms)
{
    if (snd_end < vclock)
        snd_end = vclock;
    snd_end += ms / 1000.0;
    snd_notes++;
    if (want_notes)
        printf("@note %.2f %.1f\n", f, ms);
}
double plat_sound_queued_ms(void) { return snd_end > vclock ? (snd_end - vclock) * 1000.0 : 0; }
int plat_sound_queued_notes(void) { return snd_end > vclock ? snd_notes : (snd_notes = 0); }
void plat_sound_stop(void) { snd_end = vclock; }

/* ------------------------------------------------------------ files */
static void fix_path(const char *in, char *out, int n)
{
    int k = 0;
    for (int i = 0; in[i] && k < n - 1; i++)
        out[k++] = in[i] == '\\' ? '/' : in[i];
    out[k] = 0;
}

void *plat_fopen(const char *name, int flags, int *err)
{
    char p[512];
    fix_path(name, p, sizeof p);
    const char *mode;
    if (flags & PF_CREATE)
        mode = (flags & PF_READ) ? "w+b" : "wb";
    else if (flags & PF_APPEND)
        mode = "ab";
    else if (flags & PF_WRITE)
        mode = "r+b";
    else
        mode = "rb";
    FILE *f = fopen(p, mode);
    if (!f && (flags & PF_APPEND))
        f = fopen(p, "wb");
    *err = f ? 0 : E_FILENOTFOUND;
    return f;
}
int plat_fread(void *h, void *b, int n) { return (int)fread(b, 1, n, h); }
int plat_fwrite(void *h, const void *b, int n) { int r = (int)fwrite(b, 1, n, h); fflush(h); return r; }
int plat_fseek(void *h, int64_t pos) { return fseeko(h, pos, SEEK_SET); }
int64_t plat_fsize(void *h)
{
    fflush(h);
    struct stat st;
    fstat(fileno(h), &st);
    return st.st_size;
}
void plat_fclose(void *h) { fclose(h); }
int plat_fexists(const char *n) { char p[512]; fix_path(n, p, sizeof p); return access(p, F_OK) == 0; }
int plat_remove(const char *n) { char p[512]; fix_path(n, p, sizeof p); return unlink(p) ? E_FILENOTFOUND : 0; }
int plat_rename(const char *a, const char *b)
{
    char p[512], q[512];
    fix_path(a, p, sizeof p);
    fix_path(b, q, sizeof q);
    if (access(q, F_OK) == 0)
        return E_FILEEXISTS;
    return rename(p, q) ? E_FILENOTFOUND : 0;
}
int plat_mkdir(const char *n) { char p[512]; fix_path(n, p, sizeof p); return mkdir(p, 0755) ? E_PATHACCESS : 0; }
int plat_rmdir(const char *n) { char p[512]; fix_path(n, p, sizeof p); return rmdir(p) ? E_PATHACCESS : 0; }
int plat_chdir(const char *n) { char p[512]; fix_path(n, p, sizeof p); return chdir(p) ? E_PATHNOTFOUND : 0; }
int plat_curdir(char *b, int n) { return getcwd(b, n) != 0; }

static int wild(const char *p, const char *s)
{
    if (!*p)
        return !*s;
    if (*p == '*')
        return wild(p + 1, s) || (*s && wild(p, s + 1));
    if (!*s)
        return 0;
    if (*p == '?' || qb_toupper((unsigned char)*p) == qb_toupper((unsigned char)*s))
        return wild(p + 1, s + 1);
    return 0;
}

int plat_list_dir(const char *pattern, PlatDirEnt *ents, int max)
{
    char p[512];
    fix_path(pattern, p, sizeof p);
    char dir[512] = ".";
    const char *pat = p;
    char *slash = strrchr(p, '/');
    if (slash) {
        memcpy(dir, p, slash - p);
        dir[slash - p] = 0;
        pat = slash + 1;
    }
    if (!strcmp(pat, "*.*"))
        pat = "*";
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        if (e->d_name[0] == '.' || !wild(pat, e->d_name))
            continue;
        qb_strlcpy(ents[n].name, e->d_name, sizeof ents[n].name);
        ents[n].isdir = e->d_type == DT_DIR;
        ents[n].size = 0;
        n++;
    }
    closedir(d);
    return n;
}

static const char *stub_path;
static char *read_file(const char *name, int *len);
int plat_make_exe(struct Prog *p, const char *src, const char *out, char *msg, int msglen)
{
    int sl;
    char *sb = stub_path ? read_file(stub_path, &sl) : 0;
    if (!sb) {
        qb_strlcpy(msg, "runtime stub not found", msglen);
        return 0;
    }
    char name[256];
    if (out && *out)
        fix_path(out, name, sizeof name);
    else
        qb_strlcpy(name, "OUT.EXE", sizeof name);
    uint8_t *img;
    int n;
    qbexe_build((uint8_t *)sb, sl, p, &img, &n);
    free(sb);
    FILE *f = fopen(name, "wb");
    if (!f) {
        qb_strlcpy(msg, name, msglen);
        free(img);
        return 0;
    }
    fwrite(img, 1, n, f);
    fclose(f);
    chmod(name, 0755);
    free(img);
    qb_strlcpy(msg, name, msglen);
    return 1;
}

int plat_shell(const char *cmd) { printf("@shell %s\n", cmd); return 0; }
static const char *cmdline = "";
const char *plat_command_line(void) { return cmdline; }
const char *plat_getenv(const char *n) { return getenv(n); }
const char *plat_getenv_index(int n) { extern char **environ; for (int i = 0; environ[i]; i++) if (i + 1 == n) return environ[i]; return 0; }
int plat_setenv(const char *a) { return putenv(strdup(a)) == 0; }
void plat_debug(const char *m) { fprintf(stderr, "%s\n", m); }
static char *clip;
int plat_clipboard_set(const char *t, int n) { free(clip); clip = qb_strndup(t, n); return 1; }
char *plat_clipboard_get(void) { return clip ? qb_strdup(clip) : 0; }

/* ------------------------------------------------------------ output */
static int transcript = 1;
static void echo(const char *s, int n)
{
    if (transcript)
        fwrite(s, 1, n, stdout);
}

static void dump_text(Screen *s)
{
    printf("@screen mode=%d %dx%d\n", s->mode, s->cols, s->rows);
    for (int r = 0; r < s->rows; r++) {
        char line[256];
        int n = s->cols;
        memcpy(line, s->chars[s->vpage] + r * s->cols, n);
        while (n > 0 && line[n - 1] == ' ')
            n--;
        line[n] = 0;
        printf("|%s\n", line);
    }
}

static void write_ppm(Screen *s, const char *file)
{
    uint32_t *px = malloc(sizeof(uint32_t) * 640 * 480);
    int w, h;
    scr_render(s, px, &w, &h, 1, 0);
    FILE *f = fopen(file, "wb");
    if (!f)
        return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        unsigned char c[3] = { (unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8), (unsigned char)px[i] };
        fwrite(c, 1, 3, f);
    }
    fclose(f);
    free(px);
}

static char *read_file(const char *name, int *len)
{
    if (!name)
        return 0;
    FILE *f = fopen(name, "rb");
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc(n + 1);
    if (fread(b, 1, n, f) != (size_t)n) {
        fclose(f);
        free(b);
        return 0;
    }
    b[n] = 0;
    fclose(f);
    *len = (int)n;
    return b;
}

static int run_prog(Prog *p, const char *ppm, int text)
{
    Screen *scr = scr_new();
    VM *vm = vm_new(p, scr);
    int st = vm_run(vm);
    int rc = 0;
    if (transcript)
        fflush(stdout);
    if (text)
        dump_text(scr);
    if (ppm)
        write_ppm(scr, ppm);
    switch (st) {
    case VM_END:
        printf("\n@@ END\n");
        break;
    case VM_ERROR:
        printf("\n@@ ERROR %d %s line %d\n", vm->errnum, vm->errmsg, vm->errline + 1);
        rc = 2;
        break;
    case VM_BREAK:
        printf("\n@@ %s\n", waiting_for_input ? "WAITING" : "STOPPED");
        break;
    case VM_STOPPED:
        printf("\n@@ STOP line %d\n", vm->pause_line + 1);
        break;
    default:
        printf("\n@@ STATUS %d\n", st);
    }
    vm_free(vm);
    scr_free(scr);
    return rc;
}

static void dump_ide(Ide *ide)
{
    ide_update(ide);
    printf("@ide state=%d cursor=%d:%d\n", ide->state, ide->cy + 1, ide->cx + 1);
    for (int r = 0; r < IDE_ROWS; r++) {
        char line[IDE_COLS + 1];
        for (int c = 0; c < IDE_COLS; c++) {
            int ch = ide->chars[r * IDE_COLS + c];
            line[c] = ch >= 32 && ch < 127 ? (char)ch : ch == 0xEC ? '8' : ch >= 176 && ch <= 223 ? '#' : '?';
        }
        int n = IDE_COLS;
        while (n > 0 && line[n - 1] == ' ')
            n--;
        line[n] = 0;
        printf("|%s\n", line);
    }
}

static int run_ide(const char *file, const char *ppm, int text)
{
    Screen *scr = scr_new();
    Ide *ide = ide_new(scr);
    if (file)
        ide_load(ide, file);
    int guard = 0;
    for (;;) {
        if (ide->run_pending) {
            VM *vm = ide_active_vm(ide);
            waiting_for_input = 0;
            int st = vm_run(vm);
            if (st == VM_BREAK && waiting_for_input) {
                printf("@@ program waiting for input\n");
                break;
            }
            ide_run_done(ide, st);
            continue;
        }
        if (ide->state == IDE_QUIT || keypos >= nkeys || ++guard > 100000)
            break;
        KeyEv *k = &keys[keypos++];
        if (k->t > vclock)
            vclock = k->t;
        ide_key(ide, k->key, k->mods);
    }
    if (text)
        dump_ide(ide);
    if (ppm) {
        uint32_t *px = malloc(sizeof(uint32_t) * 640 * 480);
        int w, h;
        ide_render(ide, px, &w, &h, 1);
        FILE *f = fopen(ppm, "wb");
        fprintf(f, "P6\n%d %d\n255\n", w, h);
        for (int i = 0; i < w * h; i++) {
            unsigned char c[3] = { (unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8), (unsigned char)px[i] };
            fwrite(c, 1, 3, f);
        }
        fclose(f);
        free(px);
    }
    printf("@@ IDE %s\n", ide->state == IDE_QUIT ? "QUIT" : "DONE");
    ide_free(ide);
    scr_free(scr);
    return 0;
}

int main(int argc, char **argv)
{
    int ide_mode = 0;
    const char *file = 0, *ppm = 0, *make = 0, *stub = 0, *runexe = 0, *checkline = 0;
    int text = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--keys") && i + 1 < argc)
            parse_keys(argv[++i]);
        else if (!strcmp(argv[i], "--max-stmts") && i + 1 < argc)
            stmt_budget = atoll(argv[++i]);
        else if (!strcmp(argv[i], "--text"))
            text = 1;
        else if (!strcmp(argv[i], "--ppm") && i + 1 < argc)
            ppm = argv[++i];
        else if (!strcmp(argv[i], "--notes"))
            want_notes = 1;
        else if (!strcmp(argv[i], "--quiet"))
            transcript = 0;
        else if (!strcmp(argv[i], "--transcript"))
            transcript = 1;
        else if (!strcmp(argv[i], "--make") && i + 1 < argc)
            make = argv[++i];
        else if (!strcmp(argv[i], "--stub") && i + 1 < argc)
            stub = stub_path = argv[++i];
        else if (!strcmp(argv[i], "--ide"))
            ide_mode = 1;
        else if (!strcmp(argv[i], "--run-exe") && i + 1 < argc)
            runexe = argv[++i];
        else if (!strcmp(argv[i], "--check-line") && i + 1 < argc)
            checkline = argv[++i];
        else if (!strcmp(argv[i], "--command") && i + 1 < argc)
            cmdline = argv[++i];
        else
            file = argv[i];
    }
    qb_echo = echo;
    if (checkline) {
        CompErr e;
        char out[512];
        lex_capitalize(checkline, (int)strlen(checkline), out, sizeof out);
        int ok = qb_check_line(checkline, (int)strlen(checkline), &e);
        printf("%s\n%s\n", out, ok ? "OK" : e.msg);
        return ok ? 0 : 1;
    }
    if (ide_mode)
        return run_ide(file, ppm, text);
    if (runexe) {
        int len;
        char *img = read_file(runexe, &len);
        if (!img) {
            printf("@@ cannot read %s\n", runexe);
            return 1;
        }
        Prog *p = qbexe_extract((uint8_t *)img, len);
        if (!p) {
            printf("@@ no embedded program\n");
            return 1;
        }
        return run_prog(p, ppm, text);
    }
    if (!file) {
        fprintf(stderr, "usage: qbhost [options] prog.bas\n");
        return 1;
    }
    int len;
    char *src = read_file(file, &len);
    if (!src) {
        printf("@@ cannot read %s\n", file);
        return 1;
    }
    CompErr err;
    Prog *p = qb_compile(src, len, &err);
    if (!p) {
        printf("@@ COMPILE ERROR line %d: %s\n", err.line + 1, err.msg);
        return 3;
    }
    if (make) {
        int sl;
        char *sb = stub ? read_file(stub, &sl) : 0;
        if (!sb) {
            printf("@@ no stub\n");
            return 1;
        }
        uint8_t *out;
        int outlen;
        qbexe_build((uint8_t *)sb, sl, p, &out, &outlen);
        FILE *f = fopen(make, "wb");
        fwrite(out, 1, outlen, f);
        fclose(f);
        chmod(make, 0755);
        printf("@@ MADE %s %d bytes\n", make, outlen);
        return 0;
    }
    return run_prog(p, ppm, text);
}
