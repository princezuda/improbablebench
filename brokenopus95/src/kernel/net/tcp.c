/*
 * TCP (RFC 793 state machine, RFC 6298 retransmission timer, RFC 5681
 * congestion control with fast retransmit, RFC 1122 delayed ACK, Nagle and
 * silly-window avoidance, keepalive, zero-window probing).
 *
 * Every pcb is on one list from creation to destruction. A pcb normally has
 * an owning socket; when the socket is closed the pcb is orphaned and
 * finishes the close on its own (FIN_WAIT_*, LAST_ACK, TIME_WAIT), then
 * frees itself. A pcb that dies while it is still owned (reset, timeout)
 * stays in CLOSED until the socket lets go of it. Children of a listening
 * pcb hang off its SYN queue and then its accept queue until accept()
 * gives them a socket.
 *
 * Send buffer: bytes from snd_una on, i.e. unacknowledged then unsent data;
 * offset k in the ring is sequence number snd_una + k once our SYN is
 * acknowledged. The FIN, when queued, sits at snd_una + snd.len.
 */
#include "net.h"
#include "proc.h"

#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10
#define TCP_URG 0x20

#define TCP_MSS_DEFAULT 536
#define TCP_RTO_INIT 1000
#define TCP_RTO_MIN 300
#define TCP_RTO_MAX 60000
#define TCP_SYN_RETRIES 3          /* 1 + 2 + 4 + 8 s: a dead peer fails connect() in ~15 s */
#define TCP_DATA_RETRIES 8
#define TCP_DELACK_MS 100
#define TCP_TIME_WAIT_MS 30000
#define TCP_FIN_WAIT2_MS 60000
#define TCP_KEEP_IDLE_MS (2 * 3600 * 1000)
#define TCP_KEEP_INTVL_MS 1000
#define TCP_KEEP_PROBES 10
#define TCP_OOO_MAX 16
#define TCP_PERSIST_MAX_MS 60000
#define TCP_MAX_TIMEWAIT 64

const char *tcp_state_names[] = { "CLOSED", "LISTEN", "SYN_SENT", "SYN_RCVD", "ESTABLISHED", "FIN_WAIT_1",
                                  "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK", "TIME_WAIT" };

static struct list tcp_pcbs = LIST_INIT(tcp_pcbs);
static int npcbs;
static u32 tcp_in, tcp_out, tcp_rexmits, tcp_resets_out, tcp_badsum;

void tcp_init(void) {}

/* ------------------------------------------------------------------ ring buffers */
static int ring_init(struct ringbuf *r, u32 size)
{
    r->buf = kmalloc(size);
    r->size = r->buf ? size : 0;
    r->head = r->len = 0;
    return r->buf ? 0 : -1;
}

u32 ring_free(struct ringbuf *r) { return r->size - r->len; }

static u32 ring_put(struct ringbuf *r, const void *src, u32 n)
{
    n = MIN(n, ring_free(r));
    u32 tail = (r->head + r->len) % r->size;
    u32 first = MIN(n, r->size - tail);
    memcpy(r->buf + tail, src, first);
    memcpy(r->buf, (const u8 *)src + first, n - first);
    r->len += n;
    return n;
}

static int ring_put_user(struct ringbuf *r, u32 usrc, u32 n)
{
    n = MIN(n, ring_free(r));
    u32 tail = (r->head + r->len) % r->size;
    u32 first = MIN(n, r->size - tail);
    if (copy_from_user(r->buf + tail, usrc, first) < 0 ||
        (n > first && copy_from_user(r->buf, usrc + first, n - first) < 0))
        return -WSAEFAULT;
    r->len += n;
    return (int)n;
}

u32 ring_copy_out(struct ringbuf *r, u32 off, void *dst, u32 n)
{
    if (off >= r->len)
        return 0;
    n = MIN(n, r->len - off);
    u32 pos = (r->head + off) % r->size;
    u32 first = MIN(n, r->size - pos);
    memcpy(dst, r->buf + pos, first);
    memcpy((u8 *)dst + first, r->buf, n - first);
    return n;
}

static int ring_copy_out_user(struct ringbuf *r, u32 udst, u32 n)
{
    n = MIN(n, r->len);
    u32 first = MIN(n, r->size - r->head);
    if (copy_to_user(udst, r->buf + r->head, first) < 0 ||
        (n > first && copy_to_user(udst + first, r->buf, n - first) < 0))
        return -WSAEFAULT;
    return (int)n;
}

static void ring_drop(struct ringbuf *r, u32 n)
{
    n = MIN(n, r->len);
    r->head = (r->head + n) % r->size;
    r->len -= n;
    if (!r->len)
        r->head = 0;
}

/* ------------------------------------------------------------------ pcbs */
struct tcp_pcb *tcp_new(u32 sndbuf, u32 rcvbuf)
{
    struct tcp_pcb *pcb = kzalloc(sizeof *pcb);
    if (!pcb)
        return NULL;
    if (ring_init(&pcb->snd, sndbuf) < 0 || ring_init(&pcb->rcv, rcvbuf) < 0) {
        kfree(pcb->snd.buf);
        kfree(pcb);
        return NULL;
    }
    list_init(&pcb->accept_q);
    list_init(&pcb->syn_q);
    list_init(&pcb->ooo);
    list_init(&pcb->qlink);
    pcb->state = TCP_CLOSED;
    pcb->rto = TCP_RTO_INIT;
    pcb->mss = TCP_MSS_DEFAULT;
    pcb->ttl = IP_DEFAULT_TTL;
    list_add_tail(&tcp_pcbs, &pcb->link);
    npcbs++;
    return pcb;
}

static void pcb_free(struct tcp_pcb *pcb)
{
    list_del(&pcb->link);
    npcbs--;
    while (!list_empty(&pcb->ooo)) {
        struct pkt *p = container_of(pcb->ooo.next, struct pkt, link);
        list_del(&p->link);
        pkt_free(p);
    }
    kfree(pcb->snd.buf);
    kfree(pcb->rcv.buf);
    kfree(pcb);
}

int tcp_count(int *listening, int *timewait)
{
    int l = 0, tw = 0;
    struct list *it;
    list_for_each(it, &tcp_pcbs) {
        struct tcp_pcb *pcb = container_of(it, struct tcp_pcb, link);
        if (pcb->state == TCP_LISTEN)
            l++;
        else if (pcb->state == TCP_TIME_WAIT)
            tw++;
    }
    if (listening)
        *listening = l;
    if (timewait)
        *timewait = tw;
    return npcbs;
}

