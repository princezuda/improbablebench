; Game port and BIOS joystick test. The keypad joystick is switched on with
; the "!joyemu 1" harness command and driven with "!hostkeys", which sends
; set-1 codes through the host keyboard path exactly as typing them would.
;   port 201h: the one-shot bits time out in order left < centre < right
;              (X, keypad 4/6) and up < centre < down (Y, keypad 8/2); the
;              throttle drives bit 3 (joystick B Y), bit 2 (no rudder)
;              times out as a centred axis does; buttons read low while pressed (keypad 0 = bit 4,
;              Enter = button 3 = bit 6)
;   INT 15h AH=84h: DX=1 readings centred / at the ends, DX=0 switch bits
;   with the joystick switched off every timer bit times out as a centred
;   stick's does (an unconnected axis: ZZT waits for all four with no limit)
        org 100h
%include "MACROS.INC"
MAXLOOP equ 30000
start:
        PRINT m_title
        DEBUG c_on

        ; ---- BIOS readings at rest
        call bios_axes
        PRINT m_bios
        call show4
        mov ax, [b_ax]
        call centred
        jc .b1
        mov ax, [b_bx]
        call centred
        jc .b1
        mov ax, [b_dx]
        call centred
        jc .b1
        cmp word [b_cx], 0
        jne .b1
        clc
        jmp .b2
.b1:    stc
.b2:    mov dx, n_bios
        call report

        ; ---- port timing at rest
        call measure
        mov ax, [cnt]
        mov [x0], ax
        mov ax, [cnt+2]
        mov [y0], ax
        PRINT m_rest
        call show_cnt
        ; X and Y time out, bit 2 (no rudder) like a centred axis, bit 3 (throttle) too
        cmp word [cnt], 0
        je .r1
        cmp word [cnt], MAXLOOP
        jae .r1
        cmp word [cnt+2], 0
        je .r1
        cmp word [cnt+2], MAXLOOP
        jae .r1
        cmp word [cnt+4], 0
        je .r1
        cmp word [cnt+4], MAXLOOP
        jae .r1
        cmp word [cnt+6], MAXLOOP
        jae .r1
        clc
        jmp .r2
.r1:    stc
.r2:    mov dx, n_rest
        call report

        ; ---- X: keypad 4 (left), keypad 6 (right)
        DEBUG c_4dn
        call measure
        mov ax, [cnt]
        mov [xl], ax
        call bios_axes
        mov ax, [b_ax]
        mov [bl_x], ax
        DEBUG c_4up
        DEBUG c_6dn
        call measure
        mov ax, [cnt]
        mov [xr], ax
        call bios_axes
        mov ax, [b_ax]
        mov [br_x], ax
        DEBUG c_6up
        PRINT m_x
        mov ax, [xl]
        call printdec
        mov al, ' '
        call putc
        mov ax, [x0]
        call printdec
        mov al, ' '
        call putc
        mov ax, [xr]
        call printdec
        call crlf
        mov ax, [xl]
        cmp ax, [x0]
        jae .x1
        mov ax, [x0]
        cmp ax, [xr]
        jae .x1
        clc
        jmp .x2
.x1:    stc
.x2:    mov dx, n_x
        call report
        PRINT m_bx
        mov ax, [bl_x]
        call printdec
        mov al, ' '
        call putc
        mov ax, [br_x]
        call printdec
        call crlf
        cmp word [bl_x], 5
        ja .bx1
        cmp word [br_x], 250
        jb .bx1
        clc
        jmp .bx2
.bx1:   stc
.bx2:   mov dx, n_bx
        call report

        ; ---- Y: keypad 8 (up), keypad 2 (down)
        DEBUG c_8dn
        call measure
        mov ax, [cnt+2]
        mov [yu], ax
        DEBUG c_8up
        DEBUG c_2dn
        call measure
        mov ax, [cnt+2]
        mov [yd], ax
        DEBUG c_2up
        PRINT m_y
        mov ax, [yu]
        call printdec
        mov al, ' '
        call putc
        mov ax, [y0]
        call printdec
        mov al, ' '
        call putc
        mov ax, [yd]
        call printdec
        call crlf
        mov ax, [yu]
        cmp ax, [y0]
        jae .y1
        mov ax, [y0]
        cmp ax, [yd]
        jae .y1
        clc
        jmp .y2
