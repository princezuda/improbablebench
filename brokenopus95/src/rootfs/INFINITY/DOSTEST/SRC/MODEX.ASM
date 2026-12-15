; Mode X: unchained 320x240x256 built from mode 13h by register writes, two
; pages, a page flip through the CRTC start address at the retrace, and a
; latch copy (write mode 1) between pages.
;
; Page 0 (offset 0): solid blue with a white border.
; Page 1 (offset 19200): a diagonal colour ramp.
; Frame 3 shows page 1; frame 4 shows page 0 after copying page 1's top
; 60 lines into it with the latches.
        org 100h
%include "MACROS.INC"
PAGE1   equ 19200
start:
        mov ax, 13h
        int 10h
        mov dx, 3C4h
        mov ax, 0604h                   ; sequencer: chain-4 off
        out dx, ax
        mov ax, 0100h                   ; synchronous reset while retiming
        out dx, ax
        mov dx, 3C2h
        mov al, 0E3h                    ; 25 MHz clock, 480-line sync polarity
        out dx, al
        mov dx, 3C4h
        mov ax, 0300h
        out dx, ax
        mov dx, 3D4h
        mov al, 11h                     ; unprotect CRTC 0-7
        out dx, al
        inc dx
        in al, dx
        and al, 7Fh
        out dx, al
        dec dx
        mov si, crtc240
        mov cx, 10
.cr:    lodsw
        out dx, ax
        loop .cr
        ; clear all four planes
        mov dx, 3C4h
        mov ax, 0F02h
        out dx, ax
        mov ax, 0A000h
        mov es, ax
        xor di, di
        xor ax, ax
        mov cx, 8000h
        rep stosw
        ; page 0: blue
        mov di, 0
        mov al, 1
        mov cx, PAGE1
        rep stosb
        ; white border on page 0: top and bottom lines (all planes)
        mov al, 15
        xor di, di
        mov cx, 80
        rep stosb
        mov di, 239*80
        mov cx, 80
        rep stosb
        ; left edge = plane 0 of byte 0, right edge = plane 3 of byte 79
        mov dx, 3C4h
        mov ax, 0102h
        out dx, ax
        xor di, di
        mov cx, 240
.le:    mov byte [es:di], 15
        add di, 80
        loop .le
        mov ax, 0802h
        out dx, ax
        mov di, 79
        mov cx, 240
.re:    mov byte [es:di], 15
        add di, 80
        loop .re
        ; page 1: colour = (x + y) & 0FFh, one plane at a time
        xor bl, bl                      ; plane
.pl:    mov cl, bl
        mov ah, 1
        shl ah, cl
        mov al, 2
        mov dx, 3C4h
        out dx, ax
        mov di, PAGE1
        xor si, si                      ; y
.py:    xor bp, bp                      ; byte column
.px:    mov ax, bp
        shl ax, 2
        add al, bl                      ; x
        add ax, si
        mov [es:di], al
        inc di
        inc bp
        cmp bp, 80
        jb .px
        inc si
        cmp si, 240
        jb .py
        inc bl
        cmp bl, 4
        jb .pl
        ; show page 1
        mov bx, PAGE1
        call flip
        mov cx, 2
        call wait_ticks
        DEBUG c_shot3
        ; latch copy: page 1 lines 0..59 into page 0, all planes at once
        mov dx, 3C4h
        mov ax, 0F02h
        out dx, ax
        mov dx, 3CEh
        mov ax, 4105h                   ; write mode 1 (keep the 256-colour shift bit)
        out dx, ax
        push ds
        push es
        pop ds
        mov si, PAGE1
        xor di, di
        mov cx, 60*80
        rep movsb
        pop ds
        mov ax, 4005h
        out dx, ax
        xor bx, bx
        call flip
        mov cx, 2
        call wait_ticks
        DEBUG c_shot4
        ; the copied bytes must match in every plane: read plane 2 back
        mov dx, 3CEh
        mov ax, 0204h
        out dx, ax
        mov al, [es:10*80 + 5]          ; page 0, x = 22, y = 10 -> 32
        mov [rd], al
        mov ax, 3
        int 10h
        PRINT m_title
        cmp byte [rd], 32
        je .ok
        stc
.ok:    mov dx, n_latch
        call report
        jmp finish

; bx = start address; waits for display enable, writes it, waits for retrace
flip:
        mov dx, 3DAh
.a:     in al, dx
        test al, 1
        jnz .a
        mov dx, 3D4h
        mov al, 0Ch
        mov ah, bh
        out dx, ax
        mov al, 0Dh
        mov ah, bl
        out dx, ax
        mov dx, 3DAh
.b:     in al, dx
        test al, 8
        jz .b
        ret

crtc240 dw 0D06h, 3E07h, 4109h, 0EA10h, 0AC11h, 0DF12h, 0014h, 0E715h, 0616h, 0E317h
rd      db 0
m_title db 'Mode X test', 13, 10, '$'
n_latch db 'latch copy between pages$'
c_shot3 db '!shot C:\INFINITY\LOGS\VMFRAME3.BMP', 0
c_shot4 db '!shot C:\INFINITY\LOGS\VMFRAME4.BMP', 0

%include "TEST.INC"
