/*
 * DHCP client (RFC 2131): DISCOVER -> OFFER -> REQUEST -> ACK, lease
 * renewal at T1 (unicast to the server), rebinding at T2 (broadcast), and
 * expiry. If no server has answered within six seconds the interface is
 * given the static fallback 10.0.2.15/24, gateway 10.0.2.2, DNS 10.0.2.3
 * (the QEMU user-network defaults) so the machine is usable, and discovery
 * continues in the background every 30 seconds; a lease that arrives later
 * replaces the fallback.
 */
#include "net.h"

enum { D_OFF, D_SELECTING, D_REQUESTING, D_BOUND, D_RENEWING, D_REBINDING };
static const char *dstate_names[] = { "off", "selecting", "requesting", "bound", "renewing", "rebinding" };

#define DHCP_SERVER_PORT 67
#define DHCP_CLIENT_PORT 68
#define DHCP_FALLBACK_MS 6000
#define DHCP_BACKGROUND_MS 30000

#define DHCPDISCOVER 1
#define DHCPOFFER 2
#define DHCPREQUEST 3
#define DHCPDECLINE 4
#define DHCPACK 5
#define DHCPNAK 6
#define DHCPRELEASE 7

static struct {
    int state;
    struct netif *nif;
    struct udp_pcb *pcb;
    u32 xid;
    u32 offer_ip, server;
    u32 lease, t1, t2;          /* seconds */
    int tries;
    u64 next;                   /* next transmission */
    u64 started;                /* this discovery round began */
    u64 bound_at;
    bool fallback;              /* running on the static fallback address */
} dh;

static void configure(u32 ip, u32 mask, u32 gw, u32 dns1, u32 dns2, bool from_dhcp)
{
    struct netif *n = dh.nif;
    bool changed = n->ip != ip;
    if (changed && n->ip)
        arp_flush();
    n->ip = ip;
    n->mask = mask ? mask : IP4(255, 255, 255, 0);
    n->gw = gw;
    n->dns[0] = dns1;
    n->dns[1] = dns2;
    n->dhcp = from_dhcp;
    n->configured = true;
    if (changed)
        arp_announce(n);
    waitq_wake_all(&net_config_wq);
}

static void unconfigure(void)
{
    struct netif *n = dh.nif;
    klog(LOG_NET, "dhcp: releasing " IPF, IPA(n->ip));
    n->ip = n->mask = n->gw = 0;
    n->dns[0] = n->dns[1] = 0;
    n->dhcp = false;
    n->configured = false;
    arp_flush();
}

/* ------------------------------------------------------------------ messages */
static u8 *opt(u8 *o, u8 code, u8 len, const void *data)
{
    o[0] = code;
    o[1] = len;
    memcpy(o + 2, data, len);
    return o + 2 + len;
}

static void send_msg(u8 type)
{
    struct netif *n = dh.nif;
    u8 msg[548];
    memset(msg, 0, sizeof msg);
    msg[0] = 1;             /* BOOTREQUEST */
    msg[1] = 1;             /* Ethernet */
    msg[2] = 6;
    put_be32(msg + 4, dh.xid);
    put_be16(msg + 8, (u16)MIN((ticks - dh.started) / 1000, 65535ull));
    bool renewing = dh.state == D_RENEWING || dh.state == D_REBINDING;
    if (!renewing)
        put_be16(msg + 10, 0x8000);     /* please broadcast: we have no address yet */
    if (renewing)
        put_be32(msg + 12, n->ip);      /* ciaddr */
    memcpy(msg + 28, n->mac, 6);
    put_be32(msg + 236, 0x63825363);    /* magic cookie */
    u8 *o = msg + 240;
    o = opt(o, 53, 1, &type);
    u8 cid[7] = { 1 };
    memcpy(cid + 1, n->mac, 6);
    o = opt(o, 61, 7, cid);
    o = opt(o, 12, (u8)strlen(net_hostname), net_hostname);
    if (type == DHCPREQUEST && dh.state == D_REQUESTING) {
        u8 b[4];
        put_be32(b, dh.offer_ip);
        o = opt(o, 50, 4, b);
        put_be32(b, dh.server);
        o = opt(o, 54, 4, b);
    }
    if (type == DHCPDISCOVER || type == DHCPREQUEST) {
        static const u8 params[] = { 1, 3, 6, 15, 51, 58, 59, 28 };
        o = opt(o, 55, sizeof params, params);
        u8 mx[2];
        put_be16(mx, 576);
        o = opt(o, 57, 2, mx);
    }
    *o++ = 255;
    u32 len = MAX((u32)(o - msg), 300u);
    u32 dst = dh.state == D_RENEWING ? dh.server : IP_BROADCAST;
    udp_sendto_buf(dh.pcb, msg, len, dst, DHCP_SERVER_PORT);
}

