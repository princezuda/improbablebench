/* SOUND, BEEP and the PLAY music macro language. Tones are handed to the
 * platform as (frequency, milliseconds) pairs; frequency 0 is a rest. */
#include "qb.h"
#include "vmint.h"

static void wait_queue(VM *vm, double leave_ms)
{
    int guard = 0;
    while (plat_sound_queued_ms() > leave_ms + 0.5) {
        double ms = plat_sound_queued_ms() - leave_ms;
        plat_sleep(ms > 50 ? 0.05 : ms / 1000.0);
        if (plat_break_requested() || vm->break_req)
            break;
        if (++guard > 100000)
            break;
    }
}

void snd_beep(VM *vm)
{
    plat_tone(800, 250);
    if (!vm->soundbg)
        wait_queue(vm, 0);
}

void snd_sound(VM *vm, double freq, double ticks)
{
    if (ticks < 0 || ticks > 65535 || (freq != 0 && (freq < 37 || freq > 32767))) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    if (ticks == 0) {
        plat_sound_stop();
        return;
    }
    double ms = ticks * (1000.0 / 18.2);
    /* like the original: a new SOUND waits for the previous one to finish */
    wait_queue(vm, 0);
    plat_tone(freq, ms);
}

static double note_freq(int n)
{
    /* n = 1 is C in octave 0; octave 3 begins with middle C, A = 440 Hz */
    double e = (n - 46) / 12.0;
    int err;
    return 440.0 * qb_pow(2.0, e, &err);
}

typedef struct { const char *s; int n, i; } PSrc;

static void psp(PSrc *p)
{
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == ';' || p->s[p->i] == '\t'))
        p->i++;
}

static int pnum(VM *vm, PSrc *p, int *v)
{
    psp(p);
    if (p->i < p->n && p->s[p->i] == '=') {
        p->i++;
        if (p->i + 1 < p->n && p->s[p->i] == 3) {
            int k = (unsigned char)p->s[p->i + 1];
            p->i += 2;
            if (k < vm->vref_n) {
                Val t;
                load_val(&t, vm->vref[k].p, vm->vref[k].t, 0);
                *v = (int)val_num(&t);
                val_free(&t);
                return 1;
            }
        }
        return 0;
    }
    int any = 0, r = 0;
    while (p->i < p->n && qb_isdigit(p->s[p->i])) {
        r = r * 10 + (p->s[p->i] - '0');
        if (r > 100000)
            r = 100000;
        p->i++;
        any = 1;
    }
    if (any)
        *v = r;
    return any;
}

static int dots(PSrc *p)
{
    int d = 0;
    while (p->i < p->n && p->s[p->i] == '.') {
        d++;
        p->i++;
    }
    return d;
}

static void tone(VM *vm, int note, double lenfrac, int ndots, int execute)
{
    double whole = 240.0 / vm->play_tempo;      /* seconds per whole note */
    double dur = whole * lenfrac;
    double m = 1, add = 0.5;
    for (int i = 0; i < ndots; i++) {
        m += add;
        add /= 2;
    }
    dur *= m;
    double ms = dur * 1000.0;
    if (!execute)
        return;
    if (note <= 0) {
        plat_tone(0, ms);
        return;
    }
    double on = vm->play_mode == 0 ? ms : vm->play_mode == 2 ? ms * 0.75 : ms * 0.875;
    plat_tone(note_freq(note), on);
    if (ms - on > 0.01)
        plat_tone(0, ms - on);
}

