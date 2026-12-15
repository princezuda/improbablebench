/*
 * Sockets: KO_SOCKET kernel objects in the process handle table, and the
 * networking system calls (SYS_SOCKET .. SYS_NET_WAIT_READY) behind them.
 *
 * A socket owns one protocol endpoint (a TCP pcb, a UDP pcb, or nothing for
 * a raw ICMP socket, which is fed copies of incoming ICMP). When the last
 * handle to it goes away (CloseHandle, closesocket or process exit) the
 * object's destroy hook closes the endpoint: TCP then finishes a graceful
 * close on its own.
 *
 * Blocking calls sleep on the socket's wait queue in 100 ms slices, so a
 * thread whose process is being killed, or whose socket was closed by
 * another thread, gets out promptly. Non-blocking mode (FIONBIO, or an
 * event selection) returns WSAEWOULDBLOCK instead.
 *
 * WSAEventSelect semantics are kept here too: each FD_ event is recorded
 * once and not again until the call that "re-enables" it (recv for
 * FD_READ, accept for FD_ACCEPT, a send that would block for FD_WRITE).
 */
#include "net.h"
#include "proc.h"
#include "infsys.h"

#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3

#define SOL_SOCKET 0xFFFF
#define SO_DEBUG 0x0001
#define SO_ACCEPTCONN 0x0002
#define SO_REUSEADDR 0x0004
#define SO_KEEPALIVE 0x0008
#define SO_DONTROUTE 0x0010
#define SO_BROADCAST 0x0020
#define SO_USELOOPBACK 0x0040
#define SO_LINGER 0x0080
#define SO_OOBINLINE 0x0100
#define SO_DONTLINGER ((u32)~SO_LINGER & 0xFFFF)
#define SO_EXCLUSIVEADDRUSE ((u32)~SO_REUSEADDR & 0xFFFF)
#define SO_SNDBUF 0x1001
#define SO_RCVBUF 0x1002
#define SO_SNDLOWAT 0x1003
#define SO_RCVLOWAT 0x1004
#define SO_SNDTIMEO 0x1005
#define SO_RCVTIMEO 0x1006
#define SO_ERROR 0x1007
#define SO_TYPE 0x1008
#define SO_MAX_MSG_SIZE 0x2003
#define TCP_NODELAY 0x0001
#define IP_OPTIONS 1
#define IP_HDRINCL 2
#define IP_TOS 3
#define IP_TTL 4
#define IP_MULTICAST_IF 9
#define IP_MULTICAST_TTL 10
#define IP_MULTICAST_LOOP 11
#define IP_ADD_MEMBERSHIP 12
#define IP_DROP_MEMBERSHIP 13
#define IP_DONTFRAGMENT 14

#define FIONBIO 0x8004667Eu
#define FIONREAD 0x4004667Fu
#define SIOCATMARK 0x40047307u

#define MSG_OOB 0x1
#define MSG_PEEK 0x2
#define MSG_DONTROUTE 0x4
#define MSG_WAITALL 0x8

#define DGRAM_MAX 65507
#define TCP_BUF_DEFAULT 16384

struct socket {
    struct list link;
    struct kobj *obj;
    u32 pid;
    int type, proto;
    struct tcp_pcb *tcp;
    struct udp_pcb *udp;
    struct list rxq;                /* datagrams: struct pkt with src/sport */
    u32 rxq_bytes;
    u32 rcvbuf, sndbuf;
    u32 rcvtimeo, sndtimeo;         /* ms, 0 = wait forever */
    bool nbio, reuse, bcast, keepalive, nodelay, oobinline, dontroute, debug;
    bool linger_on;
    u16 linger_secs;
    bool bound, listening, connecting, connected, conn_failed;
    bool shut_rd, shut_wr;
    bool closed;                    /* closesocket in progress: blocked calls leave */
    int so_error;
    u8 ttl, tos;
    struct waitq wq;
    /* WSAEventSelect / WSAAsyncSelect */
    struct kobj *ev;
    u32 ev_mask, ev_armed, ev_pending;
    int ev_err[10];
};

static struct list sockets = LIST_INIT(sockets);
static int nsockets;
static struct waitq select_wq = { LIST_INIT(select_wq.list) };
static u32 sock_rx_dropped;

int sock_count(void) { return nsockets; }

/* ------------------------------------------------------------------ events */
static void ev_signal(struct socket *s, u32 bit, int err)
{
    if (!(s->ev_mask & bit) || !(s->ev_armed & bit))
        return;
    s->ev_armed &= ~bit;
    s->ev_pending |= bit;
    s->ev_err[__builtin_ctz(bit)] = err;
    if (s->ev)
        event_set(s->ev);
}

static bool tcp_readable(struct socket *s)
{
    struct tcp_pcb *t = s->tcp;
    return t->rcv.len || t->fin_rcvd || (t->state == TCP_CLOSED && (s->connected || t->error));
}

static bool dgram_readable(struct socket *s) { return !list_empty(&s->rxq) || (s->udp && s->udp->so_error); }

void sock_event(struct socket *s, u32 bit, int err)
{
    if (bit == NET_FD_CONNECT) {
        s->connecting = false;
        if (err) {
            s->so_error = err;
            s->conn_failed = true;
        } else {
            s->connected = true;
        }
    }
    ev_signal(s, bit, err);
    waitq_wake_all(&s->wq);
    waitq_wake_all(&select_wq);
}

/* re-enable an event after the call that consumes it, re-signalling if still true */
static void ev_rearm(struct socket *s, u32 bit)
{
    s->ev_armed |= bit & s->ev_mask;
    bool now = false;
    if (bit == NET_FD_READ)
        now = s->tcp ? (s->tcp->rcv.len != 0) : !list_empty(&s->rxq);
    else if (bit == NET_FD_ACCEPT)
        now = s->tcp && !list_empty(&s->tcp->accept_q);
    if (now)
        ev_signal(s, bit, 0);
}