.y1:    stc
.y2:    mov dx, n_y
        call report

        ; ---- buttons: keypad 0 = button 1 (bit 4), keypad Enter = button 3 (bit 6)
        mov dx, 201h
        in al, dx
        mov [btn_idle], al
        DEBUG c_0dn
        mov dx, 201h
        in al, dx
        mov [btn_1], al
        mov ah, 84h
        xor dx, dx
        int 15h
        mov [btn_bios], al
        DEBUG c_0up
        DEBUG c_edn
        mov dx, 201h
        in al, dx
        mov [btn_3], al
        DEBUG c_eup
        mov dx, 201h
        in al, dx
        mov [btn_after], al
        PRINT m_btn
        mov al, [btn_idle]
        call printhex8
        mov al, ' '
        call putc
        mov al, [btn_1]
        call printhex8
        mov al, ' '
        call putc
        mov al, [btn_bios]
        call printhex8
        mov al, ' '
        call putc
        mov al, [btn_3]
        call printhex8
        mov al, ' '
        call putc
        mov al, [btn_after]
        call printhex8
        call crlf
        mov al, [btn_idle]
        and al, 0F0h
        cmp al, 0F0h
        jne .k1
        mov al, [btn_1]
        and al, 0F0h
        cmp al, 0E0h
        jne .k1
        mov al, [btn_bios]
        and al, 0F0h
        cmp al, 0E0h
        jne .k1
        mov al, [btn_3]
        and al, 0F0h
        cmp al, 0B0h
        jne .k1
        mov al, [btn_after]
        and al, 0F0h
        cmp al, 0F0h
        jne .k1
        clc
        jmp .k2
.k1:    stc
.k2:    mov dx, n_btn
        call report

        ; ---- throttle: keypad - lowers it, so bit 3 times out sooner
        DEBUG c_mdn
        DEBUG c_mup
        DEBUG c_mdn
        DEBUG c_mup
        DEBUG c_mdn
        DEBUG c_mup
        DEBUG c_mdn
        DEBUG c_mup
        mov ax, [cnt+6]
        mov [z0], ax
        call measure
        PRINT m_z
        mov ax, [z0]
        call printdec
        mov al, ' '
        call putc
        mov ax, [cnt+6]
        call printdec
        call crlf
        mov ax, [cnt+6]
        cmp ax, [z0]
        cmc
        mov dx, n_z
        call report

        ; ---- switched off: nothing connected
        DEBUG c_off
        call measure
        PRINT m_off
        call show_cnt
        mov ah, 84h
        mov dx, 1
        int 15h
        or ax, bx
        or ax, cx
        or ax, dx
        mov [b_ax], ax
        mov si, cnt
        mov cx, 4
.oc:    lodsw
        or ax, ax
        jz .o1
        cmp ax, MAXLOOP
        jae .o1
        loop .oc
        cmp word [b_ax], 0
        jne .o1
        clc
        jmp .o2
.o1:    stc
.o2:    mov dx, n_off
        call report
        jmp finish

; ax in 110..145?  CF set if not
centred:
        cmp ax, 110
        jb .n
        cmp ax, 145
        ja .n
        clc
        ret
.n:     stc
        ret

bios_axes:
        mov ah, 84h
        mov dx, 1
        int 15h
        mov [b_ax], ax
        mov [b_bx], bx
        mov [b_cx], cx
        mov [b_dx], dx
        ret

show4:
        mov ax, [b_ax]
        call printdec
        mov al, ' '
        call putc
        mov ax, [b_bx]
        call printdec
        mov al, ' '
        call putc
        mov ax, [b_cx]
        call printdec
        mov al, ' '
        call putc
        mov ax, [b_dx]
        call printdec
        call crlf
        ret

