/*
 * Realtek RTL8139 Fast Ethernet (10ec:8139), programmed through its I/O
 * BAR with bus-master DMA.
 *
 * Receive: one 8 KB ring (plus 16 bytes and a frame of slack, because in
 * WRAP mode the chip writes a frame past the end instead of wrapping it).
 * Each frame is preceded by a 4-byte header (status, length including the
 * CRC); frames are dword aligned; CAPR trails our read offset by 16.
 * Transmit: four fixed descriptors used round robin, each with its own
 * 2 KB buffer; writing the length into TSD starts the DMA and the OWN bit
 * comes back when the buffer may be reused.
 *
 * The IRQ handler masks the chip (IMR = 0) and wakes the network thread;
 * poll() acknowledges ISR, handles it and restores the mask.
 */
#include "kernel.h"
#include "devices.h"
#include "net/net.h"

#define R_IDR0 0x00
#define R_MAR0 0x08
#define R_TSD0 0x10
#define R_TSAD0 0x20
#define R_RBSTART 0x30
#define R_CR 0x37
#define R_CAPR 0x38
#define R_CBR 0x3A
#define R_IMR 0x3C
#define R_ISR 0x3E
#define R_TCR 0x40
#define R_RCR 0x44
#define R_MPC 0x4C
#define R_CONFIG1 0x52
#define R_MSR 0x58

#define CR_RST 0x10
#define CR_RE 0x08
#define CR_TE 0x04
#define CR_BUFE 0x01

#define INT_ROK 0x0001
#define INT_RER 0x0002
#define INT_TOK 0x0004
#define INT_TER 0x0008
#define INT_RXOVW 0x0010
#define INT_LINK 0x0020
#define INT_FOVW 0x0040
#define INT_TIMEOUT 0x4000
#define INT_SERR 0x8000
#define INT_MASK (INT_ROK | INT_RER | INT_TOK | INT_TER | INT_RXOVW | INT_LINK | INT_FOVW | INT_SERR)

#define TSD_OWN 0x2000
#define TSD_TUN 0x4000
#define TSD_TOK 0x8000

#define RX_LEN 8192
#define RX_ALLOC (RX_LEN + 16 + 2048)
#define NTX 4
#define TX_BUFSZ 2048

struct rtl {
    struct netif nif;
    u16 io;
    u8 *rx;
    u32 rx_phys;
    u32 rx_off;
    u8 *tx[NTX];
    u32 tx_phys[NTX];
    int tx_cur;
    u16 pending;            /* ISR bits the IRQ handler saw */
};

static void rx_restart(struct rtl *r)
{
    u16 io = r->io;
    klog(LOG_NET, "rtl8139: receive error, restarting the receiver");
    outb(io + R_CR, CR_TE);
    outb(io + R_CR, CR_TE | CR_RE);
    outl(io + R_RCR, 0x0000E78Eu);
    outl(io + R_RBSTART, r->rx_phys);
    r->rx_off = 0;
    outw(io + R_CAPR, (u16)(0 - 16));
}

static void rtl_rx(struct rtl *r)
{
    u16 io = r->io;
    for (int n = 0; n < 64 && !(inb(io + R_CR) & CR_BUFE); n++) {
        u8 *h = r->rx + r->rx_off;
        u16 status = (u16)(h[0] | (h[1] << 8));
        u16 len = (u16)(h[2] | (h[3] << 8));
        if (!(status & 0x0001) || len < ETH_HLEN + 4 || len > ETH_FRAME_MAX + 4 + 4 || len == 0xFFF0) {
            r->nif.rx_errors++;
            rx_restart(r);
            return;
        }
        netif_rx(&r->nif, h + 4, len - 4u);    /* drop the CRC */
        r->rx_off = (r->rx_off + len + 4 + 3) & ~3u;
        r->rx_off %= RX_LEN;
        outw(io + R_CAPR, (u16)(r->rx_off - 16));
    }
}

static int rtl_xmit(struct netif *nif, const u8 *frame, u32 len)
{
    struct rtl *r = nif->priv;
    u16 io = r->io;
    if (len > ETH_FRAME_MAX)
        return -1;
    int d = r->tx_cur;
    u16 tsd = (u16)(R_TSD0 + d * 4);
    /* the descriptor is ours again once the chip has set OWN */
    for (int i = 0; i < 20000 && !(inl(io + tsd) & TSD_OWN); i++)
        ;
    if (!(inl(io + tsd) & TSD_OWN))
        return -1;
    memcpy(r->tx[d], frame, len);
    if (len < 60) {
        memset(r->tx[d] + len, 0, 60 - len);
        len = 60;
    }
    outl(io + tsd, len);        /* size, early-TX threshold 0: clears OWN and starts DMA */
    r->tx_cur = (d + 1) % NTX;
    return 0;
}

static void update_link(struct rtl *r)
{
    bool link = !(inb(r->io + R_MSR) & 0x04);
    if (link != r->nif.link)
        klog(LOG_NET, "rtl8139: link %s", link ? "up" : "down");
    r->nif.link = link;
}

