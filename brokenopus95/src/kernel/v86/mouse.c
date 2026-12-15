/*
 * INT 33h mouse driver (Microsoft compatible, version 8.05 on a PS/2 port).
 *
 * The host feeds motion in mickeys (captured, relative) or as a position in
 * the frame it shows; the driver keeps the virtual screen coordinates DOS
 * programs expect (640 wide in 320-pixel modes, 8 units per text cell),
 * counts presses and releases, and calls the program's event handler from
 * interrupt level with the full register context saved around it. The
 * cursor is composited into the rendered frame rather than drawn into video
 * memory, so it never leaves droppings in the program's picture.
 */
#include "vm.h"

static const u16 arrow[32] = {
    0x3FFF, 0x1FFF, 0x0FFF, 0x07FF, 0x03FF, 0x01FF, 0x00FF, 0x007F,
    0x003F, 0x001F, 0x01FF, 0x10FF, 0x30FF, 0xF87F, 0xF87F, 0xFC3F,
    0x0000, 0x4000, 0x6000, 0x7000, 0x7800, 0x7C00, 0x7E00, 0x7F00,
    0x7F80, 0x7C00, 0x6C00, 0x4600, 0x0600, 0x0300, 0x0300, 0x0000,
};

static void vsize(struct vm *vm, int *w, int *h)
{
    struct vvga *g = &vm->vga;
    if (g->vbe) {
        *w = g->vbe_w;
        *h = g->vbe_h;
        return;
    }
    u8 mode = vm_rd8(vm, 0x449);
    u16 cols = vm_rd16(vm, 0x44A);
    u8 rows = vm_rd8(vm, 0x484) + 1;
    switch (mode) {
    case 0: case 1: case 2: case 3: case 7:
        *w = cols * 8;
        *h = rows * 8;
        return;
    case 4: case 5: case 6: case 9: case 0x0D: case 0x0E: case 0x13:
        *w = 640;
        *h = 200;
        return;
    case 0x0F: case 0x10:
        *w = 640;
        *h = 350;
        return;
    default:
        *w = 640;
        *h = 480;
        return;
    }
}

static void clampxy(struct vmouse *m)
{
    if (m->x < m->minx) m->x = m->minx;
    if (m->x > m->maxx) m->x = m->maxx;
    if (m->y < m->miny) m->y = m->miny;
    if (m->y > m->maxy) m->y = m->maxy;
}

static void reset(struct vm *vm)
{
    struct vmouse *m = &vm->mouse;
    int w, h;
    vsize(vm, &w, &h);
    bool used = m->reset_done;
    memset(m, 0, sizeof *m);
    m->reset_done = true;
    (void)used;
    m->shown = -1;
    m->minx = 0;
    m->maxx = w - 1;
    m->miny = 0;
    m->maxy = h - 1;
    m->x = w / 2;
    m->y = h / 2;
    m->ratio_x = 8;
    m->ratio_y = 16;
    m->dspeed = 64;
    m->hot_x = 0;
    m->hot_y = 0;
    memcpy(m->gmask, arrow, sizeof arrow);
    m->ttype = 0;
    m->tsmask = 0x77FF;
    m->tcmask = 0x7700;
    if (vm->sh) {
        vm->sh->mouse_used = 1;
        vm->sh->mouse_shown = 0;
    }
}

void mouse_init_vm(struct vm *vm)
{
    reset(vm);
    vm->mouse.reset_done = false;
}

void mouse_mode_changed(struct vm *vm)
{
    struct vmouse *m = &vm->mouse;
    int w, h;
    vsize(vm, &w, &h);
    m->minx = 0;
    m->maxx = w - 1;
    m->miny = 0;
    m->maxy = h - 1;
    m->set_x = m->set_y = false;
    clampxy(m);
}

