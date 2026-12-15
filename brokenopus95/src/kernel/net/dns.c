/*
 * DNS stub resolver (RFC 1035): A and PTR queries over UDP to the servers
 * the DHCP lease (or the fallback) named, CNAME chains followed both inside
 * one answer and by re-querying, a 32-entry cache that honours record TTLs
 * and also remembers failures (NXDOMAIN) for a minute.
 *
 * Every query has a hard budget: three rounds with 1, 2 and 3 second
 * timeouts rotating over the servers, cut short by an ICMP port unreachable
 * or a definite answer, so a name that does not exist fails as soon as the
 * server says so and an unreachable server costs at most six seconds.
 */
#include "net.h"

#define DNS_PORT 53
#define DNS_CACHE_SIZE 32
#define DNS_MAX_ADDRS 8
#define DNS_NEG_TTL 60
#define DNS_MIN_TTL 30
#define DNS_MAX_TTL 86400
#define DNS_MAX_MSG 1500
#define DNS_MAX_CNAMES 8
#define DNS_TYPE_A 1
#define DNS_TYPE_CNAME 5
#define DNS_TYPE_PTR 12

struct dns_entry {
    char name[256];
    char canon[256];
    u32 addrs[DNS_MAX_ADDRS];
    int naddrs;
    int err;                    /* cached failure: a positive WSA error */
    u64 expire;
    u64 used;
};

struct dns_query {
    struct udp_pcb *pcb;
    u32 server;
    u16 id;
    bool done;
    int icmp_err;
    u8 *resp;
    u32 resp_len;
    struct waitq wq;
};

static struct dns_entry cache[DNS_CACHE_SIZE];
static u32 dns_queries, dns_answers, dns_timeouts;

void dns_flush(void) { memset(cache, 0, sizeof cache); }

static void lower_copy(char *d, const char *s, u32 n)
{
    u32 i = 0;
    for (; s[i] && i + 1 < n; i++)
        d[i] = (char)tolower((u8)s[i]);
    d[i] = 0;
}

/* ------------------------------------------------------------------ cache */
static struct dns_entry *cache_find(const char *name)
{
    for (int i = 0; i < DNS_CACHE_SIZE; i++)
        if (cache[i].name[0] && !strcmp(cache[i].name, name)) {
            if (ticks >= cache[i].expire) {
                cache[i].name[0] = 0;
                return NULL;
            }
            cache[i].used = ticks;
            return &cache[i];
        }
    return NULL;
}

static struct dns_entry *cache_slot(const char *name)
{
    struct dns_entry *e = NULL;
    for (int i = 0; i < DNS_CACHE_SIZE; i++) {
        if (!cache[i].name[0] || !strcmp(cache[i].name, name)) {
            e = &cache[i];
            break;
        }
        if (!e || cache[i].used < e->used)
            e = &cache[i];
    }
    memset(e, 0, sizeof *e);
    strlcpy(e->name, name, sizeof e->name);
    e->used = ticks;
    return e;
}

/* ------------------------------------------------------------------ wire format */
static bool valid_name(const char *name)
{
    u32 len = strlen(name), label = 0;
    if (!len || len > 253)
        return false;
    for (u32 i = 0; i < len; i++) {
        char c = name[i];
        if (c == '.') {
            if (!label)
                return false;
            label = 0;
            continue;
        }
        if (!isalnum((u8)c) && c != '-' && c != '_')
            return false;
        if (++label > 63)
            return false;
    }
    return true;
}

static u32 build_query(u8 *buf, u16 id, const char *name, u16 type)
{
    put_be16(buf, id);
    put_be16(buf + 2, 0x0100);  /* recursion desired */
    put_be16(buf + 4, 1);
    put_be16(buf + 6, 0);
    put_be16(buf + 8, 0);
    put_be16(buf + 10, 0);
    u32 o = 12;
    const char *s = name;
    while (*s) {
        const char *dot = strchr(s, '.');
        u32 l = dot ? (u32)(dot - s) : strlen(s);
        buf[o++] = (u8)l;
        memcpy(buf + o, s, l);
        o += l;
        s += l;
        if (*s == '.')
            s++;
    }
    buf[o++] = 0;
    put_be16(buf + o, type);
    put_be16(buf + o + 2, 1);   /* class IN */
    return o + 4;
}

