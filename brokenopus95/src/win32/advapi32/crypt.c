/*
 * CryptoAPI subset: providers, random numbers, and MD5 / SHA-1 hashing with
 * implementations written here. Keys and ciphers are not provided; every
 * key operation fails with NTE_BAD_ALGID, which callers already handle for
 * a provider that lacks an algorithm.
 *
 * Also the undocumented helpers programs import from ADVAPI32 directly:
 * MD5Init/MD5Update/MD5Final, A_SHAInit/A_SHAUpdate/A_SHAFinal and
 * SystemFunction036 (RtlGenRandom).
 */
#include "adv.h"
#include <wincrypt.h>

#define PROV_MAGIC 0x564F5250u      /* 'PROV' */
#define HASH_MAGIC 0x48534148u      /* 'HASH' */

/* ------------------------------------------------------------------ random */
BOOLEAN WINAPI SystemFunction036(PVOID RandomBuffer, ULONG RandomBufferLength)
{
    BYTE *p = RandomBuffer;
    while (RandomBufferLength) {
        ULONG n = RandomBufferLength > 256 ? 256 : RandomBufferLength;
        SYSCALL(SYS_RANDOM, (u32)p, n);
        p += n;
        RandomBufferLength -= n;
    }
    return TRUE;
}

/* ------------------------------------------------------------------ MD5 (RFC 1321) */
struct md5 {
    u32 bits[2];
    u32 st[4];
    u8 buf[64];
    u8 digest[16];
};

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static const u32 md5_k[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
static const u8 md5_r[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

static void md5_block(u32 *st, const u8 *blk)
{
    u32 m[16];
    for (int i = 0; i < 16; i++)
        m[i] = blk[i * 4] | (u32)blk[i * 4 + 1] << 8 | (u32)blk[i * 4 + 2] << 16 | (u32)blk[i * 4 + 3] << 24;
    u32 a = st[0], b = st[1], c = st[2], d = st[3];
    for (int i = 0; i < 64; i++) {
        u32 f;
        int g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) & 15;
        }
        u32 t = d;
        d = c;
        c = b;
        b = b + ROL(a + f + md5_k[i] + m[g], md5_r[i]);
        a = t;
    }
    st[0] += a;
    st[1] += b;
    st[2] += c;
    st[3] += d;
}

static void md5_init(struct md5 *c)
{
    c->bits[0] = c->bits[1] = 0;
    c->st[0] = 0x67452301;
    c->st[1] = 0xefcdab89;
    c->st[2] = 0x98badcfe;
    c->st[3] = 0x10325476;
}

static void md5_update(struct md5 *c, const u8 *p, u32 n)
{
    u32 have = (c->bits[0] >> 3) & 63;
    u32 lo = c->bits[0] + (n << 3);
    if (lo < c->bits[0])
        c->bits[1]++;
    c->bits[0] = lo;
    c->bits[1] += n >> 29;
    while (n) {
        u32 take = 64 - have < n ? 64 - have : n;
        memcpy(c->buf + have, p, take);
        have += take;
        p += take;
        n -= take;
        if (have == 64) {
            md5_block(c->st, c->buf);
            have = 0;
        }
    }
}

static void md5_final(struct md5 *c)
{
    u8 len[8];
    for (int i = 0; i < 4; i++) {
        len[i] = (u8)(c->bits[0] >> (8 * i));
        len[i + 4] = (u8)(c->bits[1] >> (8 * i));
    }
    static const u8 pad[64] = { 0x80 };
    u32 have = (c->bits[0] >> 3) & 63;
    md5_update(c, pad, have < 56 ? 56 - have : 120 - have);
    md5_update(c, len, 8);
    for (int i = 0; i < 16; i++)
        c->digest[i] = (u8)(c->st[i / 4] >> (8 * (i & 3)));
}

/* ------------------------------------------------------------------ SHA-1 (FIPS 180-1) */
struct sha1 {
    u32 st[5];
    u32 count[2];       /* bytes, low and high */
    u8 buf[64];
};

static void sha1_block(u32 *st, const u8 *blk)
{
    u32 w[80];
    for (int i = 0; i < 16; i++)
        w[i] = (u32)blk[i * 4] << 24 | (u32)blk[i * 4 + 1] << 16 | (u32)blk[i * 4 + 2] << 8 | blk[i * 4 + 3];
    for (int i = 16; i < 80; i++)
        w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    u32 a = st[0], b = st[1], c = st[2], d = st[3], e = st[4];
    for (int i = 0; i < 80; i++) {
        u32 f, k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDC;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6;
        }
        u32 t = ROL(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = ROL(b, 30);
        b = a;
        a = t;
    }
    st[0] += a;
    st[1] += b;
    st[2] += c;
    st[3] += d;
    st[4] += e;
}