void mouse_host(struct vm *vm, int x, int y, u32 buttons, u32 flags)
{
    struct vmouse *m = &vm->mouse;
    u32 f = irq_save();
    u16 ev = 0;
    int ox = m->x, oy = m->y;
    if (flags & VMM_REL) {
        m->mick_x += x;
        m->mick_y += y;
        /* mickeys to virtual units: ratio mickeys per 8 units */
        s32 ax = (s32)m->fx + x * 8 * 65536 / (m->ratio_x ? m->ratio_x : 8);
        s32 ay = (s32)m->fy + y * 8 * 65536 / (m->ratio_y ? m->ratio_y : 16);
        m->x += ax / 65536;
        m->y += ay / 65536;
        m->fx = ax % 65536;
        m->fy = ay % 65536;
        m->host_abs = false;
    } else {
        int w, h;
        vsize(vm, &w, &h);
        u32 fw = vm->sh && vm->sh->width ? vm->sh->width : (u32)w;
        u32 fh = vm->sh && vm->sh->height ? vm->sh->height : (u32)h;
        /* the frame is the screen the program's pointer moves over: its
         * virtual screen, or the area it limited the pointer to (a game that
         * keeps its own coordinates sets that to the whole of them) */
        int nx = m->set_x ? m->minx + x * (m->maxx - m->minx + 1) / (int)fw : x * w / (int)fw;
        int ny = m->set_y ? m->miny + y * (m->maxy - m->miny + 1) / (int)fh : y * h / (int)fh;
        /* the motion counters count the pointer's travel in pixels of the
         * frame: a program that moves its own cursor by the mickeys (as many
         * do in modes the driver does not know) then follows the pointer */
        int px = m->host_abs ? m->hx : m->x * (int)fw / (w ? w : 1);
        int py = m->host_abs ? m->hy : m->y * (int)fh / (h ? h : 1);
        m->mick_x += x - px;
        m->mick_y += y - py;
        m->hx = x;
        m->hy = y;
        m->x = nx;
        m->y = ny;
        m->host_abs = true;
    }
    clampxy(m);
    if (m->x != ox || m->y != oy)
        ev |= 1;
    u16 nb = buttons & 7;
    static const u8 bit_of[3] = { 1, 2, 4 };    /* left, right, middle */
    for (int i = 0; i < 3; i++) {
        bool was = m->buttons & bit_of[i], now = nb & bit_of[i];
        if (now && !was) {
            m->press_n[i]++;
            m->press_x[i] = m->x;
            m->press_y[i] = m->y;
            ev |= 2 << (i * 2);
        } else if (!now && was) {
            m->rel_n[i]++;
            m->rel_x[i] = m->x;
            m->rel_y[i] = m->y;
            ev |= 4 << (i * 2);
        }
    }
    m->buttons = nb;
    m->pending |= ev;
    if (ev) {
        if (m->qn && ev == 1 && m->q[m->qn - 1].ev == 1) {
            m->q[m->qn - 1].x = (s16)m->x;              /* motion after motion: one call */
            m->q[m->qn - 1].y = (s16)m->y;
        } else {
            if (m->qn == ARRAY_SIZE(m->q)) {            /* full: the newest merge into the last */
                ev |= m->q[--m->qn].ev;
            }
            m->q[m->qn].ev = ev;
            m->q[m->qn].buttons = nb;
            m->q[m->qn].x = (s16)m->x;
            m->q[m->qn].y = (s16)m->y;
            m->qn++;
        }
    }
    irq_restore(f);
    if (ev) {
        vm->vga.dirty = true;
        vm_wake(vm);
    }
}