static void notify(struct tcp_pcb *pcb, u32 bit, int err)
{
    if (pcb->sock)
        sock_event(pcb->sock, bit, err);
}

/* the connection is over. An owned pcb waits for its socket; others are freed now */
static void set_closed(struct tcp_pcb *pcb, int err)
{
    int was = pcb->state;
    pcb->state = TCP_CLOSED;
    pcb->t_rexmit = pcb->t_delack = pcb->t_persist = pcb->t_keep = pcb->t_2msl = 0;
    if (err && !pcb->error)
        pcb->error = err;
    if (pcb->parent) {
        struct tcp_pcb *l = pcb->parent;
        list_del(&pcb->qlink);
        if (was == TCP_SYN_RCVD)
            l->nsyn--;
        else
            l->naccept--;
        pcb->parent = NULL;
        pcb_free(pcb);
        return;
    }
    if (!pcb->sock) {
        pcb_free(pcb);
        return;
    }
    if (was == TCP_SYN_SENT)
        notify(pcb, NET_FD_CONNECT, err ? err : WSAECONNREFUSED);
    notify(pcb, NET_FD_CLOSE, err);
}

static u32 rto_base(struct tcp_pcb *pcb)
{
    if (!pcb->srtt8)
        return TCP_RTO_INIT;
    u32 rto = (u32)(pcb->srtt8 >> 3) + (u32)MAX(pcb->rttvar4, 10);
    return MIN(MAX(rto, (u32)TCP_RTO_MIN), (u32)TCP_RTO_MAX);
}

static void rtt_sample(struct tcp_pcb *pcb, u32 m)
{
    if (!m)
        m = 1;
    if (!pcb->srtt8) {
        pcb->srtt8 = (s32)(m << 3);
        pcb->rttvar4 = (s32)(m << 1);
    } else {
        s32 delta = (s32)m - (pcb->srtt8 >> 3);
        pcb->srtt8 += delta;
        if (delta < 0)
            delta = -delta;
        pcb->rttvar4 += delta - (pcb->rttvar4 >> 2);
    }
    pcb->rto = rto_base(pcb);
}

static u32 new_isn(void) { return (u32)(time_us() >> 2) + (net_random() & 0xFFFF); }

static u16 our_mss(u32 dst)
{
    u32 nh;
    struct netif *n = ip_route(dst, &nh);
    u32 mtu = n ? n->mtu : ETH_MTU;
    return (u16)(mtu - IP_HLEN - 20);
}

/* ------------------------------------------------------------------ output */
static u16 advertise_window(struct tcp_pcb *pcb)
{
    u32 win = ring_free(&pcb->rcv);
    u32 promised = SEQ_GT(pcb->rcv_adv, pcb->rcv_nxt) ? pcb->rcv_adv - pcb->rcv_nxt : 0;
    /* never shrink the window, and do not announce tiny increases (receiver SWS) */
    if (win < promised)
        win = promised;
    else if (win - promised < MIN(pcb->rcv.size / 2, (u32)pcb->mss) && win < pcb->rcv.size)
        win = promised;
    if (win > 65535)
        win = 65535;
    if (SEQ_GT(pcb->rcv_nxt + win, pcb->rcv_adv))
        pcb->rcv_adv = pcb->rcv_nxt + win;
    return (u16)win;
}

static int tcp_xmit(struct tcp_pcb *pcb, u32 seq, u8 flags, u32 data_off, u32 len, bool mss_opt)
{
    u32 optlen = mss_opt ? 4 : 0;
    u32 hlen = 20 + optlen;
    struct pkt *p = pkt_alloc(hlen + len);
    if (!p)
        return -WSAENOBUFS;
    u8 *h = pkt_put(p, hlen + len);
    put_be16(h, pcb->lport);
    put_be16(h + 2, pcb->rport);
    put_be32(h + 4, seq);
    put_be32(h + 8, (flags & TCP_ACK) ? pcb->rcv_nxt : 0);
    h[12] = (u8)((hlen / 4) << 4);
    h[13] = flags;
    put_be16(h + 14, advertise_window(pcb));
    put_be16(h + 16, 0);
    put_be16(h + 18, 0);
    if (mss_opt) {
        h[20] = 2;
        h[21] = 4;
        put_be16(h + 22, our_mss(pcb->rip));
    }
    if (len)
        ring_copy_out(&pcb->snd, data_off, h + hlen, len);
    put_be16(h + 16, csum_fold(csum_add(csum_pseudo(pcb->lip, pcb->rip, IPPROTO_TCP, hlen + len), h, hlen + len)));
    if (flags & TCP_ACK) {
        pcb->ack_now = pcb->ack_delayed = false;
        pcb->unacked_segs = 0;
        pcb->t_delack = 0;
    }
    tcp_out++;
    return ip_output(p, pcb->lip, pcb->rip, IPPROTO_TCP, pcb->ttl, pcb->tos, false);
}

/* a reset for a segment that has no connection (RFC 793 "reset generation") */
static void send_reset(struct pkt *in, const u8 *th, u32 seglen)
{
    struct pkt *p = pkt_alloc(20);
    if (!p)
        return;
    u8 *h = pkt_put(p, 20);
    u8 inflags = th[13];
    memset(h, 0, 20);
    put_be16(h, get_be16(th + 2));
    put_be16(h + 2, get_be16(th));
    if (inflags & TCP_ACK) {
        put_be32(h + 4, get_be32(th + 8));
        h[13] = TCP_RST;
    } else {
        put_be32(h + 8, get_be32(th + 4) + seglen);
        h[13] = TCP_RST | TCP_ACK;
    }
    h[12] = 5 << 4;
    put_be16(h + 16, csum_fold(csum_add(csum_pseudo(in->dst, in->src, IPPROTO_TCP, 20), h, 20)));
    tcp_resets_out++;
    ip_output(p, in->dst, in->src, IPPROTO_TCP, 0, 0, false);
}

static void send_syn(struct tcp_pcb *pcb)
{
    u8 flags = TCP_SYN | (pcb->state == TCP_SYN_RCVD ? TCP_ACK : 0);
    tcp_xmit(pcb, pcb->iss, flags, 0, 0, true);
    if (!pcb->t_rexmit)
        pcb->t_rexmit = ticks + pcb->rto;
}

static bool can_send_data(int state)
{
    return state == TCP_ESTABLISHED || state == TCP_CLOSE_WAIT || state == TCP_FIN_WAIT_1 ||
           state == TCP_CLOSING || state == TCP_LAST_ACK;
}

