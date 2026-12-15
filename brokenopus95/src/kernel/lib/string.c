#include "kernel.h"

void *memcpy(void *d, const void *s, size_t n)
{
    void *r = d;
    __asm__ volatile("cld; rep movsl; movl %%edx,%%ecx; rep movsb"
                     : "+D"(d), "+S"(s), "=c"(n)
                     : "c"(n >> 2), "d"(n & 3)
                     : "memory");
    return r;
}

void *memmove(void *d, const void *s, size_t n)
{
    u8 *dp = d;
    const u8 *sp = s;
    if (dp == sp || n == 0)
        return d;
    if (dp < sp || dp >= sp + n)
        return memcpy(d, s, n);
    dp += n;
    sp += n;
    while (n--)
        *--dp = *--sp;
    return d;
}

void *memset(void *d, int c, size_t n)
{
    void *r = d;
    u32 v = (u8)c;
    v |= v << 8;
    v |= v << 16;
    __asm__ volatile("cld; rep stosl; movl %%edx,%%ecx; rep stosb"
                     : "+D"(d), "=c"(n)
                     : "a"(v), "c"(n >> 2), "d"(n & 3)
                     : "memory");
    return r;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const u8 *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y)
            return *x - *y;
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

size_t strnlen(const char *s, size_t m)
{
    size_t n = 0;
    while (n < m && s[n])
        n++;
    return n;
}

char *strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++))
        ;
    return r;
}

char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++)
        d[i] = s[i];
    for (; i < n; i++)
        d[i] = 0;
    return d;
}

size_t strlcpy(char *d, const char *s, size_t n)
{
    size_t l = strlen(s);
    if (n) {
        size_t c = l < n - 1 ? l : n - 1;
        memcpy(d, s, c);
        d[c] = 0;
    }
    return l;
}

size_t strlcat(char *d, const char *s, size_t n)
{
    size_t dl = strnlen(d, n);
    if (dl == n)
        return n + strlen(s);
    return dl + strlcpy(d + dl, s, n - dl);
}

char *strcat(char *d, const char *s)
{
    strcpy(d + strlen(d), s);
    return d;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (u8)*a - (u8)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b)
            return (u8)*a - (u8)*b;
        if (!*a)
            return 0;
    }
    return 0;
}

int toupper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
int tolower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

int stricmp(const char *a, const char *b)
{
    while (*a && toupper((u8)*a) == toupper((u8)*b))
        a++, b++;
    return toupper((u8)*a) - toupper((u8)*b);
}

int strnicmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        int x = toupper((u8)*a), y = toupper((u8)*b);
        if (x != y)
            return x - y;
        if (!x)
            return 0;
    }
    return 0;
}

char *strchr(const char *s, int c)
{
    for (; *s; s++)
        if (*s == (char)c)
            return (char *)s;
    return c ? NULL : (char *)s;
}

char *strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (; *s; s++)
        if (*s == (char)c)
            r = s;
    return c ? (char *)r : (char *)s;
}

char *strstr(const char *h, const char *n)
{
    size_t l = strlen(n);
    if (!l)
        return (char *)h;
    for (; *h; h++)
        if (!strncmp(h, n, l))
            return (char *)h;
    return NULL;
}

char *stristr(const char *h, const char *n)
{
    size_t l = strlen(n);
    if (!l)
        return (char *)h;
    for (; *h; h++)
        if (!strnicmp(h, n, l))
            return (char *)h;
    return NULL;
}

unsigned long strtoul(const char *s, char **end, int base)
{
    unsigned long v = 0;
    while (isspace(*s))
        s++;
    if (*s == '+')
        s++;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        base = 16;
    } else if (base == 0 && s[0] == '0') {
        base = 8;
    } else if (base == 0) {
        base = 10;
    }
    for (;;) {
        int d;
        if (isdigit(*s))
            d = *s - '0';
        else if (*s >= 'a' && *s <= 'z')
            d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z')
            d = *s - 'A' + 10;
        else
            break;
        if (d >= base)
            break;
        v = v * base + d;
        s++;
    }
    if (end)
        *end = (char *)s;
    return v;
}

long strtol(const char *s, char **end, int base)
{
    while (isspace(*s))
        s++;
    if (*s == '-')
        return -(long)strtoul(s + 1, end, base);
    return (long)strtoul(s, end, base);
}

int atoi(const char *s) { return (int)strtol(s, NULL, 10); }

static u32 crc_table[256];
u32 crc32(u32 crc, const void *data, size_t n)
{
    const u8 *p = data;
    if (!crc_table[1]) {
        for (u32 i = 0; i < 256; i++) {
            u32 c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
    }
    crc = ~crc;
    while (n--)
        crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

u64 udiv64(u64 n, u64 d, u64 *rem)
{
    u64 q = 0, r = 0;
    if (d == 0) {
        if (rem)
            *rem = 0;
        return 0;
    }
    if ((d >> 32) == 0 && (n >> 32) < d) {
        u32 lo = (u32)n, hi = (u32)(n >> 32), dd = (u32)d, qq, rr;
        __asm__("divl %4" : "=a"(qq), "=d"(rr) : "a"(lo), "d"(hi), "rm"(dd));
        if (rem)
            *rem = rr;
        return qq;
    }
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) {
            r -= d;
            q |= 1ULL << i;
        }
    }
    if (rem)
        *rem = r;
    return q;
}

/* libgcc helpers so 64-bit division compiles without libgcc */
u64 __udivdi3(u64 n, u64 d) { return udiv64(n, d, NULL); }
u64 __umoddi3(u64 n, u64 d) { u64 r; udiv64(n, d, &r); return r; }
s64 __divdi3(s64 n, s64 d)
{
    int neg = 0;
    if (n < 0) { n = -n; neg ^= 1; }
    if (d < 0) { d = -d; neg ^= 1; }
    s64 q = (s64)udiv64((u64)n, (u64)d, NULL);
    return neg ? -q : q;
}
s64 __moddi3(s64 n, s64 d)
{
    int neg = n < 0;
    if (n < 0) n = -n;
    if (d < 0) d = -d;
    u64 r;
    udiv64((u64)n, (u64)d, &r);
    return neg ? -(s64)r : (s64)r;
}

size_t wcslen16(const wchar *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

void utf16_to_ascii(char *dst, const wchar *src, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && src[i]; i++)
        dst[i] = src[i] < 256 ? (char)src[i] : '?';
    if (n)
        dst[i] = 0;
}

void ascii_to_utf16(wchar *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && src[i]; i++)
        dst[i] = (u8)src[i];
    if (n)
        dst[i] = 0;
}
u64 __udivmoddi4(u64 n, u64 d, u64 *rem) { return udiv64(n, d, rem); }
s64 __divmoddi4(s64 n, s64 d, s64 *rem)
{
    s64 q = __divdi3(n, d);
    if (rem)
        *rem = n - q * d;
    return q;
}