bool mouse_try_callback(struct vm *vm, struct regs *r)
{
    struct vmouse *m = &vm->mouse;
    if (m->in_handler)
        return false;                   /* events meanwhile wait for its return */
    u32 f = irq_save();
    u16 ev = 0, bt = m->buttons;
    int x = m->x, y = m->y;
    while (m->qn && !ev) {
        ev = m->q[0].ev & m->hmask;
        bt = m->q[0].buttons;
        x = m->q[0].x;
        y = m->q[0].y;
        m->qn--;
        memmove(&m->q[0], &m->q[1], m->qn * sizeof m->q[0]);
    }
    m->pending = 0;
    for (u32 i = 0; i < m->qn; i++)
        m->pending |= m->q[i].ev;
    irq_restore(f);
    if (!ev || !m->hseg)
        return false;
    if (vm->trace_calls && vm->traced < 4000) {
        vm->traced++;
        vm_log(vm, "mouse handler %04x:%04x events %02x buttons %u at %d,%d", m->hseg, m->hoff, ev, bt, x, y);
    }
    memcpy(&m->saved, r, sizeof *r);
    m->saved_vif = vm->vif;
    m->in_handler = true;
    SET_AX(r, ev);
    SET_BX(r, bt);
    SET_CX(r, (u16)x);
    SET_DX(r, (u16)y);
    SET_SI(r, (u16)m->mick_x);
    SET_DI(r, (u16)m->mick_y);
    vm->vif = false;
    vm_far_call(vm, r, m->hseg, m->hoff, SV_MOUSE_RET);
    return true;
}

int mouse_callback_ret(struct vm *vm, struct regs *r)
{
    struct vmouse *m = &vm->mouse;
    if (!m->in_handler)
        return HLE_NORET;
    u32 vec = r->vector, err = r->err;
    memcpy(r, &m->saved, sizeof *r);
    r->vector = vec;
    r->err = err;
    vm->vif = m->saved_vif;
    m->in_handler = false;
    return HLE_NORET;
}

int mouse_int33(struct vm *vm, struct regs *r)
{
    struct vmouse *m = &vm->mouse;
    u16 fn = AX(r);
    if (vm->trace_calls && vm->traced < 4000) {   /* DOSTRACE.ON */
        vm->traced++;
        vm_log(vm, "int33 AX=%04x BX=%04x CX=%04x DX=%04x ES=%04x", fn, BX(r), CX(r), DX(r), r->v86_es);
    }
    switch (fn) {
    case 0x00:
    case 0x21:
        reset(vm);
        SET_AX(r, 0xFFFF);
        SET_BX(r, 2);
        break;
    case 0x01:
        if (m->shown < 0)
            m->shown++;
        m->cond_off = false;
        break;
    case 0x02:
        m->shown--;
        break;
    case 0x03:
        SET_BX(r, m->buttons);
        SET_CX(r, m->x);
        SET_DX(r, m->y);
        break;
    case 0x04:
        m->x = (s16)CX(r);
        m->y = (s16)DX(r);
        clampxy(m);
        break;
    case 0x05:
    case 0x06: {
        int b = BX(r);
        if (b > 2) b = 0;
        int i = b == 0 ? 0 : b == 1 ? 1 : 2;
        SET_AX(r, m->buttons);
        if (fn == 5) {
            SET_BX(r, m->press_n[i]);
            SET_CX(r, m->press_x[i]);
            SET_DX(r, m->press_y[i]);
            m->press_n[i] = 0;
        } else {
            SET_BX(r, m->rel_n[i]);
            SET_CX(r, m->rel_x[i]);
            SET_DX(r, m->rel_y[i]);
            m->rel_n[i] = 0;
        }
        break;
    }
    case 0x07:
    case 0x08: {
        int a = (s16)CX(r), b = (s16)DX(r);
        if (a > b) { int t = a; a = b; b = t; }
        if (fn == 7) { m->minx = a; m->maxx = b; m->set_x = true; } else { m->miny = a; m->maxy = b; m->set_y = true; }
        clampxy(m);
        break;
    }
    case 0x09:
        m->hot_x = BX(r);
        m->hot_y = CX(r);
        for (int i = 0; i < 32; i++)
            m->gmask[i] = vm_rd16(vm, LIN(ES(r), DX(r) + i * 2));
        break;
    case 0x0A:
        m->ttype = BX(r);
        m->tsmask = CX(r);
        m->tcmask = DX(r);
        break;
    case 0x0B:
        SET_CX(r, (u16)m->mick_x);
        SET_DX(r, (u16)m->mick_y);
        m->mick_x = m->mick_y = 0;
        break;
    case 0x0C:
        m->hmask = CX(r);
        m->hseg = ES(r);
        m->hoff = DX(r);
        break;
    case 0x0F:
        m->ratio_x = CX(r) ? CX(r) : 8;
        m->ratio_y = DX(r) ? DX(r) : 16;
        break;
    case 0x10:
        m->cond_off = true;
        m->cx1 = (s16)CX(r);
        m->cy1 = (s16)DX(r);
        m->cx2 = (s16)SI(r);
        m->cy2 = (s16)DI(r);
        break;
    case 0x13:
        m->dspeed = DX(r);
        break;
    case 0x14: {
        u16 om = m->hmask, os = m->hseg, oo = m->hoff;
        m->hmask = CX(r);
        m->hseg = ES(r);
        m->hoff = DX(r);
        SET_CX(r, om);
        r->v86_es = os;
        SET_DX(r, oo);
        break;
    }
    case 0x15:
        SET_BX(r, sizeof(struct vmouse) > 512 ? 512 : sizeof(struct vmouse));
        break;
    case 0x16:
        vm_write(vm, LIN(ES(r), DX(r)), m, MIN(sizeof *m, (u32)512));
        break;
    case 0x17:
        break;
    case 0x1A:
        break;
    case 0x1B:
        SET_BX(r, 50);
        SET_CX(r, 50);
        SET_DX(r, m->dspeed);
        break;
    case 0x1D:
        m->page = BX(r);
        break;
    case 0x1E:
        SET_BX(r, m->page);
        break;
    case 0x1F:
        r->v86_es = m->hseg;
        SET_BX(r, m->hoff);
        break;
    case 0x20:
        break;
    case 0x24:
        SET_BX(r, 0x0805);
        SET_CX(r, 0x0400);
        break;
    case 0x26: {
        int w, h;
        vsize(vm, &w, &h);
        SET_BX(r, 0);
        SET_CX(r, w - 1);
        SET_DX(r, h - 1);
        break;
    }
    case 0x2A:
        SET_AX(r, (u16)m->shown);
        SET_BX(r, m->hot_x);
        SET_CX(r, m->hot_y);
        SET_DX(r, 4);
        break;
    default:
        break;
    }
    if (vm->sh)
        vm->sh->mouse_shown = m->shown >= 0;
    vm->vga.dirty = true;
    return HLE_RET;
}