/* current select() readiness */
static u32 sock_poll(struct socket *s)
{
    u32 r = 0;
    if (s->tcp) {
        struct tcp_pcb *t = s->tcp;
        if (s->listening) {
            if (!list_empty(&t->accept_q))
                r |= INF_SEL_READ;
        } else if (s->conn_failed) {
            r |= INF_SEL_EXCEPT;
        } else if (s->connected) {
            if (tcp_readable(s) || s->shut_rd)
                r |= INF_SEL_READ;
            if (tcp_writable(t) || t->state == TCP_CLOSED)
                r |= INF_SEL_WRITE;
        }
    } else {
        if (dgram_readable(s))
            r |= INF_SEL_READ;
        if (!s->shut_wr)
            r |= INF_SEL_WRITE;
    }
    return r;
}

/* ------------------------------------------------------------------ helpers */
static struct socket *get_sock(u32 h, struct kobj **op)
{
    struct kobj *o = handle_get(current->proc, h, KO_SOCKET);
    if (!o)
        return NULL;
    *op = o;
    return o->data;
}

static int get_sockaddr(u32 uaddr, u32 len, u32 *ip, u16 *port)
{
    u8 sa[16];
    if (!uaddr || (s32)len < 16 || copy_from_user(sa, uaddr, 16) < 0)
        return -WSAEFAULT;
    u16 fam = (u16)(sa[0] | (sa[1] << 8));
    if (fam != AF_INET)
        return -WSAEAFNOSUPPORT;
    *port = get_be16(sa + 2);
    *ip = get_be32(sa + 4);
    return 0;
}

static int put_sockaddr(u32 uaddr, u32 ulen, u32 ip, u16 port)
{
    if (!uaddr)
        return 0;
    s32 len;
    if (!ulen || copy_from_user(&len, ulen, 4) < 0 || len < 16)
        return -WSAEFAULT;
    u8 sa[16];
    memset(sa, 0, sizeof sa);
    sa[0] = AF_INET;
    put_be16(sa + 2, port);
    put_be32(sa + 4, ip);
    len = 16;
    if (copy_to_user(uaddr, sa, 16) < 0 || copy_to_user(ulen, &len, 4) < 0)
        return -WSAEFAULT;
    return 0;
}

/* sleep until the socket changes; 0, or -WSAETIMEDOUT / -WSAEINTR */
static int sock_wait(struct socket *s, u64 deadline)
{
    if (net_interrupted() || s->closed)
        return -WSAEINTR;
    u32 slice = 100;
    if (deadline) {
        if (ticks >= deadline)
            return -WSAETIMEDOUT;
        slice = (u32)MIN(deadline - ticks, 100ull);
    }
    net_sleep(&s->wq, slice);
    if (net_interrupted() || s->closed)
        return -WSAEINTR;
    return 0;
}

static u64 deadline_for(u32 ms) { return ms ? ticks + ms : 0; }

static void drain_rxq(struct socket *s)
{
    while (!list_empty(&s->rxq)) {
        struct pkt *p = container_of(s->rxq.next, struct pkt, link);
        list_del(&p->link);
        pkt_free(p);
    }
    s->rxq_bytes = 0;
}

/* ------------------------------------------------------------------ datagram receive */
static void queue_datagram(struct socket *s, struct pkt *p)
{
    u32 limit = MAX(s->rcvbuf, 32768u);
    if (s->shut_rd || s->rxq_bytes + p->len > limit) {
        sock_rx_dropped++;
        pkt_free(p);
        return;
    }
    list_add_tail(&s->rxq, &p->link);
    s->rxq_bytes += p->len;
    sock_event(s, NET_FD_READ, 0);
}

void sock_udp_recv(struct udp_pcb *pcb, struct pkt *p) { queue_datagram(pcb->ctx, p); }

static void sock_udp_error(struct udp_pcb *pcb, int err)
{
    struct socket *s = pcb->ctx;
    if (pcb->rport) {
        pcb->so_error = err;
        sock_event(s, NET_FD_READ, err);
    }
}

/* raw ICMP sockets get a copy of every ICMP datagram, IP header included */
void raw_icmp_input(struct pkt *p)
{
    struct list *it;
    list_for_each(it, &sockets) {
        struct socket *s = container_of(it, struct socket, link);
        if (s->type != SOCK_RAW || s->proto != IPPROTO_ICMP || !p->nh)
            continue;
        u32 ihl = (u32)(p->data - p->nh);
        struct pkt *c = pkt_alloc_raw(ihl + p->len);
        if (!c)
            continue;
        memcpy(c->data, p->nh, ihl + p->len);
        c->len = ihl + p->len;
        c->src = p->src;
        c->dst = p->dst;
        queue_datagram(s, c);
    }
}

/* ------------------------------------------------------------------ lifetime */
static void sock_destroy(struct kobj *o)
{
    struct socket *s = o->data;
    if (!s)
        return;
    net_lock();
    list_del(&s->link);
    nsockets--;
    if (s->tcp) {
        if (s->linger_on && !s->linger_secs)
            tcp_abort(s->tcp, WSAECONNABORTED);
        if (s->tcp->state == TCP_CLOSED)
            tcp_release(s->tcp);
        else
            tcp_close(s->tcp);
        s->tcp = NULL;
    }
    if (s->udp)
        udp_free(s->udp);
    drain_rxq(s);
    struct kobj *ev = s->ev;
    s->ev = NULL;
    waitq_wake_all(&select_wq);
    net_unlock();
    if (ev)
        kobj_unref(ev);
    kfree(s);
    o->data = NULL;
}

/* every socket carries kernel buffers: one program may hold SOCK_PROC_MAX
 * of them and the system SOCK_SYS_MAX, so a socket leak hits WSAEMFILE
 * instead of eating the kernel heap */
#define SOCK_PROC_MAX 256
#define SOCK_SYS_MAX  1024
static bool sock_quota_ok(u32 pid)
{
    if (nsockets >= SOCK_SYS_MAX)
        return false;
    int mine = 0;
    struct list *it;
    list_for_each(it, &sockets) {
        struct socket *q = container_of(it, struct socket, link);
        if (q->pid == pid && ++mine >= SOCK_PROC_MAX)
            return false;
    }
    return true;
}

