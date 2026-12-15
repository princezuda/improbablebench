/*
 * Ethernet framing and ARP.
 *
 * The ARP cache holds 32 entries. Resolving a new address queues up to
 * eight packets on the entry and broadcasts a request, retried once a
 * second; after three unanswered requests the queued packets are failed
 * back to their protocols as "host unreachable" (so a connect() or a ping
 * to a dead local address ends quickly) and the entry is dropped. Resolved
 * entries live 20 minutes and are refreshed in the background once they
 * are 10 minutes old and still in use.
 */
#include "net.h"

const u8 eth_broadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

#define ARP_ENTRIES 32
#define ARP_QMAX 8
#define ARP_RETRY_MS 1000
#define ARP_TRIES 3
#define ARP_LIFE_MS (20 * 60 * 1000)
#define ARP_REFRESH_MS (10 * 60 * 1000)

enum { ARP_FREE, ARP_PENDING, ARP_RESOLVED };

struct arp_entry {
    u32 ip;
    u8 mac[6];
    u8 state;
    u8 tries;
    u64 created;            /* resolved: when the mapping was learned */
    u64 next;               /* pending: next retry */
    u64 used;
    bool refreshing;
    struct netif *nif;
    struct list q;
    int qlen;
};

static struct arp_entry cache[ARP_ENTRIES];
static bool cache_ready;
void icmp_local_error(struct pkt *ip_packet, u8 type, u8 code);

static void cache_init(void)
{
    if (cache_ready)
        return;
    for (int i = 0; i < ARP_ENTRIES; i++)
        list_init(&cache[i].q);
    cache_ready = true;
}

/* ------------------------------------------------------------------ Ethernet */
int eth_output(struct netif *nif, struct pkt *p, const u8 *dst, u16 type)
{
    if (pkt_headroom(p) < ETH_HLEN) {
        pkt_free(p);
        return -WSAENOBUFS;
    }
    u8 *h = pkt_push(p, ETH_HLEN);
    memcpy(h, dst, 6);
    memcpy(h + 6, nif->mac, 6);
    put_be16(h + 12, type);
    int r = -WSAENETDOWN;
    if (nif->up && nif->xmit) {
        r = nif->xmit(nif, p->data, p->len);
        if (r >= 0) {
            nif->tx_packets++;
            nif->tx_bytes += p->len;
            net_tx_total++;
            r = 0;
        } else {
            nif->tx_errors++;
            r = -WSAENOBUFS;
        }
    }
    pkt_free(p);
    return r;
}

void eth_input(struct netif *nif, struct pkt *p)
{
    const u8 *h = p->data;
    bool mine = !memcmp(h, nif->mac, 6);
    bool bcast = !memcmp(h, eth_broadcast, 6);
    if (!mine && !bcast && !(h[0] & 1)) {
        pkt_free(p);        /* someone else's unicast */
        return;
    }
    u16 type = get_be16(h + 12);
    pkt_pull(p, ETH_HLEN);
    p->bcast = !mine;
    if (type == ETHERTYPE_IP)
        ip_input(nif, p);
    else if (type == ETHERTYPE_ARP)
        arp_input(nif, p);
    else
        pkt_free(p);
}

/* ------------------------------------------------------------------ ARP messages */
static void arp_send(struct netif *nif, u16 op, const u8 *tha, u32 tpa, const u8 *eth_dst)
{
    struct pkt *p = pkt_alloc(28);
    if (!p)
        return;
    u8 *a = pkt_put(p, 28);
    put_be16(a, 1);                 /* Ethernet */
    put_be16(a + 2, ETHERTYPE_IP);
    a[4] = 6;
    a[5] = 4;
    put_be16(a + 6, op);
    memcpy(a + 8, nif->mac, 6);
    put_be32(a + 14, nif->ip);
    if (tha)
        memcpy(a + 18, tha, 6);
    else
        memset(a + 18, 0, 6);
    put_be32(a + 24, tpa);
    eth_output(nif, p, eth_dst, ETHERTYPE_ARP);
}

static void arp_request(struct netif *nif, u32 ip) { arp_send(nif, 1, NULL, ip, eth_broadcast); }

/* gratuitous ARP when an address is taken */
void arp_announce(struct netif *nif)
{
    if (nif->ip)
        arp_send(nif, 1, NULL, nif->ip, eth_broadcast);
}

static struct arp_entry *arp_find(u32 ip)
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (cache[i].state != ARP_FREE && cache[i].ip == ip)
            return &cache[i];
    return NULL;
}

static void drop_queue(struct arp_entry *e, bool report)
{
    while (!list_empty(&e->q)) {
        struct pkt *p = container_of(e->q.next, struct pkt, link);
        list_del(&p->link);
        if (report)
            icmp_local_error(p, ICMP_UNREACH, ICMP_UNREACH_HOST);
        pkt_free(p);
    }
    e->qlen = 0;
}

static struct arp_entry *arp_alloc(void)
{
    struct arp_entry *victim = NULL;
    for (int i = 0; i < ARP_ENTRIES; i++) {
        struct arp_entry *e = &cache[i];
        if (e->state == ARP_FREE)
            return e;
        /* prefer evicting the least recently used resolved entry */
        if (e->state == ARP_RESOLVED && (!victim || victim->state != ARP_RESOLVED || e->used < victim->used))
            victim = e;
        else if (!victim)
            victim = e;
    }
    drop_queue(victim, false);
    victim->state = ARP_FREE;
    return victim;
}

