/* Byte order, dotted-quad conversion, and the database calls: hosts come
 * from the kernel resolver (DNS), services and protocols from built-in
 * tables of the well-known numbers. */
#include "ws.h"

/* ------------------------------------------------------------------ byte order */
u_long WINAPI htonl(u_long v) { return __builtin_bswap32(v); }
u_long WINAPI ntohl(u_long v) { return __builtin_bswap32(v); }
u_short WINAPI htons(u_short v) { return __builtin_bswap16(v); }
u_short WINAPI ntohs(u_short v) { return __builtin_bswap16(v); }

/* ------------------------------------------------------------------ addresses */
static bool parse_number(const char **ps, u32 *out)
{
    const char *s = *ps;
    u64 v = 0;
    int base = 10, digits = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    } else if (s[0] == '0' && ws_isdigit((u8)s[1])) {
        base = 8;
        s++;
    }
    for (;; s++, digits++) {
        int c = (u8)*s, d;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if (base == 16 && c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        else
            break;
        if (d >= base)
            return false;
        v = v * base + d;
        if (v > 0xFFFFFFFFull)
            return false;
    }
    if (!digits && base != 8)
        return false;
    *out = (u32)v;
    *ps = s;
    return true;
}

/* strict: exactly four decimal parts (inet_pton); otherwise the classic
 * inet_addr forms a, a.b, a.b.c, a.b.c.d with octal and hex parts */
bool ws_parse_ipv4(const char *s, u32 *out, bool strict)
{
    u32 part[4];
    int n = 0;
    if (!s)
        return false;
    for (;;) {
        if (strict) {
            u32 v = 0;
            int digits = 0;
            while (ws_isdigit((u8)*s)) {
                v = v * 10 + (u32)(*s++ - '0');
                if (++digits > 3 || v > 255)
                    return false;
            }
            if (!digits)
                return false;
            part[n++] = v;
        } else {
            if (!parse_number(&s, &part[n]))
                return false;
            n++;
        }
        if (*s != '.')
            break;
        if (n == 4)
            return false;
        s++;
    }
    if (strict) {
        if (*s || n != 4)
            return false;
    } else {
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s)
            return false;
    }
    u32 v;
    switch (n) {
    case 1:
        v = part[0];
        break;
    case 2:
        if (part[0] > 255 || part[1] > 0xFFFFFF)
            return false;
        v = (part[0] << 24) | part[1];
        break;
    case 3:
        if (part[0] > 255 || part[1] > 255 || part[2] > 0xFFFF)
            return false;
        v = (part[0] << 24) | (part[1] << 16) | part[2];
        break;
    default:
        for (int i = 0; i < 4; i++)
            if (part[i] > 255)
                return false;
        v = (part[0] << 24) | (part[1] << 16) | (part[2] << 8) | part[3];
        break;
    }
    *out = htonl(v);
    return true;
}

