/* MSVCRT.DLL assembly: structured exception handling frames as Visual C++
 * lays them out (_except_handler2/3, local and global unwind), setjmp and
 * longjmp with SEH unwinding, _EH_prolog, the C++ frame handler entry,
 * funclet calls, the stack probe, _ftol, the x87 register-argument math
 * entries (_CI*), the Pentium FDIV helpers and the 64-bit arithmetic helpers
 * whose callers expect the callee to pop the arguments. */

    .text

/* ------------------------------------------------------------------ SEH, VC 2.0-6.0 frames
 * registration node: [0] prev, [4] handler, [8] scope table, [12] try level,
 * [16] saved ebp (the function's ebp points here); [-4] exception pointers,
 * [-8] saved esp. Scope table entries: previous level, filter, handler. */
    .globl __except_handler3
    .globl __except_handler2
__except_handler2:
__except_handler3:
    pushl %ebp
    movl %esp, %ebp
    subl $8, %esp
    pushl %ebx
    pushl %esi
    pushl %edi
    pushl %ebp
    cld
    movl 12(%ebp), %ebx
    movl 8(%ebp), %eax
    testl $6, 4(%eax)
    jnz .Lunwinding
    movl %eax, -8(%ebp)
    movl 16(%ebp), %eax
    movl %eax, -4(%ebp)
    leal -8(%ebp), %eax
    movl %eax, -4(%ebx)
    movl 12(%ebx), %esi
.Ltop:
    cmpl $-1, %esi
    je .Lsearch
    movl 8(%ebx), %edi
    leal (%esi,%esi,2), %ecx
    movl 4(%edi,%ecx,4), %eax
    testl %eax, %eax
    jz .Lnext
    pushl %esi
    pushl %ebp
    leal 16(%ebx), %ebp
    call *%eax
    popl %ebp
    popl %esi
    movl 12(%ebp), %ebx
    testl %eax, %eax
    jz .Lnext
    js .Ldismiss
    /* EXCEPTION_EXECUTE_HANDLER: unwind everything above, then run the
     * __finally blocks nested inside this try, then enter the handler */
    pushl %ebx
    call __global_unwind2
    addl $4, %esp
    leal 16(%ebx), %ebp
    pushl %esi
    pushl %ebx
    call __local_unwind2
    addl $8, %esp
    movl 8(%ebx), %edi
    leal (%esi,%esi,2), %ecx
    movl (%edi,%ecx,4), %eax
    movl %eax, 12(%ebx)
    movl 8(%edi,%ecx,4), %eax
    call *%eax
.Lnext:
    movl 8(%ebx), %edi
    leal (%esi,%esi,2), %ecx
    movl (%edi,%ecx,4), %esi
    jmp .Ltop
.Ldismiss:
    xorl %eax, %eax             /* ExceptionContinueExecution */
    jmp .Lret
.Lsearch:
    movl $1, %eax               /* ExceptionContinueSearch */
    jmp .Lret
.Lunwinding:
    pushl %ebp
    leal 16(%ebx), %ebp
    pushl $-1
    pushl %ebx
    call __local_unwind2
    addl $8, %esp
    popl %ebp
    movl $1, %eax
.Lret:
    popl %ebp
    popl %edi
    popl %esi
    popl %ebx
    movl %ebp, %esp
    popl %ebp
    ret

/* the handler of our own registration while __finally blocks run */
    .globl _crt_unwind_guard
_crt_unwind_guard:
    movl $1, %eax
    ret

/* void _local_unwind2(registration, stop_level) */
    .globl __local_unwind2
__local_unwind2:
    pushl %ebx
    pushl %esi
    pushl %edi
    pushl %ebp
    movl 20(%esp), %ebx
    movl 24(%esp), %edi
    pushl %edi
    pushl %ebx
    pushl $_crt_unwind_guard
    pushl %fs:0
    movl %esp, %fs:0
.Llu_loop:
    movl 12(%ebx), %eax
    cmpl $-1, %eax
    je .Llu_done
    cmpl %edi, %eax
    je .Llu_done
    movl 8(%ebx), %ecx
    leal (%eax,%eax,2), %eax
    leal (%ecx,%eax,4), %esi
    movl (%esi), %edx
    movl %edx, 12(%ebx)
    cmpl $0, 4(%esi)
    jne .Llu_loop
    pushl %ebx
    pushl %edi
    movl 8(%esi), %eax
    leal 16(%ebx), %ebp
    call *%eax
    popl %edi
    popl %ebx
    jmp .Llu_loop
.Llu_done:
    popl %fs:0
    addl $12, %esp
    popl %ebp
    popl %edi
    popl %esi
    popl %ebx
    ret

/* void _global_unwind2(registration): unwind every frame above it */
    .globl __global_unwind2
