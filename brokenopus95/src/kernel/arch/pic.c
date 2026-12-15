#include "kernel.h"

#define PIC1 0x20
#define PIC2 0xA0

struct irq_slot {
    irq_handler_t h;
    void *ctx;
    const char *name;
};
static struct irq_slot slots[16][4];
volatile u32 irq_counts[16];
volatile u32 irq_spurious;
const char *irq_names[16];
static u16 mask_cache = 0xFFFF;

void pic_init(void)
{
    outb(PIC1, 0x11); io_wait();
    outb(PIC2, 0x11); io_wait();
    outb(PIC1 + 1, 0x30); io_wait();    /* vectors 48..55 */
    outb(PIC2 + 1, 0x38); io_wait();    /* vectors 56..63 */
    outb(PIC1 + 1, 4); io_wait();
    outb(PIC2 + 1, 2); io_wait();
    outb(PIC1 + 1, 1); io_wait();
    outb(PIC2 + 1, 1); io_wait();
    mask_cache = 0xFFFB;                /* everything masked except the cascade */
    outb(PIC1 + 1, mask_cache & 0xFF);
    outb(PIC2 + 1, mask_cache >> 8);
}

void pic_mask(int irq)
{
    u32 f = irq_save();
    mask_cache |= 1 << irq;
    if (irq < 8)
        outb(PIC1 + 1, mask_cache & 0xFF);
    else
        outb(PIC2 + 1, mask_cache >> 8);
    irq_restore(f);
}

void pic_unmask(int irq)
{
    u32 f = irq_save();
    mask_cache &= ~(1 << irq);
    if (irq < 8)
        outb(PIC1 + 1, mask_cache & 0xFF);
    else
        outb(PIC2 + 1, mask_cache >> 8);
    irq_restore(f);
}

void pic_eoi(int irq)
{
    if (irq >= 8)
        outb(PIC2, 0x20);
    outb(PIC1, 0x20);
}

u16 pic_get_isr(void)
{
    outb(PIC1, 0x0B);
    outb(PIC2, 0x0B);
    return (inb(PIC2) << 8) | inb(PIC1);
}

int irq_register(int irq, irq_handler_t h, void *ctx, const char *name)
{
    for (int i = 0; i < 4; i++) {
        if (!slots[irq][i].h) {
            slots[irq][i].h = h;
            slots[irq][i].ctx = ctx;
            slots[irq][i].name = name;
            if (!irq_names[irq])
                irq_names[irq] = name;
            pic_unmask(irq);
            klog(LOG_DRV, "IRQ %d registered for %s", irq, name);
            return 0;
        }
    }
    return -1;
}

struct regs *irq_frame;                 /* the interrupted context of the IRQ being handled */

void irq_dispatch(struct regs *r)
{
    int irq = r->vector - 48;
    /* spurious IRQ 7 / 15 */
    if (irq == 7 || irq == 15) {
        u16 isr = pic_get_isr();
        if (!(isr & (1 << irq))) {
            irq_spurious++;
            if (irq == 15)
                outb(PIC1, 0x20);
            return;
        }
    }
    irq_counts[irq]++;
    if (irq == 0) {
        extern void prof_tick(struct regs *r);
        prof_tick(r);
    }
    struct regs *outer = irq_frame;
    irq_frame = r;                      /* what the timer's stall judging looks at */
    u64 t0 = irq && ifoff_track ? rdtsc() : 0;
    /* EOI first so a handler that blocks or switches threads cannot wedge the PIC */
    pic_eoi(irq);
    bool handled = false;
    for (int i = 0; i < 4; i++) {
        if (slots[irq][i].h) {
            slots[irq][i].h(irq, slots[irq][i].ctx);
            handled = true;
        }
    }
    if (!handled && irq_counts[irq] < 4)
        klog(LOG_DRV, "unhandled IRQ %d", irq);
    if (t0)
        irq_busy_tsc += rdtsc() - t0;   /* time with interrupts off that was not the timer's */
    irq_frame = outer;
}
