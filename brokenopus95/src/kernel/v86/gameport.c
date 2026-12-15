/*
 * The game port at 201h, and the BIOS joystick service (INT 15h AH=84h).
 *
 * Real hardware: writing any value to 201h fires four 558 one-shots; each
 * output (bits 0-3) stays high for 24.2 us + 11 ns per ohm of its
 * potentiometer, 0..100 kOhm, so a program times how long each bit stays
 * set. Bits 4-7 are the buttons, low while pressed. Nothing connected: the
 * button bits read 1 and each timer bit drops as a centred stick's would
 * (574 us), a few hundred reads. On a real card an open axis never drops,
 * and the games written for one disagree about it: ZZT waits for every bit
 * with no limit and hangs, while Wolfenstein takes an axis that drops at
 * once for a stick held in a corner and the menu runs away. A centred,
 * idle stick satisfies both: programs that look for one find it and see
 * no movement.
 *
 * Here the time comes from the VM clock (the host TSC scaled to the PIT's
 * 1.193182 MHz, stopped while the VM is paused), so a program counting
 * loop iterations and one reading the PIT both get consistent results.
 * Axis values 0..65535 map onto 24..1124 us, sampled when the port is
 * written, as the RC circuits do.
 *
 * Joystick A is the first connected controller (X, Y, buttons 1 and 2).
 * Joystick B is the second one if there is one; otherwise A's rudder and
 * throttle take B's X and Y timers and A's buttons 3 and 4 take B's buttons,
 * which is how four-button flight sticks with a throttle wire the port.
 */
#include "vm.h"
#include "joystick.h"

struct gp_now {
    bool have[4];                   /* timer bit wired to an axis */
    u32 val[4];                     /* that axis, 0..65535 */
    u8 buttons;                     /* bits 4-7, 1 = pressed */
};

static void sample(struct gp_now *g)
{
    memset(g, 0, sizeof *g);
    struct inf_joystate a, b;
    struct inf_joyinfo ia, ib;
    int sa = joy_nth_connected(0), sb = joy_nth_connected(1);
    bool ha = sa >= 0 && joy_get_state(sa, &a) && joy_get_info(sa, &ia);
    bool hb = sb >= 0 && joy_get_state(sb, &b) && joy_get_info(sb, &ib);
    if (ha) {
        if (ia.axes & JOYA_X) {
            g->have[0] = true;
            g->val[0] = a.axes[JOY_AXIS_X];
        }
        if (ia.axes & JOYA_Y) {
            g->have[1] = true;
            g->val[1] = a.axes[JOY_AXIS_Y];
        }
        g->buttons |= (a.buttons & 3) << 4;
    }
    if (hb) {
        if (ib.axes & JOYA_X) {
            g->have[2] = true;
            g->val[2] = b.axes[JOY_AXIS_X];
        }
        if (ib.axes & JOYA_Y) {
            g->have[3] = true;
            g->val[3] = b.axes[JOY_AXIS_Y];
        }
        g->buttons |= (b.buttons & 3) << 6;
    } else if (ha) {
        if (ia.axes & JOYA_R) {
            g->have[2] = true;
            g->val[2] = a.axes[JOY_AXIS_R];
        }
        if (ia.axes & JOYA_Z) {
            g->have[3] = true;
            g->val[3] = a.axes[JOY_AXIS_Z];
        }
        g->buttons |= ((a.buttons >> 2) & 3) << 6;
    }
}

void gameport_write(struct vm *vm)
{
    struct gp_now g;
    sample(&g);
    for (int i = 0; i < 4; i++) {
        if (!g.have[i]) {
            vm->joy_dur[i] = (u32)us_to_pit(24 + 1100 / 2);     /* nothing connected: centred */
            continue;
        }
        u32 us = 24 + g.val[i] * 1100 / 65535;
        u64 t = us_to_pit(us);
        vm->joy_dur[i] = t ? (u32)t : 1;
    }
    vm->joy_fire_time = vm_now(vm);
    vm->joy_fired = true;
}

u8 gameport_read(struct vm *vm)
{
    struct gp_now g;
    sample(&g);
    u8 v = (u8)(~g.buttons & 0xF0);
    if (vm->joy_fired) {
        u64 dt = vm_now(vm) - vm->joy_fire_time;
        for (int i = 0; i < 4; i++)
            if (dt < vm->joy_dur[i])
                v |= 1 << i;
    }
    return v;
}

/* INT 15h AH=84h: which 0 -> the switch bits as the port reads them (bits
 * 7-4, low = pressed); which 1 -> four resistive readings, 0..255 (0: not
 * connected), in out[0..3] = A(x), A(y), B(x), B(y) */
void gameport_bios(struct vm *vm, int which, u16 *out)
{
    struct gp_now g;
    sample(&g);
    if (which == 0) {
        out[0] = (u8)(~g.buttons & 0xF0);
        return;
    }
    for (int i = 0; i < 4; i++)
        out[i] = g.have[i] ? (u16)(g.val[i] * 255 / 65535) : 0;
}
