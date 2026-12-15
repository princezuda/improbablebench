; Fault-safe copies between kernel and user memory. A page fault on one of
; the marked instructions is redirected to its fixup label by the page fault
; handler, so a bad pointer passed to a system call returns an error instead
; of crashing the kernel.
bits 32
section .text
global copy_user_asm
global strncpy_user_asm

; int copy_user_asm(void *dst, const void *src, u32 n)  -> 0 or -1
copy_user_asm:
    push esi
    push edi
    mov edi, [esp + 12]
    mov esi, [esp + 16]
    mov ecx, [esp + 20]
    cld
.copy:
    rep movsb
    xor eax, eax
.out:
    pop edi
    pop esi
    ret
.fix:
    mov eax, -1
    jmp .out

; int strncpy_user_asm(char *dst, const char *src, u32 n) -> length or -1
strncpy_user_asm:
    push esi
    push edi
    mov edi, [esp + 12]
    mov esi, [esp + 16]
    mov ecx, [esp + 20]
    xor edx, edx
.loop:
    test ecx, ecx
    jz .full
.ld:
    mov al, [esi]
    mov [edi], al
    test al, al
    jz .done
    inc esi
    inc edi
    inc edx
    dec ecx
    jmp .loop
.full:
    dec edi
    mov byte [edi], 0
    dec edx
.done:
    mov eax, edx
.out2:
    pop edi
    pop esi
    ret
.fix2:
    mov eax, -1
    jmp .out2

section .fixup
    dd copy_user_asm.copy, copy_user_asm.fix
    dd strncpy_user_asm.ld, strncpy_user_asm.fix2

section .note.GNU-stack noalloc noexec nowrite progbits
