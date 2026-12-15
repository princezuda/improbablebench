.code32
.altmacro
.macro trap n
isr\n:
.if !(\n==8 || \n==10 || \n==11 || \n==12 || \n==13 || \n==14 || \n==17 || \n==21 || \n==29 || \n==30)
 pushl $0
.endif
 pushl $\n
 jmp dispatch
.endm
.set n,0
.rept 256
trap %n
.set n,n+1
.endr
dispatch:
 cld
 pushal
 push %ds
 push %es
 push %fs
 push %gs
 mov $16,%ax
 mov %ax,%ds
 mov %ax,%es
 mov %ax,%fs
 mov %ax,%gs
 push %esp
 call interrupt
 mov %eax,%esp
 pop %gs
 pop %fs
 pop %es
 pop %ds
 popal
 add $8,%esp
 iret
.macro vector n
 .long isr\n
.endm
.section .rodata
.global vectors
vectors:
.set n,0
.rept 256
vector %n
.set n,n+1
.endr