static void sha1_init(struct sha1 *c)
{
    c->st[0] = 0x67452301;
    c->st[1] = 0xEFCDAB89;
    c->st[2] = 0x98BADCFE;
    c->st[3] = 0x10325476;
    c->st[4] = 0xC3D2E1F0;
    c->count[0] = c->count[1] = 0;
}

static void sha1_update(struct sha1 *c, const u8 *p, u32 n)
{
    u32 have = c->count[0] & 63;
    u32 lo = c->count[0] + n;
    if (lo < c->count[0])
        c->count[1]++;
    c->count[0] = lo;
    while (n) {
        u32 take = 64 - have < n ? 64 - have : n;
        memcpy(c->buf + have, p, take);
        have += take;
        p += take;
        n -= take;
        if (have == 64) {
            sha1_block(c->st, c->buf);
            have = 0;
        }
    }
}

static void sha1_final(struct sha1 *c, u8 *out)
{
    u32 hi = (c->count[1] << 3) | (c->count[0] >> 29), lo = c->count[0] << 3;
    u8 len[8] = { (u8)(hi >> 24), (u8)(hi >> 16), (u8)(hi >> 8), (u8)hi,
                  (u8)(lo >> 24), (u8)(lo >> 16), (u8)(lo >> 8), (u8)lo };
    static const u8 pad[64] = { 0x80 };
    u32 have = c->count[0] & 63;
    sha1_update(c, pad, have < 56 ? 56 - have : 120 - have);
    sha1_update(c, len, 8);
    for (int i = 0; i < 20; i++)
        out[i] = (u8)(c->st[i / 4] >> (24 - 8 * (i & 3)));
}

/* the exported helpers, over the caller-allocated contexts programs use */
typedef struct { u32 i[2]; u32 buf[4]; u8 in[64]; u8 digest[16]; } INF_MD5_CTX;
typedef struct { u32 unknown[6]; u32 state[5]; u32 count[2]; u8 buffer[64]; } INF_SHA_CTX;

VOID WINAPI MD5Init(INF_MD5_CTX *ctx) { md5_init((struct md5 *)ctx); }
VOID WINAPI MD5Update(INF_MD5_CTX *ctx, const unsigned char *input, unsigned int len)
{
    md5_update((struct md5 *)ctx, input, len);
}
VOID WINAPI MD5Final(INF_MD5_CTX *ctx) { md5_final((struct md5 *)ctx); }

VOID WINAPI A_SHAInit(INF_SHA_CTX *ctx) { sha1_init((struct sha1 *)ctx->state); }
VOID WINAPI A_SHAUpdate(INF_SHA_CTX *ctx, const unsigned char *input, UINT len)
{
    sha1_update((struct sha1 *)ctx->state, input, len);
}
VOID WINAPI A_SHAFinal(INF_SHA_CTX *ctx, PULONG result) { sha1_final((struct sha1 *)ctx->state, (u8 *)result); }

/* ------------------------------------------------------------------ providers */
struct prov {
    u32 magic;
    DWORD type;
    LONG refs;
    char name[80];
    char container[64];
};

struct hash {
    u32 magic;
    ALG_ID alg;
    struct prov *prov;
    BOOL done;
    u8 value[20];
    union {
        struct md5 md5;
        struct sha1 sha1;
    } u;
};

static struct prov *get_prov(HCRYPTPROV h)
{
    struct prov *p = (struct prov *)h;
    return p && p->magic == PROV_MAGIC ? p : NULL;
}

static struct hash *get_hash(HCRYPTHASH h)
{
    struct hash *x = (struct hash *)h;
    return x && x->magic == HASH_MAGIC ? x : NULL;
}

static BOOL fail(DWORD e)
{
    SetLastError(e);
    return FALSE;
}

