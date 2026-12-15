/*
 * 16 <-> 32-bit transitions for the Win16 host.
 *
 * Entry from 16-bit code (a built-in API or a 16-bit thunk of a 32-bit
 * procedure): the stub in the 16-bit stub segment does
 *        push dword <id>            (66 68 id32)
 *        jmp far 001B:w16_entry32   (66 EA ofs32 1B 00)
 * so we arrive in flat 32-bit code with the caller's 16-bit SS still loaded
 * (stack operations use SP). The registers are saved on the 16-bit stack,
 * which becomes struct frame16, and we switch to the flat stack whose top is
 * in TEB[0xF40] (TEB_W16_FLATSTACK). w16_dispatch(frame, ss) returns the SP
 * to resume at: it has already moved the saved block and the return address
 * up over the arguments the callee pops (Pascal convention).
 *
 * Calls into 16-bit code: w16_call16_asm(frame) where frame = { u32 sp; u16 ss }
 * points at a 16-bit stack prepared by call16() in dispatch.c:
 *        es, ds (dwords), edi esi ebp esp ebx edx ecx eax (popad), target ip:cs,
 *        return ip:cs (the ret stub), arguments
 * The callee returns to the ret stub, which jumps far to w16_ret32.
 */
    .intel_syntax noprefix
    .text

    .globl _w16_entry32
_w16_entry32:
    pushfd
    pushad
    push ds
    push es
    push fs
    push gs
    mov ax, 0x23
    mov ds, ax
    mov es, ax
    mov ax, 0x3B
    mov fs, ax
    xor eax, eax
    mov gs, ax
    cld
    movzx esi, sp                   /* frame offset in SS */
    mov cx, ss
    movzx edi, cx                   /* edi = 16-bit SS (callee-saved across the C call) */
    movzx ecx, cx
    shr ecx, 3
    add esi, [_w16_selbase + ecx*4] /* linear address of the frame */
    mov ebx, fs:[0xF40]
    mov ax, 0x23
    mov ss, ax
    mov esp, ebx
    push edi
    push esi
    call _w16_dispatch
    add esp, 8
    mov ss, di
    movzx esp, ax
    pop gs
    pop fs
    pop es
    pop ds
    popad
    popfd
    .byte 0x66, 0xCB                /* o16 retf: back to the 16-bit caller */

/* u32 w16_call16_asm(void *frame) -> DX:AX of the 16-bit routine */
    .globl _w16_call16_asm
_w16_call16_asm:
    push ebp
    push ebx
    push esi
    push edi
    push dword ptr fs:[0xF40]
    mov fs:[0xF40], esp             /* flat stack for exceptions and re-entry */
    mov esi, [esp + 24]
    xor eax, eax
    mov gs, ax
    lss esp, [esi]
    mov fs, ax
    pop es
    pop ds
    popad
    .byte 0x66, 0xCB                /* o16 retf into the 16-bit routine */

    .globl _w16_ret32
_w16_ret32:
    mov cx, 0x3B
    mov fs, cx
    mov cx, 0x23
    mov ds, cx
    mov es, cx
    movzx ecx, sp
    mov bx, 0x23
    mov ss, bx
    mov esp, fs:[0xF40]
    pop dword ptr fs:[0xF40]
    mov [_w16_ret_sp], cx
    movzx eax, ax
    shl edx, 16
    or eax, edx
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

/*
 * 32-bit callable thunks for 16-bit procedures. Each thunk is
 *        mov eax, <index>           (B8 idx32)
 *        jmp w16_cbN                (E9 rel32)
 * where N is the byte count of its stdcall arguments.
 * w16_callback32(index, args) is in msg.c.
 */
    .globl _w16_cb8, _w16_cb12, _w16_cb16, _w16_cb20
_w16_cb8:
    push ebp
    mov ebp, esp
    lea edx, [ebp + 8]
    push edx
    push eax
    call _w16_callback32
    leave
    ret 8
_w16_cb12:
    push ebp
    mov ebp, esp
    lea edx, [ebp + 8]
    push edx
    push eax
    call _w16_callback32
    leave
    ret 12
_w16_cb16:
    push ebp
    mov ebp, esp
    lea edx, [ebp + 8]
    push edx
    push eax
    call _w16_callback32
    leave
    ret 16
_w16_cb20:
    push ebp
    mov ebp, esp
    lea edx, [ebp + 8]
    push edx
    push eax
    call _w16_callback32
    leave
    ret 20

    .globl _w16_fpu_sw
_w16_fpu_sw:
    xor eax, eax
    fnstsw ax
    ret