__global_unwind2:
    pushl %ebp
    movl %esp, %ebp
    pushl %ebx
    pushl %esi
    pushl %edi
    pushl $0
    pushl $0
    pushl $.Lgu_ret
    pushl 8(%ebp)
    call _RtlUnwind@16
.Lgu_ret:
    popl %edi
    popl %esi
    popl %ebx
    popl %ebp
    ret

/* int _abnormal_termination(void): inside a __finally run by an unwind? */
    .globl __abnormal_termination
__abnormal_termination:
    xorl %eax, %eax
    movl %fs:0, %ecx
    cmpl $_crt_unwind_guard, 4(%ecx)
    jne 1f
    movl $1, %eax
1:  ret

/* _EH_prolog: EAX = handler; builds the C++ frame for the caller */
    .globl __EH_prolog
__EH_prolog:
    pushl $-1
    pushl %eax
    movl %fs:0, %eax
    pushl %eax
    movl 12(%esp), %eax
    movl %esp, %fs:0
    movl %ebp, 12(%esp)
    leal 12(%esp), %ebp
    pushl %eax
    ret

/* ------------------------------------------------------------------ setjmp / longjmp
 * jmp_buf: ebp, ebx, edi, esi, esp, eip, registration, try level, cookie,
 * unwind function, unwind data[6] */
    .globl __setjmp
__setjmp:
    movl 4(%esp), %edx
    movl %ebp, 0(%edx)
    movl %ebx, 4(%edx)
    movl %edi, 8(%edx)
    movl %esi, 12(%edx)
    leal 4(%esp), %eax
    movl %eax, 16(%edx)
    movl (%esp), %eax
    movl %eax, 20(%edx)
    movl %fs:0, %eax
    movl %eax, 24(%edx)
    cmpl $-1, %eax
    je 1f
    movl 12(%eax), %eax
    jmp 2f
1:  movl $-1, %eax
2:  movl %eax, 28(%edx)
    movl $0, 32(%edx)
    movl $0, 36(%edx)
    xorl %eax, %eax
    ret

    .globl __setjmp3
__setjmp3:
    movl 4(%esp), %edx
    movl %ebp, 0(%edx)
    movl %ebx, 4(%edx)
    movl %edi, 8(%edx)
    movl %esi, 12(%edx)
    leal 4(%esp), %eax
    movl %eax, 16(%edx)
    movl (%esp), %eax
    movl %eax, 20(%edx)
    movl $0x56433230, 32(%edx)
    movl $0, 36(%edx)
    movl %fs:0, %eax
    movl %eax, 24(%edx)
    cmpl $-1, %eax
    jne 1f
    movl $-1, 28(%edx)
    jmp 9f
1:  movl 8(%esp), %ecx
    testl %ecx, %ecx
    jnz 2f
    movl 12(%eax), %eax
    movl %eax, 28(%edx)
    jmp 9f
2:  movl 12(%esp), %eax
    movl %eax, 36(%edx)
    decl %ecx
    jnz 3f
    movl 24(%edx), %eax
    movl 12(%eax), %eax
    movl %eax, 28(%edx)
    jmp 9f
3:  movl 16(%esp), %eax
    movl %eax, 28(%edx)
    decl %ecx
    pushl %esi
    pushl %edi
    leal 28(%esp), %esi
    leal 40(%edx), %edi
    cmpl $6, %ecx
    jbe 4f
    movl $6, %ecx
4:  cld
    rep movsl
    popl %edi
    popl %esi
9:  xorl %eax, %eax
    ret

    .globl _longjmp
_longjmp:
    movl 4(%esp), %ebx
    movl 24(%ebx), %esi
    cmpl %fs:0, %esi
    je .Llj_same
    movl %esi, %eax
    cmpl $-1, %eax
    jne 1f
    xorl %eax, %eax
1:  pushl $0
    pushl $0
    pushl $.Llj_after
    pushl %eax
    call _RtlUnwind@16
.Llj_after:
    movl 4(%esp), %ebx
    movl 24(%ebx), %esi
.Llj_same:
    cmpl $-1, %esi
    je .Llj_restore
    testl %esi, %esi
    je .Llj_restore
    cmpl $0x56433230, 32(%ebx)
    jne .Llj_old
    movl 36(%ebx), %eax
    testl %eax, %eax
    jz .Llj_old
    pushl %ebx
    call *%eax
    jmp .Llj_restore
.Llj_old:
    movl 4(%esi), %eax
    cmpl $__except_handler3, %eax
    jne .Llj_restore
    pushl 28(%ebx)
    pushl %esi
    call __local_unwind2
    addl $8, %esp
.Llj_restore:
    movl 4(%esp), %ebx
    movl 8(%esp), %eax
    testl %eax, %eax
    jnz 1f
    movl $1, %eax
