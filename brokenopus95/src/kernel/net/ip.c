/*
 * IPv4: header validation, delivery to ICMP/UDP/TCP, routing (one Ethernet
 * interface with a default gateway, plus loopback), output fragmentation
 * and fragment reassembly.
 *
 * Reassembly keeps up to four datagrams in flight. Each has a 64 KB buffer
 * and a bitmap of the 8-byte blocks received, so duplicated or overlapping
 * fragments are harmless; incomplete datagrams are discarded after 15 s.
 */
#include "net.h"

void loop_enqueue(struct pkt *p);

#define REASM_SLOTS 4
#define REASM_MAX 65535
#define REASM_TIMEOUT_MS 15000

struct reasm {
    bool used;
    u32 src, dst;
    u16 id;
    u8 proto;
    u8 hdr[60];
    u32 hlen;               /* 0 until the first fragment (offset 0) arrives */
    u32 total;              /* payload length, 0 until the last fragment arrives */
    u8 *data;
    u8 *map;                /* one bit per 8-byte block */
    u64 expire;
    struct netif *nif;
};

static struct reasm reasm[REASM_SLOTS];
static u16 ip_id;
u32 ip_stats_reasm_ok, ip_stats_frag_out;

/* ------------------------------------------------------------------ addressing */
bool ip_is_local(u32 addr)
{
    if ((addr >> 24) == 127)
        return true;
    return net_primary && net_primary->ip && addr == net_primary->ip;
}

bool ip_is_broadcast(u32 addr)
{
    if (addr == IP_BROADCAST)
        return true;
    struct netif *n = net_primary;
    return n && n->ip && n->mask && addr == (n->ip | ~n->mask);
}

struct netif *ip_route(u32 dst, u32 *nexthop)
{
    *nexthop = dst;
    if ((dst >> 24) == 127)
        return net_loop;
    struct netif *n = net_primary;
    if (n && n->ip && dst == n->ip)
        return net_loop;
    if (!n || !n->up)
        return NULL;
    if (dst == IP_BROADCAST || (dst >> 28) == 0xE)
        return n;
    if (!n->ip)
        return NULL;
    if ((dst & n->mask) == (n->ip & n->mask))
        return n;
    if (n->gw) {
        *nexthop = n->gw;
        return n;
    }
    return NULL;
}

u32 ip_source_for(u32 dst)
{
    u32 nh;
    struct netif *n = ip_route(dst, &nh);
    if (!n)
        return 0;
    if (n == net_loop)
        return (dst >> 24) == 127 ? IP_LOOPBACK : dst;
    return n->ip;
}

/* ------------------------------------------------------------------ output */
static void build_header(u8 *h, u32 len, u16 id, u16 frag, u8 ttl, u8 tos, u8 proto, u32 src, u32 dst)
{
    h[0] = 0x45;
    h[1] = tos;
    put_be16(h + 2, (u16)len);
    put_be16(h + 4, id);
    put_be16(h + 6, frag);
    h[8] = ttl;
    h[9] = proto;
    put_be16(h + 10, 0);
    put_be32(h + 12, src);
    put_be32(h + 16, dst);
    put_be16(h + 10, csum_fold(csum_add(0, h, IP_HLEN)));
}

static int send_frame(struct netif *nif, u32 nexthop, struct pkt *p)
{
    if (nif->loopback) {
        loop_enqueue(p);
        return 0;
    }
    return arp_output(nif, nexthop, p);
}

int ip_output(struct pkt *p, u32 src, u32 dst, u8 proto, u8 ttl, u8 tos, bool df)
{
    u32 nexthop;
    struct netif *nif = ip_route(dst, &nexthop);
    if (!nif) {
        pkt_free(p);
        return (net_primary && !net_primary->ip) ? -WSAENETDOWN : -WSAENETUNREACH;
    }
    if (!src)
        src = nif == net_loop ? ((dst >> 24) == 127 ? IP_LOOPBACK : dst) : nif->ip;
    if (!ttl)
        ttl = IP_DEFAULT_TTL;
    u16 id = ++ip_id;
    u32 plen = p->len;
    if (plen + IP_HLEN <= nif->mtu) {
        if (pkt_headroom(p) < IP_HLEN + ETH_HLEN) {
            pkt_free(p);
            return -WSAENOBUFS;
        }
        u8 *h = pkt_push(p, IP_HLEN);
        build_header(h, plen + IP_HLEN, id, df ? 0x4000 : 0, ttl, tos, proto, src, dst);
        return send_frame(nif, nexthop, p);
    }
    if (df || plen > REASM_MAX - IP_HLEN) {
        pkt_free(p);
        return -WSAEMSGSIZE;
    }
    /* split into fragments carrying a multiple of 8 payload bytes each */
    u32 per = (nif->mtu - IP_HLEN) & ~7u;
    int r = 0;
    for (u32 off = 0; off < plen; off += per) {
        u32 n = MIN(per, plen - off);
        struct pkt *f = pkt_alloc(n);
        if (!f) {
            r = -WSAENOBUFS;
            break;
        }
        memcpy(pkt_put(f, n), p->data + off, n);
        u16 frag = (u16)(off / 8) | (off + n < plen ? 0x2000 : 0);
        u8 *h = pkt_push(f, IP_HLEN);
        build_header(h, n + IP_HLEN, id, frag, ttl, tos, proto, src, dst);
        ip_stats_frag_out++;
        r = send_frame(nif, nexthop, f);
        if (r < 0)
            break;
    }
    pkt_free(p);
    return r;
}

