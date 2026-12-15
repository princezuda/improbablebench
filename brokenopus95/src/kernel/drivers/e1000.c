/*
 * Intel PRO/1000 MT Desktop (82540EM, 8086:100e) and close relatives.
 * Memory-mapped registers (BAR 0), legacy descriptors, bus-master DMA.
 *
 * Receive: 32 descriptors, each with a 2 KB buffer; the hardware sets DD
 * in a descriptor's status when it has written a frame, we hand the
 * descriptor back by moving RDT past it. Transmit: 16 descriptors with
 * their own 2 KB buffers; RS asks the chip to report completion (DD) so a
 * descriptor is reused only once it has been sent.
 *
 * The station address comes from the EEPROM (EERD), falling back to what
 * the chip loaded into RAL0/RAH0 at reset. Reading ICR acknowledges
 * interrupts, so the IRQ handler keeps the causes it read in `pending`,
 * masks the chip (IMC) and wakes the network thread.
 */
#include "kernel.h"
#include "devices.h"
#include "net/net.h"

#define E_CTRL 0x0000
#define E_STATUS 0x0008
#define E_EECD 0x0010
#define E_EERD 0x0014
#define E_ICR 0x00C0
#define E_IMS 0x00D0
#define E_IMC 0x00D8
#define E_RCTL 0x0100
#define E_TCTL 0x0400
#define E_TIPG 0x0410
#define E_RDBAL 0x2800
#define E_RDBAH 0x2804
#define E_RDLEN 0x2808
#define E_RDH 0x2810
#define E_RDT 0x2818
#define E_TDBAL 0x3800
#define E_TDBAH 0x3804
#define E_TDLEN 0x3808
#define E_TDH 0x3810
#define E_TDT 0x3818
#define E_MTA 0x5200
#define E_RAL0 0x5400
#define E_RAH0 0x5404

#define CTRL_ASDE (1u << 5)
#define CTRL_SLU (1u << 6)
#define CTRL_RST (1u << 26)
#define CTRL_LRST (1u << 3)
#define CTRL_PHY_RST (1u << 31)
#define STATUS_LU (1u << 1)

#define RCTL_EN (1u << 1)
#define RCTL_BAM (1u << 15)
#define RCTL_SECRC (1u << 26)
#define TCTL_EN (1u << 1)
#define TCTL_PSP (1u << 3)

#define ICR_TXDW (1u << 0)
#define ICR_LSC (1u << 2)
#define ICR_RXDMT0 (1u << 4)
#define ICR_RXO (1u << 6)
#define ICR_RXT0 (1u << 7)
#define IMS_MASK (ICR_TXDW | ICR_LSC | ICR_RXDMT0 | ICR_RXO | ICR_RXT0)

#define NRX 32
#define NTX 16
#define BUFSZ 2048

struct rx_desc {
    u32 addr_lo, addr_hi;
    u16 length;
    u16 csum;
    u8 status;
    u8 errors;
    u16 special;
} PACKED;

struct tx_desc {
    u32 addr_lo, addr_hi;
    u16 length;
    u8 cso;
    u8 cmd;
    u8 status;
    u8 css;
    u16 special;
} PACKED;

#define DESC_DD 0x01
#define DESC_EOP 0x02
#define TXCMD_EOP 0x01
#define TXCMD_IFCS 0x02
#define TXCMD_RS 0x08

struct e1k {
    struct netif nif;
    volatile u8 *regs;
    struct rx_desc *rx;
    struct tx_desc *tx;
    u8 *rxbuf[NRX];
    u8 *txbuf[NTX];
    u32 rx_cur;
    u32 tx_cur;
    volatile u32 pending;
};

static inline u32 rd(struct e1k *e, u32 reg) { return *(volatile u32 *)(e->regs + reg); }
static inline void wr(struct e1k *e, u32 reg, u32 v) { *(volatile u32 *)(e->regs + reg) = v; }

static bool eeprom_read(struct e1k *e, u8 addr, u16 *out)
{
    wr(e, E_EERD, ((u32)addr << 8) | 1);
    for (int i = 0; i < 100000; i++) {
        u32 v = rd(e, E_EERD);
        if (v & (1u << 4)) {
            *out = (u16)(v >> 16);
            return true;
        }
    }
    return false;
}

