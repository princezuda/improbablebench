; Lemmings-style graphics in every mode its DOS versions use:
;
;  * VGA mode 13h: a level drawn straight into A000h (chained, a byte a
;    pixel) with its own palette; then the INT 33h graphics cursor (its own
;    16x16 masks, a hot spot, positioned with function 04h) over it
;  * VGA mode 12h (640x480x16): write mode 2 with the bit mask, write mode 0
;    with set/reset, write mode 3 with set/reset and a rotated mask, and the
;    XOR logical function on two planes
;  * EGA mode 0Dh: planes drawn one at a time through the map mask
;  * CGA mode 04h: four colours in the interleaved B800h banks, the palette
;    and background chosen through INT 10h/0Bh and read back through
;    INT 10h/1007h, the DAC behind them set through INT 10h/1010h
;  * Tandy / PCjr mode 09h (320x200x16, four interleaved banks at B800h,
;    two pixels a byte), its palette set through the video gate array
;    ports 3DAh/3DEh
;
; Frames LEM1..6 are compared by apps/dostest/gamecheck.py with its own
; rendering of the same pictures.
        org 100h
%include "MACROS.INC"
start:
        call m13
        call m12
        call m0d
        call cga
        call tandy
        mov ax, 3
        int 10h
        PRINT m_title
        jmp finish

; ------------------------------------------------------------------ 13h
; level pixel (x = cx, y = dx) -> al
lev_colour:
        push bx
        push dx
        mov ax, cx
        mov bx, 7
        push dx
        mul bx
        mov bx, 60
        div bx                          ; dx = 7x mod 60
        pop ax                          ; y
        add dx, 100
        cmp ax, dx
        jbe .sky
        mov bx, cx
        xor bx, ax
        mov al, bl
        and al, 3Fh
        add al, 64
        jmp .d
.sky:   shr al, 3
        add al, 16
.d:     pop dx
        pop bx
        ret

m13:
        mov ax, 13h
        int 10h
        ; palette entry i = (7i, 11i, 13i) & 63
        mov di, pal
        xor cx, cx
.p:     mov al, cl
        mov ah, 7
        mul ah
        and al, 63
        stosb
        mov al, cl
        mov ah, 11
        mul ah
        and al, 63
        stosb
        mov al, cl
        mov ah, 13
        mul ah
        and al, 63
        stosb
        inc cx
        cmp cx, 256
        jb .p
        mov si, pal
        xor al, al
        mov cx, 256
        call dac_set
        push es
        mov ax, 0A000h
        mov es, ax
        xor di, di
        xor dx, dx
.y:     xor cx, cx
.x:     call lev_colour
        stosb
        inc cx
        cmp cx, 320
        jb .x
        inc dx
        cmp dx, 200
        jb .y
        pop es
        ; the mouse: reset, own cursor, a position, shown
        xor ax, ax
        int 33h
        DEBUG c_shot1                   ; cursor still hidden after reset
        mov ax, 9
        mov bx, 3                       ; hot spot (3, 2)
        mov cx, 2
        push ds
        pop es
        mov dx, cursor
        int 33h
        mov ax, 4
        mov cx, 200                     ; virtual x 200 = pixel 100
        mov dx, 80
        int 33h
        mov ax, 1
        int 33h
        DEBUG c_shot2
        mov ax, 3
        int 33h
        mov [mx], cx
        mov [my], dx
        mov ax, 2
        int 33h
        cmp word [mx], 200
        jne .mb
        cmp word [my], 80
        je .mok
.mb:    stc
.mok:   mov dx, n_mouse
        call check
        ret

; ------------------------------------------------------------------ 12h
m12:
        mov ax, 12h
        int 10h
        mov si, pal16
        xor al, al
        mov cx, 16
        call dac_set
        mov al, 01h
        call attr_ident
        push es
        mov ax, 0A000h
        mov es, ax
        mov dx, 3CEh
        ; region A, rows 0-159: write mode 2, left half of each byte colour
        ; c1 = (x/8 + y/16) & 15, right half c2 = (3x/8 + y) & 15
        mov ax, 0205h
        out dx, ax
        xor di, di
        xor bp, bp                      ; y