BOOL WINAPI CryptAcquireContextA(HCRYPTPROV *phProv, LPCSTR szContainer, LPCSTR szProvider, DWORD dwProvType,
                                 DWORD dwFlags)
{
    if (dwFlags & CRYPT_DELETEKEYSET) {
        if (phProv)
            *phProv = 0;
        return TRUE;
    }
    if (!phProv)
        return fail(ERROR_INVALID_PARAMETER);
    if (dwProvType == 0 || dwProvType > 24)
        return fail(NTE_BAD_PROV_TYPE);
    struct prov *p = adv_zalloc(sizeof *p);
    if (!p)
        return fail(NTE_NO_MEMORY);
    p->magic = PROV_MAGIC;
    p->type = dwProvType;
    p->refs = 1;
    adv_strncpy0(p->name, szProvider && *szProvider ? szProvider : "Infinity Base Cryptographic Provider",
                 sizeof p->name);
    if (!(dwFlags & CRYPT_VERIFYCONTEXT)) {
        char user[64];
        DWORD n = sizeof user;
        if (!szContainer || !*szContainer) {
            if (!GetUserNameA(user, &n))
                adv_strncpy0(user, "User", sizeof user);
            szContainer = user;
        }
        adv_strncpy0(p->container, szContainer, sizeof p->container);
    }
    *phProv = (HCRYPTPROV)p;
    return TRUE;
}

BOOL WINAPI CryptAcquireContextW(HCRYPTPROV *phProv, LPCWSTR szContainer, LPCWSTR szProvider, DWORD dwProvType,
                                 DWORD dwFlags)
{
    char *c = adv_w2a(szContainer), *p = adv_w2a(szProvider);
    BOOL ok = CryptAcquireContextA(phProv, c, p, dwProvType, dwFlags);
    adv_free(c);
    adv_free(p);
    return ok;
}

BOOL WINAPI CryptContextAddRef(HCRYPTPROV hProv, DWORD *pdwReserved, DWORD dwFlags)
{
    struct prov *p = get_prov(hProv);
    if (!p)
        return fail(ERROR_INVALID_HANDLE);
    InterlockedIncrement(&p->refs);
    return TRUE;
}

BOOL WINAPI CryptReleaseContext(HCRYPTPROV hProv, DWORD dwFlags)
{
    struct prov *p = get_prov(hProv);
    if (!p)
        return fail(ERROR_INVALID_HANDLE);
    if (InterlockedDecrement(&p->refs) == 0) {
        p->magic = 0;
        adv_free(p);
    }
    return TRUE;
}

BOOL WINAPI CryptGenRandom(HCRYPTPROV hProv, DWORD dwLen, BYTE *pbBuffer)
{
    if (!get_prov(hProv))
        return fail(ERROR_INVALID_HANDLE);
    if (!pbBuffer && dwLen)
        return fail(ERROR_INVALID_PARAMETER);
    return SystemFunction036(pbBuffer, dwLen);
}

static BOOL put_param(const void *src, DWORD n, BYTE *out, DWORD *len)
{
    if (!len)
        return fail(ERROR_INVALID_PARAMETER);
    if (!out) {
        *len = n;
        return TRUE;
    }
    if (*len < n) {
        *len = n;
        return fail(ERROR_MORE_DATA);
    }
    memcpy(out, src, n);
    *len = n;
    return TRUE;
}

BOOL WINAPI CryptGetProvParam(HCRYPTPROV hProv, DWORD dwParam, BYTE *pbData, DWORD *pdwDataLen, DWORD dwFlags)
{
    static int enum_pos;
    struct prov *p = get_prov(hProv);
    if (!p)
        return fail(ERROR_INVALID_HANDLE);
    DWORD v;
    switch (dwParam) {
    case PP_NAME: return put_param(p->name, adv_strlen(p->name) + 1, pbData, pdwDataLen);
    case PP_CONTAINER:
    case PP_UNIQUE_CONTAINER: return put_param(p->container, adv_strlen(p->container) + 1, pbData, pdwDataLen);
    case PP_IMPTYPE: v = CRYPT_IMPL_SOFTWARE; return put_param(&v, 4, pbData, pdwDataLen);
    case PP_VERSION: v = 0x0200; return put_param(&v, 4, pbData, pdwDataLen);
    case PP_PROVTYPE: v = p->type; return put_param(&v, 4, pbData, pdwDataLen);
    case PP_ENUMALGS: {
        static const struct { ALG_ID id; DWORD bits; const char *name; } algs[] = {
            { CALG_MD5, 128, "MD5" }, { CALG_SHA1, 160, "SHA-1" },
        };
        if (dwFlags & CRYPT_FIRST)
            enum_pos = 0;
        if (enum_pos >= 2)
            return fail(ERROR_NO_MORE_ITEMS);
        PROV_ENUMALGS e;
        memset(&e, 0, sizeof e);
        e.aiAlgid = algs[enum_pos].id;
        e.dwBitLen = algs[enum_pos].bits;
        e.dwNameLen = adv_strlen(algs[enum_pos].name) + 1;
        adv_strncpy0(e.szName, algs[enum_pos].name, sizeof e.szName);
        BOOL ok = put_param(&e, sizeof e, pbData, pdwDataLen);
        if (ok && pbData)
            enum_pos++;
        return ok;
    }
    default: return fail(NTE_BAD_TYPE);
    }
}

