/*
 * Network core: the stack lock, packet buffers, the interface list, the
 * loopback interface, the network thread and net_init().
 *
 * The network thread is the only place received frames are processed. A
 * card's IRQ handler silences the card and calls netif_irq(); the thread
 * wakes, takes the stack lock, lets the driver drain its receive ring
 * (netif_rx -> eth_input -> ...), and runs the protocol timers every 10 ms.
 * Drivers are also polled on every tick, so a lost interrupt costs 10 ms of
 * latency instead of a hung connection.
 */
#include "net.h"
#include "devices.h"
#include "fs.h"
#include "proc.h"

struct netif *net_primary;
struct netif *net_loop;
static struct list netifs = LIST_INIT(netifs);
static struct kmutex_simple stack_lock;
static struct kobj *net_event;
static struct thread *net_thread;
struct waitq net_config_wq;
const char net_hostname[] = "INFINITY95";
u32 net_rx_total, net_tx_total;
static struct list loop_q = LIST_INIT(loop_q);
static int loop_qlen;
static u32 pkts_live;

/* ------------------------------------------------------------------ locking */
void net_lock(void) { kmutex_lock(&stack_lock); }
void net_unlock(void) { kmutex_unlock(&stack_lock); }

/* Sleep on q with the stack lock released. Interrupts stay off from the
 * unlock until the thread is on the wait queue, so a wakeup issued by the
 * next lock holder cannot be lost. */
int net_sleep(struct waitq *q, u32 ms)
{
    u32 f = irq_save();
    kmutex_unlock(&stack_lock);
    int r = waitq_wait(q, ms);
    irq_restore(f);
    kmutex_lock(&stack_lock);
    return r;
}

bool net_interrupted(void)
{
    return current->terminate || (current->proc && current->proc->killed && !current->kernel_only);
}

void net_kick(void)
{
    if (net_event)
        event_set(net_event);
}

/* ------------------------------------------------------------------ packets */
struct pkt *pkt_alloc_raw(u32 cap)
{
    struct pkt *p = kmalloc(sizeof *p + cap);
    if (!p)
        return NULL;
    memset(p, 0, sizeof *p);
    list_init(&p->link);
    p->cap = cap;
    p->data = p->buf;
    pkts_live++;
    return p;
}

struct pkt *pkt_alloc(u32 payload)
{
    struct pkt *p = pkt_alloc_raw(PKT_HEADROOM + payload);
    if (p)
        p->data = p->buf + PKT_HEADROOM;
    return p;
}

void pkt_free(struct pkt *p)
{
    if (!p)
        return;
    pkts_live--;
    kfree(p);
}

/* ------------------------------------------------------------------ checksums */
u32 csum_add(u32 sum, const void *data, u32 len)
{
    const u8 *b = data;
    while (len > 1) {
        sum += (u32)((b[0] << 8) | b[1]);
        b += 2;
        len -= 2;
    }
    if (len)
        sum += (u32)b[0] << 8;
    return sum;
}

u16 csum_fold(u32 sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)~sum;
}

