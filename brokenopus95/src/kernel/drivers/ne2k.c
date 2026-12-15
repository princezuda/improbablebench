/*
 * NE2000-compatible PCI Ethernet (Realtek RTL8029AS, 10ec:8029; QEMU's
 * default "ne2k_pci"). A DP8390 core with 16 KB of on-card buffer memory
 * reached through remote DMA on the data port.
 *
 * Buffer memory layout (256-byte pages): 0x40-0x45 one transmit buffer,
 * 0x46-0x7F the receive ring. The PROM (station address, every byte
 * doubled) is read through remote DMA from address 0.
 *
 * The register file is paged, so the interrupt handler must not touch the
 * card while the network thread may be half way through a page switch or a
 * remote DMA. It therefore only masks the IRQ line at the PIC and wakes the
 * network thread; poll() acknowledges the card, drains the ring and unmasks.
 */
#include "kernel.h"
#include "devices.h"
#include "net/net.h"

#define NE_CR 0x00
#define NE_PSTART 0x01
#define NE_PSTOP 0x02
#define NE_BNRY 0x03
#define NE_TPSR 0x04
#define NE_TBCR0 0x05
#define NE_TBCR1 0x06
#define NE_ISR 0x07
#define NE_RSAR0 0x08
#define NE_RSAR1 0x09
#define NE_RBCR0 0x0A
#define NE_RBCR1 0x0B
#define NE_RCR 0x0C
#define NE_TCR 0x0D
#define NE_DCR 0x0E
#define NE_IMR 0x0F
#define NE_CNTR0 0x0D   /* read side of page 0 */
#define NE_CNTR1 0x0E
#define NE_CNTR2 0x0F
#define NE_DATA 0x10
#define NE_RESET 0x1F
#define NE_PAR0 0x01    /* page 1 */
#define NE_CURR 0x07
#define NE_MAR0 0x08

#define CR_STP 0x01
#define CR_STA 0x02
#define CR_TXP 0x04
#define CR_RREAD 0x08
#define CR_RWRITE 0x10
#define CR_NODMA 0x20
#define CR_PAGE1 0x40

#define ISR_PRX 0x01
#define ISR_PTX 0x02
#define ISR_RXE 0x04
#define ISR_TXE 0x08
#define ISR_OVW 0x10
#define ISR_CNT 0x20
#define ISR_RDC 0x40
#define ISR_RST 0x80

#define TX_PAGE 0x40
#define RX_START 0x46
#define RX_STOP 0x80

struct ne2k {
    struct netif nif;
    u16 io;
    u32 overruns;
    u32 ring_resets;
    u8 frame[ETH_FRAME_MAX + 8];
    u8 pad[64];
};

static void wait_rdc(u16 io)
{
    for (int i = 0; i < 100000; i++)
        if (inb(io + NE_ISR) & ISR_RDC)
            break;
    outb(io + NE_ISR, ISR_RDC);
}

static void setup_dma(u16 io, u16 addr, u16 count)
{
    outb(io + NE_CR, CR_NODMA | CR_STA);
    outb(io + NE_RBCR0, count & 0xFF);
    outb(io + NE_RBCR1, count >> 8);
    outb(io + NE_RSAR0, addr & 0xFF);
    outb(io + NE_RSAR1, addr >> 8);
}

/* card memory -> host, word transfers */
static void read_mem(struct ne2k *ne, u16 addr, void *buf, u16 len)
{
    u16 io = ne->io;
    u16 count = (u16)((len + 1) & ~1);
    setup_dma(io, addr, count);
    outb(io + NE_CR, CR_RREAD | CR_STA);
    insw(io + NE_DATA, buf, len / 2);
    if (len & 1)
        ((u8 *)buf)[len - 1] = (u8)inw(io + NE_DATA);
    wait_rdc(io);
}

/* host -> card memory */
static void write_mem(struct ne2k *ne, u16 addr, const void *buf, u16 len)
{
    u16 io = ne->io;
    u16 count = (u16)((len + 1) & ~1);
    outb(io + NE_ISR, ISR_RDC);
    setup_dma(io, addr, count);
    outb(io + NE_CR, CR_RWRITE | CR_STA);
    outsw(io + NE_DATA, buf, len / 2);
    if (len & 1)
        outw(io + NE_DATA, ((const u8 *)buf)[len - 1]);
    wait_rdc(io);
}

