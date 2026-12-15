; Wolfenstein 3-D style VGA, done the way its engine does it:
;
;  * "Mode Y": mode 13h unchained (sequencer 4 = 06h, CRTC 14h = 0,
;    CRTC 17h = E3h), 320x200 in four planes, three pages at 0, 4000h and
;    8000h, and an off-screen status bar at C000h
;  * the 3-D view drawn as vertical columns: map mask set to the column's
;    plane, one byte per row down the column (ceiling, wall, floor)
;  * the status bar put on the page with LATCHED COPIES (write mode 1)
;  * every pixel read back through the read map select and compared
;  * page flipping through the CRTC start address (set in display enable,
;    shown from the next retrace)
;  * the palette loaded through 3C8h/3C9h, read back through 3C7h/3C9h,
;    then faded to half brightness in four retrace-synchronised steps of an
;    eight-step fade; the fade's duration is measured with the PIT
;
; Frames WGFX1..3 are compared by apps/dostest/gamecheck.py with its own
; rendering of the same picture.
        org 100h
%include "MACROS.INC"
PAGE1   equ 4000h
PAGE2   equ 8000h
BAR     equ 0C000h
VIEWH   equ 160
start:
        mov ax, 13h
        int 10h
        ; unchain
        mov dx, 3C4h
        mov ax, 0604h
        out dx, ax
        mov dx, 3D4h
        mov ax, 0014h
        out dx, ax
        mov ax, 0E317h
        out dx, ax
        call pit0_linear
        ; palette
        call build_palette
        mov si, pal
        xor al, al
        mov cx, 256
        call dac_set
        ; read it back
        mov dx, 3C7h
        xor al, al
        out dx, al
        mov dx, 3C9h
        push ds
        pop es
        mov di, palrd
        mov cx, 768
        rep insb
        mov si, pal
        mov di, palrd
        mov cx, 768
        repe cmpsb
        je .pok
        stc
.pok:   mov dx, n_dac
        call check
        mov ax, 0A000h
        mov es, ax
        ; clear all of video memory
        mov dx, 3C4h
        mov ax, 0F02h
        out dx, ax
        xor di, di
        xor eax, eax
        mov cx, 4000h
        rep stosd
        call draw_view
        call draw_bar
        call copy_bar
        mov bx, PAGE1
        xor al, al
        call set_screen
        call vr_wait
        DEBUG c_shot1
        call verify
        mov dx, n_read
        call check
        ; page 2: a diagonal ramp, drawn while page 1 is shown
        call draw_page2
        mov bx, PAGE2
        xor al, al
        call set_screen
        call vr_wait
        DEBUG c_shot2
        ; fade: steps 1..4 of 8, each after a vertical retrace. A host that
        ; deschedules the whole machine for a frame stretches one attempt
        ; however exact the retrace is, so up to three attempts are made and
        ; the first one that fits is the answer (each starts on a retrace)
        mov byte [tries], 3
.try:   call vr_wait
        call pit_stamp
        mov [t0], eax
        mov byte [step], 1
.f:     call vr_wait
        cmp byte [step], 4
        jne .f1
        call pit_stamp
        mov [t1], eax
.f1:    call fade_step
        inc byte [step]
        cmp byte [step], 4
        jbe .f
        mov eax, [t1]
        sub eax, [t0]
        ; four retraces: more than 3 frames of 17022 counts, at most 4
        mov ebx, 3 * 17022
        mov ecx, 4 * 17022 + 1000
        call range
        jnc .fdone
        dec byte [tries]
        jnz .try
        stc
.fdone: pushf
        mov si, v_fade
        call e9val
        popf
        mov dx, n_fade
        call check
        call vr_wait
        call vr_wait
        DEBUG c_shot3
        call pit0_bios
        mov ax, 3
        int 10h
        PRINT m_title
        jmp finish

; ------------------------------------------------------------------ drawing
; colour of view pixel (x = cx, y = dx) -> al
view_colour:
        push bx
        push cx
        push dx
        ; h = 16 + (x * 37) mod 140, top = (160 - h) / 2
        mov ax, cx
        mov bx, 37
        push dx
        mul bx
        mov bx, 140
        div bx
        pop ax                          ; ax = y
        add dx, 16                      ; dx = h
        mov bx, VIEWH
        sub bx, dx
        shr bx, 1                       ; bx = top
        cmp ax, bx
        jb .ceil
        add bx, dx
        cmp ax, bx
        jae .floor
        sub bx, dx
        sub ax, bx                      ; y - top
        add ax, cx
        and al, 127
        add al, 64
        jmp .d
.ceil:  mov al, 25
        jmp .d
.floor: mov al, 26
.d:     pop dx
        pop cx
        pop bx
        ret

draw_view:
        xor cx, cx                      ; x
