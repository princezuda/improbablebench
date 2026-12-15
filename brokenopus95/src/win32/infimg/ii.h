/* INFIMG internal interface: the image codecs, written to compile both into
 * INFIMG.DLL (no C library; memory comes from the process heap) and natively
 * on the build host for the unit tests (test/). Every decoder produces a
 * top-down 32-bit image, one DWORD per pixel laid out B,G,R,A in memory
 * (0xAARRGGBB as a little-endian word), with straight (not premultiplied)
 * alpha. */
#ifndef INFIMG_II_H
#define INFIMG_II_H

#include <stddef.h>

typedef unsigned char ii_u8;
typedef unsigned short ii_u16;
typedef unsigned int ii_u32;
typedef signed char ii_s8;
typedef short ii_s16;

typedef struct {
    int w, h;
    ii_u32 *px;         /* w*h pixels, row after row, top row first */
} ii_image;

/* limits: refuse anything larger instead of exhausting memory */
#define II_MAX_DIM    16384
#define II_MAX_PIXELS (48u * 1024 * 1024)

/* error codes (0 = success) */
enum { II_OK = 0, II_EFORMAT = 1, II_ECORRUPT = 2, II_EUNSUPPORTED = 3, II_ENOMEM = 4, II_ETOOBIG = 5 };

/* provided by the platform glue (infimg.c in the DLL, test/native.c on the host) */
void *ii_alloc(size_t n);          /* zeroed */
void *ii_realloc(void *p, size_t n);
void ii_free(void *p);
void ii_trace(const char *msg);    /* diagnostics */
void *ii_memcpy(void *d, const void *s, size_t n);
void *ii_memset(void *d, int c, size_t n);

int ii_image_new(ii_image *im, int w, int h);  /* allocates zeroed (transparent black) pixels */
void ii_image_free(ii_image *im);

#define II_ARGB(a, r, g, b) (((ii_u32)(a) << 24) | ((ii_u32)(r) << 16) | ((ii_u32)(g) << 8) | (ii_u32)(b))

static inline int ii_memcmp_local(const void *a, const void *b, size_t n)
{
    const ii_u8 *x = (const ii_u8 *)a, *y = (const ii_u8 *)b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i])
            return x[i] - y[i];
    return 0;
}

static inline int ii_clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* ---- zlib / deflate ---- */
ii_u32 ii_crc32(ii_u32 crc, const ii_u8 *p, size_t n);
ii_u32 ii_adler32(ii_u32 a, const ii_u8 *p, size_t n);
/* inflate a zlib (zlib_hdr=1) or raw deflate stream into dst[cap]; *outlen gets
 * the bytes produced. Returns II_OK, or an error; partial output is kept. */
int ii_inflate(const ii_u8 *src, size_t n, ii_u8 *dst, size_t cap, size_t *outlen, int zlib_hdr);
/* compress into a newly allocated zlib stream (fixed Huffman codes + LZ77) */
int ii_deflate_zlib(const ii_u8 *src, size_t n, ii_u8 **out, size_t *outlen);

/* ---- canonical prefix codes shared by deflate and WebP lossless ---- */
#define II_HUFF_FAST 9
typedef struct {
    ii_u16 fast[1 << II_HUFF_FAST];  /* (len << 12) | symbol, 0 = slow path */
    ii_u16 count[16];                /* codes per length */
    ii_u16 first[16];                /* first canonical code per length */
    ii_u16 offs[16];                 /* index into syms of the first code per length */
    ii_u16 *syms;                    /* symbols in canonical order */
    int nsyms;
    int single;                      /* >=0: the only symbol, coded with zero bits */
    ii_u16 syms_small[320];
} ii_huff;
/* build from code lengths; returns 0 on success. lens of n symbols. With
 * single_zero_bits a code of exactly one symbol is decoded with no bits (WebP). */
int ii_huff_build(ii_huff *h, const ii_u8 *lens, int n, int single_zero_bits);
void ii_huff_free(ii_huff *h);

/* LSB-first bit reader (deflate, WebP lossless, GIF) */
typedef struct {
    const ii_u8 *p, *end;
    ii_u32 buf;
    int nbits;
    int overrun;        /* bytes of zero padding read past the end */
} ii_bits;
void ii_bits_init(ii_bits *b, const ii_u8 *p, size_t n);
static inline void ii_bits_fill(ii_bits *b)
{
    while (b->nbits <= 24) {
        ii_u32 c;
        if (b->p < b->end)
            c = *b->p++;
        else {
            c = 0;
            b->overrun++;
        }
        b->buf |= c << b->nbits;
        b->nbits += 8;
    }
}
static inline ii_u32 ii_bits_get(ii_bits *b, int n)
{
    if (n == 0)
        return 0;
    if (b->nbits < n)
        ii_bits_fill(b);
    ii_u32 v = b->buf & ((n == 32) ? 0xffffffffu : ((1u << n) - 1));
    b->buf = n == 32 ? 0 : b->buf >> n;
    b->nbits -= n;
    return v;
}
int ii_huff_decode(ii_huff *h, ii_bits *b);

/* ---- codecs ---- */
int ii_decode_png(const ii_u8 *d, size_t n, ii_image *out);
int ii_decode_jpeg(const ii_u8 *d, size_t n, ii_image *out);
int ii_decode_webp(const ii_u8 *d, size_t n, ii_image *out);
int ii_decode_bmp(const ii_u8 *d, size_t n, ii_image *out);
int ii_decode_gif(const ii_u8 *d, size_t n, ii_image *out);
/* sniff the format from the first bytes and decode */
int ii_decode_any(const ii_u8 *d, size_t n, ii_image *out);

/* WebP pieces used by the container code */
int ii_vp8l_decode(const ii_u8 *d, size_t n, ii_image *out);              /* with the 5-byte header */
int ii_vp8l_decode_alpha(const ii_u8 *d, size_t n, int w, int h, ii_u8 *alpha); /* header-less stream */
int ii_vp8_decode(const ii_u8 *d, size_t n, ii_image *out);

/* encoders: produce a newly allocated file image */
int ii_encode_png(const ii_image *im, ii_u8 **out, size_t *outlen);
int ii_encode_bmp(const ii_image *im, ii_u8 **out, size_t *outlen);

static inline ii_u32 ii_rd32be(const ii_u8 *p) { return ((ii_u32)p[0] << 24) | ((ii_u32)p[1] << 16) | ((ii_u32)p[2] << 8) | p[3]; }
static inline ii_u32 ii_rd32le(const ii_u8 *p) { return ((ii_u32)p[3] << 24) | ((ii_u32)p[2] << 16) | ((ii_u32)p[1] << 8) | p[0]; }
static inline ii_u32 ii_rd16le(const ii_u8 *p) { return p[0] | ((ii_u32)p[1] << 8); }
static inline ii_u32 ii_rd16be(const ii_u8 *p) { return ((ii_u32)p[0] << 8) | p[1]; }

#endif
