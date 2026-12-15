; CGA mode 4 (320x200x4, interleaved banks at B800h) drawn directly, with
; palette 1 high intensity selected through INT 10h/0Bh, plus a line of
; text written by the BIOS in graphics mode.
        org 100h
%include "MACROS.INC"
start:
        mov ax, 4
        int 10h
        mov ah, 0Bh
        mov bx, 0101h                   ; palette 1 (cyan/magenta/white)
        int 10h
        mov ah, 0Bh
        mov bx, 0001h                   ; background blue
        int 10h
        mov ax, 0B800h
        mov es, ax
        ; four horizontal bands of colours 0..3, each 50 lines, with a
        ; checker in the last band
        xor dx, dx                      ; y
.y:     mov ax, dx
        mov bl, 50
        div bl
        mov bl, al                      ; colour
        mov al, bl
        mov ah, al
        shl ah, 2
        or al, ah
        mov ah, al
        shl ah, 4
        or al, ah                       ; 4 pixels of that colour
        cmp bl, 3
        jne .fill
        test dl, 4
        jz .fill
        mov al, 0CCh                    ; 3,0,3,0
.fill:  mov di, dx
        shr di, 1
        imul di, di, 80
        test dl, 1
        jz .even
        add di, 2000h
.even:  mov cx, 80
        rep stosb
        inc dx
        cmp dx, 200
        jb .y
        ; text through the BIOS
        mov ah, 2
        xor bh, bh
        mov dx, 0B05h
        int 10h
        mov si, m_text
.t:     lodsb
        or al, al
        jz .t2
        mov ah, 0Eh
        mov bl, 3
        int 10h
        jmp .t
.t2:    DEBUG c_shot
        mov ax, 3
        int 10h
        PRINT m_title
        jmp finish

m_text  db 'CGA mode 4 text', 0
m_title db 'CGA test done', 13, 10, '$'
c_shot  db '!shot C:\INFINITY\LOGS\VMFRAME5.BMP', 0

%include "TEST.INC"
