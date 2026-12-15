/*
 * ICMP: answers echo requests, sends echo requests for SYS_PING, generates
 * destination-unreachable errors, and routes incoming errors (and local
 * ones, such as an ARP resolution that got no answer) to the ping, TCP or
 * UDP endpoint that caused them.
 */
#include "net.h"
#include "infsys.h"

struct ping_wait {
    struct list link;
    u32 dst;
    u16 id, seq;
    u64 sent_us;
    bool done;
    struct inf_pingreply res;
    struct waitq wq;
};

static struct list pings = LIST_INIT(pings);
static u16 ping_ids;
static u32 icmp_in, icmp_out, icmp_err_in;
void raw_icmp_input(struct pkt *p);

/* ------------------------------------------------------------------ errors */
static int unreach_to_error(u8 type, u8 code, bool *hard)
{
    *hard = false;
    if (type == ICMP_TIMXCEED)
        return WSAEHOSTUNREACH;
    switch (code) {
    case ICMP_UNREACH_NET:
    case 6:     /* destination network unknown */
        return WSAENETUNREACH;
    case ICMP_UNREACH_PROTO:
    case ICMP_UNREACH_PORT:
        *hard = true;
        return WSAECONNREFUSED;
    case ICMP_UNREACH_NEEDFRAG:
        return WSAEMSGSIZE;
    default:
        return WSAEHOSTUNREACH;
    }
}

/* an error report about one of our datagrams: inner = its IP header + at least 8 bytes */
static void dispatch_error(u8 type, u8 code, u32 from, const u8 *inner, u32 len)
{
    if (len < IP_HLEN + 8)
        return;
    u32 ihl = (inner[0] & 15) * 4;
    if ((inner[0] >> 4) != 4 || ihl < IP_HLEN || len < ihl + 8)
        return;
    u8 proto = inner[9];
    u32 isrc = get_be32(inner + 12), idst = get_be32(inner + 16);
    const u8 *t = inner + ihl;
    bool hard;
    int err = unreach_to_error(type, code, &hard);
    if (type == ICMP_UNREACH && code == ICMP_UNREACH_NEEDFRAG)
        return;     /* we never set DF on anything large */
    switch (proto) {
    case IPPROTO_ICMP: {
        if (t[0] != ICMP_ECHO)
            return;
        u16 id = get_be16(t + 4), seq = get_be16(t + 6);
        struct list *it;
        list_for_each(it, &pings) {
            struct ping_wait *w = container_of(it, struct ping_wait, link);
            if (w->id == id && w->seq == seq && !w->done) {
                w->res.rtt_us = (u32)(time_us() - w->sent_us);
                w->res.from = net_swap32(from);
                w->res.type = type;
                w->res.code = code;
                w->res.ttl = 0;
                w->res.bytes = 0;
                w->done = true;
                waitq_wake_all(&w->wq);
            }
        }
        break;
    }
    case IPPROTO_TCP:
        tcp_icmp_error(idst, get_be16(t + 2), isrc, get_be16(t), err, hard);
        break;
    case IPPROTO_UDP:
        udp_icmp_error(idst, get_be16(t + 2), isrc, get_be16(t), type == ICMP_UNREACH && code == ICMP_UNREACH_PORT
                                                                      ? WSAECONNRESET : err);
        break;
    }
}

/* the local stack gave up on a packet (ARP failure): report it like a remote error */
void icmp_local_error(struct pkt *ip_packet, u8 type, u8 code)
{
    u32 me = net_primary ? net_primary->ip : 0;
    dispatch_error(type, code, me, ip_packet->data, ip_packet->len);
}

void icmp_send_error(struct pkt *orig, u8 type, u8 code)
{
    if (!orig->nh || orig->bcast)
        return;
    const u8 *oh = orig->nh;
    u32 ihl = (oh[0] & 15) * 4;
    /* never report an error about an ICMP error */
    if (oh[9] == IPPROTO_ICMP && oh[ihl] != ICMP_ECHO && oh[ihl] != ICMP_ECHOREPLY)
        return;
    if (get_be16(oh + 6) & 0x1FFF)
        return;     /* only about first fragments */
    u32 src = get_be32(oh + 12);
    if (!src || ip_is_broadcast(src) || (src >> 28) == 0xE)
        return;
    u32 quote = MIN((u32)get_be16(oh + 2), ihl + 8);
    struct pkt *p = pkt_alloc(8 + quote);
    if (!p)
        return;
    u8 *d = pkt_put(p, 8 + quote);
    d[0] = type;
    d[1] = code;
    put_be16(d + 2, 0);
    put_be32(d + 4, 0);
    memcpy(d + 8, oh, quote);
    put_be16(d + 2, csum_fold(csum_add(0, d, 8 + quote)));
    icmp_out++;
    ip_output(p, orig->dst && !ip_is_broadcast(orig->dst) ? orig->dst : 0, src, IPPROTO_ICMP, 64, 0, false);
}