static void tcp_output(struct tcp_pcb *pcb)
{
    bool sent = false;
    if (can_send_data(pcb->state)) {
        u32 win = MIN(pcb->snd_wnd, pcb->cwnd);
        for (;;) {
            u32 off = pcb->snd_nxt - pcb->snd_una;
            if (off > pcb->snd.len)
                break;          /* the FIN is already out */
            u32 avail = pcb->snd.len - off;
            u32 len = MIN(avail, (u32)pcb->mss);
            if (off + len > win)
                len = win > off ? win - off : 0;
            bool fin = pcb->fin_queued && off + len == pcb->snd.len;
            if (!len && !fin) {
                if (avail && !pcb->snd_wnd && !pcb->t_rexmit && !pcb->t_persist) {
                    pcb->persist_shift = 0;
                    pcb->t_persist = ticks + pcb->rto;
                }
                break;
            }
            if (len && len < pcb->mss && !fin) {
                /* Nagle: one small segment in flight at a time */
                if (!pcb->nodelay && off > 0)
                    break;
                /* sender SWS: a window-limited sliver waits unless it is half the peer's window */
                if (len < avail && off > 0 && len < pcb->max_sndwnd / 2)
                    break;
            }
            u8 flags = TCP_ACK;
            if (fin)
                flags |= TCP_FIN;
            if (len && off + len == pcb->snd.len)
                flags |= TCP_PSH;
            if (tcp_xmit(pcb, pcb->snd_nxt, flags, off, len, false) < 0 && !len)
                break;
            if (len && !pcb->rtt_start) {
                pcb->rtt_start = ticks;
                pcb->rtt_seq = pcb->snd_nxt;
            }
            pcb->snd_nxt += len + (fin ? 1 : 0);
            if (SEQ_GT(pcb->snd_nxt, pcb->snd_max))
                pcb->snd_max = pcb->snd_nxt;
            if (!pcb->t_rexmit)
                pcb->t_rexmit = ticks + pcb->rto;
            pcb->t_persist = 0;
            sent = true;
            if (fin)
                break;
        }
    }
    if (!sent && pcb->ack_now && pcb->state != TCP_CLOSED && pcb->state != TCP_LISTEN &&
        pcb->state != TCP_SYN_SENT)
        tcp_xmit(pcb, pcb->snd_nxt, TCP_ACK, 0, 0, false);
}

/* retransmit the first unacknowledged segment (fast retransmit) */
static void resend_first(struct tcp_pcb *pcb)
{
    u32 len = MIN(pcb->snd.len, (u32)pcb->mss);
    u8 flags = TCP_ACK;
    if (pcb->fin_queued && len == pcb->snd.len && SEQ_GT(pcb->snd_max, pcb->snd_una + pcb->snd.len))
        flags |= TCP_FIN;
    if (len || (flags & TCP_FIN)) {
        tcp_xmit(pcb, pcb->snd_una, flags, 0, len, false);
        tcp_rexmits++;
    }
}

static void send_rst_for(struct tcp_pcb *pcb)
{
    struct pkt *p = pkt_alloc(20);
    if (!p)
        return;
    u8 *h = pkt_put(p, 20);
    memset(h, 0, 20);
    put_be16(h, pcb->lport);
    put_be16(h + 2, pcb->rport);
    put_be32(h + 4, pcb->snd_nxt);
    put_be32(h + 8, pcb->rcv_nxt);
    h[12] = 5 << 4;
    h[13] = TCP_RST | TCP_ACK;
    put_be16(h + 16, csum_fold(csum_add(csum_pseudo(pcb->lip, pcb->rip, IPPROTO_TCP, 20), h, 20)));
    tcp_resets_out++;
    ip_output(p, pcb->lip, pcb->rip, IPPROTO_TCP, pcb->ttl, 0, false);
}

void tcp_abort(struct tcp_pcb *pcb, int err)
{
    switch (pcb->state) {
    case TCP_SYN_RCVD:
    case TCP_ESTABLISHED:
    case TCP_FIN_WAIT_1:
    case TCP_FIN_WAIT_2:
    case TCP_CLOSE_WAIT:
    case TCP_CLOSING:
    case TCP_LAST_ACK:
        send_rst_for(pcb);
        break;
    default:
        break;
    }
    set_closed(pcb, err);
}

/* ------------------------------------------------------------------ user operations */
static struct tcp_pcb *find_pcb(u32 lip, u16 lport, u32 rip, u16 rport)
{
    struct list *it;
    list_for_each(it, &tcp_pcbs) {
        struct tcp_pcb *pcb = container_of(it, struct tcp_pcb, link);
        if (pcb->state > TCP_LISTEN && pcb->lport == lport && pcb->rport == rport && pcb->rip == rip &&
            pcb->lip == lip)
            return pcb;
    }
    return NULL;
}

bool tcp_port_in_use(u32 ip, u16 port, bool reuse)
{
    struct list *it;
    list_for_each(it, &tcp_pcbs) {
        struct tcp_pcb *pcb = container_of(it, struct tcp_pcb, link);
        if (pcb->lport != port)
            continue;
        if (ip && pcb->lip && pcb->lip != ip)
            continue;
        if (reuse && pcb->state != TCP_LISTEN)
            continue;
        return true;
    }
    return false;
}

int tcp_bind(struct tcp_pcb *pcb, u32 ip, u16 port)
{
    if (ip && !ip_is_local(ip))
        return -WSAEADDRNOTAVAIL;
    if (!port) {
        port = net_ephemeral_port();
        if (!port)
            return -WSAEADDRINUSE;
    } else {
        /* a port held only by TIME_WAIT connections may be bound again */
        struct list *it;
        list_for_each(it, &tcp_pcbs) {
            struct tcp_pcb *o = container_of(it, struct tcp_pcb, link);
            if (o == pcb || o->lport != port || o->state == TCP_TIME_WAIT)
                continue;
            if (ip && o->lip && o->lip != ip)
                continue;
            if (pcb->reuse && o->state != TCP_LISTEN)
                continue;
            if (pcb->reuse && o->state == TCP_LISTEN && o->lip != ip)
                continue;
            return -WSAEADDRINUSE;
        }
    }
    pcb->lip = ip;
    pcb->lport = port;
    return 0;
}

