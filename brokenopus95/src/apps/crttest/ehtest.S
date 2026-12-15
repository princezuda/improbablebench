/* Hand-built Visual C++ style frames for the C runtime test:
 *   seh_av()        __try { *(int*)0 = 0; } __except(1) { return 42; }  -> 42
 *   seh_finally()   __try { __try { fault } __finally { note } } __except(1) -> 43
 *   cxx_throw()     C++ frame: object with a destructor, try { thrower() }
 *                   catch (int e) -> returns e; thrower's own local is destroyed
 *   cxx_catchall()  C++ frame: try { *(int*)0 = 0; } catch (...) -> 44
 * The frame layouts, scope tables and FuncInfo/ThrowInfo records follow what
 * the Visual C++ compiler of the era emits. */

    .text

/* ------------------------------------------------------------------ SEH */
    .globl _seh_av
_seh_av:
    pushl %ebp
    movl %esp, %ebp
    pushl $-1
    pushl $seh_av_scope
    pushl __imp___except_handler3
    pushl %fs:0
    movl %esp, %fs:0
    subl $8, %esp
    pushl %ebx
    pushl %esi
    pushl %edi
    movl %esp, -0x18(%ebp)
    movl $0, -4(%ebp)           /* enter __try, level 0 */
    xorl %eax, %eax
    movl %eax, (%eax)           /* access violation */
    movl $-1, -4(%ebp)
    xorl %eax, %eax
    jmp 2f
seh_av_filter:
    movl -0x14(%ebp), %eax      /* exception pointers */
    movl (%eax), %eax           /* record */
    cmpl $0xC0000005, (%eax)
    jne 1f
    movl $1, %eax               /* EXCEPTION_EXECUTE_HANDLER */
    ret
1:  xorl %eax, %eax
    ret
seh_av_handler:
    movl -0x18(%ebp), %esp
    movl $-1, -4(%ebp)
    movl $42, %eax
2:  movl -0x10(%ebp), %ecx
    movl %ecx, %fs:0
    popl %edi
    popl %esi
    popl %ebx
    movl %ebp, %esp
    popl %ebp
    ret

    .globl _seh_finally
_seh_finally:
    pushl %ebp
    movl %esp, %ebp
    pushl $-1
    pushl $seh_fin_scope
    pushl __imp___except_handler3
    pushl %fs:0
    movl %esp, %fs:0
    subl $8, %esp
    pushl %ebx
    pushl %esi
    pushl %edi
    movl %esp, -0x18(%ebp)
    movl $0, -4(%ebp)           /* outer __try (level 0) */
    movl $1, -4(%ebp)           /* inner __try (level 1) */
    xorl %eax, %eax
    movl %eax, (%eax)
    movl $0, -4(%ebp)
    call seh_fin_block          /* normal path runs the finally */
    movl $-1, -4(%ebp)
    xorl %eax, %eax
    jmp 2f
seh_fin_block:
    incl _g_finally_runs
    call *__imp___abnormal_termination
    movl %eax, _g_finally_abnormal
    ret
seh_fin_filter:
    movl $1, %eax
    ret
seh_fin_handler:
    movl -0x18(%ebp), %esp
    movl $-1, -4(%ebp)
    movl $43, %eax
2:  movl -0x10(%ebp), %ecx
    movl %ecx, %fs:0
    popl %edi
    popl %esi
    popl %ebx
    movl %ebp, %esp
    popl %ebp
    ret

/* ------------------------------------------------------------------ C++ EH */
/* thrower(): has a local with a destructor (state 0), throws int 7 */
thrower:
    pushl %ebp
    movl %esp, %ebp
    pushl $-1
    pushl $thrower_eh
    pushl %fs:0
    movl %esp, %fs:0
    subl $12, %esp
    pushl %ebx
    pushl %esi
    pushl %edi
    movl %esp, -0x10(%ebp)
    movl $0, -4(%ebp)           /* local constructed */
    movl $7, -0x14(%ebp)        /* the exception object */
    pushl $ti_int
    leal -0x14(%ebp), %eax
    pushl %eax
    call *__imp___CxxThrowException@8
    /* not reached */
    int3
thrower_dtor:
    incl _g_inner_dtor
    ret
thrower_eh:
    movl $thrower_fi, %eax
    jmp *__imp____CxxFrameHandler

/* int cxx_throw(void) */
    .globl _cxx_throw
