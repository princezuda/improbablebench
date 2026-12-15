/* Host-side harness for the INFIMG codecs (not part of the DLL build).
 *   native decode <in> <out.raw>      writes "w h\n" then w*h*4 BGRA bytes
 *   native png <in> <out.png>          decode, re-encode as PNG
 *   native bmp <in> <out.bmp>          decode, re-encode as BMP
 *   native bench <in> <n>              decode n times */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ii.h"

void *ii_alloc(size_t n) { return calloc(1, n ? n : 1); }
void *ii_realloc(void *p, size_t n) { return realloc(p, n ? n : 1); }
void ii_free(void *p) { free(p); }
void ii_trace(const char *m) { fprintf(stderr, "trace: %s\n", m); }
void *ii_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
void *ii_memset(void *d, int c, size_t n) { return memset(d, c, n); }

static unsigned char *slurp(const char *p, size_t *n)
{
    FILE *f = fopen(p, "rb");
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc(*n + 1);
    if (fread(b, 1, *n, f) != *n) {
        fclose(f);
        free(b);
        return 0;
    }
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    if (argc < 4)
        return 2;
    size_t n;
    unsigned char *d = slurp(argv[2], &n);
    if (!d) {
        fprintf(stderr, "cannot read %s\n", argv[2]);
        return 2;
    }
    ii_image im;
    if (!strcmp(argv[1], "bench")) {
        int k = atoi(argv[3]);
        for (int i = 0; i < k; i++) {
            if (ii_decode_any(d, n, &im))
                return 1;
            ii_image_free(&im);
        }
        return 0;
    }
    int e = ii_decode_any(d, n, &im);
    if (e) {
        fprintf(stderr, "decode error %d\n", e);
        free(d);
        return 1;
    }
    FILE *f = fopen(argv[3], "wb");
    if (!strcmp(argv[1], "decode")) {
        fprintf(f, "%d %d\n", im.w, im.h);
        fwrite(im.px, 4, (size_t)im.w * im.h, f);
    } else {
        unsigned char *o;
        size_t ol;
        e = !strcmp(argv[1], "png") ? ii_encode_png(&im, &o, &ol) : ii_encode_bmp(&im, &o, &ol);
        if (e) {
            fprintf(stderr, "encode error %d\n", e);
            return 1;
        }
        fwrite(o, 1, ol, f);
        free(o);
    }
    fclose(f);
    ii_image_free(&im);
    free(d);
    return 0;
}