/* ------------------------------------------------------------------ input */
void icmp_input(struct pkt *p)
{
    icmp_in++;
    if (p->len < 8 || csum_fold(csum_add(0, p->data, p->len)) != 0) {
        pkt_free(p);
        return;
    }
    raw_icmp_input(p);
    u8 *d = p->data;
    switch (d[0]) {
    case ICMP_ECHO: {
        if (p->bcast)
            break;
        struct pkt *r = pkt_alloc(p->len);
        if (!r)
            break;
        u8 *e = pkt_put(r, p->len);
        memcpy(e, d, p->len);
        e[0] = ICMP_ECHOREPLY;
        e[1] = 0;
        put_be16(e + 2, 0);
        put_be16(e + 2, csum_fold(csum_add(0, e, r->len)));
        icmp_out++;
        ip_output(r, p->dst, p->src, IPPROTO_ICMP, 0, 0, false);
        break;
    }
    case ICMP_ECHOREPLY: {
        u16 id = get_be16(d + 4), seq = get_be16(d + 6);
        struct list *it;
        list_for_each(it, &pings) {
            struct ping_wait *w = container_of(it, struct ping_wait, link);
            if (w->id == id && w->seq == seq && !w->done && (w->dst == p->src || ip_is_broadcast(w->dst))) {
                w->res.rtt_us = (u32)(time_us() - w->sent_us);
                w->res.from = net_swap32(p->src);
                w->res.ttl = p->ttl;
                w->res.type = ICMP_ECHOREPLY;
                w->res.code = 0;
                w->res.bytes = p->len - 8;
                w->done = true;
                waitq_wake_all(&w->wq);
            }
        }
        break;
    }
    case ICMP_UNREACH:
    case ICMP_TIMXCEED:
        icmp_err_in++;
        dispatch_error(d[0], d[1], p->src, d + 8, p->len - 8);
        break;
    default:
        break;
    }
    pkt_free(p);
}

void icmp_timer(void) {}

/* ------------------------------------------------------------------ ping */
int icmp_ping(u32 dst, u16 seq, u32 size, u8 ttl, u32 timeout_ms, struct inf_pingreply *out)
{
    static const char pattern[] = "abcdefghijklmnopqrstuvwabcdefghi";
    if (size > 65500)
        return -WSAEMSGSIZE;
    struct pkt *p = pkt_alloc(8 + size);
    if (!p)
        return -WSAENOBUFS;
    struct ping_wait w;
    memset(&w, 0, sizeof w);
    waitq_init(&w.wq);
    w.dst = dst;
    w.id = 0x4000 | (++ping_ids & 0x3FFF);
    w.seq = seq;
    u8 *d = pkt_put(p, 8 + size);
    d[0] = ICMP_ECHO;
    d[1] = 0;
    put_be16(d + 2, 0);
    put_be16(d + 4, w.id);
    put_be16(d + 6, seq);
    for (u32 i = 0; i < size; i++)
        d[8 + i] = (u8)pattern[i % 32];
    put_be16(d + 2, csum_fold(csum_add(0, d, 8 + size)));
    list_add_tail(&pings, &w.link);
    w.sent_us = time_us();
    icmp_out++;
    int r = ip_output(p, 0, dst, IPPROTO_ICMP, ttl, 0, false);
    if (r < 0) {
        list_del(&w.link);
        return r;
    }
    u64 end = ticks + timeout_ms;
    while (!w.done && ticks < end && !net_interrupted())
        net_sleep(&w.wq, (u32)MIN(end - ticks, 100ull));
    list_del(&w.link);
    if (!w.done)
        return -ERROR_TIMEOUT_NET;
    *out = w.res;
    return 0;
}
