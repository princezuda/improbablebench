/*
 * Infinity 95 video core: the codecs, containers and audio decoders shared by
 * MSVFW32, AVIFIL32, MCIAVI and MCIMPEG. Pure C with no Windows dependency so
 * the same files also build natively on the host for tools/vidcheck.c, which
 * decodes the generated test media and compares it against the encoder's own
 * reconstruction.
 *
 * The including module supplies vc_malloc / vc_free (HeapAlloc, or malloc on
 * the host) and the usual memcpy / memset.
 */
#ifndef VIDCORE_H
#define VIDCORE_H

#include <stddef.h>
#include <stdint.h>

typedef uint8_t vu8;
typedef int8_t vs8;
typedef uint16_t vu16;
typedef int16_t vs16;
typedef uint32_t vu32;
typedef int32_t vs32;
typedef uint64_t vu64;
typedef int64_t vs64;

void *vc_malloc(size_t n);          /* zero-filled */
void vc_free(void *p);
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
void *memmove(void *, const void *, size_t);
int memcmp(const void *, const void *, size_t);

#define VC_FCC(a, b, c, d) ((vu32)(vu8)(a) | ((vu32)(vu8)(b) << 8) | ((vu32)(vu8)(c) << 16) | ((vu32)(vu8)(d) << 24))
#define VC_RL16(p) ((vu16)((p)[0] | ((p)[1] << 8)))
#define VC_RL32(p) ((vu32)((p)[0] | ((p)[1] << 8) | ((p)[2] << 16) | ((vu32)(p)[3] << 24)))
#define VC_RB16(p) ((vu16)(((p)[0] << 8) | (p)[1]))
#define VC_RB24(p) ((vu32)(((p)[0] << 16) | ((p)[1] << 8) | (p)[2]))
#define VC_RB32(p) ((vu32)(((vu32)(p)[0] << 24) | ((p)[1] << 16) | ((p)[2] << 8) | (p)[3]))

static inline int vc_clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* ------------------------------------------------------------------ DIB description */
/* the fields of BITMAPINFOHEADER that matter, in host-neutral form */
typedef struct {
    vs32 width, height;         /* height < 0: top-down */
    vu16 bpp;
    vu32 compression;           /* 0 = BI_RGB, 1 = RLE8, 2 = RLE4, 3 = BITFIELDS, else a fourcc */
    vu32 masks[3];              /* BI_BITFIELDS */
    vu32 ncolors;
    vu32 pal[256];              /* 0x00RRGGBB */
} vc_fmt;

#define VC_BI_RGB 0
#define VC_BI_RLE8 1
#define VC_BI_RLE4 2
#define VC_BI_BITFIELDS 3

/* ------------------------------------------------------------------ video decoders */
/*
 * Every decoder renders into its canonical picture: top-down, either 8-bit
 * palette indices (canon8) or 32-bit 0x00RRGGBB. The canonical picture
 * persists between frames, which is what delta frames (RLE deltas, Video 1
 * skips, Cinepak inter strips) need. vc_convert then writes any DIB format.
 */
typedef struct vcodec vcodec;
struct vcodec {
    vu32 fourcc;                /* lower-cased handler, or 0 for BI_RGB/RLE */
    vc_fmt in;
    int w, h;
    int canon8;
    vu8 *canon;
    int cstride;
    vu32 pal[256];
    int npal;
    int have_frame;
    void *priv;
    int (*decode)(vcodec *c, const vu8 *data, vu32 len, int keyframe);
    void (*destroy)(vcodec *c);
    /* 8-bit output from a 32-bit canonical picture: an RGB555 -> index table */
    vu8 *inv;
    vu32 inv_pal[256];
    int inv_n;
};

/* can a decoder handle this input? returns 1 if so */
int vc_supported(const vc_fmt *in);
vcodec *vc_open(const vc_fmt *in);
void vc_close(vcodec *c);
/* decode one compressed frame (len may be 0: a dropped frame repeats the last picture) */
int vc_decode(vcodec *c, const vu8 *data, vu32 len, int keyframe);
/* write the current picture as a DIB: out points at the pixel bits of a DIB in format
 * `of` (height sign selects the orientation); rows are 4-byte aligned */
int vc_output_ok(const vcodec *c, const vc_fmt *of);
void vc_convert(vcodec *c, vu8 *out, const vc_fmt *of);
/* the current picture as 32-bit 0x00RRGGBB top-down rows of `stride` bytes */
void vc_to_rgb32(vcodec *c, vu32 *out, int stride);
vu32 vc_dib_stride(int w, int bpp);
void vc_set_palette(vcodec *c, const vu32 *pal, int n);

/* individual decoders (internal) */
int vc_init_rgb(vcodec *c);
int vc_init_rle(vcodec *c);
int vc_init_msvc(vcodec *c);
int vc_init_cvid(vcodec *c);
int vc_init_yuv(vcodec *c);

/* ------------------------------------------------------------------ YCbCr -> RGB */
void vc_yuv_tables(void);
/* planes of a 4:2:0 picture, BT.601 studio range */
void vc_yuv420_to_rgb32(const vu8 *y, int ys, const vu8 *u, const vu8 *v, int cs, int w, int h, vu32 *out,
                        int ostride);
extern int vc_crv[256], vc_cbu[256], vc_cgu[256], vc_cgv[256], vc_yy[256];
extern int vc_tables_ready;

