/* "Make EXE": the output file is the runtime stub unchanged, followed by
 * the serialized program and a 16-byte trailer the stub finds by seeking to
 * the end of its own file. Windows loaders ignore data past the last
 * section, so the stub stays a valid PE. */
#include "qbexe.h"

int qbexe_build(const uint8_t *stub, int stublen, Prog *p, uint8_t **out, int *outlen)
{
    uint8_t *img;
    int ilen;
    if (!prog_save(p, &img, &ilen))
        return 0;
    int pad = (16 - (stublen & 15)) & 15;
    int total = stublen + pad + ilen + QBEXE_TRAILER;
    uint8_t *b = qb_alloc(total);
    memcpy(b, stub, stublen);
    memcpy(b + stublen + pad, img, ilen);
    uint32_t off = (uint32_t)(stublen + pad), l = (uint32_t)ilen;
    uint8_t *t = b + total - QBEXE_TRAILER;
    memcpy(t, &off, 4);
    memcpy(t + 4, &l, 4);
    memcpy(t + 8, QB_EXE_MAGIC, 8);
    qb_free(img);
    *out = b;
    *outlen = total;
    return 1;
}

Prog *qbexe_extract(const uint8_t *file, int len)
{
    if (len < QBEXE_TRAILER)
        return 0;
    const uint8_t *t = file + len - QBEXE_TRAILER;
    if (memcmp(t + 8, QB_EXE_MAGIC, 8))
        return 0;
    uint32_t off, l;
    memcpy(&off, t, 4);
    memcpy(&l, t + 4, 4);
    if ((uint64_t)off + l > (uint64_t)(len - QBEXE_TRAILER))
        return 0;
    return prog_load(file + off, (int)l);
}