static u32 do_socket(u32 af, u32 type, u32 proto)
{
    if (af != AF_INET)
        return (u32)-WSAEAFNOSUPPORT;
    if (type == SOCK_STREAM) {
        if (proto && proto != IPPROTO_TCP)
            return (u32)-WSAEPROTONOSUPPORT;
        proto = IPPROTO_TCP;
    } else if (type == SOCK_DGRAM) {
        if (proto && proto != IPPROTO_UDP)
            return (u32)-WSAEPROTONOSUPPORT;
        proto = IPPROTO_UDP;
    } else if (type == SOCK_RAW) {
        if (proto != IPPROTO_ICMP)
            return (u32)-WSAEPROTONOSUPPORT;
    } else {
        return (u32)-WSAESOCKTNOSUPPORT;
    }
    net_lock();
    bool quota = sock_quota_ok(current->proc->pid);
    net_unlock();
    if (!quota)
        return (u32)-WSAEMFILE;
    struct socket *s = kzalloc(sizeof *s);
    struct kobj *o = kobj_new(KO_SOCKET, 0);
    if (!s || !o) {
        kfree(s);
        kobj_unref(o);
        return (u32)-WSAENOBUFS;
    }
    s->obj = o;
    s->type = (int)type;
    s->proto = (int)proto;
    s->pid = current->proc->pid;
    s->rcvbuf = s->sndbuf = TCP_BUF_DEFAULT;
    s->ttl = IP_DEFAULT_TTL;
    list_init(&s->rxq);
    waitq_init(&s->wq);
    net_lock();
    if (type == SOCK_STREAM) {
        s->tcp = tcp_new(s->sndbuf, s->rcvbuf);
        if (s->tcp)
            s->tcp->sock = s;
    } else if (type == SOCK_DGRAM) {
        s->udp = udp_new(sock_udp_recv, s);
        if (s->udp)
            s->udp->error = sock_udp_error;
    }
    if ((type == SOCK_STREAM && !s->tcp) || (type == SOCK_DGRAM && !s->udp)) {
        net_unlock();
        kfree(s);
        kobj_unref(o);
        return (u32)-WSAENOBUFS;
    }
    list_add_tail(&sockets, &s->link);
    nsockets++;
    net_unlock();
    o->data = s;
    o->destroy = sock_destroy;
    u32 h = handle_alloc(current->proc, o, 0x1F01FF);
    if (!h) {
        kobj_unref(o);
        return (u32)-WSAEMFILE;
    }
    return h;
}

/* a TCP socket whose connection attempt died gets a fresh pcb to try again */
static int renew_pcb(struct socket *s)
{
    struct tcp_pcb *old = s->tcp;
    struct tcp_pcb *t = tcp_new(s->sndbuf, s->rcvbuf);
    if (!t)
        return -WSAENOBUFS;
    t->sock = s;
    t->nodelay = s->nodelay;
    t->keepalive = s->keepalive;
    t->reuse = s->reuse;
    t->ttl = s->ttl;
    t->tos = s->tos;
    u32 lip = old->lip;
    u16 lport = old->lport;
    bool was_bound = s->bound;
    tcp_release(old);
    s->tcp = t;
    s->conn_failed = false;
    s->so_error = 0;
    if (was_bound)
        tcp_bind(t, lip, lport);
    return 0;
}

/* ------------------------------------------------------------------ calls */
static int do_bind(struct socket *s, u32 ua, u32 len)
{
    u32 ip;
    u16 port;
    int r = get_sockaddr(ua, len, &ip, &port);
    if (r < 0)
        return r;
    if (s->bound)
        return -WSAEINVAL;
    if (s->tcp)
        r = tcp_bind(s->tcp, ip, port);
    else if (s->udp)
        r = udp_bind(s->udp, ip, port);
    if (r == 0)
        s->bound = true;
    return r;
}

static int do_connect(struct socket *s, u32 ua, u32 len)
{
    u32 ip;
    u16 port;
    int r = get_sockaddr(ua, len, &ip, &port);
    if (r < 0)
        return r;
    if (s->udp || s->type == SOCK_RAW) {
        if (!ip && !port) {
            if (s->udp)
                udp_connect(s->udp, 0, 0);
            s->connected = false;
            return 0;
        }
        if (s->udp) {
            if (ip_is_broadcast(ip) && !s->bcast)
                return -WSAEACCES;
            r = udp_connect(s->udp, ip, port);
            if (r < 0)
                return r;
        }
        s->bound = true;
        s->connected = true;
        return 0;
    }
    if (s->listening)
        return -WSAEINVAL;
    if (s->connected && s->tcp->state != TCP_CLOSED)
        return -WSAEISCONN;
    if (s->connecting)
        return s->nbio ? -WSAEALREADY : -WSAEINPROGRESS;
    if (!ip || !port)
        return -WSAEADDRNOTAVAIL;
    if (s->tcp->state != TCP_CLOSED || s->tcp->rport || s->conn_failed) {
        r = renew_pcb(s);
        if (r < 0)
            return r;
        s->connected = false;
    }
    r = tcp_connect(s->tcp, ip, port);
    if (r < 0)
        return r;
    s->bound = true;
    s->connecting = true;
    s->so_error = 0;
    if (s->nbio)
        return -WSAEWOULDBLOCK;
    u64 end = ticks + 75000;    /* TCP gives up long before this */
    while (s->tcp->state == TCP_SYN_SENT || s->tcp->state == TCP_SYN_RCVD) {
        int w = sock_wait(s, end);
        if (w < 0) {
            if (w == -WSAEINTR)
                tcp_abort(s->tcp, WSAEINTR);
            s->connecting = false;
            return w;
        }
    }
    s->connecting = false;
    if (s->tcp->state == TCP_CLOSED) {
        /* reported right here, so it is not left pending for select or SO_ERROR */
        s->conn_failed = false;
        s->so_error = 0;
        int err = s->tcp->error ? s->tcp->error : WSAECONNREFUSED;
        return -err;
    }
    s->connected = true;
    return 0;
}