static void flush_pending(struct arp_entry *e)
{
    while (!list_empty(&e->q)) {
        struct pkt *p = container_of(e->q.next, struct pkt, link);
        list_del(&p->link);
        e->qlen--;
        eth_output(e->nif, p, e->mac, ETHERTYPE_IP);
    }
    e->qlen = 0;
}

static void arp_learn(struct netif *nif, u32 ip, const u8 *mac, bool create)
{
    struct arp_entry *e = arp_find(ip);
    if (!e) {
        if (!create)
            return;
        e = arp_alloc();
        e->ip = ip;
        e->qlen = 0;
        list_init(&e->q);
        e->used = ticks;
    }
    bool was_pending = e->state == ARP_PENDING;
    memcpy(e->mac, mac, 6);
    e->state = ARP_RESOLVED;
    e->nif = nif;
    e->created = ticks;
    e->refreshing = false;
    e->tries = 0;
    if (was_pending)
        klog(LOG_NET, "arp: " IPF " is at " MACF, IPA(ip), MACA(mac));
    flush_pending(e);
}

void arp_input(struct netif *nif, struct pkt *p)
{
    cache_init();
    if (p->len < 28) {
        pkt_free(p);
        return;
    }
    const u8 *a = p->data;
    if (get_be16(a) != 1 || get_be16(a + 2) != ETHERTYPE_IP || a[4] != 6 || a[5] != 4) {
        pkt_free(p);
        return;
    }
    u16 op = get_be16(a + 6);
    u8 sha[6];
    memcpy(sha, a + 8, 6);
    u32 spa = get_be32(a + 14);
    u32 tpa = get_be32(a + 24);
    pkt_free(p);
    if (!nif->ip || !spa)
        return;
    if (spa == nif->ip) {
        if (memcmp(sha, nif->mac, 6))
            klog(LOG_NET, "arp: address conflict: " IPF " is also used by " MACF, IPA(spa), MACA(sha));
        return;
    }
    bool for_us = tpa == nif->ip;
    arp_learn(nif, spa, sha, for_us);
    if (for_us && op == 1)
        arp_send(nif, 2, sha, spa, sha);
}

/* send p (an IP packet) to nexthop, resolving its hardware address */
int arp_output(struct netif *nif, u32 nexthop, struct pkt *p)
{
    cache_init();
    if (nexthop == IP_BROADCAST || (nif->mask && (nexthop | nif->mask) == IP_BROADCAST && nif->ip))
        return eth_output(nif, p, eth_broadcast, ETHERTYPE_IP);
    if ((nexthop >> 28) == 0xE) {
        /* IPv4 multicast maps onto 01:00:5e */
        u8 m[6] = { 0x01, 0x00, 0x5E, (u8)((nexthop >> 16) & 0x7F), (u8)(nexthop >> 8), (u8)nexthop };
        return eth_output(nif, p, m, ETHERTYPE_IP);
    }
    struct arp_entry *e = arp_find(nexthop);
    if (e && e->state == ARP_RESOLVED) {
        e->used = ticks;
        if (ticks - e->created > ARP_REFRESH_MS && !e->refreshing) {
            e->refreshing = true;
            e->next = ticks + ARP_RETRY_MS;
            arp_request(nif, nexthop);
        }
        return eth_output(nif, p, e->mac, ETHERTYPE_IP);
    }
    if (!e) {
        e = arp_alloc();
        e->ip = nexthop;
        e->state = ARP_PENDING;
        e->nif = nif;
        e->tries = 1;
        e->next = ticks + ARP_RETRY_MS;
        e->used = ticks;
        e->qlen = 0;
        list_init(&e->q);
        arp_request(nif, nexthop);
    }
    if (e->qlen >= ARP_QMAX) {
        struct pkt *old = container_of(e->q.next, struct pkt, link);
        list_del(&old->link);
        e->qlen--;
        pkt_free(old);
        nif->tx_errors++;
    }
    list_add_tail(&e->q, &p->link);
    e->qlen++;
    return 0;
}

void arp_timer(void)
{
    if (!cache_ready)
        return;
    for (int i = 0; i < ARP_ENTRIES; i++) {
        struct arp_entry *e = &cache[i];
        if (e->state == ARP_PENDING && ticks >= e->next) {
            if (e->tries < ARP_TRIES) {
                e->tries++;
                e->next = ticks + ARP_RETRY_MS;
                arp_request(e->nif, e->ip);
            } else {
                klog(LOG_NET, "arp: no answer from " IPF ", %d queued packets dropped", IPA(e->ip), e->qlen);
                e->state = ARP_FREE;
                drop_queue(e, true);
            }
        } else if (e->state == ARP_RESOLVED) {
            if (e->refreshing && ticks >= e->next) {
                /* keep using the old mapping; try again later */
                e->refreshing = false;
                e->created = ticks - ARP_REFRESH_MS + 30000;
            }
            if (ticks - e->created > ARP_LIFE_MS) {
                e->state = ARP_FREE;
                drop_queue(e, false);
            }
        }
    }
}

void arp_flush(void)
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (cache[i].state != ARP_FREE) {
            drop_queue(&cache[i], false);
            cache[i].state = ARP_FREE;
        }
}
