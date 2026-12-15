; AdLib / OPL detection the usual way (timer 1 overflow seen in the status
; port), then a short two-operator note. Exit code 0 = found.
        org 100h
%include "MACROS.INC"
start:
        PRINT m_title
        mov ax, 6004h                   ; reset both timers
        call opl
        mov ax, 8004h                   ; reset the IRQ flags
        call opl
        mov dx, 388h
        in al, dx
        mov [s1], al
        mov ax, 0FF02h                  ; timer 1 count
        call opl
        mov ax, 2104h                   ; start timer 1
        call opl
        mov cx, 2                       ; well over the 80 us it needs
        call wait_ticks
        mov dx, 388h
        in al, dx
        mov [s2], al
        mov ax, 6004h
        call opl
        mov ax, 8004h
        call opl
        PRINT m_status
        mov al, [s1]
        call printhex8
        mov al, ' '
        call putc
        mov al, [s2]
        call printhex8
        call crlf
        mov al, [s1]
        and al, 0E0h
        jnz .no
        mov al, [s2]
        and al, 0E0h
        cmp al, 0C0h
        jne .no
        PRINT m_found
        ; a note: operator 1 modulator / operator 4 carrier of channel 0
        mov si, note
.n:     lodsw
        or ax, ax
        jz .play
        call opl
        jmp .n
.play:  mov ax, 31B0h                   ; key on, block 4
        call opl
        mov cx, 9
        call wait_ticks
        mov ax, 11B0h                   ; key off
        call opl
        clc
        jmp .r
.no:    PRINT m_nf
        stc
.r:     mov dx, n_det
        call report
        jmp finish

; ah = value, al = register
opl:    push ax
        push cx
        push dx
        mov dx, 388h
        out dx, al
        mov cx, 6
.a:     in al, dx
        loop .a
        inc dx
        mov al, ah
        out dx, al
        dec dx
        mov cx, 35
.b:     in al, dx
        loop .b
        pop dx
        pop cx
        pop ax
        ret

note    dw 0120h, 1040h, 0F060h, 7780h, 0123h, 0043h, 0F063h, 7783h, 98A0h, 0
s1      db 0
s2      db 0
m_title db 'AdLib test', 13, 10, '$'
m_status db 'status before/after timer: $'
m_found db 'AdLib found, playing a note', 13, 10, '$'
m_nf    db 'AdLib not found', 13, 10, '$'
n_det   db 'OPL detection$'

%include "TEST.INC"