static void rtl_poll(struct netif *nif)
{
    struct rtl *r = nif->priv;
    u16 io = r->io;
    u16 isr = inw(io + R_ISR) | r->pending;
    r->pending = 0;
    if (isr)
        outw(io + R_ISR, isr);
    if (isr & (INT_RXOVW | INT_FOVW)) {
        nif->rx_dropped++;
        rtl_rx(r);
    } else {
        rtl_rx(r);
    }
    if (isr & INT_RER)
        nif->rx_errors++;
    if (isr & INT_TER)
        nif->tx_errors++;
    if (isr & INT_LINK)
        update_link(r);
    if (isr & INT_SERR)
        klog(LOG_NET, "rtl8139: PCI system error");
    outw(io + R_IMR, INT_MASK);
}

static void rtl_irq(int irq, void *ctx)
{
    (void)irq;
    struct rtl *r = ctx;
    u16 isr = inw(r->io + R_ISR);
    if (!isr || isr == 0xFFFF)
        return;     /* not ours (shared line) */
    outw(r->io + R_IMR, 0);
    netif_irq(&r->nif);
}

int rtl8139_probe(void)
{
    struct pci_dev *pd = pci_find(0x10EC, 0x8139, 0);
    if (!pd || pd->claimed)
        return 0;
    if (!(pd->bar[0] & 1)) {
        klog(LOG_DRV, "rtl8139: no I/O BAR");
        return 0;
    }
    u16 io = (u16)(pd->bar[0] & ~3u);
    pci_enable_busmaster(pd);
    struct rtl *r = kzalloc(sizeof *r);
    if (!r)
        return 0;
    r->io = io;
    u32 rx_pages = ALIGN_UP(RX_ALLOC, PAGE_SIZE) / PAGE_SIZE;
    r->rx_phys = pmm_alloc_contig(rx_pages, 1, DIRECT_MAP_MAX);
    u32 tx_phys = pmm_alloc_contig(NTX * TX_BUFSZ / PAGE_SIZE, 1, DIRECT_MAP_MAX);
    if (!r->rx_phys || !tx_phys) {
        klog(LOG_DRV, "rtl8139: out of DMA memory");
        kfree(r);
        return 0;
    }
    r->rx = PHYS2VIRT(r->rx_phys);
    memset(r->rx, 0, rx_pages * PAGE_SIZE);
    for (int i = 0; i < NTX; i++) {
        r->tx_phys[i] = tx_phys + i * TX_BUFSZ;
        r->tx[i] = PHYS2VIRT(r->tx_phys[i]);
    }
    outb(io + R_CONFIG1, 0x00);                 /* wake the chip up */
    outb(io + R_CR, CR_RST);
    u64 until = ticks + 50;
    while ((inb(io + R_CR) & CR_RST) && ticks < until)
        ;
    if (inb(io + R_CR) & CR_RST) {
        klog(LOG_DRV, "rtl8139: chip at %04x did not come out of reset", io);
        if (pd->devid >= 0)
            device_set_status(pd->devid, false, 10, "This device cannot start. (Code 10)");
        return 0;
    }
    struct netif *nif = &r->nif;
    for (int i = 0; i < 6; i++)
        nif->mac[i] = inb(io + R_IDR0 + i);
    outl(io + R_RBSTART, r->rx_phys);
    for (int i = 0; i < NTX; i++)
        outl(io + R_TSAD0 + i * 4, r->tx_phys[i]);
    outl(io + R_MAR0, 0);
    outl(io + R_MAR0 + 4, 0);
    outb(io + R_CR, CR_RE | CR_TE);
    /* broadcast + our address + multicast, wrap mode, unlimited DMA burst, 8 KB ring */
    outl(io + R_RCR, 0x0000E78Eu);
    outl(io + R_TCR, 0x03000700u);              /* normal IFG, 2 KB DMA burst */
    outw(io + R_CAPR, (u16)(0 - 16));
    outl(io + R_MPC, 0);
    outw(io + R_ISR, 0xFFFF);
    outw(io + R_IMR, INT_MASK);
    r->rx_off = 0;
    r->tx_cur = 0;

    nif->priv = r;
    strlcpy(nif->driver, "rtl8139", sizeof nif->driver);
    snprintf(nif->desc, sizeof nif->desc, "Realtek RTL8139 Family PCI Fast Ethernet NIC");
    nif->io_base = io;
    nif->irq = pd->irq && pd->irq < 16 ? pd->irq : -1;
    nif->devid = pd->devid;
    nif->xmit = rtl_xmit;
    nif->poll = rtl_poll;
    nif->up = true;
    update_link(r);
    pd->claimed = true;
    if (nif->irq > 0)
        irq_register(nif->irq, rtl_irq, r, "RTL8139 Ethernet");
    klog(LOG_DRV, "rtl8139: at io %04x irq %d, MAC " MACF ", link %s", io, nif->irq, MACA(nif->mac),
         nif->link ? "up" : "down");
    netif_update_device(nif, "This device is working properly.");
    netif_register(nif);
    return 1;
}
