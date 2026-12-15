; Interactive check for the DOSWIN window: mode 13h rings with the palette
; rotated at every vertical retrace, until a key is pressed (or 60 s pass).
; Then a line of text input in text mode, echoed back, and a key to exit.
        org 100h
%include "MACROS.INC"
start:
        mov ax, 13h
        int 10h
        mov ax, 0A000h
        mov es, ax
        xor di, di
        xor si, si                      ; y
.y:     xor cx, cx                      ; x
.x:     mov ax, cx
        sub ax, 160
        imul ax                         ; dx:ax = (x-160)^2
        mov bx, ax
        mov ax, si
        sub ax, 100
        imul ax
        add ax, bx                      ; + (y-100)^2, low 16 bits
        shr ax, 6
        or al, 1                        ; never colour 0
        stosb
        inc cx
        cmp cx, 320
        jb .x
        inc si
        cmp si, 200
        jb .y
        ; caption through the BIOS
        mov ah, 2
        xor bh, bh
        mov dx, 1706h
        int 10h
        mov si, m_cap
.c:     lodsb
        or al, al
        jz .c2
        mov ah, 0Eh
        mov bl, 0Fh
        int 10h
        jmp .c
.c2:    mov ax, 40h
        mov fs, ax
        mov ax, [fs:6Ch]
        mov [t0], ax
        xor bp, bp                      ; rotation
.frame: mov dx, 3DAh
.r1:    in al, dx
        test al, 8
        jnz .r1
.r2:    in al, dx
        test al, 8
        jz .r2
        ; colours 1..255 = a rotating rainbow
        mov dx, 3C8h
        mov al, 1
        out dx, al
        inc dx
        mov cx, 255
        mov bx, bp
.p:     inc bx
        mov al, bl
        and al, 3Fh
        out dx, al                      ; red ramp
        mov al, bl
        shr al, 1
        and al, 3Fh
        xor al, 3Fh
        out dx, al                      ; green
        mov al, bl
        shl al, 1
        and al, 3Fh
        out dx, al                      ; blue
        loop .p
        inc bp
        mov ah, 1
        int 16h
        jnz .key
        mov ax, [fs:6Ch]
        sub ax, [t0]
        cmp ax, 1092                    ; 60 s
        jb .frame
        jmp .text
.key:   xor ah, ah
        int 16h
.text:  mov ax, 3
        int 10h
        PRINT m_ask
        mov dx, inbuf
        mov ah, 0Ah
        int 21h
        PRINT m_got
        xor bx, bx
        mov bl, [inbuf+1]
        mov byte [inbuf+2+bx], '$'
        PRINT inbuf+2
        PRINT m_end
        xor ah, ah
        int 16h
        mov ax, 4C00h
        int 21h

t0      dw 0
m_cap   db 'Infinity 95 DOS - press a key', 0
m_ask   db 'Type something and press Enter: $'
m_got   db 13, 10, 'You typed: $'
m_end   db 13, 10, 'Press a key to finish.$'
inbuf   db 60, 0
        times 62 db 0

%include "TEST.INC"