static int do_listen(struct socket *s, int backlog)
{
    if (!s->tcp)
        return -WSAEOPNOTSUPP;
    if (s->connected || s->connecting)
        return -WSAEISCONN;
    if (!s->bound)
        return -WSAEINVAL;
    if (backlog > 32 || backlog < 0)
        backlog = 32;
    int r = tcp_listen(s->tcp, backlog ? backlog : 1);
    if (r == 0)
        s->listening = true;
    return r;
}

static u32 do_accept(struct socket *s, u32 ua, u32 ulen)
{
    if (!s->tcp)
        return (u32)-WSAEOPNOTSUPP;
    if (!s->listening)
        return (u32)-WSAEINVAL;
    if (ua) {
        s32 l;
        if (!ulen || copy_from_user(&l, ulen, 4) < 0 || l < 16)
            return (u32)-WSAEFAULT;
    }
    struct tcp_pcb *c;
    while (!(c = tcp_accept(s->tcp))) {
        if (s->nbio) {
            ev_rearm(s, NET_FD_ACCEPT);
            return (u32)-WSAEWOULDBLOCK;
        }
        int w = sock_wait(s, 0);
        if (w < 0)
            return (u32)w;
        if (s->tcp->state != TCP_LISTEN)
            return (u32)-WSAEINVAL;
    }
    struct socket *n = kzalloc(sizeof *n);
    struct kobj *o = kobj_new(KO_SOCKET, 0);
    if (!n || !o) {
        kfree(n);
        kobj_unref(o);
        tcp_abort(c, WSAENOBUFS);
        return (u32)-WSAENOBUFS;
    }
    /* the accepted socket inherits the listener's properties */
    n->obj = o;
    n->pid = current->proc->pid;
    n->type = SOCK_STREAM;
    n->proto = IPPROTO_TCP;
    n->tcp = c;
    c->sock = n;
    n->rcvbuf = s->rcvbuf;
    n->sndbuf = s->sndbuf;
    n->rcvtimeo = s->rcvtimeo;
    n->sndtimeo = s->sndtimeo;
    n->nbio = s->nbio;
    n->keepalive = s->keepalive;
    n->nodelay = s->nodelay;
    n->linger_on = s->linger_on;
    n->linger_secs = s->linger_secs;
    n->oobinline = s->oobinline;
    n->ttl = s->ttl;
    n->bound = n->connected = true;
    list_init(&n->rxq);
    waitq_init(&n->wq);
    if (s->ev) {
        kobj_ref(s->ev);
        n->ev = s->ev;
        n->ev_mask = s->ev_mask;
        n->ev_armed = s->ev_mask;
    }
    list_add_tail(&sockets, &n->link);
    nsockets++;
    o->data = n;
    o->destroy = sock_destroy;
    ev_rearm(s, NET_FD_ACCEPT);
    if (c->rcv.len || c->fin_rcvd)
        ev_signal(n, NET_FD_READ, 0);
    if (c->fin_rcvd)
        ev_signal(n, NET_FD_CLOSE, 0);
    ev_signal(n, NET_FD_WRITE, 0);
    u32 h = handle_alloc(current->proc, o, 0x1F01FF);
    if (!h) {
        /* the destroy hook closes the connection; it needs the lock we hold, which is recursive */
        kobj_unref(o);
        return (u32)-WSAEMFILE;
    }
    int r = put_sockaddr(ua, ulen, c->rip, c->rport);
    (void)r;
    return h;
}

static int do_send(struct socket *s, u32 buf, u32 n, u32 flags, u32 ua, u32 ualen)
{
    if (s->shut_wr)
        return -WSAESHUTDOWN;
    if (s->tcp) {
        if (s->listening)
            return -WSAENOTCONN;
        if (!s->connected)
            return -WSAENOTCONN;
        if (s->tcp->state == TCP_CLOSED)
            return s->tcp->error ? -s->tcp->error : -WSAECONNRESET;
        u32 total = 0;
        u64 end = deadline_for(s->sndtimeo);
        while (total < n) {
            int r = tcp_send_user(s->tcp, buf + total, n - total, false);
            if (r < 0)
                return total ? (int)total : r;
            total += (u32)r;
            if (total == n)
                break;
            if (s->nbio) {
                if (!total) {
                    ev_rearm(s, NET_FD_WRITE);
                    return -WSAEWOULDBLOCK;
                }
                break;
            }
            int w = sock_wait(s, end);
            if (w < 0)
                return total ? (int)total : w;
            if (s->tcp->state == TCP_CLOSED)
                return total ? (int)total : (s->tcp->error ? -s->tcp->error : -WSAECONNRESET);
        }
        return (int)total;
    }
    /* datagram */
    u32 ip;
    u16 port;
    if (s->connected && s->udp) {
        ip = s->udp->rip;
        port = s->udp->rport;
    } else if (s->connected && s->type == SOCK_RAW && !ua) {
        return -WSAEDESTADDRREQ;
    } else {
        if (!ua)
            return -WSAENOTCONN;
        int r = get_sockaddr(ua, ualen, &ip, &port);
        if (r < 0)
            return r;
    }
    if (!ip || (s->udp && !port))
        return -WSAEADDRNOTAVAIL;
    if (n > DGRAM_MAX)
        return -WSAEMSGSIZE;
    if (ip_is_broadcast(ip) && !s->bcast)
        return -WSAEACCES;
    struct pkt *p = pkt_alloc(n + 8);
    if (!p)
        return -WSAENOBUFS;
    if (n && copy_from_user(pkt_put(p, n), buf, n) < 0) {
        pkt_free(p);
        return -WSAEFAULT;
    }
    int r;
    if (s->udp) {
        s->udp->broadcast = s->bcast;
        s->udp->ttl = s->ttl;
        s->udp->tos = s->tos;
        r = udp_send(s->udp, p, ip, port);
        s->bound = true;
    } else {
        r = ip_output(p, 0, ip, (u8)s->proto, s->ttl, s->tos, false);
    }
    return r < 0 ? r : (int)n;
}