BOOL WINAPI CryptSetProvParam(HCRYPTPROV hProv, DWORD dwParam, const BYTE *pbData, DWORD dwFlags)
{
    return get_prov(hProv) ? TRUE : fail(ERROR_INVALID_HANDLE);
}

BOOL WINAPI CryptGetDefaultProviderA(DWORD dwProvType, DWORD *pdwReserved, DWORD dwFlags, LPSTR pszProvName,
                                     DWORD *pcbProvName)
{
    const char *n = "Infinity Base Cryptographic Provider";
    return put_param(n, adv_strlen(n) + 1, (BYTE *)pszProvName, pcbProvName);
}

/* ------------------------------------------------------------------ hashes */
BOOL WINAPI CryptCreateHash(HCRYPTPROV hProv, ALG_ID Algid, HCRYPTKEY hKey, DWORD dwFlags, HCRYPTHASH *phHash)
{
    struct prov *p = get_prov(hProv);
    if (!p)
        return fail(ERROR_INVALID_HANDLE);
    if (!phHash)
        return fail(ERROR_INVALID_PARAMETER);
    if (hKey)
        return fail(NTE_BAD_KEY);
    if (Algid != CALG_MD5 && Algid != CALG_SHA1)
        return fail(NTE_BAD_ALGID);
    struct hash *h = adv_zalloc(sizeof *h);
    if (!h)
        return fail(NTE_NO_MEMORY);
    h->magic = HASH_MAGIC;
    h->alg = Algid;
    h->prov = p;
    if (Algid == CALG_MD5)
        md5_init(&h->u.md5);
    else
        sha1_init(&h->u.sha1);
    *phHash = (HCRYPTHASH)h;
    return TRUE;
}

BOOL WINAPI CryptDuplicateHash(HCRYPTHASH hHash, DWORD *pdwReserved, DWORD dwFlags, HCRYPTHASH *phHash)
{
    struct hash *h = get_hash(hHash);
    if (!h)
        return fail(ERROR_INVALID_HANDLE);
    if (!phHash)
        return fail(ERROR_INVALID_PARAMETER);
    struct hash *c = adv_alloc(sizeof *c);
    if (!c)
        return fail(NTE_NO_MEMORY);
    memcpy(c, h, sizeof *c);
    *phHash = (HCRYPTHASH)c;
    return TRUE;
}

BOOL WINAPI CryptHashData(HCRYPTHASH hHash, const BYTE *pbData, DWORD dwDataLen, DWORD dwFlags)
{
    struct hash *h = get_hash(hHash);
    if (!h)
        return fail(ERROR_INVALID_HANDLE);
    if (h->done)
        return fail(NTE_BAD_HASH_STATE);
    if (!pbData && dwDataLen)
        return fail(ERROR_INVALID_PARAMETER);
    if (h->alg == CALG_MD5)
        md5_update(&h->u.md5, pbData, dwDataLen);
    else
        sha1_update(&h->u.sha1, pbData, dwDataLen);
    return TRUE;
}

BOOL WINAPI CryptHashSessionKey(HCRYPTHASH hHash, HCRYPTKEY hKey, DWORD dwFlags) { return fail(NTE_BAD_KEY); }

static void hash_finish(struct hash *h)
{
    if (h->done)
        return;
    if (h->alg == CALG_MD5) {
        md5_final(&h->u.md5);
        memcpy(h->value, h->u.md5.digest, 16);
    } else {
        sha1_final(&h->u.sha1, h->value);
    }
    h->done = TRUE;
}

BOOL WINAPI CryptGetHashParam(HCRYPTHASH hHash, DWORD dwParam, BYTE *pbData, DWORD *pdwDataLen, DWORD dwFlags)
{
    struct hash *h = get_hash(hHash);
    if (!h)
        return fail(ERROR_INVALID_HANDLE);
    DWORD size = h->alg == CALG_MD5 ? 16 : 20, v;
    switch (dwParam) {
    case HP_ALGID: v = h->alg; return put_param(&v, 4, pbData, pdwDataLen);
    case HP_HASHSIZE: return put_param(&size, 4, pbData, pdwDataLen);
    case HP_HASHVAL:
        if (pbData && pdwDataLen && *pdwDataLen >= size)
            hash_finish(h);
        else if (!pbData) {
            if (!pdwDataLen)
                return fail(ERROR_INVALID_PARAMETER);
            *pdwDataLen = size;
            return TRUE;
        }
        return put_param(h->value, size, pbData, pdwDataLen);
    default: return fail(NTE_BAD_TYPE);
    }
}