static int ne_xmit(struct netif *nif, const u8 *frame, u32 len)
{
    struct ne2k *ne = nif->priv;
    u16 io = ne->io;
    if (len > ETH_FRAME_MAX)
        return -1;
    /* one transmit buffer: the previous frame must have left */
    for (int i = 0; i < 20000 && (inb(io + NE_CR) & CR_TXP); i++)
        ;
    if (inb(io + NE_CR) & CR_TXP)
        return -1;
    if (len < 60) {
        memcpy(ne->pad, frame, len);
        memset(ne->pad + len, 0, 60 - len);
        frame = ne->pad;
        len = 60;
    }
    write_mem(ne, TX_PAGE << 8, frame, (u16)len);
    outb(io + NE_TPSR, TX_PAGE);
    outb(io + NE_TBCR0, len & 0xFF);
    outb(io + NE_TBCR1, len >> 8);
    outb(io + NE_CR, CR_NODMA | CR_TXP | CR_STA);
    return 0;
}

static u8 read_curr(u16 io)
{
    outb(io + NE_CR, CR_PAGE1 | CR_NODMA | CR_STA);
    u8 c = inb(io + NE_CURR);
    outb(io + NE_CR, CR_NODMA | CR_STA);
    return c;
}

/* the ring pointers are inconsistent: start the ring over empty */
static void ring_reset(struct ne2k *ne)
{
    u16 io = ne->io;
    ne->ring_resets++;
    outb(io + NE_BNRY, RX_START);
    outb(io + NE_CR, CR_PAGE1 | CR_NODMA | CR_STA);
    outb(io + NE_CURR, RX_START + 1);
    outb(io + NE_CR, CR_NODMA | CR_STA);
}

static void drain_ring(struct ne2k *ne)
{
    u16 io = ne->io;
    for (int n = 0; n < 64; n++) {
        u8 curr = read_curr(io);
        u8 next = (u8)(inb(io + NE_BNRY) + 1);
        if (next >= RX_STOP)
            next = RX_START;
        if (next == curr)
            break;
        u8 hdr[4];
        read_mem(ne, (u16)(next << 8), hdr, 4);
        u8 status = hdr[0], nextpg = hdr[1];
        u32 count = (u32)hdr[2] | ((u32)hdr[3] << 8);
        if (nextpg < RX_START || nextpg >= RX_STOP || count < 4 + ETH_HLEN || count > ETH_FRAME_MAX + 8) {
            klog(LOG_NET, "ne2k: receive ring corrupt (page %02x next %02x count %u), resetting", next, nextpg, count);
            ne->nif.rx_errors++;
            ring_reset(ne);
            return;
        }
        u32 flen = count - 4;
        u32 data = ((u32)next << 8) + 4;
        u32 ring_end = (u32)RX_STOP << 8;
        if (status & 0x01) {
            if (data + flen > ring_end) {
                u32 first = ring_end - data;
                read_mem(ne, (u16)data, ne->frame, (u16)first);
                read_mem(ne, RX_START << 8, ne->frame + first, (u16)(flen - first));
            } else {
                read_mem(ne, (u16)data, ne->frame, (u16)flen);
            }
            netif_rx(&ne->nif, ne->frame, flen);
        } else {
            ne->nif.rx_errors++;
        }
        u8 bnry = (u8)(nextpg - 1);
        if (bnry < RX_START)
            bnry = RX_STOP - 1;
        outb(io + NE_BNRY, bnry);
    }
}

/* DP8390 receive-buffer overflow recovery: stop, drain in loopback, restart */
static void overflow(struct ne2k *ne)
{
    u16 io = ne->io;
    ne->overruns++;
    ne->nif.rx_dropped++;
    bool txp = (inb(io + NE_CR) & CR_TXP) != 0;
    outb(io + NE_CR, CR_NODMA | CR_STP);
    udelay(1600);
    outb(io + NE_RBCR0, 0);
    outb(io + NE_RBCR1, 0);
    u8 isr = inb(io + NE_ISR);
    bool resend = txp && !(isr & (ISR_PTX | ISR_TXE));
    outb(io + NE_TCR, 0x02);
    outb(io + NE_CR, CR_NODMA | CR_STA);
    drain_ring(ne);
    outb(io + NE_ISR, ISR_OVW);
    outb(io + NE_TCR, 0x00);
    if (resend)
        outb(io + NE_CR, CR_NODMA | CR_TXP | CR_STA);
}