int tcp_listen(struct tcp_pcb *pcb, int backlog)
{
    if (pcb->state == TCP_LISTEN) {
        pcb->backlog = MIN(MAX(backlog, 1), 32);
        return 0;
    }
    if (pcb->state != TCP_CLOSED || !pcb->lport)
        return -WSAEINVAL;
    struct list *it;
    list_for_each(it, &tcp_pcbs) {
        struct tcp_pcb *o = container_of(it, struct tcp_pcb, link);
        if (o != pcb && o->state == TCP_LISTEN && o->lport == pcb->lport && (o->lip == pcb->lip || !o->lip || !pcb->lip))
            return -WSAEADDRINUSE;
    }
    pcb->backlog = MIN(MAX(backlog, 1), 32);
    pcb->state = TCP_LISTEN;
    return 0;
}

int tcp_connect(struct tcp_pcb *pcb, u32 ip, u16 port)
{
    if (pcb->state == TCP_LISTEN)
        return -WSAEINVAL;
    if (pcb->state != TCP_CLOSED)
        return -WSAEISCONN;
    if (!ip || ip_is_broadcast(ip) || (ip >> 28) >= 0xE)
        return -WSAEADDRNOTAVAIL;
    u32 src = pcb->lip ? pcb->lip : ip_source_for(ip);
    if (!src)
        return (net_primary && net_primary->up && !net_primary->ip) ? -WSAENETDOWN : -WSAENETUNREACH;
    if (!pcb->lport) {
        int r = tcp_bind(pcb, 0, 0);
        if (r < 0)
            return r;
    }
    struct tcp_pcb *dup = find_pcb(src, pcb->lport, ip, port);
    if (dup) {
        if (dup->state != TCP_TIME_WAIT)
            return -WSAEADDRINUSE;
        set_closed(dup, 0);     /* reuse the 4-tuple: the TIME_WAIT record goes */
    }
    pcb->lip = src;
    pcb->rip = ip;
    pcb->rport = port;
    pcb->iss = new_isn();
    pcb->snd_una = pcb->iss;
    pcb->snd_nxt = pcb->snd_max = pcb->iss + 1;
    pcb->mss = MIN((u16)TCP_MSS_DEFAULT, our_mss(ip));
    pcb->cwnd = pcb->mss;
    pcb->ssthresh = 65535;
    pcb->rto = TCP_RTO_INIT;
    pcb->retries = 0;
    pcb->error = 0;
    pcb->state = TCP_SYN_SENT;
    pcb->rtt_start = ticks;
    pcb->rtt_seq = pcb->iss;
    send_syn(pcb);
    return 0;
}

struct tcp_pcb *tcp_accept(struct tcp_pcb *l)
{
    if (list_empty(&l->accept_q))
        return NULL;
    struct tcp_pcb *c = container_of(l->accept_q.next, struct tcp_pcb, qlink);
    list_del(&c->qlink);
    l->naccept--;
    c->parent = NULL;
    return c;
}

u32 tcp_sendspace(struct tcp_pcb *pcb) { return ring_free(&pcb->snd); }

bool tcp_writable(struct tcp_pcb *pcb)
{
    if (pcb->state != TCP_ESTABLISHED && pcb->state != TCP_CLOSE_WAIT)
        return false;
    if (pcb->fin_queued)
        return false;
    return ring_free(&pcb->snd) >= MIN(pcb->snd.size / 4, 2048u);
}

int tcp_send_user(struct tcp_pcb *pcb, u32 ubuf, u32 n, bool more)
{
    (void)more;
    if (pcb->fin_queued)
        return -WSAESHUTDOWN;
    if (pcb->state != TCP_ESTABLISHED && pcb->state != TCP_CLOSE_WAIT) {
        if (pcb->state == TCP_SYN_SENT || pcb->state == TCP_SYN_RCVD)
            return 0;
        return pcb->error ? -pcb->error : -WSAENOTCONN;
    }
    int r = ring_put_user(&pcb->snd, ubuf, n);
    if (r > 0)
        tcp_output(pcb);
    return r;
}

void tcp_window_update(struct tcp_pcb *pcb)
{
    if (pcb->state < TCP_ESTABLISHED || pcb->fin_rcvd)
        return;
    u32 promised = SEQ_GT(pcb->rcv_adv, pcb->rcv_nxt) ? pcb->rcv_adv - pcb->rcv_nxt : 0;
    u32 freebytes = ring_free(&pcb->rcv);
    if (freebytes > promised && freebytes - promised >= MIN(pcb->rcv.size / 2, 2u * pcb->mss)) {
        pcb->ack_now = true;
        tcp_output(pcb);
    }
}

int tcp_recv_user(struct tcp_pcb *pcb, u32 ubuf, u32 n, bool peek)
{
    int r = ring_copy_out_user(&pcb->rcv, ubuf, n);
    if (r > 0 && !peek) {
        ring_drop(&pcb->rcv, (u32)r);
        tcp_window_update(pcb);
    }
    return r;
}

void tcp_shutdown_send(struct tcp_pcb *pcb)
{
    if (pcb->fin_queued)
        return;
    switch (pcb->state) {
    case TCP_SYN_RCVD:
        pcb->fin_queued = true;     /* sent once the handshake completes */
        return;
    case TCP_ESTABLISHED:
        pcb->fin_queued = true;
        pcb->state = TCP_FIN_WAIT_1;
        break;
    case TCP_CLOSE_WAIT:
        pcb->fin_queued = true;
        pcb->state = TCP_LAST_ACK;
        break;
    default:
        return;
    }
    tcp_output(pcb);
}

/* the owning socket is gone */
void tcp_close(struct tcp_pcb *pcb)
{
    pcb->sock = NULL;
    switch (pcb->state) {
    case TCP_CLOSED:
    case TCP_SYN_SENT:
        set_closed(pcb, 0);
        return;
    case TCP_LISTEN: {
        while (!list_empty(&pcb->syn_q))
            tcp_abort(container_of(pcb->syn_q.next, struct tcp_pcb, qlink), WSAECONNRESET);
        while (!list_empty(&pcb->accept_q))
            tcp_abort(container_of(pcb->accept_q.next, struct tcp_pcb, qlink), WSAECONNRESET);
        set_closed(pcb, 0);
        return;
    }
    case TCP_SYN_RCVD:
    case TCP_ESTABLISHED:
    case TCP_CLOSE_WAIT:
        /* closing with unread data is an abortive close, as on the reference stack */
        if (pcb->rcv.len) {
            tcp_abort(pcb, WSAECONNABORTED);
            return;
        }
        tcp_shutdown_send(pcb);
        break;
    case TCP_FIN_WAIT_2:
        pcb->t_2msl = ticks + TCP_FIN_WAIT2_MS;
        break;
    default:
        break;
    }
}