BOOL WINAPI CryptSetHashParam(HCRYPTHASH hHash, DWORD dwParam, const BYTE *pbData, DWORD dwFlags)
{
    struct hash *h = get_hash(hHash);
    if (!h)
        return fail(ERROR_INVALID_HANDLE);
    if (dwParam == HP_HASHVAL && pbData) {
        memcpy(h->value, pbData, h->alg == CALG_MD5 ? 16 : 20);
        h->done = TRUE;
        return TRUE;
    }
    return fail(NTE_BAD_TYPE);
}

BOOL WINAPI CryptDestroyHash(HCRYPTHASH hHash)
{
    struct hash *h = get_hash(hHash);
    if (!h)
        return fail(ERROR_INVALID_HANDLE);
    h->magic = 0;
    adv_free(h);
    return TRUE;
}

/* ------------------------------------------------------------------ keys: not provided */
BOOL WINAPI CryptDeriveKey(HCRYPTPROV hProv, ALG_ID Algid, HCRYPTHASH hBaseData, DWORD dwFlags, HCRYPTKEY *phKey)
{
    return fail(NTE_BAD_ALGID);
}

BOOL WINAPI CryptGenKey(HCRYPTPROV hProv, ALG_ID Algid, DWORD dwFlags, HCRYPTKEY *phKey) { return fail(NTE_BAD_ALGID); }

BOOL WINAPI CryptImportKey(HCRYPTPROV hProv, const BYTE *pbData, DWORD dwDataLen, HCRYPTKEY hPubKey, DWORD dwFlags,
                           HCRYPTKEY *phKey)
{
    return fail(NTE_BAD_ALGID);
}

BOOL WINAPI CryptExportKey(HCRYPTKEY hKey, HCRYPTKEY hExpKey, DWORD dwBlobType, DWORD dwFlags, BYTE *pbData,
                           DWORD *pdwDataLen)
{
    return fail(NTE_BAD_KEY);
}

BOOL WINAPI CryptGetUserKey(HCRYPTPROV hProv, DWORD dwKeySpec, HCRYPTKEY *phUserKey) { return fail(NTE_NO_KEY); }

BOOL WINAPI CryptDestroyKey(HCRYPTKEY hKey) { return fail(NTE_BAD_KEY); }

BOOL WINAPI CryptEncrypt(HCRYPTKEY hKey, HCRYPTHASH hHash, BOOL Final, DWORD dwFlags, BYTE *pbData,
                         DWORD *pdwDataLen, DWORD dwBufLen)
{
    return fail(NTE_BAD_ALGID);
}

BOOL WINAPI CryptDecrypt(HCRYPTKEY hKey, HCRYPTHASH hHash, BOOL Final, DWORD dwFlags, BYTE *pbData, DWORD *pdwDataLen)
{
    return fail(NTE_BAD_ALGID);
}

BOOL WINAPI CryptGetKeyParam(HCRYPTKEY hKey, DWORD dwParam, BYTE *pbData, DWORD *pdwDataLen, DWORD dwFlags)
{
    return fail(NTE_BAD_KEY);
}

BOOL WINAPI CryptSetKeyParam(HCRYPTKEY hKey, DWORD dwParam, const BYTE *pbData, DWORD dwFlags)
{
    return fail(NTE_BAD_KEY);
}

BOOL WINAPI CryptSignHashA(HCRYPTHASH hHash, DWORD dwKeySpec, LPCSTR szDescription, DWORD dwFlags, BYTE *pbSignature,
                           DWORD *pdwSigLen)
{
    return fail(NTE_NO_KEY);
}

BOOL WINAPI CryptSignHashW(HCRYPTHASH hHash, DWORD dwKeySpec, LPCWSTR szDescription, DWORD dwFlags,
                           BYTE *pbSignature, DWORD *pdwSigLen)
{
    return fail(NTE_NO_KEY);
}

BOOL WINAPI CryptVerifySignatureA(HCRYPTHASH hHash, const BYTE *pbSignature, DWORD dwSigLen, HCRYPTKEY hPubKey,
                                  LPCSTR szDescription, DWORD dwFlags)
{
    return fail(NTE_BAD_KEY);
}

BOOL WINAPI CryptVerifySignatureW(HCRYPTHASH hHash, const BYTE *pbSignature, DWORD dwSigLen, HCRYPTKEY hPubKey,
                                  LPCWSTR szDescription, DWORD dwFlags)
{
    return fail(NTE_BAD_KEY);
}