_cxx_throw:
    pushl %ebp
    movl %esp, %ebp
    pushl $-1
    pushl $cxx_throw_eh
    pushl %fs:0
    movl %esp, %fs:0
    subl $16, %esp
    pushl %ebx
    pushl %esi
    pushl %edi
    movl %esp, -0x10(%ebp)
    movl $-1, -0x18(%ebp)       /* result */
    movl $0, -4(%ebp)           /* outer local constructed: state 0 */
    movl $1, -4(%ebp)           /* try: state 1 */
    call thrower
    movl $0, -4(%ebp)
cxx_throw_after:
    /* normal destruction of the local */
    movl $-1, -4(%ebp)
    call cxx_throw_dtor
    movl -0x18(%ebp), %eax
    movl -0x0C(%ebp), %ecx
    movl %ecx, %fs:0
    popl %edi
    popl %esi
    popl %ebx
    movl %ebp, %esp
    popl %ebp
    ret
cxx_throw_dtor:
    incl _g_outer_dtor
    ret
cxx_throw_catch:
    /* catch (int e): e was copied to ebp-0x14 */
    movl -0x14(%ebp), %eax
    movl %eax, -0x18(%ebp)
    movl $cxx_throw_after, %eax
    ret
cxx_throw_eh:
    movl $cxx_throw_fi, %eax
    jmp *__imp____CxxFrameHandler

/* int cxx_catchall(void): catch (...) of a hardware fault */
    .globl _cxx_catchall
_cxx_catchall:
    pushl %ebp
    movl %esp, %ebp
    pushl $-1
    pushl $cxx_all_eh
    pushl %fs:0
    movl %esp, %fs:0
    subl $8, %esp
    pushl %ebx
    pushl %esi
    pushl %edi
    movl %esp, -0x10(%ebp)
    movl $0, -0x14(%ebp)
    movl $0, -4(%ebp)           /* try: state 0 */
    xorl %eax, %eax
    movl %eax, (%eax)
    movl $-1, -4(%ebp)
cxx_all_after:
    movl $-1, -4(%ebp)
    movl -0x14(%ebp), %eax
    movl -0x0C(%ebp), %ecx
    movl %ecx, %fs:0
    popl %edi
    popl %esi
    popl %ebx
    movl %ebp, %esp
    popl %ebp
    ret
cxx_all_catch:
    movl $44, -0x14(%ebp)
    movl $cxx_all_after, %eax
    ret
cxx_all_eh:
    movl $cxx_all_fi, %eax
    jmp *__imp____CxxFrameHandler

    .data
    .globl _g_finally_runs
    .globl _g_finally_abnormal
    .globl _g_inner_dtor
    .globl _g_outer_dtor
_g_finally_runs: .long 0
_g_finally_abnormal: .long 0
_g_inner_dtor: .long 0
_g_outer_dtor: .long 0

    .section .rdata,"dr"
    .balign 4
seh_av_scope:
    .long -1, seh_av_filter, seh_av_handler
seh_fin_scope:
    .long -1, seh_fin_filter, seh_fin_handler     /* level 0: __except */
    .long 0, 0, seh_fin_block                     /* level 1: __finally */

/* type descriptor for int: vftable, spare, ".H" */
td_int:
    .long 0, 0
    .asciz ".H"
    .balign 4
ct_int:
    .long 1, td_int, 0, -1, 0, 4, 0
cta_int:
    .long 1, ct_int
ti_int:
    .long 0, 0, 0, cta_int

/* thrower: one unwind entry (state 0 -> -1, run destructor), no try blocks */
thrower_unwind:
    .long -1, thrower_dtor
thrower_fi:
    .long 0x19930520, 1, thrower_unwind, 0, 0, 0, 0

/* cxx_throw: state 0 local (dtor), state 1 inside try, state 2 inside catch */
cxx_throw_unwind:
    .long -1, cxx_throw_dtor
    .long 0, 0
    .long 0, 0
cxx_throw_handlers:
    .long 0, td_int, -0x14, cxx_throw_catch
cxx_throw_try:
    .long 1, 1, 2, 1, cxx_throw_handlers
cxx_throw_fi:
    .long 0x19930520, 3, cxx_throw_unwind, 1, cxx_throw_try, 0, 0

cxx_all_unwind:
    .long -1, 0
    .long -1, 0
cxx_all_handlers:
    .long 0, 0, 0, cxx_all_catch
cxx_all_try:
    .long 0, 0, 1, 1, cxx_all_handlers
cxx_all_fi:
    .long 0x19930520, 2, cxx_all_unwind, 1, cxx_all_try, 0, 0