static void ne_poll(struct netif *nif)
{
    struct ne2k *ne = nif->priv;
    u16 io = ne->io;
    u8 isr = inb(io + NE_ISR);
    /* acknowledge first, so an event that arrives while we work raises a new interrupt */
    outb(io + NE_ISR, isr & (ISR_PRX | ISR_PTX | ISR_RXE | ISR_TXE | ISR_CNT));
    if (isr & ISR_OVW)
        overflow(ne);
    else
        drain_ring(ne);
    if (isr & ISR_TXE)
        nif->tx_errors++;
    if (isr & ISR_RXE)
        nif->rx_errors++;
    if (isr & ISR_CNT) {
        nif->rx_errors += inb(io + NE_CNTR0) + inb(io + NE_CNTR1);
        nif->rx_dropped += inb(io + NE_CNTR2);
    }
    if (nif->irq > 0)
        pic_unmask(nif->irq);
}

static void ne_irq(int irq, void *ctx)
{
    struct ne2k *ne = ctx;
    pic_mask(irq);
    netif_irq(&ne->nif);
}

int ne2k_probe(void)
{
    struct pci_dev *pd = pci_find(0x10EC, 0x8029, 0);
    if (!pd || pd->claimed)
        return 0;
    if (!(pd->bar[0] & 1)) {
        klog(LOG_DRV, "ne2k: RTL8029 has no I/O BAR");
        return 0;
    }
    u16 io = (u16)(pd->bar[0] & ~3u);
    pci_enable_busmaster(pd);
    /* reset: reading then writing the reset port; the card sets ISR.RST */
    outb(io + NE_RESET, inb(io + NE_RESET));
    u64 until = ticks + 20;
    while (!(inb(io + NE_ISR) & ISR_RST) && ticks < until)
        ;
    if (!(inb(io + NE_ISR) & ISR_RST)) {
        klog(LOG_DRV, "ne2k: card at %04x did not reset", io);
        if (pd->devid >= 0)
            device_set_status(pd->devid, false, 10, "This device cannot start. (Code 10)");
        return 0;
    }
    outb(io + NE_ISR, 0xFF);
    struct ne2k *ne = kzalloc(sizeof *ne);
    if (!ne)
        return 0;
    ne->io = io;
    outb(io + NE_CR, CR_NODMA | CR_STP);
    outb(io + NE_DCR, 0x49);            /* word transfers, normal operation, 8-byte FIFO threshold */
    outb(io + NE_RBCR0, 0);
    outb(io + NE_RBCR1, 0);
    outb(io + NE_RCR, 0x20);            /* monitor mode while we set up */
    outb(io + NE_TCR, 0x02);            /* internal loopback */
    u8 prom[32];
    read_mem(ne, 0, prom, sizeof prom);
    for (int i = 0; i < 6; i++)
        ne->nif.mac[i] = prom[i * 2];
    outb(io + NE_TPSR, TX_PAGE);
    outb(io + NE_PSTART, RX_START);
    outb(io + NE_PSTOP, RX_STOP);
    outb(io + NE_BNRY, RX_START);
    outb(io + NE_ISR, 0xFF);
    outb(io + NE_IMR, 0x00);
    outb(io + NE_CR, CR_PAGE1 | CR_NODMA | CR_STP);
    for (int i = 0; i < 6; i++)
        outb(io + NE_PAR0 + i, ne->nif.mac[i]);
    for (int i = 0; i < 8; i++)
        outb(io + NE_MAR0 + i, 0x00);
    outb(io + NE_CURR, RX_START + 1);
    outb(io + NE_CR, CR_NODMA | CR_STP);
    outb(io + NE_CR, CR_NODMA | CR_STA);
    outb(io + NE_TCR, 0x00);
    outb(io + NE_RCR, 0x04);            /* our address and broadcasts */
    outb(io + NE_ISR, 0xFF);
    outb(io + NE_IMR, ISR_PRX | ISR_PTX | ISR_RXE | ISR_TXE | ISR_OVW | ISR_CNT);

    struct netif *nif = &ne->nif;
    nif->priv = ne;
    strlcpy(nif->driver, "ne2k", sizeof nif->driver);
    snprintf(nif->desc, sizeof nif->desc, "Realtek RTL8029(AS) PCI Ethernet Adapter (NE2000 compatible)");
    nif->io_base = io;
    nif->irq = pd->irq && pd->irq < 16 ? pd->irq : -1;
    nif->devid = pd->devid;
    nif->xmit = ne_xmit;
    nif->poll = ne_poll;
    nif->link = true;           /* the 8390 cannot sense carrier */
    nif->up = true;
    pd->claimed = true;
    if (nif->irq > 0)
        irq_register(nif->irq, ne_irq, ne, "NE2000 Ethernet");
    klog(LOG_DRV, "ne2k: RTL8029 at io %04x-%04x irq %d, MAC " MACF, io, io + 0x1F, nif->irq, MACA(nif->mac));
    netif_update_device(nif, "This device is working properly.");
    netif_register(nif);
    return 1;
}