.ay:    xor bx, bx                      ; byte x
.ax:    mov ax, 0F008h
        out dx, ax
        mov al, [es:di]
        mov ax, bp
        shr ax, 4
        add ax, bx
        and al, 15
        mov [es:di], al
        mov ax, 0F08h
        out dx, ax
        mov al, [es:di]
        mov ax, bx
        imul ax, ax, 3
        add ax, bp
        and al, 15
        mov [es:di], al
        inc di
        inc bx
        cmp bx, 80
        jb .ax
        inc bp
        cmp bp, 160
        jb .ay
        ; region B, rows 160-319: write mode 0 with set/reset = (y/8) & 15,
        ; bit mask AAh on even rows and 55h on odd rows
        mov ax, 0005h
        out dx, ax
        mov ax, 0F01h
        out dx, ax
.by:    mov ax, bp
        shr ax, 3
        and al, 15
        mov ah, al
        xor al, al
        out dx, ax                      ; set/reset
        mov ah, 0AAh
        test bp, 1
        jz .be
        mov ah, 55h
.be:    mov al, 8
        out dx, ax
        mov cx, 80
.bx:    mov al, [es:di]
        mov byte [es:di], 0FFh          ; data ignored: set/reset on all planes
        inc di
        loop .bx
        inc bp
        cmp bp, 320
        jb .by
        ; region C, rows 320-479: write mode 3, colour (y/4) & 15, CPU data
        ; 3Ch rotated right by 1 = 1Eh: pixels 3..6 of each byte
        mov ax, 0FF08h
        out dx, ax
        mov ax, 0305h
        out dx, ax
        mov ax, 0103h                   ; rotate by 1, replace
        out dx, ax
.cy:    mov ax, bp
        shr ax, 2
        and al, 15
        mov ah, al
        xor al, al
        out dx, ax
        mov cx, 80
.cx:    mov al, [es:di]
        mov byte [es:di], 3Ch
        inc di
        loop .cx
        inc bp
        cmp bp, 480
        jb .cy
        ; rows 400-479: XOR 81h into planes 0 and 2 (write mode 0, no set/reset)
        mov ax, 0005h
        out dx, ax
        mov ax, 0001h
        out dx, ax
        mov ax, 1803h                   ; XOR, no rotation
        out dx, ax
        mov dx, 3C4h
        mov ax, 0502h
        out dx, ax
        mov di, 400 * 80
        mov cx, 80 * 80
.xr:    mov al, [es:di]
        mov byte [es:di], 81h
        inc di
        loop .xr
        mov ax, 0F02h
        out dx, ax
        mov dx, 3CEh
        mov ax, 0003h
        out dx, ax
        mov ax, 0FF08h
        out dx, ax
        ; read mode 1: on row 100 (region A), byte 7: c1 = (7 + 6) & 15 = 13,
        ; c2 = (21 + 100) & 15 = 9; compare with 13: left four pixels match
        mov ax, 0805h
        out dx, ax
        mov ax, 0D02h
        out dx, ax
        mov ax, 0F07h
        out dx, ax
        mov al, [es:100 * 80 + 7]
        mov [rm1], al
        mov ax, 0005h
        out dx, ax
        pop es
        DEBUG c_shot3
        cmp byte [rm1], 0F0h
        clc
        je .rok
        stc
.rok:   mov dx, n_rm1
        call check
        ret

; ------------------------------------------------------------------ 0Dh
; plane p of byte (bx, y = bp): bit i set when colour((8bx + i), y) has bit p,
; colour = (x / 3 + y / 5) & 15
m0d:
        mov ax, 0Dh
        int 10h
        mov si, pal16
        xor al, al
        mov cx, 16
        call dac_set
        mov al, 01h
        call attr_ident
        push es
        mov ax, 0A000h
        mov es, ax
        xor si, si                      ; plane
