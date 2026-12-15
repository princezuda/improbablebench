; EGA mode 0Dh (320x200x16, planar) with a wider virtual screen, drawn
; with set/reset and the bit mask, then scrolled by the CRTC start address
; and the attribute controller's pel panning. Also checks read mode 1.
;
; Virtual width 352 pixels (44 bytes a line). Sixteen vertical bars of 22
; pixels each, colours 0..15, with a white frame around the virtual screen
; and a yellow marker at virtual x = 11. Start address 1 (8 pixels) plus
; pel panning 3 puts virtual x = 11 at the left edge of the display.
        org 100h
%include "MACROS.INC"
LINE    equ 44
start:
        mov ax, 0Dh
        int 10h
        ; logical line width: CRTC 13h (offset) counts words in byte mode
        mov dx, 3D4h
        mov ax, (LINE/2) << 8 | 13h
        out dx, ax
        mov ax, 0A000h
        mov es, ax
        mov dx, 3CEh
        mov ax, 0F01h                   ; enable set/reset on all planes
        out dx, ax
        ; bars: for each x, set/reset = colour, bit mask = the pixel's bit
        xor cx, cx                      ; x
.bx:    mov ax, cx
        mov bl, 22
        div bl                          ; al = colour
        mov ah, al
        xor al, al                      ; GC 0 set/reset
        mov dx, 3CEh
        out dx, ax
        mov ax, cx
        and al, 7
        mov bl, al
        mov ah, 80h
        push cx
        mov cl, bl
        shr ah, cl
        pop cx
        mov al, 8                       ; GC 8 bit mask
        out dx, ax
        mov di, cx
        shr di, 3
        mov bx, 200
.by:    mov al, [es:di]                 ; load the latches
        mov [es:di], al
        add di, LINE
        dec bx
        jnz .by
        inc cx
        cmp cx, LINE*8
        jb .bx
        ; white frame: top and bottom lines, then the first and last columns
        mov dx, 3CEh
        mov ax, 0F00h
        out dx, ax
        mov ax, 0FF08h
        out dx, ax
        xor di, di
        mov cx, LINE
.ft:    mov al, [es:di]
        mov byte [es:di], 0FFh
        mov al, [es:di + 199*LINE]
        mov byte [es:di + 199*LINE], 0FFh
        inc di
        loop .ft
        mov ax, 8008h                   ; leftmost pixel
        out dx, ax
        xor di, di
        mov cx, 200
.fl:    mov al, [es:di]
        mov [es:di], al
        add di, LINE
        loop .fl
        mov ax, 0108h                   ; rightmost pixel
        out dx, ax
        mov di, LINE-1
        mov cx, 200
.fr:    mov al, [es:di]
        mov [es:di], al
        add di, LINE
        loop .fr
        ; yellow marker, 2 pixels wide at virtual x = 11..12, lines 80..119
        mov ax, 0E00h
        out dx, ax
        mov ax, 1808h                   ; bits for x = 11, 12 in byte 1
        out dx, ax
        mov di, 80*LINE + 1
        mov cx, 40
.mk:    mov al, [es:di]
        mov [es:di], al
        add di, LINE
        loop .mk
        ; read mode 1: compare byte 3 of line 50 (x = 24..31, bar 1) with colour 1
        mov ax, 0FF08h
        out dx, ax
        mov ax, 0F01h
        out dx, ax
        mov ax, 0102h                   ; colour compare = 1
        out dx, ax
        mov ax, 0F07h                   ; all planes matter
        out dx, ax
        mov ax, 0805h                   ; read mode 1
        out dx, ax
        mov al, [es:50*LINE + 3]
        mov [cmp1], al
        mov ax, 0005h
        out dx, ax
        mov ax, 0001h
        out dx, ax
        ; scroll: start address 1, pel panning 3, at the next retrace
        mov dx, 3DAh
.w1:    in al, dx
        test al, 8
        jnz .w1
.w2:    in al, dx
        test al, 8
        jz .w2
        mov dx, 3D4h
        mov ax, 000Ch
        out dx, ax
        mov ax, 010Dh
        out dx, ax
        mov dx, 3DAh
        in al, dx                       ; reset the attribute flip-flop
        mov dx, 3C0h
        mov al, 33h                     ; index 13h, keep the palette enabled
        out dx, al
        mov al, 3
        out dx, al
        mov cx, 2
        call wait_ticks
        DEBUG c_shot
        mov ax, 3
        int 10h
        PRINT m_title
        PRINT m_cmp
        mov al, [cmp1]
        call printhex8
        call crlf
        cmp byte [cmp1], 0FFh           ; x = 24..31 all lie in bar 1 (22..43)
        je .ok
        stc
.ok:    mov dx, n_cmp
        call report
        jmp finish

cmp1    db 0
m_title db 'EGA 0Dh planar / panning test', 13, 10, '$'
m_cmp   db 'read mode 1 result: $'
n_cmp   db 'colour compare$'
c_shot  db '!shot C:\INFINITY\LOGS\VMFRAME2.BMP', 0

%include "TEST.INC"
