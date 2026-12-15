/*
 * Infinity 95 TCP/IP stack: internal interfaces shared by the protocol
 * modules (kernel/net) and the network card drivers (kernel/drivers).
 *
 * Concurrency model: the whole stack is protected by one sleeping lock
 * (net_lock). The network thread takes it to drain the cards and run the
 * protocol timers; system calls take it to operate on sockets. Interrupt
 * handlers never take it: a card's IRQ handler only silences the card and
 * calls netif_irq(), which wakes the network thread. Anything that has to
 * wait (a blocking recv, connect, a DNS answer, a ping reply) sleeps with
 * net_sleep(), which drops the lock and always has a timeout.
 *
 * Addresses are kept in HOST byte order inside the stack (10.0.2.15 is
 * 0x0A00020F) and converted at the wire and at the system call boundary.
 */
#ifndef INF_NET_H
#define INF_NET_H

#include "kernel.h"

/* ------------------------------------------------------------------ byte order */
static inline u16 net_swap16(u16 v) { return __builtin_bswap16(v); }
static inline u32 net_swap32(u32 v) { return __builtin_bswap32(v); }
static inline u16 get_be16(const void *p) { const u8 *b = p; return (u16)((b[0] << 8) | b[1]); }
static inline u32 get_be32(const void *p)
{
    const u8 *b = p;
    return ((u32)b[0] << 24) | ((u32)b[1] << 16) | ((u32)b[2] << 8) | b[3];
}
static inline void put_be16(void *p, u16 v) { u8 *b = p; b[0] = v >> 8; b[1] = (u8)v; }
static inline void put_be32(void *p, u32 v)
{
    u8 *b = p;
    b[0] = v >> 24;
    b[1] = (u8)(v >> 16);
    b[2] = (u8)(v >> 8);
    b[3] = (u8)v;
}

#define IP4(a, b, c, d) (((u32)(a) << 24) | ((u32)(b) << 16) | ((u32)(c) << 8) | (u32)(d))
#define IPF "%u.%u.%u.%u"
#define IPA(ip) (u32)((ip) >> 24) & 255, (u32)((ip) >> 16) & 255, (u32)((ip) >> 8) & 255, (u32)(ip) & 255
#define MACF "%02x:%02x:%02x:%02x:%02x:%02x"
#define MACA(m) (m)[0], (m)[1], (m)[2], (m)[3], (m)[4], (m)[5]

/* sequence space comparisons (TCP) and wrap-safe time comparisons */
#define SEQ_LT(a, b) ((s32)((u32)(a) - (u32)(b)) < 0)
#define SEQ_LE(a, b) ((s32)((u32)(a) - (u32)(b)) <= 0)
#define SEQ_GT(a, b) ((s32)((u32)(a) - (u32)(b)) > 0)
#define SEQ_GE(a, b) ((s32)((u32)(a) - (u32)(b)) >= 0)

/* ------------------------------------------------------------------ errors */
/* Winsock error numbers are Win32 error codes; the stack returns them negated */
#define WSAEINTR 10004
#define WSAEBADF 10009
#define WSAEACCES 10013
#define WSAEFAULT 10014
#define WSAEINVAL 10022
#define WSAEMFILE 10024
#define WSAEWOULDBLOCK 10035
#define WSAEINPROGRESS 10036
#define WSAEALREADY 10037
#define WSAENOTSOCK 10038
#define WSAEDESTADDRREQ 10039
#define WSAEMSGSIZE 10040
#define WSAEPROTOTYPE 10041
#define WSAENOPROTOOPT 10042
#define WSAEPROTONOSUPPORT 10043
#define WSAESOCKTNOSUPPORT 10044
#define WSAEOPNOTSUPP 10045
#define WSAEPFNOSUPPORT 10046
#define WSAEAFNOSUPPORT 10047
#define WSAEADDRINUSE 10048
#define WSAEADDRNOTAVAIL 10049
#define WSAENETDOWN 10050
#define WSAENETUNREACH 10051
#define WSAENETRESET 10052
#define WSAECONNABORTED 10053
#define WSAECONNRESET 10054
#define WSAENOBUFS 10055
#define WSAEISCONN 10056
#define WSAENOTCONN 10057
#define WSAESHUTDOWN 10058
#define WSAETIMEDOUT 10060
#define WSAECONNREFUSED 10061
#define WSAEHOSTDOWN 10064
#define WSAEHOSTUNREACH 10065
#define WSAHOST_NOT_FOUND 11001
#define WSATRY_AGAIN 11002
#define WSANO_RECOVERY 11003
#define WSANO_DATA 11004
#define ERROR_TIMEOUT_NET 1460      /* ERROR_TIMEOUT */