.pl:    mov cx, si
        mov ah, 1
        shl ah, cl
        mov al, 2
        mov dx, 3C4h
        out dx, ax
        xor di, di
        xor bp, bp
.y:     xor bx, bx
.b:     xor ah, ah
        mov cx, 8
.bit:   push cx
        push ax
        mov ax, bx
        shl ax, 3
        add ax, 8
        sub ax, cx                      ; x = 8bx + (8 - cx)
        xor dx, dx
        push bx
        mov bx, 3
        div bx
        mov bx, ax
        mov ax, bp
        xor dx, dx
        push cx
        mov cx, 5
        div cx
        pop cx
        add ax, bx
        pop bx
        mov cx, si
        shr al, cl
        and al, 1
        mov dl, al
        pop ax
        add ah, ah
        or ah, dl
        pop cx
        loop .bit
        mov [es:di], ah
        inc di
        inc bx
        cmp bx, 40
        jb .b
        inc bp
        cmp bp, 200
        jb .y
        inc si
        cmp si, 4
        jb .pl
        mov dx, 3C4h
        mov ax, 0F02h
        out dx, ax
        pop es
        DEBUG c_shot4
        ret

; ------------------------------------------------------------------ CGA
cga:
        mov ax, 4
        int 10h
        mov ah, 0Bh
        mov bx, 0101h                   ; palette 1
        int 10h
        mov ah, 0Bh
        mov bx, 0001h                   ; background blue
        int 10h
        ; the DAC behind the 64 EGA colours: i -> (i, 63 - i, 5i & 63)
        mov di, pal
        xor cx, cx
.d:     mov al, cl
        stosb
        mov al, 63
        sub al, cl
        stosb
        mov al, cl
        mov ah, 5
        mul ah
        and al, 63
        stosb
        inc cx
        cmp cx, 64
        jb .d
        mov ax, 1012h
        xor bx, bx
        mov cx, 64
        push ds
        pop es
        mov dx, pal
        int 10h
        ; the attribute registers the BIOS chose, for the checker
        xor bl, bl
.ar:    mov ax, 1007h
        int 10h
        movzx eax, bh
        push bx
        mov bh, 0
        add bx, bx
        mov si, [anames + bx]
        pop bx
        call e9val
        inc bl
        cmp bl, 4
        jb .ar
        ; pixel (x, y) colour (x / 40 + y / 50) & 3, two bits a pixel,
        ; odd rows in the bank at 2000h
        push es
        mov ax, 0B800h
        mov es, ax
        xor bp, bp
.y:     mov di, bp
        shr di, 1
        imul di, di, 80
        test bp, 1
        jz .e
        add di, 2000h
.e:     xor bx, bx                      ; byte
.b:     xor ah, ah
        mov cx, 4
.px:    mov ax, bx
        shl ax, 2
        add ax, 4
        sub ax, cx                      ; x
        push cx
        push dx
        xor dx, dx
        mov cx, 40
        div cx
        mov cx, ax
        mov ax, bp
        xor dx, dx
        push bx
        mov bx, 50
        div bx
        pop bx
        add ax, cx
        and al, 3
        pop dx
        pop cx
        shl dl, 2
        or dl, al
        loop .px
        mov [es:di], dl
        inc di
        inc bx
        cmp bx, 80
        jb .b
        inc bp
        cmp bp, 200
        jb .y
        pop es
        DEBUG c_shot5
        ret

; ------------------------------------------------------------------ Tandy
; mode 09h: pixel (x, y) = ((x / 20) + (y / 25) * 3) & 15, logical colours
; 1 and 2 remapped through the video gate array (palette registers 11h, 12h)
tandy:
        mov ax, 9
        int 10h
        mov ah, 0Fh
        int 10h
        movzx eax, al
        mov si, v_tmode
        call e9val
        cmp al, 9
        clc
        je .m
        stc
.m:     mov dx, n_tmode
        call check
        push es
        mov ax, 0B800h
        mov es, ax
        xor bp, bp                      ; y
.y:     mov di, bp
        and di, 3
        shl di, 13                      ; bank (y & 3) * 2000h
        mov ax, bp
        shr ax, 2
        imul ax, ax, 160
        add di, ax
        xor bx, bx                      ; x, two at a time
.x:     mov ax, bx
        call t_colour
        mov dl, al
        shl dl, 4
        mov ax, bx
        inc ax
        call t_colour
        or dl, al
        mov [es:di], dl
        inc di
        add bx, 2
        cmp bx, 320
        jb .x
        inc bp
        cmp bp, 200
        jb .y
        pop es
        ; palette registers through the gate array
        mov dx, 3DAh
        in al, dx
        mov al, 11h
        out dx, al
        mov dx, 3DEh
        mov al, 0Eh                     ; logical 1 shows yellow
        out dx, al
        mov dx, 3DAh
        mov al, 12h
        out dx, al
        mov dx, 3DEh
        mov al, 04h                     ; logical 2 shows red
        out dx, al
        DEBUG c_shot6
        ret

; colour of Tandy pixel (x = ax, y = bp) -> al
t_colour:
        push bx
        push cx
        push dx
        xor dx, dx
        mov cx, 20
        div cx
        mov bx, ax
        mov ax, bp
        xor dx, dx
        mov cx, 25
        div cx
        imul ax, ax, 3
        add ax, bx
        and al, 15
        pop dx
        pop cx
        pop bx
        ret

mx      dw 0
my      dw 0
rm1     db 0
; screen mask, then cursor mask: a hollow 8x8 box with a cross
cursor  dw 0000h, 0000h, 0000h, 0000h, 0000h, 0000h, 0000h, 0000h
        dw 0FFFFh, 0FFFFh, 0FFFFh, 0FFFFh, 0FFFFh, 0FFFFh, 0FFFFh, 0FFFFh
        dw 0FF00h, 8100h, 9900h, 0BD00h, 0BD00h, 9900h, 8100h, 0FF00h
        dw 0, 0, 0, 0, 0, 0, 0, 0
pal16   db 0, 0, 0,  0, 0, 42,  0, 42, 0,  0, 42, 42,  42, 0, 0,  42, 0, 42,  42, 21, 0,  42, 42, 42
        db 21, 21, 21,  21, 21, 63,  21, 63, 21,  21, 63, 63,  63, 21, 21,  63, 21, 63,  63, 63, 21,  63, 63, 63
anames  dw a0, a1, a2, a3
a0      db 'lemm_cga_attr0', 0
a1      db 'lemm_cga_attr1', 0
a2      db 'lemm_cga_attr2', 0
a3      db 'lemm_cga_attr3', 0
v_tmode db 'lemm_tandy_mode', 0
n_mouse db 'mouse position in 13h (virtual 640 wide)$'
n_rm1   db 'mode 12h read mode 1 colour compare$'
n_tmode db 'Tandy mode 09h set$'
m_title db 'Lemmings-style graphics test', 13, 10, '$'
c_shot1 db '!shot C:\INFINITY\LOGS\LEM1.BMP', 0
c_shot2 db '!shot C:\INFINITY\LOGS\LEM2.BMP', 0
c_shot3 db '!shot C:\INFINITY\LOGS\LEM3.BMP', 0
c_shot4 db '!shot C:\INFINITY\LOGS\LEM4.BMP', 0
c_shot5 db '!shot C:\INFINITY\LOGS\LEM5.BMP', 0
c_shot6 db '!shot C:\INFINITY\LOGS\LEM6.BMP', 0

%include "TEST.INC"
%include "HW.INC"
pal     times 768 db 0