/* read a possibly compressed name at off; returns the offset after it in the
 * record (not after any pointer target), or -1 if malformed */
static int read_name(const u8 *m, u32 len, u32 off, char *out, u32 outlen)
{
    u32 o = off, w = 0;
    int end = -1;
    for (int hops = 0; hops < 160; hops++) {
        if (o >= len)
            return -1;
        u8 l = m[o];
        if ((l & 0xC0) == 0xC0) {
            /* compression pointer; the hop limit stops pointer loops */
            if (o + 1 >= len)
                return -1;
            if (end < 0)
                end = (int)o + 2;
            o = ((u32)(l & 0x3F) << 8) | m[o + 1];
            continue;
        }
        if (l & 0xC0)
            return -1;
        if (!l) {
            if (end < 0)
                end = (int)o + 1;
            if (w)
                w--;            /* drop the trailing dot */
            out[w] = 0;
            return end;
        }
        if (o + 1 + l > len || w + l + 2 > outlen)
            return -1;
        for (u32 i = 0; i < l; i++)
            out[w++] = (char)tolower(m[o + 1 + i]);
        out[w++] = '.';
        o += 1 + l;
    }
    return -1;
}

struct answer {
    int rcode;
    bool truncated;
    char target[256];           /* name the A records must belong to (after CNAMEs) */
    u32 addrs[DNS_MAX_ADDRS];
    int naddrs;
    u32 min_ttl;
    char ptr[256];
};