void tcp_release(struct tcp_pcb *pcb)
{
    pcb->sock = NULL;
    if (pcb->state == TCP_CLOSED)
        pcb_free(pcb);
}

/* ------------------------------------------------------------------ input */
struct seg {
    u32 seq, ack, len;              /* len: payload bytes */
    u16 wnd, mss;
    u8 flags;
    const u8 *data;
};

static void parse_options(const u8 *h, u32 hlen, struct seg *s)
{
    s->mss = 0;
    for (u32 i = 20; i < hlen;) {
        u8 kind = h[i];
        if (kind == 0)
            break;
        if (kind == 1) {
            i++;
            continue;
        }
        if (i + 1 >= hlen || h[i + 1] < 2 || i + h[i + 1] > hlen)
            break;
        if (kind == 2 && h[i + 1] == 4)
            s->mss = get_be16(h + i + 2);
        i += h[i + 1];
    }
}

static struct tcp_pcb *find_listener(u32 lip, u16 lport)
{
    struct tcp_pcb *wild = NULL;
    struct list *it;
    list_for_each(it, &tcp_pcbs) {
        struct tcp_pcb *pcb = container_of(it, struct tcp_pcb, link);
        if (pcb->state != TCP_LISTEN || pcb->lport != lport)
            continue;
        if (pcb->lip == lip)
            return pcb;
        if (!pcb->lip)
            wild = pcb;
    }
    return wild;
}

static void keepalive_reset(struct tcp_pcb *pcb)
{
    pcb->last_rx = ticks;
    pcb->keep_probes = 0;
    pcb->t_keep = pcb->keepalive && pcb->state == TCP_ESTABLISHED ? ticks + TCP_KEEP_IDLE_MS : 0;
}

static void enter_time_wait(struct tcp_pcb *pcb)
{
    pcb->state = TCP_TIME_WAIT;
    pcb->t_rexmit = pcb->t_persist = pcb->t_keep = 0;
    pcb->t_2msl = ticks + TCP_TIME_WAIT_MS;
    /* keep the number of TIME_WAIT records bounded: recycle the oldest */
    int tw = 0;
    struct tcp_pcb *oldest = NULL;
    struct list *it;
    list_for_each(it, &tcp_pcbs) {
        struct tcp_pcb *o = container_of(it, struct tcp_pcb, link);
        if (o->state == TCP_TIME_WAIT) {
            tw++;
            if (!o->sock && (!oldest || o->t_2msl < oldest->t_2msl))
                oldest = o;
        }
    }
    if (tw > TCP_MAX_TIMEWAIT && oldest && oldest != pcb)
        set_closed(oldest, 0);
}

static void listen_input(struct tcp_pcb *l, struct pkt *p, const u8 *h, struct seg *s)
{
    if (s->flags & TCP_RST)
        return;
    if (s->flags & TCP_ACK) {
        send_reset(p, h, s->len);
        return;
    }
    if (!(s->flags & TCP_SYN))
        return;
    if (l->nsyn + l->naccept >= l->backlog)
        return;     /* queue full: the peer will retransmit its SYN */
    struct tcp_pcb *c = tcp_new(l->snd.size, l->rcv.size);
    if (!c)
        return;
    c->lip = p->dst;
    c->lport = l->lport;
    c->rip = p->src;
    c->rport = get_be16(h);
    c->nodelay = l->nodelay;
    c->keepalive = l->keepalive;
    c->ttl = l->ttl;
    c->irs = s->seq;
    c->rcv_nxt = s->seq + 1;
    c->rcv_adv = c->rcv_nxt;
    c->iss = new_isn();
    c->snd_una = c->iss;
    c->snd_nxt = c->snd_max = c->iss + 1;
    c->snd_wnd = s->wnd;
    c->max_sndwnd = s->wnd;
    c->snd_wl1 = s->seq;
    c->snd_wl2 = c->iss;
    c->mss = MIN(s->mss ? s->mss : (u16)TCP_MSS_DEFAULT, our_mss(c->rip));
    c->cwnd = c->mss;
    c->ssthresh = 65535;
    c->state = TCP_SYN_RCVD;
    c->parent = l;
    list_add_tail(&l->syn_q, &c->qlink);
    l->nsyn++;
    c->rtt_start = ticks;
    c->rtt_seq = c->iss;
    send_syn(c);
}

static void syn_sent_input(struct tcp_pcb *pcb, struct pkt *p, const u8 *h, struct seg *s)
{
    if (s->flags & TCP_ACK) {
        if (SEQ_LE(s->ack, pcb->iss) || SEQ_GT(s->ack, pcb->snd_max)) {
            if (!(s->flags & TCP_RST))
                send_reset(p, h, s->len);
            return;
        }
    }
    if (s->flags & TCP_RST) {
        if (s->flags & TCP_ACK)
            set_closed(pcb, WSAECONNREFUSED);
        return;
    }
    if (!(s->flags & TCP_SYN))
        return;
    pcb->irs = s->seq;
    pcb->rcv_nxt = s->seq + 1;
    pcb->rcv_adv = pcb->rcv_nxt;
    if (s->mss)
        pcb->mss = MIN(s->mss, our_mss(pcb->rip));
    pcb->cwnd = MIN(4u * pcb->mss, MAX(2u * pcb->mss, 4380u));
    if (s->flags & TCP_ACK) {
        pcb->snd_una = s->ack;
        pcb->snd_wnd = s->wnd;
        pcb->max_sndwnd = s->wnd;
        pcb->snd_wl1 = s->seq;
        pcb->snd_wl2 = s->ack;
        pcb->t_rexmit = 0;
        if (pcb->rtt_start && !pcb->retries)
            rtt_sample(pcb, (u32)(ticks - pcb->rtt_start));
        pcb->rtt_start = 0;
        pcb->retries = 0;
        pcb->rto = rto_base(pcb);
        pcb->state = TCP_ESTABLISHED;
        keepalive_reset(pcb);
        pcb->ack_now = true;
        tcp_output(pcb);
        notify(pcb, NET_FD_CONNECT, 0);
        notify(pcb, NET_FD_WRITE, 0);
    } else {
        /* simultaneous open */
        pcb->state = TCP_SYN_RCVD;
        pcb->t_rexmit = 0;
        send_syn(pcb);
    }
}

