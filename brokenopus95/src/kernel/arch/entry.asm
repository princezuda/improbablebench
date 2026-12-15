; Infinity 95 kernel entry.
; Entered from INFLDR in 32-bit protected mode, paging off, at physical
; 0x100000, with EAX = 'I95B' and EBX = physical address of the boot info.
; Builds bootstrap page tables (identity + higher half for the first 16 MB),
; loads CR3, sets CR0.PG and jumps to the higher-half kmain.
bits 32

KERNEL_VBASE equ 0xC0000000

section .text.entry
global _start
extern kmain
extern _bss_start, _bss_end

_start:
    cli
    mov esi, eax
    mov edi, ebx

    ; zero .bss (physical addresses)
    mov eax, edi
    push edi
    mov edi, _bss_start - KERNEL_VBASE
    mov ecx, _bss_end - KERNEL_VBASE
    sub ecx, edi
    shr ecx, 2
    xor eax, eax
    rep stosd
    pop edi

    ; four page tables mapping 0..16 MB
    mov ebx, boot_pt - KERNEL_VBASE
    xor ecx, ecx
.fill:
    mov eax, ecx
    shl eax, 12
    or eax, 3                           ; present | writable
    mov [ebx + ecx * 4], eax
    inc ecx
    cmp ecx, 4096
    jb .fill

    mov edx, boot_pd - KERNEL_VBASE
    xor ecx, ecx
.pde:
    mov eax, ecx
    shl eax, 12
    add eax, boot_pt - KERNEL_VBASE
    or eax, 3
    mov [edx + ecx * 4], eax            ; identity 0..16 MB
    mov [edx + 768 * 4 + ecx * 4], eax  ; 0xC0000000..
    inc ecx
    cmp ecx, 4
    jb .pde

    mov cr3, edx
    mov eax, cr0
    or eax, 0x80010000                  ; PG | WP
    mov cr0, eax
    lea eax, [.higher]
    jmp eax
.higher:
    mov esp, boot_stack_top
    xor ebp, ebp
    push edi
    push esi
    call kmain
.hang:
    cli
    hlt
    jmp .hang

section .bss
align 4096
global boot_pd
boot_pd:    resb 4096
boot_pt:    resb 4096 * 4
global boot_stack_bottom, boot_stack_top
boot_stack_bottom:
    resb 16384
boot_stack_top:
section .note.GNU-stack noalloc noexec nowrite progbits