void mouse_overlay(struct vm *vm, u32 *fb, u32 stride, u32 fw, u32 fh, bool text, int cols, int rows)
{
    struct vmouse *m = &vm->mouse;
    if (!m->reset_done || m->shown < 0 || !fw || !fh)
        return;
    int w, h;
    vsize(vm, &w, &h);
    if (m->cond_off && m->x >= m->cx1 && m->x <= m->cx2 && m->y >= m->cy1 && m->y <= m->cy2)
        return;
    if (text && cols > 0 && rows > 0) {
        int cx = m->x / 8, cy = m->y / 8;
        u32 cw = fw / cols, ch = fh / rows;
        for (u32 y = cy * ch; y < (u32)(cy + 1) * ch && y < fh; y++)
            for (u32 x = cx * cw; x < (u32)(cx + 1) * cw && x < fw; x++)
                fb[y * stride + x] ^= 0x00FFFFFF;
        return;
    }
    int px = m->x * (int)fw / w - m->hot_x * (int)fw / w * (w > (int)fw ? 1 : 1);
    int py = m->y * (int)fh / h - m->hot_y;
    if (w > (int)fw)
        px = m->x * (int)fw / w - m->hot_x / 2;
    for (int y = 0; y < 16; y++) {
        u16 s = m->gmask[y], c = m->gmask[16 + y];
        int yy = py + y;
        if (yy < 0 || yy >= (int)fh)
            continue;
        for (int x = 0; x < 16; x++) {
            int xx = px + x;
            if (xx < 0 || xx >= (int)fw)
                continue;
            bool sb = (s >> (15 - x)) & 1, cb = (c >> (15 - x)) & 1;
            u32 *p = &fb[yy * stride + xx];
            if (!sb)
                *p = cb ? 0xFFFFFF : 0x000000;
            else if (cb)
                *p ^= 0x00FFFFFF;
        }
    }
}