/* ------------------------------------------------------------------ packets */
#define ETH_HLEN 14
#define ETH_FRAME_MAX 1514
#define ETH_MTU 1500
#define PKT_HEADROOM 96             /* room for Ethernet + IP + TCP headers with options */
#define PKT_DEFAULT_CAP (PKT_HEADROOM + ETH_FRAME_MAX + 2)

struct netif;

struct pkt {
    struct list link;
    u8 *data;                       /* first valid byte */
    u32 len;                        /* valid bytes from data */
    u32 cap;                        /* size of buf[] */
    struct netif *nif;              /* receiving interface */
    u8 *nh;                         /* IP header of a received packet */
    u32 src, dst;                   /* IP addresses of a received packet (host order) */
    u16 sport, dport;               /* transport ports, for queued datagrams */
    u8 proto, ttl;
    u8 bcast;                       /* arrived as a link or IP broadcast */
    u8 pad;
    u32 seq;                        /* TCP out of order queue */
    u8 buf[];
};

struct pkt *pkt_alloc(u32 payload);             /* headroom reserved, len 0 */
struct pkt *pkt_alloc_raw(u32 cap);             /* no headroom */
void pkt_free(struct pkt *p);
static inline u8 *pkt_push(struct pkt *p, u32 n) { p->data -= n; p->len += n; return p->data; }
static inline u8 *pkt_pull(struct pkt *p, u32 n) { p->data += n; p->len -= n; return p->data; }
static inline u8 *pkt_put(struct pkt *p, u32 n) { u8 *t = p->data + p->len; p->len += n; return t; }
static inline u32 pkt_headroom(struct pkt *p) { return (u32)(p->data - p->buf); }

/* ------------------------------------------------------------------ interfaces */
struct netif {
    struct list node;               /* on the interface list */
    char name[8];                   /* "eth0", "lo" */
    char desc[96];                  /* adapter description */
    char driver[16];
    u8 mac[6];
    u16 mtu;
    bool loopback;
    bool up;                        /* driver started */
    bool link;                      /* carrier */
    int irq;
    int devid;                      /* device manager entry */
    u32 io_base;
    u32 mem_base;
    void *priv;
    /* driver operations; both are called with the net lock held */
    int (*xmit)(struct netif *nif, const u8 *frame, u32 len);
    void (*poll)(struct netif *nif);
    volatile u32 irq_pending;       /* set by the IRQ handler */
    /* configuration, host byte order */
    u32 ip, mask, gw, dns[2];
    u32 dhcp_server;
    u32 lease_secs;
    bool dhcp;                      /* address came from a DHCP lease */
    bool configured;                /* has an address (DHCP or fallback) */
    char domain[64];
    /* statistics */
    u32 rx_packets, tx_packets, rx_bytes, tx_bytes;
    u32 rx_errors, tx_errors, rx_dropped;
};

extern struct netif *net_primary;       /* the Ethernet interface, or NULL */
extern struct netif *net_loop;          /* 127.0.0.1 */

/* driver interface */
int netif_register(struct netif *nif);
void netif_rx(struct netif *nif, const u8 *frame, u32 len);    /* from poll() */
void netif_irq(struct netif *nif);                              /* from IRQ context */
void netif_update_device(struct netif *nif, const char *status);

/* the three card drivers (kernel/drivers) */
int ne2k_probe(void);
int rtl8139_probe(void);
int e1000_probe(void);

/* ------------------------------------------------------------------ locking */
void net_lock(void);
void net_unlock(void);
int net_sleep(struct waitq *q, u32 ms);         /* drops the lock while asleep; 1 = timed out */
bool net_interrupted(void);                     /* the calling thread is being killed */
void net_kick(void);                            /* wake the network thread */
void loop_enqueue(struct pkt *p);               /* deliver an IP packet to ourselves */
extern struct waitq net_config_wq;              /* woken when an address is configured */

/* ------------------------------------------------------------------ checksums */
u32 csum_add(u32 sum, const void *data, u32 len);
u16 csum_fold(u32 sum);
u32 csum_pseudo(u32 src, u32 dst, u8 proto, u32 len);

/* ------------------------------------------------------------------ Ethernet and ARP */
#define ETHERTYPE_IP 0x0800
#define ETHERTYPE_ARP 0x0806
extern const u8 eth_broadcast[6];
void eth_input(struct netif *nif, struct pkt *p);
int eth_output(struct netif *nif, struct pkt *p, const u8 *dst, u16 type);   /* consumes p */
int arp_output(struct netif *nif, u32 nexthop, struct pkt *p);                /* consumes p */
void arp_input(struct netif *nif, struct pkt *p);
void arp_timer(void);
void arp_announce(struct netif *nif);
void arp_flush(void);

/* ------------------------------------------------------------------ IPv4 */
#define IPPROTO_ICMP 1
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define IP_HLEN 20
#define IP_DEFAULT_TTL 128
#define IP_BROADCAST 0xFFFFFFFFu
#define IP_LOOPBACK IP4(127, 0, 0, 1)

void ip_input(struct netif *nif, struct pkt *p);
/* p->data is the transport header; src 0 picks the interface address. Consumes p. */
int ip_output(struct pkt *p, u32 src, u32 dst, u8 proto, u8 ttl, u8 tos, bool df);
struct netif *ip_route(u32 dst, u32 *nexthop);
u32 ip_source_for(u32 dst);
bool ip_is_local(u32 addr);
bool ip_is_broadcast(u32 addr);
void ip_timer(void);
extern u32 ip_stats_reasm_ok, ip_stats_frag_out;

/* ------------------------------------------------------------------ ICMP */
#define ICMP_ECHOREPLY 0
#define ICMP_UNREACH 3
#define ICMP_ECHO 8
#define ICMP_TIMXCEED 11
#define ICMP_UNREACH_NET 0
#define ICMP_UNREACH_HOST 1
#define ICMP_UNREACH_PROTO 2
#define ICMP_UNREACH_PORT 3
#define ICMP_UNREACH_NEEDFRAG 4

struct inf_pingreply;
void icmp_input(struct pkt *p);
void icmp_send_error(struct pkt *orig, u8 type, u8 code);   /* orig->nh must be valid */
int icmp_ping(u32 dst, u16 seq, u32 size, u8 ttl, u32 timeout_ms, struct inf_pingreply *out);
void icmp_timer(void);
void icmp_local_error(struct pkt *ip_packet, u8 type, u8 code);

/* ------------------------------------------------------------------ UDP */
struct udp_pcb {
    struct list link;
    u32 lip;                        /* 0 = any */
    u16 lport;
    u32 rip;                        /* connected peer, 0 = none */
    u16 rport;
    u8 ttl, tos;
    bool broadcast;                 /* SO_BROADCAST */
    bool reuse;
    /* receive upcall: takes ownership of p (p->data = payload, src/sport set) */
    void (*recv)(struct udp_pcb *pcb, struct pkt *p);
    void (*error)(struct udp_pcb *pcb, int err);    /* optional: ICMP error for this endpoint */
    void *ctx;
    int so_error;                   /* ICMP errors for a connected pcb */
};

struct udp_pcb *udp_new(void (*recv)(struct udp_pcb *, struct pkt *), void *ctx);
void udp_free(struct udp_pcb *pcb);
int udp_bind(struct udp_pcb *pcb, u32 ip, u16 port);
int udp_connect(struct udp_pcb *pcb, u32 ip, u16 port);
int udp_send(struct udp_pcb *pcb, struct pkt *p, u32 dst, u16 dport);        /* consumes p */
int udp_sendto_buf(struct udp_pcb *pcb, const void *data, u32 len, u32 dst, u16 dport);
void udp_input(struct pkt *p);
void udp_icmp_error(u32 dst, u16 dport, u32 src, u16 sport, int err);
int udp_count(void);

/* ------------------------------------------------------------------ TCP */
enum tcp_state {
    TCP_CLOSED, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RCVD, TCP_ESTABLISHED, TCP_FIN_WAIT_1, TCP_FIN_WAIT_2,
    TCP_CLOSE_WAIT, TCP_CLOSING, TCP_LAST_ACK, TCP_TIME_WAIT
};
extern const char *tcp_state_names[];

struct ringbuf {
    u8 *buf;
    u32 size;
    u32 head;                       /* read position */
    u32 len;                        /* bytes stored */
};