static void read_mac(struct e1k *e)
{
    u8 *m = e->nif.mac;
    u16 w[3];
    if (eeprom_read(e, 0, &w[0]) && eeprom_read(e, 1, &w[1]) && eeprom_read(e, 2, &w[2]) &&
        (w[0] | w[1] | w[2])) {
        for (int i = 0; i < 3; i++) {
            m[i * 2] = (u8)w[i];
            m[i * 2 + 1] = (u8)(w[i] >> 8);
        }
        return;
    }
    u32 lo = rd(e, E_RAL0), hi = rd(e, E_RAH0);
    m[0] = (u8)lo;
    m[1] = (u8)(lo >> 8);
    m[2] = (u8)(lo >> 16);
    m[3] = (u8)(lo >> 24);
    m[4] = (u8)hi;
    m[5] = (u8)(hi >> 8);
}

static void update_link(struct e1k *e)
{
    bool link = (rd(e, E_STATUS) & STATUS_LU) != 0;
    if (link != e->nif.link)
        klog(LOG_NET, "e1000: link %s", link ? "up" : "down");
    e->nif.link = link;
}

static int e_xmit(struct netif *nif, const u8 *frame, u32 len)
{
    struct e1k *e = nif->priv;
    if (len > ETH_FRAME_MAX)
        return -1;
    struct tx_desc *d = &e->tx[e->tx_cur];
    /* a descriptor handed out before must have been reported done */
    for (int i = 0; i < 20000 && d->cmd && !(d->status & DESC_DD); i++)
        ;
    if (d->cmd && !(d->status & DESC_DD))
        return -1;
    memcpy(e->txbuf[e->tx_cur], frame, len);
    if (len < 60) {
        memset(e->txbuf[e->tx_cur] + len, 0, 60 - len);
        len = 60;
    }
    d->length = (u16)len;
    d->cso = 0;
    d->css = 0;
    d->special = 0;
    d->status = 0;
    d->cmd = TXCMD_EOP | TXCMD_IFCS | TXCMD_RS;
    barrier();
    e->tx_cur = (e->tx_cur + 1) % NTX;
    wr(e, E_TDT, e->tx_cur);
    return 0;
}

static void e_rx(struct e1k *e)
{
    for (int n = 0; n < NRX; n++) {
        struct rx_desc *d = &e->rx[e->rx_cur];
        if (!(d->status & DESC_DD))
            break;
        if ((d->status & DESC_EOP) && !d->errors && d->length)
            netif_rx(&e->nif, e->rxbuf[e->rx_cur], d->length);
        else
            e->nif.rx_errors++;
        d->status = 0;
        barrier();
        wr(e, E_RDT, e->rx_cur);    /* give it back */
        e->rx_cur = (e->rx_cur + 1) % NRX;
    }
}

static void e_poll(struct netif *nif)
{
    struct e1k *e = nif->priv;
    u32 icr = rd(e, E_ICR) | e->pending;
    e->pending = 0;
    e_rx(e);
    if (icr & ICR_RXO)
        nif->rx_dropped++;
    if (icr & ICR_LSC)
        update_link(e);
    wr(e, E_IMS, IMS_MASK);
}

static void e_irq(int irq, void *ctx)
{
    (void)irq;
    struct e1k *e = ctx;
    u32 icr = rd(e, E_ICR);        /* reading acknowledges */
    if (!icr)
        return;     /* not ours */
    e->pending |= icr;
    wr(e, E_IMC, 0xFFFFFFFFu);
    netif_irq(&e->nif);
}