/* walk the answer section, following CNAMEs from qname */
static int parse_answer(const u8 *m, u32 len, u16 id, const char *qname, u16 qtype, struct answer *a)
{
    memset(a, 0, sizeof *a);
    a->min_ttl = DNS_MAX_TTL;
    strlcpy(a->target, qname, sizeof a->target);
    if (len < 12 || get_be16(m) != id || !(m[2] & 0x80))
        return -1;
    a->truncated = (m[2] & 0x02) != 0;
    a->rcode = m[3] & 0x0F;
    u32 qd = get_be16(m + 4), an = get_be16(m + 6);
    u32 o = 12;
    char name[256];
    for (u32 i = 0; i < qd; i++) {
        int r = read_name(m, len, o, name, sizeof name);
        if (r < 0 || (u32)r + 4 > len)
            return -1;
        o = (u32)r + 4;
    }
    /* CNAMEs may come in any order: make a few passes */
    for (int pass = 0; pass < DNS_MAX_CNAMES; pass++) {
        bool moved = false;
        u32 p = o;
        for (u32 i = 0; i < an; i++) {
            int r = read_name(m, len, p, name, sizeof name);
            if (r < 0 || (u32)r + 10 > len)
                return -1;
            p = (u32)r;
            u16 type = get_be16(m + p), cls = get_be16(m + p + 2);
            u32 ttl = get_be32(m + p + 4);
            u16 rdlen = get_be16(m + p + 8);
            p += 10;
            if (p + rdlen > len)
                return -1;
            if (cls == 1 && !strcmp(name, a->target)) {
                if (type == DNS_TYPE_CNAME) {
                    char t[256];
                    if (read_name(m, len, p, t, sizeof t) > 0 && strcmp(t, a->target)) {
                        strlcpy(a->target, t, sizeof a->target);
                        a->min_ttl = MIN(a->min_ttl, ttl);
                        moved = true;
                    }
                } else if (type == DNS_TYPE_A && qtype == DNS_TYPE_A && rdlen == 4 && pass == 0) {
                    /* collected below once the chain is resolved */
                } else if (type == DNS_TYPE_PTR && qtype == DNS_TYPE_PTR && !a->ptr[0]) {
                    read_name(m, len, p, a->ptr, sizeof a->ptr);
                    a->min_ttl = MIN(a->min_ttl, ttl);
                }
            }
            p += rdlen;
        }
        if (!moved)
            break;
    }
    if (qtype == DNS_TYPE_A) {
        u32 p = o;
        for (u32 i = 0; i < an; i++) {
            int r = read_name(m, len, p, name, sizeof name);
            if (r < 0)
                return -1;
            p = (u32)r;
            u16 type = get_be16(m + p), cls = get_be16(m + p + 2);
            u32 ttl = get_be32(m + p + 4);
            u16 rdlen = get_be16(m + p + 8);
            p += 10;
            if (type == DNS_TYPE_A && cls == 1 && rdlen == 4 && !strcmp(name, a->target) &&
                a->naddrs < DNS_MAX_ADDRS) {
                a->addrs[a->naddrs++] = get_be32(m + p);
                a->min_ttl = MIN(a->min_ttl, ttl);
            }
            p += rdlen;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ transport */
static void q_recv(struct udp_pcb *pcb, struct pkt *p)
{
    struct dns_query *q = pcb->ctx;
    if (!q->done && p->len >= 12 && p->src == q->server && p->sport == DNS_PORT && get_be16(p->data) == q->id) {
        q->resp_len = MIN(p->len, (u32)DNS_MAX_MSG);
        memcpy(q->resp, p->data, q->resp_len);
        q->done = true;
        waitq_wake_all(&q->wq);
    }
    pkt_free(p);
}

static void q_error(struct udp_pcb *pcb, int err)
{
    struct dns_query *q = pcb->ctx;
    if (!q->done) {
        q->icmp_err = err;
        q->done = true;
        waitq_wake_all(&q->wq);
    }
}

/* one question to the configured servers; 0 with *a filled, or -error */
static int ask(const char *qname, u16 qtype, struct answer *a)
{
    struct netif *n = net_primary;
    if (!n)
        return -WSAENETDOWN;
    /* give DHCP a moment if the machine just booted */
    u64 until = ticks + 8000;
    while (!n->configured && ticks < until && !net_interrupted())
        net_sleep(&net_config_wq, 200);
    u32 servers[2];
    int ns = 0;
    for (int i = 0; i < 2; i++)
        if (n->dns[i])
            servers[ns++] = n->dns[i];
    if (!ns)
        return -WSAHOST_NOT_FOUND;
    struct dns_query q;
    memset(&q, 0, sizeof q);
    waitq_init(&q.wq);
    q.resp = kmalloc(DNS_MAX_MSG);
    u8 *msg = kmalloc(512);
    if (!q.resp || !msg) {
        kfree(q.resp);
        kfree(msg);
        return -WSAENOBUFS;
    }
    int result = -WSATRY_AGAIN;
    static const u32 timeouts[] = { 1000, 2000, 3000 };
    int attempt = 0;
    for (int round = 0; round < 3; round++) {
        for (int si = 0; si < ns; si++, attempt++) {
            q.pcb = udp_new(q_recv, &q);
            if (!q.pcb) {
                result = -WSAENOBUFS;
                goto out;
            }
            q.pcb->error = q_error;
            if (udp_bind(q.pcb, 0, 0) < 0) {
                udp_free(q.pcb);
                result = -WSAENOBUFS;
                goto out;
            }
            q.server = servers[(si + round) % ns];
            q.id = (u16)net_random();
            q.done = false;
            q.icmp_err = 0;
            u32 len = build_query(msg, q.id, qname, qtype);
            dns_queries++;
            int sr = udp_sendto_buf(q.pcb, msg, len, q.server, DNS_PORT);
            u64 end = ticks + timeouts[round];
            while (sr >= 0 && !q.done && ticks < end && !net_interrupted())
                net_sleep(&q.wq, (u32)MIN(end - ticks, 100ull));
            udp_free(q.pcb);
            q.pcb = NULL;
            if (net_interrupted()) {
                result = -WSAEINTR;
                goto out;
            }
            if (!q.done) {
                dns_timeouts++;
                continue;
            }
            if (q.icmp_err)
                continue;   /* nobody listening there: next server */
            if (parse_answer(q.resp, q.resp_len, q.id, qname, qtype, a) < 0)
                continue;
            dns_answers++;
            if (a->rcode == 0 || a->rcode == 3) {
                result = 0;
                goto out;
            }
            /* SERVFAIL / REFUSED: another server may do better */
        }
    }
out:
    kfree(q.resp);
    kfree(msg);
    return result;
}

/* ------------------------------------------------------------------ API */
static bool parse_dotted(const char *s, u32 *ip)
{
    u32 v = 0;
    for (int part = 0; part < 4; part++) {
        if (!isdigit((u8)*s))
            return false;
        u32 x = 0;
        int digits = 0;
        while (isdigit((u8)*s)) {
            x = x * 10 + (u32)(*s++ - '0');
            if (++digits > 3 || x > 255)
                return false;
        }
        v = (v << 8) | x;
        if (part < 3 && *s++ != '.')
            return false;
    }
    if (*s)
        return false;
    *ip = v;
    return true;
}

int dns_resolve(const char *input, u32 *addrs, int max, char *canon, u32 canon_len)
{
    char name[256];
    lower_copy(name, input, sizeof name);
    u32 l = strlen(name);
    if (l && name[l - 1] == '.')
        name[--l] = 0;
    if (canon && canon_len)
        canon[0] = 0;
    if (max <= 0)
        return -WSAEINVAL;
    u32 ip;
    if (parse_dotted(name, &ip)) {
        addrs[0] = ip;
        return 1;
    }
    if (!valid_name(name))
        return -WSAHOST_NOT_FOUND;
    if (!strcmp(name, "localhost")) {
        addrs[0] = IP_LOOPBACK;
        return 1;
    }
    if (!stricmp(name, net_hostname)) {
        addrs[0] = net_primary && net_primary->ip ? net_primary->ip : IP_LOOPBACK;
        return 1;
    }
    struct dns_entry *e = cache_find(name);
    if (!e) {
        /* follow CNAME chains that need another question */
        char target[256];
        strlcpy(target, name, sizeof target);
        struct answer *a = kmalloc(sizeof *a);
        if (!a)
            return -WSAENOBUFS;
        u32 ttl = DNS_MAX_TTL;
        int r = 0;
        for (int hop = 0; hop < DNS_MAX_CNAMES; hop++) {
            r = ask(target, DNS_TYPE_A, a);
            if (r < 0)
                break;
            ttl = MIN(ttl, a->min_ttl);
            if (a->rcode == 3) {
                r = -WSAHOST_NOT_FOUND;
                break;
            }
            if (a->naddrs) {
                strlcpy(target, a->target, sizeof target);
                break;
            }
            if (!strcmp(a->target, target)) {
                r = -WSANO_DATA;    /* the name exists but has no address */
                break;
            }
            strlcpy(target, a->target, sizeof target);
        }
        if (r == -WSAEINTR || r == -WSAENOBUFS) {
            kfree(a);
            return r;
        }
        e = cache_slot(name);
        if (r < 0) {
            e->err = -r;
            /* do not remember "the server did not answer" for long */
            e->expire = ticks + (r == -WSATRY_AGAIN ? 5000 : DNS_NEG_TTL * 1000ull);
            klog(LOG_NET, "dns: %s: %s", name, r == -WSAHOST_NOT_FOUND ? "no such host" : r == -WSANO_DATA ?
                                                   "no address record" : "no answer from the name server");
        } else {
            e->naddrs = a->naddrs;
            memcpy(e->addrs, a->addrs, sizeof e->addrs);
            if (strcmp(target, name))
                strlcpy(e->canon, target, sizeof e->canon);
            ttl = MIN(MAX(ttl, (u32)DNS_MIN_TTL), (u32)DNS_MAX_TTL);
            e->expire = ticks + ttl * 1000ull;
            klog(LOG_NET, "dns: %s -> " IPF "%s%s (%d address%s, ttl %u s)", name, IPA(e->addrs[0]),
                 e->canon[0] ? " via " : "", e->canon, e->naddrs, e->naddrs == 1 ? "" : "es", ttl);
        }
        kfree(a);
    }
    if (e->err)
        return -e->err;
    int n = MIN(e->naddrs, max);
    memcpy(addrs, e->addrs, n * 4);
    if (canon && canon_len)
        strlcpy(canon, e->canon[0] ? e->canon : e->name, canon_len);
    return n;
}

int dns_reverse(u32 ip, char *out, u32 n)
{
    if ((ip >> 24) == 127) {
        strlcpy(out, "localhost", n);
        return (int)strlen(out);
    }
    if (net_primary && ip == net_primary->ip) {
        strlcpy(out, net_hostname, n);
        return (int)strlen(out);
    }
    char q[64];
    snprintf(q, sizeof q, "%u.%u.%u.%u.in-addr.arpa", ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24);
    struct answer *a = kmalloc(sizeof *a);
    if (!a)
        return -WSAENOBUFS;
    int r = ask(q, DNS_TYPE_PTR, a);
    if (r == 0) {
        if (a->rcode == 3 || !a->ptr[0])
            r = -WSAHOST_NOT_FOUND;
        else {
            strlcpy(out, a->ptr, n);
            r = (int)strlen(out);
        }
    }
    kfree(a);
    return r;
}