.x:     mov ax, cx
        and al, 3
        push cx
        mov cl, al
        mov ah, 1
        shl ah, cl
        pop cx
        mov al, 2
        mov dx, 3C4h
        out dx, ax                      ; map mask = the column's plane
        mov di, cx
        shr di, 2
        add di, PAGE1
        xor dx, dx                      ; y
.y:     call view_colour
        mov [es:di], al
        add di, 80
        inc dx
        cmp dx, VIEWH
        jb .y
        inc cx
        cmp cx, 320
        jb .x
        ret

; bar pixel (x = cx, y = dx) -> al: 128 + (((x >> 3) ^ (y >> 2)) & 63)
bar_colour:
        push cx
        push dx
        shr cx, 3
        shr dx, 2
        xor cx, dx
        mov al, cl
        and al, 63
        add al, 128
        pop dx
        pop cx
        ret

draw_bar:
        xor bx, bx                      ; plane
.p:     mov cl, bl
        mov ah, 1
        shl ah, cl
        mov al, 2
        mov dx, 3C4h
        out dx, ax
        mov di, BAR
        xor dx, dx                      ; y
.y:     mov cx, bx                      ; x = plane, plane + 4, ...
.x:     call bar_colour
        stosb
        add cx, 4
        cmp cx, 320
        jb .x
        inc dx
        cmp dx, 40
        jb .y
        inc bx
        cmp bx, 4
        jb .p
        ret

copy_bar:
        mov dx, 3C4h
        mov ax, 0F02h
        out dx, ax
        mov dx, 3CEh
        mov ax, 4105h                   ; write mode 1, 256-colour shift kept
        out dx, ax
        push ds
        push es
        pop ds
        mov si, BAR
        mov di, PAGE1 + VIEWH * 80
        mov cx, 40 * 80
        rep movsb
        pop ds
        mov ax, 4005h
        out dx, ax
        ret

; page 2 pixel (x, y) = (x + 2y) & 255
draw_page2:
        xor bx, bx
.p:     mov cl, bl
        mov ah, 1
        shl ah, cl
        mov al, 2
        mov dx, 3C4h
        out dx, ax
        mov di, PAGE2
        xor dx, dx
.y:     mov cx, bx
.x:     mov ax, dx
        add ax, ax
        add ax, cx
        stosb
        add cx, 4
        cmp cx, 320
        jb .x
        inc dx
        cmp dx, 200
        jb .y
        inc bx
        cmp bx, 4
        jb .p
        ret

; read page 1 back plane by plane: CF = a pixel differs
verify:
        mov word [bad], 0
        xor bx, bx                      ; plane
.p:     mov ah, bl
        mov al, 4
        mov dx, 3CEh
        out dx, ax                      ; read map select
        mov si, PAGE1
        xor dx, dx                      ; y
.y:     mov cx, bx
.x:     cmp dx, VIEWH
        jae .bar
        call view_colour
        jmp .cmp
.bar:   push dx
        sub dx, VIEWH
        call bar_colour
        pop dx
.cmp:   cmp [es:si], al
        je .eq
        inc word [bad]
.eq:    inc si
        add cx, 4
        cmp cx, 320
        jb .x
        inc dx
        cmp dx, 200
        jb .y
        inc bx
        cmp bx, 4
        jb .p
        movzx eax, word [bad]
        mov si, v_bad
        call e9val
        cmp word [bad], 1
        cmc
        ret

; palette entry i: (i >> 2, (5i) & 63, (255 - i) >> 2)
build_palette:
        mov di, pal
        xor cx, cx
.l:     mov al, cl
        shr al, 2
        stosb
        mov al, cl
        mov ah, 5
        mul ah
        and al, 63
        stosb
        mov al, 255
        sub al, cl
        shr al, 2
        stosb
        inc cx
        cmp cx, 256
        jb .l
        ret

; the whole palette at (8 - step) / 8 of its brightness
fade_step:
        mov dx, 3C8h
        xor al, al
        out dx, al
        inc dx
        mov si, pal
        mov cx, 768
        mov bl, 8
        sub bl, [step]
.l:     lodsb
        mul bl
        shr ax, 3
        out dx, al
        loop .l
        ret

t0      dd 0
t1      dd 0
step    db 0
tries   db 0
bad     dw 0
m_title db 'Wolfenstein-style VGA test', 13, 10, '$'
n_dac   db 'palette reads back through 3C7h/3C9h$'
n_read  db 'Mode Y page reads back through the read map$'
n_fade  db 'four retrace-synchronised fade steps take four frames$'
v_bad   db 'wolfgfx_read_mismatch', 0
v_fade  db 'wolfgfx_fade_pit', 0
c_shot1 db '!shot C:\INFINITY\LOGS\WGFX1.BMP', 0
c_shot2 db '!shot C:\INFINITY\LOGS\WGFX2.BMP', 0
c_shot3 db '!shot C:\INFINITY\LOGS\WGFX3.BMP', 0

%include "TEST.INC"
%include "HW.INC"
pal     times 768 db 0
palrd   times 768 db 0
