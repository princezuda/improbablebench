#ifndef INF_V86_H
#define INF_V86_H
#include "kernel.h"

struct vm;
void v86_exception(struct regs *r);
void v86_before_return(struct regs *r);
void v86_enter_kernel(void);
void v86_timer_tick(void);
void v86_thread_exit(struct thread *t);
void v86_init(void);

#endif