static void process_fin(struct tcp_pcb *pcb)
{
    pcb->rcv_nxt++;
    pcb->fin_rcvd = true;
    pcb->ack_now = true;
    switch (pcb->state) {
    case TCP_SYN_RCVD:
    case TCP_ESTABLISHED:
        pcb->state = TCP_CLOSE_WAIT;
        pcb->t_keep = 0;
        break;
    case TCP_FIN_WAIT_1:
        /* our FIN not yet acknowledged: simultaneous close */
        pcb->state = TCP_CLOSING;
        break;
    case TCP_FIN_WAIT_2:
        enter_time_wait(pcb);
        break;
    default:
        break;
    }
    notify(pcb, NET_FD_READ, 0);
    notify(pcb, NET_FD_CLOSE, 0);
}

/* append in-order payload (whatever fits in the receive buffer) */
static void deliver(struct tcp_pcb *pcb, const u8 *data, u32 len)
{
    u32 put = ring_put(&pcb->rcv, data, len);
    pcb->rcv_nxt += put;
    if (put)
        notify(pcb, NET_FD_READ, 0);
}

static void ooo_insert(struct tcp_pcb *pcb, u32 seq, const u8 *data, u32 len, bool fin)
{
    if (pcb->nooo >= TCP_OOO_MAX)
        return;
    struct list *it;
    list_for_each(it, &pcb->ooo) {
        struct pkt *o = container_of(it, struct pkt, link);
        if (o->seq == seq && o->len >= len)
            return;     /* duplicate */
        if (SEQ_GT(o->seq, seq))
            break;
    }
    struct pkt *p = pkt_alloc_raw(len ? len : 1);
    if (!p)
        return;
    memcpy(p->data, data, len);
    p->len = len;
    p->seq = seq;
    p->pad = fin;
    /* insert before it (sorted by sequence) */
    p->link.next = it;
    p->link.prev = it->prev;
    it->prev->next = &p->link;
    it->prev = &p->link;
    pcb->nooo++;
}

/* move out-of-order segments that now fit into the receive buffer */
static void ooo_merge(struct tcp_pcb *pcb)
{
    while (!list_empty(&pcb->ooo)) {
        struct pkt *o = container_of(pcb->ooo.next, struct pkt, link);
        if (SEQ_GT(o->seq, pcb->rcv_nxt))
            break;
        u32 skip = pcb->rcv_nxt - o->seq;
        bool had_fin = o->pad;
        if (skip < o->len)
            deliver(pcb, o->data + skip, o->len - skip);
        bool consumed = SEQ_GE(pcb->rcv_nxt, o->seq + o->len);
        list_del(&o->link);
        pcb->nooo--;
        pkt_free(o);
        if (had_fin && consumed && !pcb->fin_rcvd) {
            process_fin(pcb);
            break;
        }
    }
}

