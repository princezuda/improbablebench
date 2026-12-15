; A program-installed INT 9 handler (like a game's) reading port 60h and
; acknowledging the PIC itself, fed with scancodes injected by the test
; harness. Afterwards the BIOS handler is back and INT 16h must see a key.
        org 100h
%include "MACROS.INC"
start:
        PRINT m_title
        mov ax, 3509h
        int 21h
        mov [old9], bx
        mov [old9+2], es
        mov ax, 2509h
        mov dx, int9
        int 21h
        DEBUG c_keys
        ; wait up to 2 s for all eight bytes
        mov ax, 40h
        mov es, ax
        mov bx, [es:6Ch]
.w:     cmp word [count], 8
        jae .got
        sti
        hlt
        mov ax, [es:6Ch]
        sub ax, bx
        cmp ax, 36
        jb .w
.got:   push ds
        lds dx, [old9]
        mov ax, 2509h
        int 21h
        pop ds
        PRINT m_got
        xor si, si
.p:     cmp si, [count]
        jae .p2
        mov al, [codes + si]
        call printhex8
        mov al, ' '
        call putc
        inc si
        jmp .p
.p2:    call crlf
        mov si, codes
        mov di, expect
        push ds
        pop es
        mov cx, 8
        repe cmpsb
        je .ok
        stc
.ok:    mov dx, n_codes
        call report
        ; through the BIOS again: 'h' make and break, then INT 16h
        DEBUG c_keys2
        mov ah, 0
        int 16h
        mov [key], ax
        PRINT m_key
        mov ax, [key]
        call printhex16
        call crlf
        cmp word [key], 2368h
        je .ok2
        stc
.ok2:   mov dx, n_bios
        call report
        jmp finish

int9:   push ax
        push bx
        in al, 60h
        mov bx, [cs:count]
        cmp bx, 32
        jae .full
        mov [cs:codes + bx], al
        inc word [cs:count]
.full:  in al, 61h                      ; XT-style acknowledge
        or al, 80h
        out 61h, al
        and al, 7Fh
        out 61h, al
        mov al, 20h
        out 20h, al
        pop bx
        pop ax
        iret

old9    dd 0
count   dw 0
key     dw 0
codes   times 32 db 0
expect  db 1Eh, 9Eh, 30h, 0B0h, 0E0h, 48h, 0E0h, 0C8h
m_title db 'INT 9 replacement test', 13, 10, '$'
m_got   db 'scancodes received: $'
m_key   db 'INT 16h key: $'
n_codes db 'scancodes through own INT 9$'
n_bios  db 'BIOS keyboard after restore$'
c_keys  db '!keys 1E 9E 30 B0 E0 48 E0 C8', 0
c_keys2 db '!keys 23 A3', 0

%include "TEST.INC"