int snd_parse_play(VM *vm, const char *s, int n, int execute)
{
    PSrc p = { s, n, 0 };
    static const int base[7] = { 9, 11, 0, 2, 4, 5, 7 };   /* A..G semitones from C */
    int notes = 0;
    while (p.i < p.n) {
        psp(&p);
        if (p.i >= p.n)
            break;
        int c = qb_toupper((unsigned char)p.s[p.i++]);
        int v;
        if (c >= 'A' && c <= 'G') {
            int semi = base[c - 'A'];
            psp(&p);
            if (p.i < p.n && (p.s[p.i] == '#' || p.s[p.i] == '+')) {
                semi++;
                p.i++;
            } else if (p.i < p.n && p.s[p.i] == '-') {
                semi--;
                p.i++;
            }
            int len = vm->play_len;
            if (pnum(vm, &p, &v)) {
                if (v < 1 || v > 64) {
                    vm_raise(vm, E_ILLFUNC);
                    return notes;
                }
                len = v;
            }
            int nd = dots(&p);
            int note = vm->play_octave * 12 + semi + 1;
            if (note < 1)
                note = 1;
            if (note > 84)
                note = 84;
            tone(vm, note, 1.0 / len, nd, execute);
            notes++;
            continue;
        }
        switch (c) {
        case 'O':
            if (!pnum(vm, &p, &v) || v < 0 || v > 6) {
                vm_raise(vm, E_ILLFUNC);
                return notes;
            }
            vm->play_octave = v;
            break;
        case '<':
            if (vm->play_octave > 0)
                vm->play_octave--;
            break;
        case '>':
            if (vm->play_octave < 6)
                vm->play_octave++;
            break;
        case 'L':
            if (!pnum(vm, &p, &v) || v < 1 || v > 64) {
                vm_raise(vm, E_ILLFUNC);
                return notes;
            }
            vm->play_len = v;
            break;
        case 'T':
            if (!pnum(vm, &p, &v) || v < 32 || v > 255) {
                vm_raise(vm, E_ILLFUNC);
                return notes;
            }
            vm->play_tempo = v;
            break;
        case 'N': {
            if (!pnum(vm, &p, &v) || v < 0 || v > 84) {
                vm_raise(vm, E_ILLFUNC);
                return notes;
            }
            int nd = dots(&p);
            tone(vm, v, 1.0 / vm->play_len, nd, execute);
            notes++;
            break;
        }
        case 'P': {
            if (!pnum(vm, &p, &v) || v < 1 || v > 64) {
                vm_raise(vm, E_ILLFUNC);
                return notes;
            }
            int nd = dots(&p);
            tone(vm, 0, 1.0 / v, nd, execute);
            break;
        }
        case 'M': {
            psp(&p);
            int m = p.i < p.n ? qb_toupper((unsigned char)p.s[p.i++]) : 0;
            switch (m) {
            case 'N': vm->play_mode = 1; break;
            case 'L': vm->play_mode = 0; break;
            case 'S': vm->play_mode = 2; break;
            case 'F': vm->soundbg = 0; break;
            case 'B': vm->soundbg = 1; break;
            default: vm_raise(vm, E_ILLFUNC); return notes;
            }
            break;
        }
        case 'X': {
            psp(&p);
            if (p.i + 1 < p.n && p.s[p.i] == 3) {
                int k = (unsigned char)p.s[p.i + 1];
                p.i += 2;
                if (k < vm->vref_n) {
                    Val t;
                    load_val(&t, vm->vref[k].p, vm->vref[k].t, 0);
                    if (t.t == T_STR) {
                        notes += snd_parse_play(vm, qs_ptr(t.s), qs_len(t.s), execute);
                        val_free(&t);
                        break;
                    }
                    val_free(&t);
                }
            }
            vm_raise(vm, E_ILLFUNC);
            return notes;
        }
        default:
            vm_raise(vm, E_ILLFUNC);
            return notes;
        }
    }
    return notes;
}

void snd_play(VM *vm, const char *s, int n)
{
    if (vm->soundbg) {
        /* background: keep at most 32 notes queued */
        while (plat_sound_queued_notes() > 32) {
            plat_sleep(0.02);
            if (plat_break_requested() || vm->break_req)
                return;
        }
    }
    snd_parse_play(vm, s, n, 1);
    if (!vm->soundbg)
        wait_queue(vm, 0);
}