static void start_discovery(void)
{
    dh.state = D_SELECTING;
    dh.xid = net_random();
    dh.tries = 0;
    dh.started = ticks;
    dh.next = ticks;    /* send on the next timer tick */
}

static void schedule_retry(void)
{
    /* 1, 2, 4, 4, 4 ... seconds, with a little jitter */
    u32 delay = dh.tries < 3 ? 1000u << dh.tries : 4000u;
    dh.next = ticks + delay + (net_random() % 250);
    dh.tries++;
}

/* ------------------------------------------------------------------ input */
struct dhcp_opts {
    u8 type;
    u32 server, mask, router, dns[2], lease, t1, t2;
    char domain[64];
};

static void parse_opts(const u8 *o, u32 len, struct dhcp_opts *r)
{
    memset(r, 0, sizeof *r);
    for (u32 i = 0; i < len;) {
        u8 code = o[i];
        if (code == 0) {
            i++;
            continue;
        }
        if (code == 255 || i + 1 >= len)
            break;
        u8 l = o[i + 1];
        const u8 *v = o + i + 2;
        if (i + 2 + l > len)
            break;
        switch (code) {
        case 53: if (l >= 1) r->type = v[0]; break;
        case 54: if (l >= 4) r->server = get_be32(v); break;
        case 1: if (l >= 4) r->mask = get_be32(v); break;
        case 3: if (l >= 4) r->router = get_be32(v); break;
        case 6:
            if (l >= 4)
                r->dns[0] = get_be32(v);
            if (l >= 8)
                r->dns[1] = get_be32(v + 4);
            break;
        case 51: if (l >= 4) r->lease = get_be32(v); break;
        case 58: if (l >= 4) r->t1 = get_be32(v); break;
        case 59: if (l >= 4) r->t2 = get_be32(v); break;
        case 15: {
            u32 n = MIN((u32)l, (u32)sizeof r->domain - 1);
            memcpy(r->domain, v, n);
            r->domain[n] = 0;
            break;
        }
        }
        i += 2 + l;
    }
}

static void dhcp_recv(struct udp_pcb *pcb, struct pkt *p)
{
    (void)pcb;
    struct netif *n = dh.nif;
    const u8 *m = p->data;
    if (p->len < 240 || m[0] != 2 || get_be32(m + 4) != dh.xid || memcmp(m + 28, n->mac, 6) ||
        get_be32(m + 236) != 0x63825363)
        goto out;
    struct dhcp_opts o;
    parse_opts(m + 240, p->len - 240, &o);
    u32 yiaddr = get_be32(m + 16);
    if (!o.server)
        o.server = p->src;
    switch (o.type) {
    case DHCPOFFER:
        if (dh.state != D_SELECTING || !yiaddr)
            break;
        klog(LOG_NET, "dhcp: offer of " IPF " from server " IPF, IPA(yiaddr), IPA(o.server));
        dh.offer_ip = yiaddr;
        dh.server = o.server;
        dh.state = D_REQUESTING;
        dh.tries = 0;
        send_msg(DHCPREQUEST);
        schedule_retry();
        break;
    case DHCPACK: {
        if (dh.state != D_REQUESTING && dh.state != D_RENEWING && dh.state != D_REBINDING)
            break;
        if (!yiaddr)
            break;
        bool first = dh.state == D_REQUESTING;
        dh.server = o.server;
        dh.lease = o.lease ? o.lease : 86400;
        if (dh.lease == 0xFFFFFFFF)
            dh.lease = 0x7FFFFFFF / 1000;
        dh.t1 = o.t1 ? o.t1 : dh.lease / 2;
        dh.t2 = o.t2 ? o.t2 : dh.lease / 8 * 7;
        dh.bound_at = ticks;
        dh.state = D_BOUND;
        dh.fallback = false;
        configure(yiaddr, o.mask, o.router, o.dns[0], o.dns[1], true);
        n->dhcp_server = dh.server;
        n->lease_secs = dh.lease;
        strlcpy(n->domain, o.domain, sizeof n->domain);
        if (first)
            klog(LOG_NET, "dhcp: lease obtained: " IPF " mask " IPF " gateway " IPF " dns " IPF
                          " lease %u s (server " IPF ", %u ms)",
                 IPA(n->ip), IPA(n->mask), IPA(n->gw), IPA(n->dns[0]), dh.lease, IPA(dh.server),
                 (u32)(ticks - dh.started));
        else
            klog(LOG_NET, "dhcp: lease on " IPF " renewed for %u s", IPA(n->ip), dh.lease);
        break;
    }
    case DHCPNAK:
        if (dh.state == D_REQUESTING || dh.state == D_RENEWING || dh.state == D_REBINDING) {
            klog(LOG_NET, "dhcp: server " IPF " refused the request (NAK), starting over", IPA(o.server));
            if (dh.state != D_REQUESTING && !dh.fallback)
                unconfigure();
            start_discovery();
        }
        break;
    }
out:
    pkt_free(p);
}