void tcp_input(struct pkt *p)
{
    tcp_in++;
    if (p->bcast || p->len < 20)
        goto drop;
    const u8 *h = p->data;
    u32 hlen = (h[12] >> 4) * 4;
    if (hlen < 20 || hlen > p->len)
        goto drop;
    if (csum_fold(csum_add(csum_pseudo(p->src, p->dst, IPPROTO_TCP, p->len), h, p->len)) != 0) {
        tcp_badsum++;
        goto drop;
    }
    struct seg s;
    s.seq = get_be32(h + 4);
    s.ack = get_be32(h + 8);
    s.flags = h[13];
    s.wnd = get_be16(h + 14);
    s.len = p->len - hlen;
    s.data = h + hlen;
    parse_options(h, hlen, &s);
    u16 sport = get_be16(h), dport = get_be16(h + 2);
    u32 seglen = s.len + ((s.flags & TCP_SYN) ? 1 : 0) + ((s.flags & TCP_FIN) ? 1 : 0);

    struct tcp_pcb *pcb = find_pcb(p->dst, dport, p->src, sport);
    if (!pcb) {
        struct tcp_pcb *l = find_listener(p->dst, dport);
        if (l)
            listen_input(l, p, h, &s);
        else if (!(s.flags & TCP_RST))
            send_reset(p, h, seglen);
        goto drop;
    }
    if (pcb->state == TCP_SYN_SENT) {
        syn_sent_input(pcb, p, h, &s);
        goto drop;
    }
    /* our SYN-ACK was lost and the peer repeated its SYN */
    if (pcb->state == TCP_SYN_RCVD && (s.flags & TCP_SYN) && !(s.flags & TCP_ACK) && s.seq == pcb->irs) {
        tcp_xmit(pcb, pcb->iss, TCP_SYN | TCP_ACK, 0, 0, true);
        goto drop;
    }

    /* ---- acceptability (RFC 793 p.69) */
    u32 rwnd = MAX(ring_free(&pcb->rcv), SEQ_GT(pcb->rcv_adv, pcb->rcv_nxt) ? pcb->rcv_adv - pcb->rcv_nxt : 0u);
    bool ok;
    if (!seglen)
        ok = rwnd ? (SEQ_GE(s.seq, pcb->rcv_nxt) && SEQ_LT(s.seq, pcb->rcv_nxt + rwnd)) : s.seq == pcb->rcv_nxt;
    else
        ok = rwnd && ((SEQ_GE(s.seq, pcb->rcv_nxt) && SEQ_LT(s.seq, pcb->rcv_nxt + rwnd)) ||
                      (SEQ_GE(s.seq + seglen - 1, pcb->rcv_nxt) && SEQ_LT(s.seq + seglen - 1, pcb->rcv_nxt + rwnd)));
    /* a zero-window probe or a keepalive still gets an ACK telling the truth */
    if (!ok) {
        if (!(s.flags & TCP_RST)) {
            pcb->ack_now = true;
            tcp_output(pcb);
        }
        goto drop;
    }
    keepalive_reset(pcb);

    /* ---- RST */
    if (s.flags & TCP_RST) {
        switch (pcb->state) {
        case TCP_SYN_RCVD:
            set_closed(pcb, WSAECONNREFUSED);
            break;
        case TCP_ESTABLISHED:
        case TCP_FIN_WAIT_1:
        case TCP_FIN_WAIT_2:
        case TCP_CLOSE_WAIT:
            set_closed(pcb, WSAECONNRESET);
            break;
        default:
            set_closed(pcb, 0);
            break;
        }
        goto drop;
    }
    /* ---- SYN inside the window: the peer lost its state */
    if (s.flags & TCP_SYN) {
        tcp_abort(pcb, WSAECONNRESET);
        goto drop;
    }
    if (!(s.flags & TCP_ACK))
        goto drop;

    /* ---- ACK */
    if (pcb->state == TCP_SYN_RCVD) {
        if (SEQ_GT(s.ack, pcb->snd_una) && SEQ_LE(s.ack, pcb->snd_max)) {
            pcb->snd_una = s.ack;
            pcb->snd_wnd = s.wnd;
            pcb->max_sndwnd = MAX(pcb->max_sndwnd, (u32)s.wnd);
            pcb->snd_wl1 = s.seq;
            pcb->snd_wl2 = s.ack;
            pcb->t_rexmit = 0;
            if (pcb->rtt_start && !pcb->retries)
                rtt_sample(pcb, (u32)(ticks - pcb->rtt_start));
            pcb->rtt_start = 0;
            pcb->retries = 0;
            pcb->rto = rto_base(pcb);
            pcb->cwnd = MIN(4u * pcb->mss, MAX(2u * pcb->mss, 4380u));
            pcb->state = pcb->fin_queued ? TCP_FIN_WAIT_1 : TCP_ESTABLISHED;
            keepalive_reset(pcb);
            if (pcb->parent) {
                struct tcp_pcb *l = pcb->parent;
                list_del(&pcb->qlink);
                l->nsyn--;
                list_add_tail(&l->accept_q, &pcb->qlink);
                l->naccept++;
                if (l->sock)
                    sock_event(l->sock, NET_FD_ACCEPT, 0);
            } else {
                notify(pcb, NET_FD_CONNECT, 0);
                notify(pcb, NET_FD_WRITE, 0);
            }
        } else {
            send_reset(p, h, seglen);
            goto drop;
        }
    }

    if (SEQ_GT(s.ack, pcb->snd_max)) {
        pcb->ack_now = true;
        tcp_output(pcb);
        goto drop;
    }
    bool fin_acked = false;
    if (SEQ_GT(s.ack, pcb->snd_una)) {
        u32 acked = s.ack - pcb->snd_una;
        u32 data = MIN(acked, pcb->snd.len);
        bool had_space = tcp_writable(pcb);
        ring_drop(&pcb->snd, data);
        if (pcb->fin_queued && acked > data)
            fin_acked = true;
        pcb->snd_una = s.ack;
        if (SEQ_LT(pcb->snd_nxt, pcb->snd_una))
            pcb->snd_nxt = pcb->snd_una;
        if (pcb->rtt_start && SEQ_GT(s.ack, pcb->rtt_seq)) {
            rtt_sample(pcb, (u32)(ticks - pcb->rtt_start));
            pcb->rtt_start = 0;
        }
        pcb->retries = 0;
        pcb->rto = rto_base(pcb);
        if (pcb->dupacks >= 3)
            pcb->cwnd = pcb->ssthresh;      /* leave fast recovery */
        else if (pcb->cwnd < pcb->ssthresh)
            pcb->cwnd += pcb->mss;          /* slow start */
        else
            pcb->cwnd += MAX(1u, (u32)pcb->mss * pcb->mss / pcb->cwnd);
        if (pcb->cwnd > 1024u * 1024)
            pcb->cwnd = 1024u * 1024;
        pcb->dupacks = 0;
        pcb->t_rexmit = pcb->snd_una == pcb->snd_max ? 0 : ticks + pcb->rto;
        if (!had_space && tcp_writable(pcb))
            notify(pcb, NET_FD_WRITE, 0);
    } else if (s.ack == pcb->snd_una && !s.len && s.wnd == pcb->snd_wnd && pcb->snd_una != pcb->snd_max &&
               !(s.flags & TCP_FIN)) {
        if (++pcb->dupacks == 3) {
            u32 flight = pcb->snd_max - pcb->snd_una;
            pcb->ssthresh = MAX(flight / 2, 2u * pcb->mss);
            resend_first(pcb);
            pcb->cwnd = pcb->ssthresh + 3u * pcb->mss;
            pcb->rtt_start = 0;
        } else if (pcb->dupacks > 3) {
            pcb->cwnd += pcb->mss;
        }
    }
    /* send window update (RFC 793 SND.WL1/WL2 rule) */
    if (SEQ_LT(pcb->snd_wl1, s.seq) || (pcb->snd_wl1 == s.seq && SEQ_LE(pcb->snd_wl2, s.ack))) {
        bool opened = !pcb->snd_wnd && s.wnd;
        pcb->snd_wnd = s.wnd;
        pcb->snd_wl1 = s.seq;
        pcb->snd_wl2 = s.ack;
        if (s.wnd > pcb->max_sndwnd)
            pcb->max_sndwnd = s.wnd;
        if (opened) {
            pcb->t_persist = 0;
            pcb->persist_shift = 0;
        }
    }
    switch (pcb->state) {
    case TCP_FIN_WAIT_1:
        if (fin_acked) {
            pcb->state = TCP_FIN_WAIT_2;
            pcb->t_rexmit = 0;
            if (!pcb->sock)
                pcb->t_2msl = ticks + TCP_FIN_WAIT2_MS;
        }
        break;
    case TCP_CLOSING:
        if (fin_acked)
            enter_time_wait(pcb);
        break;
    case TCP_LAST_ACK:
        if (fin_acked) {
            set_closed(pcb, 0);
            goto drop;
        }
        break;
    case TCP_TIME_WAIT:
        if (s.flags & TCP_FIN) {
            pcb->t_2msl = ticks + TCP_TIME_WAIT_MS;
            pcb->ack_now = true;
            tcp_output(pcb);
        }
        goto drop;
    default:
        break;
    }

    /* ---- payload */
    bool fin = (s.flags & TCP_FIN) != 0;
    if (s.len && (pcb->state == TCP_ESTABLISHED || pcb->state == TCP_FIN_WAIT_1 || pcb->state == TCP_FIN_WAIT_2)) {
        if (!pcb->sock && !pcb->parent) {
            /* data for a connection the application already closed */
            tcp_abort(pcb, WSAECONNABORTED);
            goto drop;
        }
        const u8 *data = s.data;
        u32 len = s.len;
        u32 seq = s.seq;
        if (SEQ_LT(seq, pcb->rcv_nxt)) {
            u32 skip = pcb->rcv_nxt - seq;
            if (skip >= len) {
                len = 0;
            } else {
                data += skip;
                len -= skip;
            }
            seq = pcb->rcv_nxt;
        }
        u32 room = ring_free(&pcb->rcv);
        u32 ahead = seq - pcb->rcv_nxt;
        if (ahead + len > room) {
            len = room > ahead ? room - ahead : 0;
            fin = false;    /* the tail (and the FIN) will be retransmitted */
        }
        if (len) {
            if (seq == pcb->rcv_nxt) {
                deliver(pcb, data, len);
                if (!list_empty(&pcb->ooo)) {
                    ooo_merge(pcb);
                    pcb->ack_now = true;
                }
                /* ACK every second full segment at once, others after the delayed-ACK timer */
                if (++pcb->unacked_segs >= 2)
                    pcb->ack_now = true;
                else if (!pcb->ack_now && !pcb->t_delack)
                    pcb->t_delack = ticks + TCP_DELACK_MS;
            } else {
                ooo_insert(pcb, seq, data, len, fin);
                fin = false;
                pcb->ack_now = true;    /* duplicate ACK tells the sender what is missing */
            }
        } else if (s.len) {
            pcb->ack_now = true;
        }
        if (fin && seq + len != pcb->rcv_nxt)
            fin = false;
    } else if (fin && s.seq != pcb->rcv_nxt) {
        /* FIN beyond a gap: remember it with the out-of-order data */
        if (SEQ_GT(s.seq, pcb->rcv_nxt))
            ooo_insert(pcb, s.seq, s.data, 0, true);
        pcb->ack_now = true;
        fin = false;
    }
    if (fin && !pcb->fin_rcvd && pcb->state != TCP_CLOSED)
        process_fin(pcb);
    if (pcb->state != TCP_CLOSED)
        tcp_output(pcb);
drop:
    pkt_free(p);
}

