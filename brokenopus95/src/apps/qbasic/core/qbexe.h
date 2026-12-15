/* Standalone executables: runtime stub + bytecode image + trailer. */
#ifndef QBEXE_H
#define QBEXE_H
#include "qb.h"

/* trailer: [u32 image offset][u32 image length][8 bytes QB_EXE_MAGIC] */
#define QBEXE_TRAILER 16
int qbexe_build(const uint8_t *stub, int stublen, Prog *p, uint8_t **out, int *outlen);
Prog *qbexe_extract(const uint8_t *file, int len);
#endif
