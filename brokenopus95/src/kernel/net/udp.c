/*
 * UDP. A pcb is an endpoint with a receive upcall; sockets, the DHCP client
 * and the DNS resolver are all pcb owners. Unicast datagrams go to the most
 * specific match (connected beats bound-to-address beats wildcard);
 * broadcasts are copied to every matching pcb. A datagram for a port no one
 * holds is answered with ICMP port unreachable.
 */
#include "net.h"

static struct list udp_pcbs = LIST_INIT(udp_pcbs);
static int npcbs;
static u32 udp_in, udp_out, udp_noport, udp_badsum;

struct udp_pcb *udp_new(void (*recv)(struct udp_pcb *, struct pkt *), void *ctx)
{
    struct udp_pcb *pcb = kzalloc(sizeof *pcb);
    if (!pcb)
        return NULL;
    pcb->recv = recv;
    pcb->ctx = ctx;
    pcb->ttl = IP_DEFAULT_TTL;
    list_add_tail(&udp_pcbs, &pcb->link);
    npcbs++;
    return pcb;
}

void udp_free(struct udp_pcb *pcb)
{
    if (!pcb)
        return;
    list_del(&pcb->link);
    npcbs--;
    kfree(pcb);
}

int udp_count(void) { return npcbs; }

static bool port_taken(struct udp_pcb *self, u32 ip, u16 port, bool reuse)
{
    struct list *it;
    list_for_each(it, &udp_pcbs) {
        struct udp_pcb *o = container_of(it, struct udp_pcb, link);
        if (o == self || o->lport != port)
            continue;
        if (o->lip && ip && o->lip != ip)
            continue;
        if (reuse && o->reuse)
            continue;
        return true;
    }
    return false;
}

int udp_bind(struct udp_pcb *pcb, u32 ip, u16 port)
{
    if (ip && !ip_is_local(ip) && !ip_is_broadcast(ip))
        return -WSAEADDRNOTAVAIL;
    if (!port) {
        for (int tries = 0; tries < 16384 && !port; tries++) {
            u16 c = net_ephemeral_port();
            if (c && !port_taken(pcb, ip, c, false))
                port = c;
        }
        if (!port)
            return -WSAEADDRINUSE;
    } else if (port_taken(pcb, ip, port, pcb->reuse)) {
        return -WSAEADDRINUSE;
    }
    pcb->lip = ip;
    pcb->lport = port;
    return 0;
}

int udp_connect(struct udp_pcb *pcb, u32 ip, u16 port)
{
    if (!ip && !port) {
        pcb->rip = 0;
        pcb->rport = 0;
        return 0;
    }
    if (!pcb->lport) {
        int r = udp_bind(pcb, 0, 0);
        if (r < 0)
            return r;
    }
    pcb->rip = ip;
    pcb->rport = port;
    pcb->so_error = 0;
    return 0;
}

int udp_send(struct udp_pcb *pcb, struct pkt *p, u32 dst, u16 dport)
{
    if (!pcb->lport) {
        int r = udp_bind(pcb, 0, 0);
        if (r < 0) {
            pkt_free(p);
            return r;
        }
    }
    if (ip_is_broadcast(dst) && !pcb->broadcast) {
        pkt_free(p);
        return -WSAEACCES;
    }
    u32 src = pcb->lip && !ip_is_broadcast(pcb->lip) ? pcb->lip : ip_source_for(dst);
    u32 len = p->len + 8;
    if (len > 65535 - IP_HLEN) {
        pkt_free(p);
        return -WSAEMSGSIZE;
    }
    u8 *h = pkt_push(p, 8);
    put_be16(h, pcb->lport);
    put_be16(h + 2, dport);
    put_be16(h + 4, (u16)len);
    put_be16(h + 6, 0);
    u16 sum = csum_fold(csum_add(csum_pseudo(src, dst, IPPROTO_UDP, len), h, len));
    put_be16(h + 6, sum ? sum : 0xFFFF);
    udp_out++;
    return ip_output(p, src, dst, IPPROTO_UDP, pcb->ttl, pcb->tos, false);
}

int udp_sendto_buf(struct udp_pcb *pcb, const void *data, u32 len, u32 dst, u16 dport)
{
    struct pkt *p = pkt_alloc(len + 8);
    if (!p)
        return -WSAENOBUFS;
    memcpy(pkt_put(p, len), data, len);
    return udp_send(pcb, p, dst, dport);
}

static int match_score(struct udp_pcb *pcb, struct pkt *p)
{
    if (pcb->lport != p->dport)
        return -1;
    if (pcb->lip && pcb->lip != p->dst && !(p->bcast && ip_is_broadcast(pcb->lip)))
        return -1;
    if (pcb->rport && (pcb->rip != p->src || pcb->rport != p->sport))
        return -1;
    return (pcb->lip ? 1 : 0) + (pcb->rport ? 2 : 0);
}

void udp_input(struct pkt *p)
{
    udp_in++;
    if (p->len < 8)
        goto drop;
    u8 *h = p->data;
    u32 ulen = get_be16(h + 4);
    if (ulen < 8 || ulen > p->len)
        goto drop;
    p->len = ulen;
    if (get_be16(h + 6) && csum_fold(csum_add(csum_pseudo(p->src, p->dst, IPPROTO_UDP, ulen), h, ulen)) != 0) {
        udp_badsum++;
        goto drop;
    }
    p->sport = get_be16(h);
    p->dport = get_be16(h + 2);
    pkt_pull(p, 8);
    struct list *it, *tmp;
    if (p->bcast) {
        /* every listener on the port gets its own copy */
        struct udp_pcb *last = NULL;
        list_for_each_safe(it, tmp, &udp_pcbs) {
            struct udp_pcb *pcb = container_of(it, struct udp_pcb, link);
            if (match_score(pcb, p) < 0)
                continue;
            if (last) {
                struct pkt *c = pkt_alloc_raw(p->len);
                if (c) {
                    memcpy(c->data, p->data, p->len);
                    c->len = p->len;
                    c->src = p->src;
                    c->dst = p->dst;
                    c->sport = p->sport;
                    c->dport = p->dport;
                    c->bcast = 1;
                    c->nif = p->nif;
                    last->recv(last, c);
                }
            }
            last = pcb;
        }
        if (last) {
            last->recv(last, p);
            return;
        }
        goto drop;
    }
    struct udp_pcb *best = NULL;
    int best_score = -1;
    list_for_each(it, &udp_pcbs) {
        struct udp_pcb *pcb = container_of(it, struct udp_pcb, link);
        int s = match_score(pcb, p);
        if (s > best_score) {
            best = pcb;
            best_score = s;
        }
    }
    if (best) {
        best->recv(best, p);
        return;
    }
    udp_noport++;
    if (ip_is_local(p->dst))
        icmp_send_error(p, ICMP_UNREACH, ICMP_UNREACH_PORT);
drop:
    pkt_free(p);
}

void udp_icmp_error(u32 dst, u16 dport, u32 src, u16 sport, int err)
{
    struct list *it;
    list_for_each(it, &udp_pcbs) {
        struct udp_pcb *pcb = container_of(it, struct udp_pcb, link);
        if (pcb->lport != sport || (pcb->lip && pcb->lip != src))
            continue;
        if (pcb->rport && (pcb->rip != dst || pcb->rport != dport))
            continue;
        if (pcb->error)
            pcb->error(pcb, err);
        else if (pcb->rport)
            pcb->so_error = err;
    }
}