void ws_format_ipv4(u32 addr, char *out)
{
    const u8 *b = (const u8 *)&addr;
    rtl_snprintf(out, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

unsigned __LONG32 WINAPI inet_addr(const char *cp)
{
    u32 a;
    if (!cp || !ws_parse_ipv4(cp, &a, false))
        return INADDR_NONE;
    return a;
}

char *WINAPI inet_ntoa(struct in_addr in)
{
    struct ws_thread *t = ws_tls();
    if (!t)
        return NULL;
    ws_format_ipv4(in.s_addr, t->ntoa);
    return t->ntoa;
}

/* ------------------------------------------------------------------ tables */
static const struct ws_service services[] = {
    { "echo", NULL, 7, "tcp" }, { "echo", NULL, 7, "udp" },
    { "discard", "sink", 9, "tcp" }, { "discard", "sink", 9, "udp" },
    { "systat", "users", 11, "tcp" }, { "daytime", NULL, 13, "tcp" }, { "daytime", NULL, 13, "udp" },
    { "qotd", "quote", 17, "tcp" }, { "qotd", "quote", 17, "udp" },
    { "chargen", "ttytst", 19, "tcp" }, { "chargen", "ttytst", 19, "udp" },
    { "ftp-data", NULL, 20, "tcp" }, { "ftp", NULL, 21, "tcp" }, { "ssh", NULL, 22, "tcp" },
    { "telnet", NULL, 23, "tcp" }, { "smtp", "mail", 25, "tcp" },
    { "time", "timserver", 37, "tcp" }, { "time", "timserver", 37, "udp" },
    { "rlp", "resource", 39, "udp" }, { "nameserver", "name", 42, "tcp" }, { "nameserver", "name", 42, "udp" },
    { "nicname", "whois", 43, "tcp" }, { "domain", NULL, 53, "tcp" }, { "domain", NULL, 53, "udp" },
    { "bootps", "dhcps", 67, "udp" }, { "bootpc", "dhcpc", 68, "udp" }, { "tftp", NULL, 69, "udp" },
    { "gopher", NULL, 70, "tcp" }, { "finger", NULL, 79, "tcp" }, { "http", "www", 80, "tcp" },
    { "kerberos", "krb5", 88, "tcp" }, { "kerberos", "krb5", 88, "udp" },
    { "hostname", "hostnames", 101, "tcp" }, { "iso-tsap", NULL, 102, "tcp" },
    { "pop2", "postoffice", 109, "tcp" }, { "pop3", NULL, 110, "tcp" },
    { "sunrpc", "rpcbind", 111, "tcp" }, { "sunrpc", "rpcbind", 111, "udp" },
    { "auth", "ident", 113, "tcp" }, { "uucp-path", NULL, 117, "tcp" }, { "nntp", "usenet", 119, "tcp" },
    { "ntp", NULL, 123, "udp" }, { "epmap", "loc-srv", 135, "tcp" }, { "epmap", "loc-srv", 135, "udp" },
    { "netbios-ns", "nbname", 137, "tcp" }, { "netbios-ns", "nbname", 137, "udp" },
    { "netbios-dgm", "nbdatagram", 138, "udp" }, { "netbios-ssn", "nbsession", 139, "tcp" },
    { "imap", "imap4", 143, "tcp" }, { "snmp", NULL, 161, "udp" }, { "snmptrap", "snmp-trap", 162, "udp" },
    { "irc", NULL, 194, "tcp" }, { "ldap", NULL, 389, "tcp" }, { "https", NULL, 443, "tcp" },
    { "snpp", NULL, 444, "tcp" }, { "kpasswd", NULL, 464, "tcp" }, { "isakmp", "ike", 500, "udp" },
    { "exec", NULL, 512, "tcp" }, { "biff", "comsat", 512, "udp" }, { "login", NULL, 513, "tcp" },
    { "who", "whod", 513, "udp" }, { "cmd", "shell", 514, "tcp" }, { "syslog", NULL, 514, "udp" },
    { "printer", "spooler", 515, "tcp" }, { "talk", NULL, 517, "udp" }, { "ntalk", NULL, 518, "udp" },
    { "efs", NULL, 520, "tcp" }, { "router", "route", 520, "udp" }, { "timed", "timeserver", 525, "udp" },
    { "tempo", "newdate", 526, "tcp" }, { "courier", "rpc", 530, "tcp" }, { "conference", "chat", 531, "tcp" },
    { "netnews", "readnews", 532, "tcp" }, { "netwall", NULL, 533, "udp" }, { "uucp", "uucpd", 540, "tcp" },
    { "klogin", NULL, 543, "tcp" }, { "kshell", "krcmd", 544, "tcp" }, { "new-rwho", "new-who", 550, "udp" },
    { "remotefs", "rfs", 556, "tcp" }, { "rmonitor", "rmonitord", 560, "udp" }, { "monitor", NULL, 561, "udp" },
    { "ldaps", NULL, 636, "tcp" }, { "doom", NULL, 666, "tcp" }, { "doom", NULL, 666, "udp" },
    { "kerberos-adm", NULL, 749, "tcp" }, { "socks", NULL, 1080, "tcp" }, { "kpop", NULL, 1109, "tcp" },
    { "phone", NULL, 1167, "udp" }, { "ingreslock", "ingres", 1524, "tcp" }, { "l2tp", NULL, 1701, "udp" },
    { "pptp", NULL, 1723, "tcp" }, { "radius", NULL, 1812, "udp" }, { "nfsd", "nfs", 2049, "udp" },
    { "ircs", NULL, 6697, "tcp" }, { "irc-alt", NULL, 6667, "tcp" }, { "http-alt", NULL, 8080, "tcp" },
};

static const struct ws_protocol protocols[] = {
    { "ip", "IP", 0 }, { "icmp", "ICMP", 1 }, { "igmp", "IGMP", 2 }, { "ggp", "GGP", 3 }, { "tcp", "TCP", 6 },
    { "egp", "EGP", 8 }, { "pup", "PUP", 12 }, { "udp", "UDP", 17 }, { "hmp", "HMP", 20 },
    { "xns-idp", "XNS-IDP", 22 }, { "rdp", "RDP", 27 }, { "ipv6", "IPv6", 41 }, { "esp", "ESP", 50 },
    { "ah", "AH", 51 }, { "rvd", "RVD", 66 }, { "raw", "RAW", 255 },
};

const struct ws_service *ws_find_service(const char *name, u16 port, const char *proto)
{
    for (u32 i = 0; i < sizeof services / sizeof services[0]; i++) {
        const struct ws_service *s = &services[i];
        if (proto && *proto && ws_stricmp(proto, s->proto))
            continue;
        if (name ? (!ws_stricmp(name, s->name) || (s->alias && !ws_stricmp(name, s->alias))) : s->port == port)
            return s;
    }
    return NULL;
}

const struct ws_protocol *ws_find_protocol(const char *name, int number)
{
    for (u32 i = 0; i < sizeof protocols / sizeof protocols[0]; i++) {
        const struct ws_protocol *p = &protocols[i];
        if (name ? (!ws_stricmp(name, p->name) || !ws_stricmp(name, p->alias)) : p->number == number)
            return p;
    }
    return NULL;
}

/* ------------------------------------------------------------------ hosts */
int ws_resolve(const char *name, u32 *addrs, int max, char *canon)
{
    if (canon)
        canon[0] = 0;
    u32 r = SYSCALL(SYS_RESOLVE, U(name), U(addrs), (u32)max, U(canon));
    return (int)r;      /* a count, or -error */
}

static struct hostent *make_hostent(const char *name, const char *alias, const u32 *addrs, int n)
{
    struct ws_thread *t = ws_tls();
    if (!t) {
        ws_set_error(WSAENOBUFS);
        return NULL;
    }
    ws_strcpyn(t->host_name, name, sizeof t->host_name);
    int a = 0;
    if (alias && *alias && ws_stricmp(alias, name)) {
        ws_strcpyn(t->host_alias, alias, sizeof t->host_alias);
        t->host_aliases[a++] = t->host_alias;
    }
    t->host_aliases[a] = NULL;
    if (n > 8)
        n = 8;
    for (int i = 0; i < n; i++) {
        t->addrs[i].s_addr = addrs[i];
        t->host_addrs[i] = (char *)&t->addrs[i];
    }
    t->host_addrs[n] = NULL;
    t->host.h_name = t->host_name;
    t->host.h_aliases = t->host_aliases;
    t->host.h_addrtype = AF_INET;
    t->host.h_length = 4;
    t->host.h_addr_list = t->host_addrs;
    return &t->host;
}

static void local_hostname(char *out, int n)
{
    struct inf_netinfo ni;
    memset(&ni, 0, sizeof ni);
    SYSCALL(SYS_NET_INFO, U(&ni), sizeof ni);
    ws_strcpyn(out, ni.hostname[0] ? ni.hostname : "INFINITY95", n);
}

struct hostent *WINAPI gethostbyname(const char *name)
{
    WS_NEED_STARTUP(NULL);
    char local[64];
    if (!name || !*name) {
        local_hostname(local, sizeof local);
        name = local;
    }
    u32 ip;
    if (ws_parse_ipv4(name, &ip, false))
        return make_hostent(name, NULL, &ip, 1);
    u32 addrs[8];
    char canon[256];
    int n = ws_resolve(name, addrs, 8, canon);
    if (n <= 0) {
        ws_set_error(n < 0 ? -n : WSANO_DATA);
        return NULL;
    }
    ws_set_error(0);
    if (canon[0] && ws_stricmp(canon, name))
        return make_hostent(canon, name, addrs, n);
    return make_hostent(name, NULL, addrs, n);
}

struct hostent *WINAPI gethostbyaddr(const char *addr, int len, int type)
{
    WS_NEED_STARTUP(NULL);
    if (type != AF_INET) {
        ws_set_error(WSAEAFNOSUPPORT);
        return NULL;
    }
    if (!addr || len < 4) {
        ws_set_error(WSAEFAULT);
        return NULL;
    }
    u32 ip;
    memcpy(&ip, addr, 4);
    char name[256];
    u32 r = SYSCALL(SYS_RESOLVE_ADDR, ip, U(name), sizeof name);
    if (ws_failed(r)) {
        ws_fail(r);
        return NULL;
    }
    return make_hostent(name, NULL, &ip, 1);
}

int WINAPI gethostname(char *name, int namelen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    char local[64];
    local_hostname(local, sizeof local);
    if (!name || namelen <= ws_strlen(local)) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    ws_strcpyn(name, local, namelen);
    return 0;
}

/* ------------------------------------------------------------------ services and protocols */
static struct servent *make_servent(const struct ws_service *s)
{
    struct ws_thread *t = ws_tls();
    if (!t) {
        ws_set_error(WSAENOBUFS);
        return NULL;
    }
    ws_strcpyn(t->serv_name, s->name, sizeof t->serv_name);
    ws_strcpyn(t->serv_proto, s->proto, sizeof t->serv_proto);
    int a = 0;
    if (s->alias) {
        ws_strcpyn(t->serv_alias, s->alias, sizeof t->serv_alias);
        t->serv_aliases[a++] = t->serv_alias;
    }
    t->serv_aliases[a] = NULL;
    t->serv.s_name = t->serv_name;
    t->serv.s_aliases = t->serv_aliases;
    t->serv.s_port = (short)htons(s->port);
    t->serv.s_proto = t->serv_proto;
    return &t->serv;
}

struct servent *WINAPI getservbyname(const char *name, const char *proto)
{
    WS_NEED_STARTUP(NULL);
    if (!name) {
        ws_set_error(WSAEFAULT);
        return NULL;
    }
    const struct ws_service *s = ws_find_service(name, 0, proto);
    if (!s) {
        ws_set_error(WSANO_DATA);
        return NULL;
    }
    return make_servent(s);
}

struct servent *WINAPI getservbyport(int port, const char *proto)
{
    WS_NEED_STARTUP(NULL);
    const struct ws_service *s = ws_find_service(NULL, ntohs((u_short)port), proto);
    if (!s) {
        ws_set_error(WSANO_DATA);
        return NULL;
    }
    return make_servent(s);
}

static struct protoent *make_protoent(const struct ws_protocol *p)
{
    struct ws_thread *t = ws_tls();
    if (!t) {
        ws_set_error(WSAENOBUFS);
        return NULL;
    }
    ws_strcpyn(t->proto_name, p->name, sizeof t->proto_name);
    ws_strcpyn(t->proto_alias, p->alias, sizeof t->proto_alias);
    t->proto_aliases[0] = t->proto_alias;
    t->proto_aliases[1] = NULL;
    t->proto.p_name = t->proto_name;
    t->proto.p_aliases = t->proto_aliases;
    t->proto.p_proto = (short)p->number;
    return &t->proto;
}

struct protoent *WINAPI getprotobyname(const char *name)
{
    WS_NEED_STARTUP(NULL);
    const struct ws_protocol *p = name ? ws_find_protocol(name, 0) : NULL;
    if (!p) {
        ws_set_error(WSANO_DATA);
        return NULL;
    }
    return make_protoent(p);
}

struct protoent *WINAPI getprotobynumber(int number)
{
    WS_NEED_STARTUP(NULL);
    const struct ws_protocol *p = ws_find_protocol(NULL, number);
    if (!p) {
        ws_set_error(WSANO_DATA);
        return NULL;
    }
    return make_protoent(p);
}

/* ------------------------------------------------------------------ packing into caller buffers */
static char *align4(char *p) { return (char *)(((u32)p + 3) & ~3u); }

int ws_pack_hostent(char *buf, int buflen, const char *name, const char *alias, const u32 *addrs, int n)
{
    bool has_alias = alias && *alias && ws_stricmp(alias, name);
    int need = (int)sizeof(struct hostent) + 4 + (has_alias ? 8 : 4) + (n + 1) * 4 + n * 4 + ws_strlen(name) + 1 +
               (has_alias ? ws_strlen(alias) + 1 : 0);
    if (!buf || buflen < need)
        return -need;
    struct hostent *h = (struct hostent *)buf;
    char *p = align4(buf + sizeof *h);
    char **aliases = (char **)p;
    p += has_alias ? 8 : 4;
    char **list = (char **)p;
    p += (n + 1) * 4;
    u32 *a = (u32 *)p;
    p += n * 4;
    for (int i = 0; i < n; i++) {
        a[i] = addrs[i];
        list[i] = (char *)&a[i];
    }
    list[n] = NULL;
    h->h_name = p;
    ws_strcpyn(p, name, ws_strlen(name) + 1);
    p += ws_strlen(name) + 1;
    if (has_alias) {
        aliases[0] = p;
        ws_strcpyn(p, alias, ws_strlen(alias) + 1);
        aliases[1] = NULL;
    } else {
        aliases[0] = NULL;
    }
    h->h_aliases = aliases;
    h->h_addrtype = AF_INET;
    h->h_length = 4;
    h->h_addr_list = list;
    return need;
}

int ws_pack_servent(char *buf, int buflen, const struct ws_service *s)
{
    int need = (int)sizeof(struct servent) + 4 + 8 + ws_strlen(s->name) + 1 + ws_strlen(s->proto) + 1 +
               (s->alias ? ws_strlen(s->alias) + 1 : 0);
    if (!buf || buflen < need)
        return -need;
    struct servent *e = (struct servent *)buf;
    char *p = align4(buf + sizeof *e);
    char **aliases = (char **)p;
    p += 8;
    e->s_name = p;
    ws_strcpyn(p, s->name, 64);
    p += ws_strlen(s->name) + 1;
    e->s_proto = p;
    ws_strcpyn(p, s->proto, 16);
    p += ws_strlen(s->proto) + 1;
    aliases[0] = NULL;
    if (s->alias) {
        aliases[0] = p;
        ws_strcpyn(p, s->alias, 64);
    }
    aliases[1] = NULL;
    e->s_aliases = aliases;
    e->s_port = (short)htons(s->port);
    return need;
}

int ws_pack_protoent(char *buf, int buflen, const struct ws_protocol *pr)
{
    int need = (int)sizeof(struct protoent) + 4 + 8 + ws_strlen(pr->name) + 1 + ws_strlen(pr->alias) + 1;
    if (!buf || buflen < need)
        return -need;
    struct protoent *e = (struct protoent *)buf;
    char *p = align4(buf + sizeof *e);
    char **aliases = (char **)p;
    p += 8;
    e->p_name = p;
    ws_strcpyn(p, pr->name, 32);
    p += ws_strlen(pr->name) + 1;
    aliases[0] = p;
    ws_strcpyn(p, pr->alias, 32);
    aliases[1] = NULL;
    e->p_aliases = aliases;
    e->p_proto = (short)pr->number;
    return need;
}