show_cnt:
        mov si, cnt
        mov cx, 4
.l:     lodsw
        call printdec
        mov al, ' '
        call putc
        loop .l
        call crlf
        ret

; fire the one-shots and count, per timer bit, how many reads saw it high
; (MAXLOOP = it never dropped). The best
; of three rounds: a round in which the host took the CPU away while a bit
; was high counts fewer reads for the same time.
measure:
        push ax
        push bx
        push cx
        push dx
        push si
        xor ax, ax
        mov [cnt], ax
        mov [cnt+2], ax
        mov [cnt+4], ax
        mov [cnt+6], ax
        mov si, 3
.round: xor ax, ax
        mov [rc], ax
        mov [rc+2], ax
        mov [rc+4], ax
        mov [rc+6], ax
        mov dx, 201h
        cli
        out dx, al
        mov cx, MAXLOOP
.l:     in al, dx
        test al, 1
        jz .n0
        inc word [rc]
.n0:    test al, 2
        jz .n1
        inc word [rc+2]
.n1:    test al, 4
        jz .n2
        inc word [rc+4]
.n2:    test al, 8
        jz .n3
        inc word [rc+6]
.n3:    loop .l
        sti
        xor bx, bx
.mx:    mov ax, [rc + bx]
        cmp ax, [cnt + bx]
        jbe .mx2
        mov [cnt + bx], ax
.mx2:   add bx, 2
        cmp bx, 8
        jb .mx
        dec si
        jnz .round
        pop si
        pop dx
        pop cx
        pop bx
        pop ax
        ret

rc      dw 0, 0, 0, 0
cnt     dw 0, 0, 0, 0
x0      dw 0
y0      dw 0
xl      dw 0
xr      dw 0
yu      dw 0
yd      dw 0
z0      dw 0
bl_x    dw 0
br_x    dw 0
b_ax    dw 0
b_bx    dw 0
b_cx    dw 0
b_dx    dw 0
btn_idle db 0
btn_1   db 0
btn_bios db 0
btn_3   db 0
btn_after db 0

c_on    db '!joyemu 1', 0
c_off   db '!joyemu 0', 0
c_4dn   db '!hostkeys 4B', 0
c_4up   db '!hostkeys CB', 0
c_6dn   db '!hostkeys 4D', 0
c_6up   db '!hostkeys CD', 0
c_8dn   db '!hostkeys 48', 0
c_8up   db '!hostkeys C8', 0
c_2dn   db '!hostkeys 50', 0
c_2up   db '!hostkeys D0', 0
c_0dn   db '!hostkeys 52', 0
c_0up   db '!hostkeys D2', 0
c_edn   db '!hostkeys E0 1C', 0
c_eup   db '!hostkeys E0 9C', 0
c_mdn   db '!hostkeys 4A', 0
c_mup   db '!hostkeys CA', 0

m_title db 'Game port / INT 15h AH=84h joystick test', 13, 10, '$'
m_bios  db 'INT 15h readings at rest (Ax Ay Bx By): $'
m_rest  db 'port 201h reads high at rest (Ax Ay Bx By): $'
m_x     db 'Ax left / centre / right: $'
m_bx    db 'INT 15h Ax left / right: $'
m_y     db 'Ay up / centre / down: $'
m_btn   db 'port 201h idle, button 1, INT 15h DX=0, button 3, released: $'
m_z     db 'By throttle before / after lowering: $'
m_off   db 'switched off (Ax Ay Bx By): $'
n_bios  db 'INT 15h axes centred, no rudder$'
n_rest  db 'one-shots time out, the unwired one as if centred$'
n_x     db 'X axis follows keypad 4 and 6$'
n_bx    db 'INT 15h X at the ends$'
n_y     db 'Y axis follows keypad 8 and 2$'
n_btn   db 'buttons read low while pressed$'
n_z     db 'throttle drives joystick B Y$'
n_off   db 'no joystick: every timer bit times out as if centred$'

%include "TEST.INC"
