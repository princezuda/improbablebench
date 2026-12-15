/* VM internals shared by vm.c and the runtime library files. */
#ifndef VMINT_H
#define VMINT_H
#include "qb.h"

int to_int16(VM *vm, double x, int32_t *out);
int to_int32(VM *vm, double x, int32_t *out);
void conv_val(VM *vm, Val *v, int t);
void load_val(Val *v, const uint8_t *a, int t, int rx);
void store_val(VM *vm, uint8_t *a, int t, int rx, Val *v);
uint8_t *slot_addr(VM *vm, int where, int off);
QArray *arr_new(VM *vm, int t, int rx, int nd, const int32_t *lb, const int32_t *ub, int dyn);
void arr_clear(QArray *a);
void arr_free(QArray *a);
void vm_frame_cleanup(VM *vm, int proc);
Val *vm_push(VM *vm);
void vm_push_int(VM *vm, int t, int32_t v);
void vm_push_num(VM *vm, int t, double v);
void vm_push_str(VM *vm, QStr *s);
int vm_binop(int op, Val *a, Val *b, Val *r);
int vm_unop(int op, Val *a, Val *r);

/* output hook: the host may observe everything printed to the screen */
extern void (*qb_echo)(const char *s, int n);

/* runtime helpers across files */
int arg_int(VM *vm, Val *v, int32_t *out);
int arg_long(VM *vm, Val *v, int32_t *out);
double arg_num(VM *vm, Val *v);
int has(Val *v);
void file_close(VM *vm, int n);
int file_read_byte(VM *vm, QFile *f);
void file_write(VM *vm, QFile *f, const char *s, int n);
uint8_t *mem_ptr(VM *vm, uint32_t linear, int write);
int mem_peek(VM *vm, uint32_t linear);
void mem_poke(VM *vm, uint32_t linear, int v);
int port_in(VM *vm, int port);
void port_out(VM *vm, int port, int v);
int read_key(VM *vm);
void rt_restart(VM *vm, int pc);

#endif