/* ------------------------------------------------------------------ errors from ICMP */
void tcp_icmp_error(u32 dst, u16 dport, u32 src, u16 sport, int err, bool hard)
{
    struct tcp_pcb *pcb = find_pcb(src, sport, dst, dport);
    if (!pcb)
        return;
    if (pcb->state == TCP_SYN_SENT) {
        klog(LOG_NET, "tcp: connect to " IPF ":%u failed: error %d", IPA(dst), dport, err);
        set_closed(pcb, err);
    } else if (pcb->state == TCP_SYN_RCVD && pcb->parent) {
        set_closed(pcb, err);
    } else if (hard) {
        set_closed(pcb, err);
    } else {
        pcb->error = err;   /* soft error: reported if the connection later times out */
    }
}

/* ------------------------------------------------------------------ timers */
static void rexmit_timeout(struct tcp_pcb *pcb)
{
    pcb->t_rexmit = 0;
    bool syn = pcb->state == TCP_SYN_SENT || pcb->state == TCP_SYN_RCVD;
    if (++pcb->retries > (syn ? TCP_SYN_RETRIES : TCP_DATA_RETRIES)) {
        int err = pcb->error ? pcb->error : WSAETIMEDOUT;
        klog(LOG_NET, "tcp: " IPF ":%u -> " IPF ":%u %s: giving up after %u retransmissions", IPA(pcb->lip), pcb->lport,
             IPA(pcb->rip), pcb->rport, tcp_state_names[pcb->state], pcb->retries - 1);
        if (syn)
            set_closed(pcb, err);
        else
            tcp_abort(pcb, err);
        return;
    }
    pcb->rto = MIN(pcb->rto * 2, (u32)TCP_RTO_MAX);
    pcb->rtt_start = 0;     /* Karn: never time a retransmitted segment */
    tcp_rexmits++;
    if (syn) {
        send_syn(pcb);
        return;
    }
    u32 flight = pcb->snd_max - pcb->snd_una;
    pcb->ssthresh = MAX(flight / 2, 2u * pcb->mss);
    pcb->cwnd = pcb->mss;
    pcb->dupacks = 0;
    pcb->snd_nxt = pcb->snd_una;
    tcp_output(pcb);
    if (!pcb->t_rexmit && pcb->snd_una != pcb->snd_max)
        pcb->t_rexmit = ticks + pcb->rto;
}

static void persist_timeout(struct tcp_pcb *pcb)
{
    /* zero-window probe: one byte beyond the window */
    u32 off = pcb->snd_nxt - pcb->snd_una;
    if (pcb->snd_wnd || off >= pcb->snd.len) {
        pcb->t_persist = 0;
        return;
    }
    tcp_xmit(pcb, pcb->snd_nxt, TCP_ACK, off, 1, false);
    /* the probe byte is in flight like any other, so its ACK is acceptable */
    pcb->snd_nxt++;
    if (SEQ_GT(pcb->snd_nxt, pcb->snd_max))
        pcb->snd_max = pcb->snd_nxt;
    u32 wait = pcb->rto << MIN(pcb->persist_shift, (u8)7);
    if (pcb->persist_shift < 7)
        pcb->persist_shift++;
    pcb->t_persist = ticks + MIN(wait, (u32)TCP_PERSIST_MAX_MS);
}

void tcp_timer(void)
{
    struct list *it, *tmp;
    list_for_each_safe(it, tmp, &tcp_pcbs) {
        struct tcp_pcb *pcb = container_of(it, struct tcp_pcb, link);
        if (pcb->state == TCP_CLOSED || pcb->state == TCP_LISTEN)
            continue;
        if (pcb->t_2msl && ticks >= pcb->t_2msl) {
            set_closed(pcb, pcb->state == TCP_FIN_WAIT_2 ? WSAETIMEDOUT : 0);
            continue;
        }
        if (pcb->t_rexmit && ticks >= pcb->t_rexmit) {
            rexmit_timeout(pcb);
            if (pcb->state == TCP_CLOSED)
                continue;
        }
        if (pcb->t_persist && ticks >= pcb->t_persist)
            persist_timeout(pcb);
        if (pcb->t_keep && ticks >= pcb->t_keep) {
            if (pcb->keep_probes >= TCP_KEEP_PROBES) {
                tcp_abort(pcb, WSAETIMEDOUT);
                continue;
            }
            /* keepalive probe: an old sequence number forces an ACK */
            tcp_xmit(pcb, pcb->snd_una - 1, TCP_ACK, 0, 0, false);
            pcb->keep_probes++;
            pcb->t_keep = ticks + TCP_KEEP_INTVL_MS;
        }
        if (pcb->t_delack && ticks >= pcb->t_delack) {
            pcb->ack_now = true;
            tcp_output(pcb);
        }
    }
}