/* ------------------------------------------------------------------ reassembly */
static void reasm_free(struct reasm *r)
{
    kfree(r->data);
    kfree(r->map);
    memset(r, 0, sizeof *r);
}

static bool reasm_complete(struct reasm *r)
{
    if (!r->hlen || !r->total)
        return false;
    u32 blocks = (r->total + 7) / 8;
    for (u32 b = 0; b < blocks; b++)
        if (!(r->map[b >> 3] & (1 << (b & 7))))
            return false;
    return true;
}

/* returns the reassembled datagram (data at its IP header) or NULL */
static struct pkt *ip_reassemble(struct netif *nif, struct pkt *p)
{
    u8 *h = p->data;
    u32 ihl = (h[0] & 15) * 4;
    u32 src = get_be32(h + 12), dst = get_be32(h + 16);
    u16 id = get_be16(h + 4);
    u16 frag = get_be16(h + 6);
    u32 off = (frag & 0x1FFF) * 8;
    bool more = (frag & 0x2000) != 0;
    u32 n = p->len - ihl;
    if (off + n > REASM_MAX || (more && (n & 7)) || !n) {
        pkt_free(p);
        return NULL;
    }
    struct reasm *r = NULL, *slot = NULL;
    for (int i = 0; i < REASM_SLOTS; i++) {
        struct reasm *c = &reasm[i];
        if (c->used && c->src == src && c->dst == dst && c->id == id && c->proto == h[9]) {
            r = c;
            break;
        }
        if (!c->used && !slot)
            slot = c;
    }
    if (!r) {
        if (!slot) {
            /* all slots busy: evict the one closest to expiry */
            slot = &reasm[0];
            for (int i = 1; i < REASM_SLOTS; i++)
                if (reasm[i].expire < slot->expire)
                    slot = &reasm[i];
            reasm_free(slot);
        }
        r = slot;
        r->data = kmalloc(REASM_MAX);
        r->map = kzalloc(REASM_MAX / 64 + 1);
        if (!r->data || !r->map) {
            reasm_free(r);
            pkt_free(p);
            return NULL;
        }
        r->used = true;
        r->src = src;
        r->dst = dst;
        r->id = id;
        r->proto = h[9];
        r->nif = nif;
        r->expire = ticks + REASM_TIMEOUT_MS;
    }
    memcpy(r->data + off, h + ihl, n);
    for (u32 b = off / 8; b < (off + n + 7) / 8; b++)
        r->map[b >> 3] |= (u8)(1 << (b & 7));
    if (off == 0) {
        memcpy(r->hdr, h, ihl);
        r->hlen = ihl;
    }
    if (!more)
        r->total = off + n;
    pkt_free(p);
    if (!reasm_complete(r))
        return NULL;
    struct pkt *whole = pkt_alloc_raw(r->hlen + r->total);
    if (whole) {
        memcpy(whole->data, r->hdr, r->hlen);
        memcpy(whole->data + r->hlen, r->data, r->total);
        whole->len = r->hlen + r->total;
        put_be16(whole->data + 2, (u16)MIN(whole->len, 0xFFFFu));
        put_be16(whole->data + 6, 0);
        whole->nif = nif;
        ip_stats_reasm_ok++;
    }
    reasm_free(r);
    return whole;
}

void ip_timer(void)
{
    for (int i = 0; i < REASM_SLOTS; i++)
        if (reasm[i].used && ticks >= reasm[i].expire) {
            klog(LOG_NET, "ip: reassembly of datagram %u from " IPF " timed out", reasm[i].id, IPA(reasm[i].src));
            reasm_free(&reasm[i]);
        }
}

/* ------------------------------------------------------------------ input */
void ip_input(struct netif *nif, struct pkt *p)
{
    if (p->len < IP_HLEN)
        goto drop;
    u8 *h = p->data;
    u32 ihl = (h[0] & 15) * 4;
    if ((h[0] >> 4) != 4 || ihl < IP_HLEN || ihl > p->len)
        goto drop;
    u32 total = get_be16(h + 2);
    if (total < ihl || total > p->len)
        goto drop;
    if (!nif->loopback && csum_fold(csum_add(0, h, ihl)) != 0)
        goto drop;
    p->len = total;         /* strip Ethernet padding */
    u32 dst = get_be32(h + 16);
    bool bcast = ip_is_broadcast(dst) || (dst >> 28) == 0xE;
    bool local = ip_is_local(dst);
    /* an unconfigured interface accepts unicast so the DHCP offer gets in */
    if (!local && !bcast && !(nif->ip == 0 && !nif->loopback))
        goto drop;
    if (get_be16(h + 6) & 0x3FFF) {
        p = ip_reassemble(nif, p);
        if (!p)
            return;
        h = p->data;
        ihl = (h[0] & 15) * 4;
    }
    p->nh = h;
    p->src = get_be32(h + 12);
    p->dst = dst;
    p->proto = h[9];
    p->ttl = h[8];
    p->bcast = p->bcast || bcast;
    p->nif = nif;
    pkt_pull(p, ihl);
    switch (p->proto) {
    case IPPROTO_ICMP:
        icmp_input(p);
        return;
    case IPPROTO_TCP:
        tcp_input(p);
        return;
    case IPPROTO_UDP:
        udp_input(p);
        return;
    default:
        if (local && !p->bcast)
            icmp_send_error(p, ICMP_UNREACH, ICMP_UNREACH_PROTO);
        break;
    }
drop:
    pkt_free(p);
}