static int do_recv(struct socket *s, u32 buf, u32 n, u32 flags, u32 ua, u32 ualen)
{
    bool peek = (flags & MSG_PEEK) != 0;
    if (flags & MSG_OOB)
        return -WSAEINVAL;      /* no urgent data is ever kept */
    if (s->shut_rd)
        return -WSAESHUTDOWN;
    u64 end = deadline_for(s->rcvtimeo);
    if (s->tcp) {
        if (s->listening || (!s->connected && !s->conn_failed))
            return -WSAENOTCONN;
        struct tcp_pcb *t = s->tcp;
        u32 total = 0;
        for (;;) {
            if (t->rcv.len) {
                int r = tcp_recv_user(t, buf + total, n - total, peek);
                if (r < 0)
                    return total ? (int)total : r;
                total += (u32)r;
                if (!(flags & MSG_WAITALL) || peek || total >= n)
                    break;
                continue;
            }
            if (t->fin_rcvd || total)
                break;      /* orderly close (0), or a short MSG_WAITALL read */
            if (t->state == TCP_CLOSED)
                return t->error ? -t->error : 0;
            if (s->nbio) {
                ev_rearm(s, NET_FD_READ);
                return -WSAEWOULDBLOCK;
            }
            int w = sock_wait(s, end);
            if (w < 0)
                return w;
        }
        ev_rearm(s, NET_FD_READ);
        if (ua)
            put_sockaddr(ua, ualen, t->rip, t->rport);
        return (int)total;
    }
    /* datagram */
    if (!s->bound && s->udp)
        return -WSAEINVAL;
    for (;;) {
        if (s->udp && s->udp->so_error) {
            int e = s->udp->so_error;
            s->udp->so_error = 0;
            return -e;
        }
        if (!list_empty(&s->rxq))
            break;
        if (s->nbio) {
            ev_rearm(s, NET_FD_READ);
            return -WSAEWOULDBLOCK;
        }
        int w = sock_wait(s, end);
        if (w < 0)
            return w;
    }
    struct pkt *p = container_of(s->rxq.next, struct pkt, link);
    u32 k = MIN(n, p->len);
    if (k && copy_to_user(buf, p->data, k) < 0)
        return -WSAEFAULT;
    int r = put_sockaddr(ua, ualen, p->src, p->sport);
    if (r < 0)
        return r;
    bool truncated = p->len > n;
    if (!peek) {
        list_del(&p->link);
        s->rxq_bytes -= p->len;
        pkt_free(p);
    }
    ev_rearm(s, NET_FD_READ);
    return truncated ? -WSAEMSGSIZE : (int)k;
}

static int do_shutdown(struct socket *s, u32 how)
{
    if (how > 2)
        return -WSAEINVAL;
    if (s->tcp && !s->connected)
        return -WSAENOTCONN;
    if (how == 0 || how == 2)
        s->shut_rd = true;
    if (how == 1 || how == 2) {
        s->shut_wr = true;
        if (s->tcp)
            tcp_shutdown_send(s->tcp);
    }
    waitq_wake_all(&s->wq);
    return 0;
}

static int optval_in(u32 uval, u32 len, u32 *v)
{
    *v = 0;
    if (!uval || !len)
        return -WSAEFAULT;
    u8 b[4] = { 0 };
    if (copy_from_user(b, uval, MIN(len, 4u)) < 0)
        return -WSAEFAULT;
    *v = (u32)b[0] | ((u32)b[1] << 8) | ((u32)b[2] << 16) | ((u32)b[3] << 24);
    return 0;
}

static int do_setopt(struct socket *s, u32 level, u32 opt, u32 uval, u32 len)
{
    u32 v;
    if (level == SOL_SOCKET && opt == SO_LINGER) {
        u16 l[2];
        if (!uval || len < 4 || copy_from_user(l, uval, 4) < 0)
            return -WSAEFAULT;
        if (s->type != SOCK_STREAM)
            return -WSAENOPROTOOPT;
        s->linger_on = l[0] != 0;
        s->linger_secs = l[1];
        return 0;
    }
    int r = optval_in(uval, len, &v);
    if (r < 0)
        return r;
    if (level == SOL_SOCKET) {
        switch (opt) {
        case SO_DEBUG: s->debug = v != 0; return 0;
        case SO_REUSEADDR:
            s->reuse = v != 0;
            if (s->tcp)
                s->tcp->reuse = s->reuse;
            if (s->udp)
                s->udp->reuse = s->reuse;
            return 0;
        case SO_EXCLUSIVEADDRUSE: return 0;
        case SO_KEEPALIVE:
            if (!s->tcp)
                return -WSAENOPROTOOPT;
            s->keepalive = s->tcp->keepalive = v != 0;
            s->tcp->t_keep = s->keepalive && s->tcp->state == TCP_ESTABLISHED ? ticks + 2ull * 3600 * 1000 : 0;
            return 0;
        case SO_DONTROUTE: s->dontroute = v != 0; return 0;
        case SO_BROADCAST:
            if (s->tcp)
                return -WSAENOPROTOOPT;
            s->bcast = v != 0;
            if (s->udp)
                s->udp->broadcast = s->bcast;
            return 0;
        case SO_USELOOPBACK: return 0;
        case SO_OOBINLINE: s->oobinline = v != 0; return 0;
        case SO_DONTLINGER:
            if (s->type != SOCK_STREAM)
                return -WSAENOPROTOOPT;
            s->linger_on = v == 0;
            return 0;
        case SO_SNDBUF:
        case SO_RCVBUF: {
            u32 size = MIN(MAX(v, 1024u), 256u * 1024);
            if (opt == SO_SNDBUF)
                s->sndbuf = size;
            else
                s->rcvbuf = size;
            /* a TCP ring can still be resized while nothing is in it */
            if (s->tcp && s->tcp->state == TCP_CLOSED && !s->listening) {
                struct ringbuf *rb = opt == SO_SNDBUF ? &s->tcp->snd : &s->tcp->rcv;
                if (!rb->len) {
                    u8 *nb = kmalloc(size);
                    if (nb) {
                        kfree(rb->buf);
                        rb->buf = nb;
                        rb->size = size;
                        rb->head = 0;
                    }
                }
            }
            return 0;
        }
        case SO_SNDLOWAT:
        case SO_RCVLOWAT: return 0;
        case SO_SNDTIMEO: s->sndtimeo = v; return 0;
        case SO_RCVTIMEO: s->rcvtimeo = v; return 0;
        default: return -WSAENOPROTOOPT;
        }
    }
    if (level == IPPROTO_TCP) {
        if (!s->tcp)
            return -WSAENOPROTOOPT;
        if (opt == TCP_NODELAY) {
            s->nodelay = s->tcp->nodelay = v != 0;
            return 0;
        }
        return -WSAENOPROTOOPT;
    }
    if (level == 0) {   /* IPPROTO_IP */
        switch (opt) {
        case IP_TTL:
            if (v < 1 || v > 255)
                return -WSAEINVAL;
            s->ttl = (u8)v;
            if (s->tcp)
                s->tcp->ttl = s->ttl;
            if (s->udp)
                s->udp->ttl = s->ttl;
            return 0;
        case IP_TOS:
            s->tos = (u8)v;
            if (s->tcp)
                s->tcp->tos = s->tos;
            return 0;
        case IP_DONTFRAGMENT:
        case IP_OPTIONS:
        case IP_MULTICAST_IF:
        case IP_MULTICAST_TTL:
        case IP_MULTICAST_LOOP:
        case IP_ADD_MEMBERSHIP:
        case IP_DROP_MEMBERSHIP:
            return 0;   /* accepted; multicast is not routed */
        default:
            return -WSAENOPROTOOPT;
        }
    }
    return -WSAEINVAL;
}