/* ------------------------------------------------------------------ timer */
void dhcp_timer(void)
{
    if (dh.state == D_OFF || !dh.nif)
        return;
    struct netif *n = dh.nif;
    /* nobody answered in time: take the fallback address and keep asking */
    if (!n->configured && (dh.state == D_SELECTING || dh.state == D_REQUESTING) &&
        ticks - dh.started >= DHCP_FALLBACK_MS) {
        klog(LOG_NET, "dhcp: no answer after %u ms, using static fallback 10.0.2.15/24 gateway 10.0.2.2 dns 10.0.2.3",
             (u32)(ticks - dh.started));
        dh.fallback = true;
        configure(IP4(10, 0, 2, 15), IP4(255, 255, 255, 0), IP4(10, 0, 2, 2), IP4(10, 0, 2, 3), 0, false);
        n->lease_secs = 0;
        n->dhcp_server = 0;
        dh.state = D_SELECTING;
        dh.next = ticks + DHCP_BACKGROUND_MS;
        return;
    }
    u64 held_ms = ticks - dh.bound_at;
    switch (dh.state) {
    case D_SELECTING:
    case D_REQUESTING:
        if (ticks >= dh.next) {
            if (dh.state == D_REQUESTING && dh.tries >= 4) {
                start_discovery();      /* the offer went stale */
                break;
            }
            if (dh.fallback && dh.state == D_SELECTING) {
                /* background discovery while on the fallback address */
                dh.xid = net_random();
                send_msg(DHCPDISCOVER);
                dh.next = ticks + DHCP_BACKGROUND_MS;
                break;
            }
            send_msg(dh.state == D_SELECTING ? DHCPDISCOVER : DHCPREQUEST);
            schedule_retry();
        }
        break;
    case D_BOUND:
        if (held_ms >= (u64)dh.t1 * 1000) {
            dh.state = D_RENEWING;
            dh.xid = net_random();
            dh.tries = 0;
            dh.next = ticks;
        }
        break;
    case D_RENEWING:
    case D_REBINDING:
        if (held_ms >= (u64)dh.lease * 1000) {
            klog(LOG_NET, "dhcp: lease expired");
            unconfigure();
            start_discovery();
            break;
        }
        if (dh.state == D_RENEWING && held_ms >= (u64)dh.t2 * 1000)
            dh.state = D_REBINDING;
        if (ticks >= dh.next) {
            send_msg(DHCPREQUEST);
            dh.next = ticks + 10000;
        }
        break;
    }
}

void dhcp_start(struct netif *nif)
{
    dh.nif = nif;
    if (!dh.pcb) {
        dh.pcb = udp_new(dhcp_recv, NULL);
        if (!dh.pcb)
            return;
        dh.pcb->broadcast = true;
        dh.pcb->reuse = true;
        udp_bind(dh.pcb, 0, DHCP_CLIENT_PORT);
    }
    klog(LOG_NET, "dhcp: %s: discovering (state %s)", nif->name, dstate_names[dh.state]);
    start_discovery();
}
