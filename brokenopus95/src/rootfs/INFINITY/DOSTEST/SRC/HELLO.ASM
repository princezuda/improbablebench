; Text mode: DOS and BIOS output, direct video memory, the whole CP437
; character set, a box in line-drawing characters, DOS version, mouse.
        org 100h
%include "MACROS.INC"
start:
        mov ax, 3
        int 10h
        PRINT m_title
        ; BIOS teletype
        mov si, m_tty
.t:     lodsb
        or al, al
        jz .t2
        mov ah, 0Eh
        mov bx, 7
        int 10h
        jmp .t
.t2:
        ; DOS version: expect 6.22 from 30h, true 3306h
        mov ax, 3000h
        int 21h
        push ax
        PRINT m_ver
        pop ax
        push ax
        xor ah, ah
        call printdec
        mov al, '.'
        call putc
        pop ax
        mov al, ah
        xor ah, ah
        call printdec
        call crlf
        mov ax, 3306h
        int 21h
        PRINT m_true
        mov ax, bx
        call printhex16
        call crlf
        ; mouse driver
        xor ax, ax
        int 33h
        push bx
        push ax
        PRINT m_mouse
        pop ax
        call printhex16
        mov al, ' '
        call putc
        pop ax
        call printdec
        call crlf

        ; direct video memory: box drawn with CP437 double lines
        push es
        mov ax, 0B800h
        mov es, ax
        mov di, (7*80+4)*2
        mov ah, 1Eh
        mov al, 0C9h
        stosw
        mov cx, 70
        mov al, 0CDh
        rep stosw
        mov al, 0BBh
        stosw
        mov di, (8*80+4)*2
        mov al, 0BAh
        stosw
        mov si, m_box
        mov cx, 70
.b:     lodsb
        stosw
        loop .b
        mov al, 0BAh
        stosw
        mov di, (9*80+4)*2
        mov al, 0C8h
        stosw
        mov cx, 70
        mov al, 0CDh
        rep stosw
        mov al, 0BCh
        stosw
        ; all 256 characters, 4 rows of 64, cycling colours
        mov di, (11*80+8)*2
        xor bx, bx
.c:     mov al, bl
        mov ah, bl
        and ah, 0Fh
        or ah, 1
        stosw
        inc bl
        test bl, 63
        jnz .c2
        add di, (80-64)*2
.c2:    or bl, bl
        jnz .c
        ; a blinking attribute
        mov di, (16*80+8)*2
        mov si, m_blink
        mov ah, 0CEh
.k:     lodsb
        or al, al
        jz .k2
        stosw
        jmp .k
.k2:    pop es
        ; cursor to row 18
        mov ah, 2
        xor bh, bh
        mov dx, 1200h
        int 10h
        PRINT m_done
        DEBUG c_text
        DEBUG c_shot
        mov ax, 4C00h
        int 21h

m_title db 'Infinity 95 DOS VM - text mode test', 13, 10, '$'
m_tty   db 'BIOS teletype output works.', 13, 10, 0
m_ver   db 'DOS version: $'
m_true  db 'True version (BX): $'
m_mouse db 'INT 33h reset: $'
m_box   db ' CP437: ', 82h, 'l', 8Ah, 've ', 81h, 'ber ', 0E1h, ' ', 9Ch, '5 ', 0ABh, ' ', 0B0h, 0B1h, 0B2h, 0DBh
        db ' ', 0E0h, 0E1h, 0E2h, 0E3h, ' ', 0F1h, 0F6h, 0FBh, ' ', 03h, 04h, 05h, 06h, ' ', 0C4h, 0C5h, 0B3h
        times 70-($-m_box) db ' '
m_blink db ' blinking red on red-background attribute ', 0
m_done  db 'Done.', 13, 10, '$'
c_text  db '!text', 0
c_shot  db '!shot C:\INFINITY\LOGS\VMFRAME0.BMP', 0

%include "TEST.INC"
