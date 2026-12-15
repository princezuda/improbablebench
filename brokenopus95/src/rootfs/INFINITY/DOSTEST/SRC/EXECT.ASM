; EXEC: run CHILD.COM and CHILDX.EXE with a command tail, collect their
; return codes with 4Dh, then load CHILD.COM as an overlay (4B03h).
        org 100h
%include "MACROS.INC"
start:
        mov sp, stack_top
        mov ah, 4Ah                     ; shrink to what we use
        mov bx, (stack_top - $$ + 100h + 15) / 16
        int 21h
        mov dx, n_shrink
        call report
        PRINT m_title

        mov dx, p_child
        call run
        mov dx, n_exec
        call report
        cmp word [code], 42
        je .c1
        stc
.c1:    mov dx, n_code
        call report

        mov dx, p_childx
        call run
        mov dx, n_exece
        call report
        cmp word [code], 43
        je .c2
        stc
.c2:    mov dx, n_codee
        call report

        ; overlay load of CHILD.COM into a block we allocate
        mov ah, 48h
        mov bx, 100h
        int 21h
        jc .ovf
        mov [ovl], ax
        mov [ovl+2], ax                 ; relocation factor (unused for .COM)
        push ds
        pop es
        mov bx, ovl
        mov dx, p_child
        mov ax, 4B03h
        int 21h
        push cs
        pop ds
        jc .ovf
        mov es, [ovl]
        cmp byte [es:0], 0BCh           ; first opcode of CHILD.COM: mov sp,imm16
        je .ovf
        stc
.ovf:   mov dx, n_ovl
        call report
        jmp finish

; ds:dx -> program; returns CF and code in [code]
run:
        mov word [code], 0FFFFh
        mov word [pb], 0
        mov word [pb+2], tail
        mov [pb+4], cs
        mov word [pb+6], 5Ch
        mov [pb+8], cs
        mov word [pb+10], 6Ch
        mov [pb+12], cs
        push ds
        pop es
        mov bx, pb
        mov [save_sp], sp
        mov ax, 4B00h
        int 21h
        mov bx, cs                      ; registers are not preserved
        mov ds, bx
        mov es, bx
        cli
        mov ss, bx
        mov sp, [save_sp]
        sti
        jc .f
        mov ah, 4Dh
        int 21h
        mov [code], ax
        PRINT m_ret
        mov ax, [code]
        call printhex16
        call crlf
        clc
        ret
.f:     PRINT m_err
        call printdec
        call crlf
        stc
        ret

m_title db 'EXEC test', 13, 10, '$'
m_ret   db 'child returned (AH=type, AL=code): $'
m_err   db 'EXEC failed, error $'
n_shrink db 'shrink memory$'
n_exec  db 'exec CHILD.COM$'
n_code  db 'return code 42$'
n_exece db 'exec CHILDX.EXE$'
n_codee db 'return code 43$'
n_ovl   db 'overlay load$'
p_child db 'CHILD.COM', 0
p_childx db 'CHILDX.EXE', 0
tail    db 12, ' hello world', 13
code    dw 0
save_sp dw 0
pb      times 14 db 0
ovl     dw 0, 0

%include "TEST.INC"
        align 16
        times 512 db 0
stack_top:
