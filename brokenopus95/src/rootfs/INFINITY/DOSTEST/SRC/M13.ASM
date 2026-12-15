; Mode 13h: 320x200x256 drawn straight into A000h, a palette ramp set
; through the DAC ports, a pixel read back through INT 10h/0Dh.
        org 100h
%include "MACROS.INC"
start:
        mov ax, 13h
        int 10h
        mov ax, 0A000h
        mov es, ax
        ; 16x16 swatches of the default palette, 20x12 pixels each
        xor di, di
        xor dx, dx                      ; y
.row:   mov ax, dx
        mov bl, 12
        div bl                          ; al = swatch row
        mov bh, al
        shl bh, 4
        xor cx, cx                      ; x
.col:   mov ax, cx
        mov bl, 20
        div bl
        add al, bh
        cmp dx, 192
        jb .put
        mov al, cl                      ; the bottom 8 lines: a 0..255 ramp
.put:   stosb
        inc cx
        cmp cx, 320
        jb .col
        inc dx
        cmp dx, 200
        jb .row
        ; a white diagonal and a red frame
        xor di, di
        mov cx, 200
.dg:    mov byte [es:di], 15
        add di, 321
        loop .dg
        xor di, di
        mov cx, 320
        mov al, 4
        rep stosb
        mov di, 199*320
        mov cx, 320
        rep stosb
        ; colours 240-255 become a blue ramp through the DAC
        mov dx, 3C8h
        mov al, 240
        out dx, al
        inc dx
        xor bl, bl
.pal:   xor al, al
        out dx, al
        out dx, al
        mov al, bl
        shl al, 2
        out dx, al
        inc bl
        cmp bl, 16
        jb .pal
        ; read one pixel back: (30, 20) is swatch row 1, column 1 = 17
        mov ah, 0Dh
        xor bh, bh
        mov cx, 30
        mov dx, 20
        int 10h
        mov [pix], al
        DEBUG c_shot
        mov ax, 3
        int 10h
        PRINT m_title
        cmp byte [pix], 17
        je .ok
        stc
.ok:    mov dx, n_read
        call report
        jmp finish

pix     db 0
m_title db 'Mode 13h test', 13, 10, '$'
n_read  db 'INT 10h read pixel$'
c_shot  db '!shot C:\INFINITY\LOGS\VMFRAME1.BMP', 0

%include "TEST.INC"