/* ------------------------------------------------------------------ AVI files */
typedef struct {
    int (*read)(void *ctx, vu64 off, void *buf, vu32 n);   /* bytes read */
    void *ctx;
    vu64 size;
} vc_io;

typedef struct {
    vu64 off;                   /* file offset of the chunk data */
    vu32 size;                  /* bit 31 clear; size of the data */
    vu32 flags;                 /* AVIIF_KEYFRAME = 0x10 */
    vu32 start;                 /* first sample in the chunk */
} avi_chunk;

typedef struct {
    vu32 type, handler;         /* 'vids' 'auds' ... */
    vu32 flags, priority_lang, initial_frames, scale, rate, start, length, bufsize, quality, samplesize;
    vs16 frame[4];
    vu8 *fmt;
    vu32 fmtlen;
    char name[64];
    avi_chunk *chunks;
    vu32 nchunks, cap;
    vu32 nsamples;              /* total samples (frames, or audio blocks) */
    vu32 twocc;                 /* 'dc'/'db'/'wb'... of the stream's chunks as seen */
} avi_stream;

#define AVI_MAX_STREAMS 16
typedef struct {
    vu32 usec_per_frame, max_bytes_per_sec, flags, total_frames, initial_frames, nstreams, bufsize;
    vu32 width, height;
    avi_stream s[AVI_MAX_STREAMS];
    int ns;
    vu64 movi_off, movi_end;    /* first movi list (data start, end) */
    int indexed_by;             /* 1 idx1, 2 OpenDML indx, 3 scan */
} avi_file;

int avi_parse(avi_file *a, vc_io *io);
void avi_free(avi_file *a);
/* the chunk holding `sample`, or -1 */
int avi_find_chunk(const avi_stream *s, vu32 sample);
/* nearest key frame at or before `frame` */
vu32 avi_prev_key(const avi_stream *s, vu32 frame);
vu32 avi_next_key(const avi_stream *s, vu32 frame);

/* ------------------------------------------------------------------ audio */
/* WAVEFORMATEX tags */
#define VC_WAVE_PCM 1
#define VC_WAVE_MSADPCM 2
#define VC_WAVE_IMAADPCM 0x11
#define VC_WAVE_MPEG 0x50
#define VC_WAVE_MP3 0x55

typedef struct {
    int tag, channels, rate, block_align, bits;
    int samples_per_block;      /* ADPCM */
    int ms_ncoef;
    vs16 ms_coef[32][2];
} vc_afmt;

int vc_afmt_parse(vc_afmt *f, const vu8 *wfx, vu32 len);
/* decode one ADPCM block to interleaved 16-bit PCM; returns samples per channel */
int vc_ima_block(const vc_afmt *f, const vu8 *in, vu32 len, vs16 *out);
int vc_msadpcm_block(const vc_afmt *f, const vu8 *in, vu32 len, vs16 *out);

/* MPEG audio layer I / II */
typedef struct mpa_dec mpa_dec;
mpa_dec *mpa_open(void);
void mpa_close(mpa_dec *d);
/* parse a frame header at p: returns the frame length or 0 */
int mpa_header(const vu8 *p, int *rate, int *channels, int *layer, int *samples);
/* decode one complete frame; writes interleaved s16 (channels as in the stream); returns samples/channel */
int mpa_decode_frame(mpa_dec *d, const vu8 *frame, int len, vs16 *out, int *channels, int *rate);

/* ------------------------------------------------------------------ MPEG-1 video */
typedef struct mpv_dec mpv_dec;
typedef struct {
    vu8 *y, *u, *v;             /* planes (luma stride ys, chroma stride cs) */
    int ys, cs;
    int w, h;                   /* display size */
    int type;                   /* 1 I, 2 P, 3 B, 4 D */
    int temporal_ref;
    vu32 pts_valid;
    vu64 pts;                   /* 90 kHz */
} mpv_picture;

mpv_dec *mpv_open(void);
void mpv_close(mpv_dec *d);
void mpv_reset(mpv_dec *d);     /* forget references (after a seek) */
/* feed elementary-stream bytes; pts (90 kHz) applies to the next picture start in the data */
void mpv_feed(mpv_dec *d, const vu8 *data, vu32 len, int has_pts, vu64 pts);
/* signal the end of the stream: the last reference picture becomes available */
void mpv_flush(mpv_dec *d);
/* next picture in display order, or NULL; valid until the next call.
 * skip_b: B pictures are parsed but not reconstructed (frame dropping) */
mpv_picture *mpv_next(mpv_dec *d, int skip_b);
int mpv_info(mpv_dec *d, int *w, int *h, int *rate_num, int *rate_den, int *aspect);
extern const int mpv_rates[16][2];

/* ------------------------------------------------------------------ MPEG-1 system streams */
typedef struct {
    int stream_id;              /* 0xE0.. video, 0xC0.. audio */
    const vu8 *data;
    vu32 len;
    int has_pts;
    vu64 pts;
    vu64 scr;
} mps_packet;

/* parse one pack/packet starting at p (must start with a start code). Returns bytes consumed
 * (0: need more data, <0: skip that many bytes to resync). A packet is returned in *pk
 * when pk->data is set. */
int mps_parse(const vu8 *p, vu32 avail, mps_packet *pk);

#endif