1:  movl 0(%ebx), %ebp
    movl 8(%ebx), %edi
    movl 12(%ebx), %esi
    movl 20(%ebx), %ecx
    movl 16(%ebx), %esp
    movl 4(%ebx), %ebx
    jmp *%ecx

/* ------------------------------------------------------------------ C++ EH entry */
    .globl ___CxxFrameHandler
    .globl ___CxxFrameHandler2
    .globl ___CxxFrameHandler3
___CxxFrameHandler:
___CxxFrameHandler2:
___CxxFrameHandler3:
    pushl %eax
    pushl 20(%esp)
    pushl 20(%esp)
    pushl 20(%esp)
    pushl 20(%esp)
    call _crt_cxx_frame_handler
    addl $20, %esp
    ret

/* u32 crt_call_funclet(void *fn, u32 ebp) */
    .globl _crt_call_funclet
_crt_call_funclet:
    pushl %ebp
    pushl %ebx
    pushl %esi
    pushl %edi
    movl 20(%esp), %eax
    movl 24(%esp), %ebp
    call *%eax
    popl %edi
    popl %esi
    popl %ebx
    popl %ebp
    ret

/* void crt_jump_to_continuation(void *addr, EHReg *reg) */
    .globl _crt_jump_to_continuation
_crt_jump_to_continuation:
    movl 4(%esp), %eax
    movl 8(%esp), %edx
    movl %edx, %fs:0
    movl -4(%edx), %esp
    leal 12(%edx), %ebp
    jmp *%eax

/* ------------------------------------------------------------------ stack probe */
    .globl __chkstk
    .globl __alloca_probe
__chkstk:
__alloca_probe:
    pushl %ecx
    leal 8(%esp), %ecx
1:  cmpl $0x1000, %eax
    jb 2f
    subl $0x1000, %ecx
    orl $0, (%ecx)
    subl $0x1000, %eax
    jmp 1b
2:  subl %eax, %ecx
    orl $0, (%ecx)
    movl %esp, %eax
    movl %ecx, %esp
    movl (%eax), %ecx
    movl 4(%eax), %eax
    jmp *%eax

/* _chkesp: the debug-build check that ESP survived a call (ZF set = fine) */
    .globl __chkesp
__chkesp:
    jne 1f
    ret
1:  pushal
    pushl $.Lesp_msg
    call _OutputDebugStringA@4
    popal
    ret

/* ------------------------------------------------------------------ floating point */
/* _ftol: ST(0) -> EDX:EAX, truncating, popping ST(0) */
    .globl __ftol
    .globl __ftol2
    .globl __ftol2_sse
__ftol:
__ftol2:
__ftol2_sse:
    pushl %ebp
    movl %esp, %ebp
    subl $12, %esp
    fnstcw -2(%ebp)
    movw -2(%ebp), %ax
    orw $0x0C00, %ax
    movw %ax, -4(%ebp)
    fldcw -4(%ebp)
    fistpll -12(%ebp)
    fldcw -2(%ebp)
    movl -12(%ebp), %eax
    movl -8(%ebp), %edx
    leave
    ret

/* one-argument _CI functions: x in ST(0), result in ST(0) */
#define CI1(name, fn) \
    .globl name; \
name: \
    subl $8, %esp; \
    fstpl (%esp); \
    call fn; \
    addl $8, %esp; \
    ret

/* two-argument ones: x in ST(1), y in ST(0) */
#define CI2(name, fn) \
    .globl name; \
name: \
    subl $16, %esp; \
    fstpl 8(%esp); \
    fstpl (%esp); \
    call fn; \
    addl $16, %esp; \
    ret

CI1(__CIsin, _sin)
CI1(__CIcos, _cos)
CI1(__CItan, _tan)
CI1(__CIasin, _asin)
CI1(__CIacos, _acos)
CI1(__CIatan, _atan)
CI1(__CIsinh, _sinh)
CI1(__CIcosh, _cosh)
CI1(__CItanh, _tanh)
CI1(__CIexp, _exp)
CI1(__CIlog, _log)
CI1(__CIlog10, _log10)
CI1(__CIsqrt, _sqrt)
CI2(__CIatan2, _atan2)
CI2(__CIpow, _pow)
CI2(__CIfmod, _fmod)

/* Pentium FDIV workarounds: the chip here divides correctly, so divide */
    .globl __adj_fdiv_m32
__adj_fdiv_m32:
    fdivs 4(%esp)
    ret $4
    .globl __adj_fdiv_m64
__adj_fdiv_m64:
    fdivl 4(%esp)
    ret $8
    .globl __adj_fdiv_m16i
__adj_fdiv_m16i:
    fidivs 4(%esp)
    ret $4
    .globl __adj_fdiv_m32i
__adj_fdiv_m32i:
    fidivl 4(%esp)
    ret $4
    .globl __adj_fdivr_m32