static int do_getopt(struct socket *s, u32 level, u32 opt, u32 uval, u32 ulen)
{
    s32 len;
    if (!uval || !ulen || copy_from_user(&len, ulen, 4) < 0 || len <= 0)
        return -WSAEFAULT;
    u32 v = 0;
    u32 size = 4;
    u16 lg[2];
    const void *src = &v;
    if (level == SOL_SOCKET) {
        switch (opt) {
        case SO_DEBUG: v = s->debug; break;
        case SO_ACCEPTCONN: v = s->listening; break;
        case SO_REUSEADDR: v = s->reuse; break;
        case SO_EXCLUSIVEADDRUSE: v = 0; break;
        case SO_KEEPALIVE: v = s->keepalive; break;
        case SO_DONTROUTE: v = s->dontroute; break;
        case SO_BROADCAST: v = s->bcast; break;
        case SO_OOBINLINE: v = s->oobinline; break;
        case SO_DONTLINGER: v = !s->linger_on; break;
        case SO_LINGER:
            lg[0] = s->linger_on;
            lg[1] = s->linger_secs;
            src = lg;
            break;
        case SO_SNDBUF: v = s->sndbuf; break;
        case SO_RCVBUF: v = s->rcvbuf; break;
        case SO_SNDLOWAT: v = 1; break;
        case SO_RCVLOWAT: v = 1; break;
        case SO_SNDTIMEO: v = s->sndtimeo; break;
        case SO_RCVTIMEO: v = s->rcvtimeo; break;
        case SO_ERROR:
            v = (u32)s->so_error;
            if (!v && s->tcp && s->tcp->state == TCP_CLOSED && s->tcp->error && s->connected)
                v = (u32)s->tcp->error;
            s->so_error = 0;
            break;
        case SO_TYPE: v = (u32)s->type; break;
        case SO_MAX_MSG_SIZE:
            if (s->tcp)
                return -WSAENOPROTOOPT;
            v = DGRAM_MAX;
            break;
        default: return -WSAENOPROTOOPT;
        }
    } else if (level == IPPROTO_TCP) {
        if (!s->tcp || opt != TCP_NODELAY)
            return -WSAENOPROTOOPT;
        v = s->nodelay;
    } else if (level == 0) {
        if (opt == IP_TTL)
            v = s->ttl;
        else if (opt == IP_TOS)
            v = s->tos;
        else if (opt == IP_MULTICAST_TTL)
            v = 1;
        else if (opt == IP_MULTICAST_LOOP)
            v = 1;
        else if (opt == IP_DONTFRAGMENT)
            v = 0;
        else
            return -WSAENOPROTOOPT;
    } else {
        return -WSAEINVAL;
    }
    /* BOOLs and small values may be read into a shorter buffer */
    u32 out = MIN((u32)len, size);
    if (copy_to_user(uval, src, out) < 0)
        return -WSAEFAULT;
    len = (s32)out;
    copy_to_user(ulen, &len, 4);
    return 0;
}

static int do_sockname(struct socket *s, bool peer, u32 ua, u32 ulen)
{
    u32 ip = 0;
    u16 port = 0;
    if (peer) {
        if (!s->connected)
            return -WSAENOTCONN;
        if (s->tcp) {
            ip = s->tcp->rip;
            port = s->tcp->rport;
        } else if (s->udp) {
            ip = s->udp->rip;
            port = s->udp->rport;
        }
    } else {
        if (!s->bound)
            return -WSAEINVAL;
        if (s->tcp) {
            ip = s->tcp->lip;
            port = s->tcp->lport;
        } else if (s->udp) {
            ip = s->udp->lip;
            port = s->udp->lport;
            if (!ip && s->udp->rip)
                ip = ip_source_for(s->udp->rip);
        }
    }
    if (!ua || !ulen)
        return -WSAEFAULT;
    return put_sockaddr(ua, ulen, ip, port);
}

static int do_ioctl(struct socket *s, u32 cmd, u32 uarg)
{
    u32 v;
    switch (cmd) {
    case FIONBIO:
        if (copy_from_user(&v, uarg, 4) < 0)
            return -WSAEFAULT;
        if (!v && s->ev_mask)
            return -WSAEINVAL;      /* an event selection keeps the socket non-blocking */
        s->nbio = v != 0;
        return 0;
    case FIONREAD:
        if (s->tcp)
            v = s->listening ? 0 : s->tcp->rcv.len;
        else
            v = s->rxq_bytes;
        return copy_to_user(uarg, &v, 4) < 0 ? -WSAEFAULT : 0;
    case SIOCATMARK:
        v = 1;
        return copy_to_user(uarg, &v, 4) < 0 ? -WSAEFAULT : 0;
    default:
        return -WSAEINVAL;
    }
}