int e1000_probe(void)
{
    static const u16 ids[] = { 0x100E, 0x100F, 0x1004, 0x100C, 0x1015, 0x1017, 0x101E };
    struct pci_dev *pd = NULL;
    for (u32 i = 0; i < ARRAY_SIZE(ids) && !pd; i++) {
        pd = pci_find(0x8086, ids[i], 0);
        if (pd && pd->claimed)
            pd = NULL;
    }
    if (!pd)
        return 0;
    if ((pd->bar[0] & 1) || !(pd->bar[0] & ~15u)) {
        klog(LOG_DRV, "e1000: no memory BAR");
        return 0;
    }
    u32 mmio = pd->bar[0] & ~15u;
    u32 mlen = pd->bar_size[0] ? pd->bar_size[0] : 0x20000;
    pci_enable_busmaster(pd);
    struct e1k *e = kzalloc(sizeof *e);
    if (!e)
        return 0;
    e->regs = ioremap(mmio, mlen, false);
    /* descriptor rings in one page, buffers in their own pages */
    u32 ring_phys = pmm_alloc_contig(1, 1, DIRECT_MAP_MAX);
    u32 rxb_phys = pmm_alloc_contig(NRX * BUFSZ / PAGE_SIZE, 1, DIRECT_MAP_MAX);
    u32 txb_phys = pmm_alloc_contig(NTX * BUFSZ / PAGE_SIZE, 1, DIRECT_MAP_MAX);
    if (!e->regs || !ring_phys || !rxb_phys || !txb_phys) {
        klog(LOG_DRV, "e1000: cannot map registers or allocate DMA memory");
        kfree(e);
        return 0;
    }
    u8 *ring = PHYS2VIRT(ring_phys);
    memset(ring, 0, PAGE_SIZE);
    e->rx = (struct rx_desc *)ring;
    e->tx = (struct tx_desc *)(ring + 2048);
    for (int i = 0; i < NRX; i++) {
        e->rxbuf[i] = PHYS2VIRT(rxb_phys + i * BUFSZ);
        e->rx[i].addr_lo = rxb_phys + i * BUFSZ;
    }
    for (int i = 0; i < NTX; i++)
        e->txbuf[i] = PHYS2VIRT(txb_phys + i * BUFSZ);
    for (int i = 0; i < NTX; i++)
        e->tx[i].addr_lo = txb_phys + i * BUFSZ;

    /* reset the MAC, then bring the link up */
    wr(e, E_IMC, 0xFFFFFFFFu);
    wr(e, E_CTRL, rd(e, E_CTRL) | CTRL_RST);
    mdelay(2);
    u64 until = ticks + 50;
    while ((rd(e, E_CTRL) & CTRL_RST) && ticks < until)
        ;
    wr(e, E_IMC, 0xFFFFFFFFu);
    rd(e, E_ICR);
    wr(e, E_CTRL, (rd(e, E_CTRL) | CTRL_SLU | CTRL_ASDE) & ~(CTRL_LRST | CTRL_PHY_RST));
    read_mac(e);
    struct netif *nif = &e->nif;
    wr(e, E_RAL0, (u32)nif->mac[0] | ((u32)nif->mac[1] << 8) | ((u32)nif->mac[2] << 16) | ((u32)nif->mac[3] << 24));
    wr(e, E_RAH0, (u32)nif->mac[4] | ((u32)nif->mac[5] << 8) | (1u << 31));
    for (int i = 0; i < 128; i++)
        wr(e, E_MTA + i * 4, 0);

    wr(e, E_RDBAL, ring_phys);
    wr(e, E_RDBAH, 0);
    wr(e, E_RDLEN, NRX * sizeof(struct rx_desc));
    wr(e, E_RDH, 0);
    wr(e, E_RDT, NRX - 1);
    wr(e, E_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);     /* 2 KB buffers, strip CRC */

    wr(e, E_TDBAL, ring_phys + 2048);
    wr(e, E_TDBAH, 0);
    wr(e, E_TDLEN, NTX * sizeof(struct tx_desc));
    wr(e, E_TDH, 0);
    wr(e, E_TDT, 0);
    wr(e, E_TCTL, TCTL_EN | TCTL_PSP | (0x0Fu << 4) | (0x40u << 12));
    wr(e, E_TIPG, 10 | (8u << 10) | (6u << 20));
    e->rx_cur = 0;
    e->tx_cur = 0;

    nif->priv = e;
    strlcpy(nif->driver, "e1000", sizeof nif->driver);
    snprintf(nif->desc, sizeof nif->desc, "Intel PRO/1000 MT Desktop Adapter (82540EM)");
    nif->mem_base = mmio;
    nif->irq = pd->irq && pd->irq < 16 ? pd->irq : -1;
    nif->devid = pd->devid;
    nif->xmit = e_xmit;
    nif->poll = e_poll;
    nif->up = true;
    update_link(e);
    pd->claimed = true;
    if (nif->irq > 0)
        irq_register(nif->irq, e_irq, e, "PRO/1000 Ethernet");
    wr(e, E_IMS, IMS_MASK);
    klog(LOG_DRV, "e1000: 82540EM (8086:%04x) at mem %08x irq %d, MAC " MACF ", link %s", pd->device, mmio, nif->irq,
         MACA(nif->mac), nif->link ? "up" : "down");
    netif_update_device(nif, "This device is working properly.");
    netif_register(nif);
    return 1;
}