struct socket;
struct tcp_pcb {
    struct list link;               /* all live pcbs */
    struct list qlink;              /* listener's accept or SYN queue */
    int state;
    u32 lip, rip;
    u16 lport, rport;
    struct socket *sock;            /* owner, NULL once the socket is closed */
    struct tcp_pcb *parent;         /* listener that spawned it, until accepted */
    /* listener */
    struct list accept_q;           /* established, waiting for accept() */
    struct list syn_q;              /* SYN_RCVD children */
    int backlog, nsyn, naccept;
    /* send side */
    u32 iss, snd_una, snd_nxt, snd_max, snd_wnd, snd_wl1, snd_wl2, max_sndwnd;
    u32 cwnd, ssthresh;
    u16 mss;                        /* peer's MSS, clamped to our MTU */
    u8 dupacks;
    bool fin_queued;                /* user closed or shut down sending */
    bool nodelay, keepalive;
    struct ringbuf snd;
    /* receive side */
    u32 irs, rcv_nxt, rcv_adv;
    struct ringbuf rcv;
    struct list ooo;                /* out of order segments (struct pkt, seq) */
    int nooo;
    bool fin_rcvd;                  /* peer sent FIN: no more data */
    bool ack_now, ack_delayed;
    u8 unacked_segs;
    /* timers: absolute ticks, 0 = off */
    u64 t_rexmit, t_delack, t_persist, t_keep, t_2msl;
    u32 rto;                        /* ms */
    s32 srtt8, rttvar4;             /* smoothed RTT * 8 and variance * 4, ms */
    u32 rtt_seq;
    u64 rtt_start;                  /* 0 = no segment being timed */
    u8 retries;
    u8 persist_shift;
    u8 keep_probes;
    u64 last_rx;                    /* for keepalive */
    int error;                      /* reason the connection died */
    u8 ttl, tos;
    bool reuse;
};

void tcp_input(struct pkt *p);
void tcp_timer(void);
void tcp_init(void);
struct tcp_pcb *tcp_new(u32 sndbuf, u32 rcvbuf);
int tcp_bind(struct tcp_pcb *pcb, u32 ip, u16 port);
int tcp_listen(struct tcp_pcb *pcb, int backlog);
int tcp_connect(struct tcp_pcb *pcb, u32 ip, u16 port);
struct tcp_pcb *tcp_accept(struct tcp_pcb *listener);
int tcp_send_user(struct tcp_pcb *pcb, u32 ubuf, u32 n, bool more);   /* bytes queued or -err */
int tcp_recv_user(struct tcp_pcb *pcb, u32 ubuf, u32 n, bool peek);   /* bytes copied or -err */
void tcp_shutdown_send(struct tcp_pcb *pcb);
void tcp_close(struct tcp_pcb *pcb);            /* the owner is gone: graceful close, pcb frees itself */
void tcp_abort(struct tcp_pcb *pcb, int err);   /* send RST, connection dies */
void tcp_release(struct tcp_pcb *pcb);          /* owner drops a dead pcb */
bool tcp_writable(struct tcp_pcb *pcb);
u32 tcp_sendspace(struct tcp_pcb *pcb);
void tcp_icmp_error(u32 dst, u16 dport, u32 src, u16 sport, int err, bool hard);
int tcp_count(int *listening, int *timewait);
bool tcp_port_in_use(u32 ip, u16 port, bool reuse);
void tcp_window_update(struct tcp_pcb *pcb);

u32 ring_free(struct ringbuf *r);
u32 ring_copy_out(struct ringbuf *r, u32 off, void *dst, u32 n);

/* ------------------------------------------------------------------ DHCP and DNS */
void dhcp_start(struct netif *nif);
void dhcp_timer(void);
int dns_resolve(const char *name, u32 *addrs, int max, char *cname, u32 cname_len);
int dns_reverse(u32 ip, char *name, u32 n);
void dns_flush(void);

/* ------------------------------------------------------------------ sockets */
#define FD_READ_BIT 0
#define FD_WRITE_BIT 1
#define FD_OOB_BIT 2
#define FD_ACCEPT_BIT 3
#define FD_CONNECT_BIT 4
#define FD_CLOSE_BIT 5
#define NET_FD_READ (1 << FD_READ_BIT)
#define NET_FD_WRITE (1 << FD_WRITE_BIT)
#define NET_FD_OOB (1 << FD_OOB_BIT)
#define NET_FD_ACCEPT (1 << FD_ACCEPT_BIT)
#define NET_FD_CONNECT (1 << FD_CONNECT_BIT)
#define NET_FD_CLOSE (1 << FD_CLOSE_BIT)

void sock_event(struct socket *s, u32 fd_bit, int err);     /* protocol -> socket notification */
void sock_udp_recv(struct udp_pcb *pcb, struct pkt *p);
int sock_count(void);

/* ------------------------------------------------------------------ misc */
u32 net_random(void);
u16 net_ephemeral_port(void);
extern const char net_hostname[];
extern u32 net_rx_total, net_tx_total;

#endif