static int do_eventselect(struct socket *s, u32 hev, u32 mask)
{
    struct kobj *ev = NULL;
    if (hev) {
        ev = handle_get(current->proc, hev, KO_EVENT);
        if (!ev)
            return -WSAEINVAL;
    } else if (mask) {
        return -WSAEINVAL;
    }
    struct kobj *old = s->ev;
    s->ev = ev;
    s->ev_mask = mask & 0x3FF;
    s->ev_armed = s->ev_mask;
    s->ev_pending = 0;
    memset(s->ev_err, 0, sizeof s->ev_err);
    if (s->ev_mask)
        s->nbio = true;
    /* report what is already true */
    if (s->tcp) {
        struct tcp_pcb *t = s->tcp;
        if (s->listening && !list_empty(&t->accept_q))
            ev_signal(s, NET_FD_ACCEPT, 0);
        if (s->connected && (t->rcv.len || t->fin_rcvd))
            ev_signal(s, NET_FD_READ, 0);
        if (s->connected && tcp_writable(t))
            ev_signal(s, NET_FD_WRITE, 0);
        if (s->connected && (t->fin_rcvd || t->state == TCP_CLOSED))
            ev_signal(s, NET_FD_CLOSE, t->state == TCP_CLOSED ? t->error : 0);
    } else {
        if (!list_empty(&s->rxq))
            ev_signal(s, NET_FD_READ, 0);
        ev_signal(s, NET_FD_WRITE, 0);
    }
    if (old)
        kobj_unref(old);
    return 0;
}

static int do_enum_events(struct socket *s, u32 hev, u32 uout)
{
    struct inf_netevents ne;
    ne.events = s->ev_pending;
    for (int i = 0; i < 10; i++)
        ne.errors[i] = (s->ev_pending & (1u << i)) ? s->ev_err[i] : 0;
    s->ev_pending = 0;
    if (hev) {
        struct kobj *e = handle_get(current->proc, hev, KO_EVENT);
        if (e) {
            event_reset(e);
            kobj_unref(e);
        }
    }
    if (!uout || copy_to_user(uout, &ne, sizeof ne) < 0)
        return -WSAEFAULT;
    return 0;
}

/* closesocket: honour SO_LINGER, then drop the handle */
static int do_close(u32 h)
{
    struct kobj *o;
    struct socket *s = get_sock(h, &o);
    if (!s)
        return -WSAENOTSOCK;
    net_lock();
    s->closed = true;
    waitq_wake_all(&s->wq);
    waitq_wake_all(&select_wq);
    if (s->tcp && s->linger_on && s->linger_secs && !s->nbio && s->connected) {
        /* lingering close: wait for the data and our FIN to be acknowledged */
        tcp_shutdown_send(s->tcp);
        u64 end = ticks + s->linger_secs * 1000ull;
        while (s->tcp->state != TCP_CLOSED && s->tcp->state != TCP_TIME_WAIT && s->tcp->state != TCP_FIN_WAIT_2 &&
               ticks < end && !net_interrupted())
            net_sleep(&s->wq, (u32)MIN(end - ticks, 100ull));
    }
    net_unlock();
    kobj_unref(o);
    int r = handle_close(current->proc, h);
    return r < 0 ? -WSAENOTSOCK : 0;
}

static int do_select(u32 n, u32 uhandles, u32 uevents, u32 timeout)
{
    if (!n || n > 1024)
        return -WSAEINVAL;
    u32 *hs = kmalloc(n * 4), *ev = kmalloc(n * 4), *out = kzalloc(n * 4);
    struct kobj **objs = kzalloc(n * sizeof *objs);
    int result = 0;
    if (!hs || !ev || !out || !objs) {
        result = -WSAENOBUFS;
        goto done;
    }
    if (copy_from_user(hs, uhandles, n * 4) < 0 || copy_from_user(ev, uevents, n * 4) < 0) {
        result = -WSAEFAULT;
        goto done;
    }
    for (u32 i = 0; i < n; i++) {
        objs[i] = handle_get(current->proc, hs[i], KO_SOCKET);
        if (!objs[i]) {
            result = -WSAENOTSOCK;
            goto done;
        }
    }
    u64 end = timeout == 0xFFFFFFFFu ? 0 : ticks + timeout;
    net_lock();
    for (;;) {
        int ready = 0;
        for (u32 i = 0; i < n; i++) {
            struct socket *s = objs[i]->data;
            out[i] = s ? (sock_poll(s) & ev[i]) : (ev[i] & INF_SEL_EXCEPT);
            if (out[i])
                ready++;
        }
        if (ready || !timeout || (end && ticks >= end)) {
            result = ready;
            break;
        }
        if (net_interrupted()) {
            result = -WSAEINTR;
            break;
        }
        net_sleep(&select_wq, end ? (u32)MIN(end - ticks, 100ull) : 100);
    }
    net_unlock();
    if (result >= 0 && copy_to_user(uevents, out, n * 4) < 0)
        result = -WSAEFAULT;
done:
    if (objs)
        for (u32 i = 0; i < n; i++)
            if (objs[i])
                kobj_unref(objs[i]);
    kfree(hs);
    kfree(ev);
    kfree(out);
    kfree(objs);
    return result;
}