__adj_fdivr_m32:
    fdivrs 4(%esp)
    ret $4
    .globl __adj_fdivr_m64
__adj_fdivr_m64:
    fdivrl 4(%esp)
    ret $8
    .globl __adj_fdivr_m16i
__adj_fdivr_m16i:
    fidivrs 4(%esp)
    ret $4
    .globl __adj_fdivr_m32i
__adj_fdivr_m32i:
    fidivrl 4(%esp)
    ret $4
    .globl __adj_fdiv_r
    .globl __safe_fdiv
__adj_fdiv_r:
__safe_fdiv:
    fdivrp %st, %st(1)
    ret
    .globl __adj_fdivr_r
    .globl __safe_fdivr
__adj_fdivr_r:
__safe_fdivr:
    fdivp %st, %st(1)
    ret
    .globl __adj_fpatan
__adj_fpatan:
    fpatan
    ret
    .globl __adj_fptan
__adj_fptan:
    fptan
    ret
    .globl __adj_fprem
    .globl __safe_fprem
__adj_fprem:
__safe_fprem:
1:  fprem
    fnstsw %ax
    testw $0x400, %ax
    jnz 1b
    ret
    .globl __adj_fprem1
    .globl __safe_fprem1
__adj_fprem1:
__safe_fprem1:
1:  fprem1
    fnstsw %ax
    testw $0x400, %ax
    jnz 1b
    ret

/* ------------------------------------------------------------------ 64-bit helpers
 * operands on the stack (low word first), result in EDX:EAX, callee pops */
#define I64OP(name, fn) \
    .globl name; \
name: \
    pushl 16(%esp); \
    pushl 16(%esp); \
    pushl 16(%esp); \
    pushl 16(%esp); \
    call fn; \
    addl $16, %esp; \
    ret $16

I64OP(_crt_alldiv, _crt_i64_div)
I64OP(_crt_allrem, _crt_i64_rem)
I64OP(_crt_allmul, _crt_i64_mul)
I64OP(_crt_aulldiv, _crt_u64_div)
I64OP(_crt_aullrem, _crt_u64_rem)

/* quotient in EDX:EAX, remainder in EBX:ECX */
    .globl _crt_alldvrm
_crt_alldvrm:
    pushl 16(%esp)
    pushl 16(%esp)
    pushl 16(%esp)
    pushl 16(%esp)
    call _crt_i64_rem
    movl %eax, %ecx
    movl %edx, %ebx
    pushl %ebx
    pushl %ecx
    pushl 40(%esp)
    pushl 40(%esp)
    pushl 40(%esp)
    pushl 40(%esp)
    call _crt_i64_div
    addl $16, %esp
    popl %ecx
    popl %ebx
    addl $16, %esp
    ret $16

    .globl _crt_aulldvrm
_crt_aulldvrm:
    pushl 16(%esp)
    pushl 16(%esp)
    pushl 16(%esp)
    pushl 16(%esp)
    call _crt_u64_rem
    movl %eax, %ecx
    movl %edx, %ebx
    pushl %ebx
    pushl %ecx
    pushl 40(%esp)
    pushl 40(%esp)
    pushl 40(%esp)
    pushl 40(%esp)
    call _crt_u64_div
    addl $16, %esp
    popl %ecx
    popl %ebx
    addl $16, %esp
    ret $16

/* shifts: value in EDX:EAX, count in CL */
    .globl _crt_allshl
_crt_allshl:
    cmpb $64, %cl
    jae 2f
    cmpb $32, %cl
    jae 1f
    shldl %cl, %eax, %edx
    shll %cl, %eax
    ret
1:  movl %eax, %edx
    xorl %eax, %eax
    andb $31, %cl
    shll %cl, %edx
    ret
2:  xorl %eax, %eax
    xorl %edx, %edx
    ret

    .globl _crt_allshr
_crt_allshr:
    cmpb $64, %cl
    jae 2f
    cmpb $32, %cl
    jae 1f
    shrdl %cl, %edx, %eax
    sarl %cl, %edx
    ret
1:  movl %edx, %eax
    sarl $31, %edx
    andb $31, %cl
    sarl %cl, %eax
    ret
2:  sarl $31, %edx
    movl %edx, %eax
    ret

    .globl _crt_aullshr
_crt_aullshr:
    cmpb $64, %cl
    jae 2f
    cmpb $32, %cl
    jae 1f
    shrdl %cl, %edx, %eax
    shrl %cl, %edx
    ret
1:  movl %edx, %eax
    xorl %edx, %edx
    andb $31, %cl
    shrl %cl, %eax
    ret
2:  xorl %eax, %eax
    xorl %edx, %edx
    ret

    .section .rdata,"dr"
.Lesp_msg:
    .asciz "Run-Time Check: the value of ESP was not properly saved across a function call"