u32 csum_pseudo(u32 src, u32 dst, u8 proto, u32 len)
{
    return (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + proto + len;
}

/* ------------------------------------------------------------------ misc */
u32 net_random(void)
{
    static u32 state;
    if (!state)
        state = (u32)rdtsc() | 1;
    /* xorshift, stirred with the cycle counter */
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state ^ (u32)(rdtsc() >> 3);
}

u16 net_ephemeral_port(void)
{
    static u16 next;
    if (!next)
        next = 49152 + (u16)(net_random() % 8192);
    for (int tries = 0; tries < 16384; tries++) {
        u16 p = next++;
        if (next < 49152)
            next = 49152;
        if (!tcp_port_in_use(0, p, false))
            return p;
    }
    return 0;
}

/* ------------------------------------------------------------------ interfaces */
int netif_register(struct netif *nif)
{
    if (!nif->mtu)
        nif->mtu = ETH_MTU;
    list_add_tail(&netifs, &nif->node);
    if (nif->loopback) {
        net_loop = nif;
    } else if (!net_primary) {
        net_primary = nif;
        strlcpy(nif->name, "eth0", sizeof nif->name);
    }
    klog(LOG_NET, "%s: %s, driver %s, MAC " MACF ", irq %d", nif->name, nif->desc, nif->driver, MACA(nif->mac),
         nif->irq);
    return 0;
}

/* claim the device manager entry the PCI scan made for this card */
void netif_update_device(struct netif *nif, const char *status)
{
    struct device *d = device_get(nif->devid);
    if (!d)
        return;
    strlcpy(d->driver, nif->driver, sizeof d->driver);
    if (nif->irq > 0)
        d->irq = nif->irq;
    if (status)
        device_set_status(nif->devid, nif->up, nif->up ? 0 : 10, status);
}

void netif_irq(struct netif *nif)
{
    nif->irq_pending = 1;
    if (net_event)
        event_set(net_event);
}

void netif_rx(struct netif *nif, const u8 *frame, u32 len)
{
    if (len < ETH_HLEN || len > ETH_FRAME_MAX + 4) {
        nif->rx_errors++;
        return;
    }
    struct pkt *p = pkt_alloc_raw(len + 2);
    if (!p) {
        nif->rx_dropped++;
        return;
    }
    p->data = p->buf + 2;       /* keeps the IP header 4-byte aligned */
    memcpy(p->data, frame, len);
    p->len = len;
    p->nif = nif;
    nif->rx_packets++;
    nif->rx_bytes += len;
    net_rx_total++;
    eth_input(nif, p);
}

/* ------------------------------------------------------------------ loopback */
static int loop_xmit(struct netif *nif, const u8 *frame, u32 len)
{
    (void)nif;
    (void)frame;
    (void)len;
    return -1;      /* never called: ip_output hands loopback packets to loop_enqueue */
}

void loop_enqueue(struct pkt *p)
{
    if (loop_qlen >= 256) {
        net_loop->rx_dropped++;
        pkt_free(p);
        return;
    }
    net_loop->tx_packets++;
    net_loop->tx_bytes += p->len;
    list_add_tail(&loop_q, &p->link);
    loop_qlen++;
    net_kick();
}

static void loop_drain(void)
{
    /* bounded so a ping-pong between two local sockets cannot starve timers */
    for (int n = 0; n < 128 && !list_empty(&loop_q); n++) {
        struct pkt *p = container_of(loop_q.next, struct pkt, link);
        list_del(&p->link);
        loop_qlen--;
        p->nif = net_loop;
        net_loop->rx_packets++;
        net_loop->rx_bytes += p->len;
        ip_input(net_loop, p);
    }
    if (!list_empty(&loop_q))
        net_kick();
}

static struct netif loopback_if;

static void loopback_init(void)
{
    struct netif *lo = &loopback_if;
    strcpy(lo->name, "lo");
    strcpy(lo->desc, "Loopback interface");
    strcpy(lo->driver, "loop");
    lo->loopback = true;
    lo->mtu = ETH_MTU;
    lo->up = lo->link = true;
    lo->ip = IP_LOOPBACK;
    lo->mask = IP4(255, 0, 0, 0);
    lo->configured = true;
    lo->devid = -1;
    lo->irq = -1;
    lo->xmit = loop_xmit;
    netif_register(lo);
}

/* ------------------------------------------------------------------ the network thread */
static void net_thread_main(void *arg)
{
    (void)arg;
    u64 last_tick = 0;
    for (;;) {
        kwait_one(net_event, 10);
        net_lock();
        struct list *it;
        list_for_each(it, &netifs) {
            struct netif *nif = container_of(it, struct netif, node);
            if (nif->poll && nif->up) {
                nif->irq_pending = 0;
                nif->poll(nif);
            }
        }
        loop_drain();
        if (ticks - last_tick >= 10) {
            last_tick = ticks;
            tcp_timer();
            arp_timer();
            ip_timer();
            icmp_timer();
            dhcp_timer();
        }
        net_unlock();
    }
}

/* ------------------------------------------------------------------ init */
void net_init(void)
{
    kmutex_init(&stack_lock, "net");
    waitq_init(&net_config_wq);
    net_event = event_create(false, false);
    tcp_init();
    loopback_init();

    /* one Ethernet adapter drives the stack; the first one found wins */
    int found = ne2k_probe();
    if (!found)
        found = rtl8139_probe();
    if (!found)
        found = e1000_probe();
    if (!net_primary)
        klog(LOG_NET, "no supported network adapter found (NE2000 PCI, RTL8139, Intel 82540EM)");

    net_thread = thread_create_kernel("network", net_thread_main, NULL, 23);
    if (net_primary) {
        net_lock();
        dhcp_start(net_primary);
        net_unlock();
    }
}