static int do_net_info(u32 uout, u32 size)
{
    struct inf_netinfo ni;
    memset(&ni, 0, sizeof ni);
    net_lock();
    struct netif *n = net_primary;
    if (n) {
        ni.ip = net_swap32(n->ip);
        ni.mask = net_swap32(n->mask);
        ni.gateway = net_swap32(n->gw);
        ni.dns = net_swap32(n->dns[0]);
        ni.dns2 = net_swap32(n->dns[1]);
        memcpy(ni.mac, n->mac, 6);
        ni.up = n->up && n->link && n->configured;
        ni.dhcp = n->dhcp;
        ni.rx_packets = n->rx_packets;
        ni.tx_packets = n->tx_packets;
        ni.rx_bytes = n->rx_bytes;
        ni.tx_bytes = n->tx_bytes;
        ni.rx_errors = n->rx_errors;
        ni.tx_errors = n->tx_errors;
        ni.rx_dropped = n->rx_dropped;
        ni.dhcp_server = net_swap32(n->dhcp_server);
        ni.lease_secs = n->lease_secs;
        ni.mtu = n->mtu;
        strlcpy(ni.driver, n->desc, sizeof ni.driver);
        strlcpy(ni.drvname, n->driver, sizeof ni.drvname);
        strlcpy(ni.domain, n->domain, sizeof ni.domain);
    }
    ni.sockets = (u32)nsockets;
    int l, tw;
    ni.tcp_conns = (u32)tcp_count(&l, &tw);
    ni.tcp_listen = (u32)l;
    ni.tcp_timewait = (u32)tw;
    ni.udp_pcbs = (u32)udp_count();
    strlcpy(ni.hostname, net_hostname, sizeof ni.hostname);
    net_unlock();
    u32 len = size ? MIN(size, (u32)sizeof ni) : (u32)sizeof ni;
    return copy_to_user(uout, &ni, len) < 0 ? -WSAEFAULT : 0;
}

/* ------------------------------------------------------------------ dispatcher */
u32 sys_net(u32 n, u32 *a)
{
    if (n == SYS_SOCKET)
        return do_socket(a[0], a[1], a[2]);
    if (n == SYS_SOCK_CLOSE)
        return (u32)do_close(a[0]);
    if (n == SYS_SELECT)
        return (u32)do_select(a[0], a[1], a[2], a[3]);
    if (n == SYS_NET_INFO)
        return (u32)do_net_info(a[0], a[1]);
    if (n == SYS_RESOLVE) {
        char name[256];
        if (strncpy_from_user(name, a[0], sizeof name) < 0)
            return (u32)-WSAEFAULT;
        u32 addrs[8];
        char canon[256];
        int max = (int)MIN(a[2], 8u);
        if (max <= 0 || !a[1])
            return (u32)-WSAEINVAL;
        net_lock();
        int r = dns_resolve(name, addrs, max, canon, sizeof canon);
        net_unlock();
        if (r > 0) {
            for (int i = 0; i < r; i++)
                addrs[i] = net_swap32(addrs[i]);
            if (copy_to_user(a[1], addrs, (u32)r * 4) < 0)
                return (u32)-WSAEFAULT;
            if (a[3] && copy_to_user(a[3], canon, strlen(canon) + 1) < 0)
                return (u32)-WSAEFAULT;
        }
        return (u32)r;
    }
    if (n == SYS_RESOLVE_ADDR) {
        char name[256];
        net_lock();
        int r = dns_reverse(net_swap32(a[0]), name, sizeof name);
        net_unlock();
        if (r >= 0 && copy_to_user(a[1], name, MIN((u32)r + 1, a[2])) < 0)
            return (u32)-WSAEFAULT;
        return (u32)r;
    }
    if (n == SYS_PING) {
        struct inf_pingreply res;
        memset(&res, 0, sizeof res);
        u32 timeout = MIN(MAX(a[2], 1u), 60000u);
        net_lock();
        int r = icmp_ping(net_swap32(a[0]), (u16)a[1], MIN(a[4], 65500u), (u8)a[5], timeout, &res);
        net_unlock();
        if (r == 0 && a[3] && copy_to_user(a[3], &res, sizeof res) < 0)
            return (u32)-WSAEFAULT;
        return (u32)r;
    }
    if (n == SYS_NET_WAIT_READY) {
        u64 end = ticks + MIN(a[0], 60000u);
        net_lock();
        while ((!net_primary || !net_primary->configured) && ticks < end && !net_interrupted())
            net_sleep(&net_config_wq, (u32)MIN(end - ticks, 100ull));
        int r = net_primary && net_primary->configured ? 0 : net_primary ? -WSAETIMEDOUT : -WSAENETDOWN;
        net_unlock();
        return (u32)r;
    }

    /* everything else works on a socket */
    struct kobj *o;
    struct socket *s = get_sock(a[0], &o);
    if (!s)
        return (u32)-WSAENOTSOCK;
    int r;
    net_lock();
    switch (n) {
    case SYS_BIND: r = do_bind(s, a[1], a[2]); break;
    case SYS_CONNECT: r = do_connect(s, a[1], a[2]); break;
    case SYS_LISTEN: r = do_listen(s, (int)a[1]); break;
    case SYS_ACCEPT: r = (int)do_accept(s, a[1], a[2]); break;
    case SYS_SEND: r = do_send(s, a[1], a[2], a[3], 0, 0); break;
    case SYS_SENDTO: r = do_send(s, a[1], a[2], a[3], a[4], a[5]); break;
    case SYS_RECV: r = do_recv(s, a[1], a[2], a[3], 0, 0); break;
    case SYS_RECVFROM: r = do_recv(s, a[1], a[2], a[3], a[4], a[5]); break;
    case SYS_SHUTDOWN_SOCK: r = do_shutdown(s, a[1]); break;
    case SYS_SOCK_OPT: r = a[1] ? do_setopt(s, a[2], a[3], a[4], a[5]) : do_getopt(s, a[2], a[3], a[4], a[5]); break;
    case SYS_SOCK_NAME: r = do_sockname(s, a[1] != 0, a[2], a[3]); break;
    case SYS_SOCK_IOCTL: r = do_ioctl(s, a[1], a[2]); break;
    case SYS_SOCK_EVENTSELECT: r = do_eventselect(s, a[1], a[2]); break;
    case SYS_SOCK_ENUM_EVENTS: r = do_enum_events(s, a[1], a[2]); break;
    default: r = -WSAEINVAL; break;
    }
    net_unlock();
    kobj_unref(o);
    return (u32)r;
}
