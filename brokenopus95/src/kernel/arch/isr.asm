; Interrupt / exception / syscall entry stubs and context switching.
bits 32
section .text

extern isr_dispatch
global isr_stub_table
global isr_return
global context_switch
global ret_from_fork

%macro ISR_NOERR 1
isr%1:
    push 0
    push %1
    jmp isr_common
%endmacro
%macro ISR_ERR 1
isr%1:
    push %1
    jmp isr_common
%endmacro

%assign i 0
%rep 256
%if i = 8 || i = 10 || i = 11 || i = 12 || i = 13 || i = 14 || i = 17 || i = 21 || i = 29 || i = 30
    ISR_ERR i
%else
    ISR_NOERR i
%endif
%assign i i+1
%endrep

isr_common:
    pusha
    push ds
    push es
    push fs
    push gs
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    cld
    push esp
    call isr_dispatch
    add esp, 4
isr_return:
    pop gs
    pop fs
    pop es
    pop ds
    popa
    add esp, 8
    iret

; void context_switch(u32 *old_esp, u32 new_esp)
context_switch:
    mov eax, [esp + 4]
    mov edx, [esp + 8]
    push ebp
    push ebx
    push esi
    push edi
    mov [eax], esp
    mov esp, edx
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

; first switch into a new user/v86 thread lands here with ESP -> struct regs
ret_from_fork:
    jmp isr_return

section .data
align 4
isr_stub_table:
%assign i 0
%rep 256
    dd isr%+i
%assign i i+1
%endrep
section .note.GNU-stack noalloc noexec nowrite progbits
