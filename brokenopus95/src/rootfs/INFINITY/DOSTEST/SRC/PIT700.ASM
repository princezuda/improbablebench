; PIT channel 0 reprogrammed to 700 Hz (divisor 1704) with the program's own
; INT 8 handler, chaining to the BIOS at the original 18.2 Hz rate the way
; games do. Counts interrupts over 18 BIOS ticks (0.989 s): expect ~692.
        org 100h
%include "MACROS.INC"
DIVISOR equ 1704
start:
        PRINT m_title
        mov ax, 3508h
        int 21h
        mov [old8], bx
        mov [old8+2], es
        mov ax, 2508h
        mov dx, int8
        int 21h
        cli
        mov al, 36h
        out 43h, al
        mov ax, DIVISOR
        out 40h, al
        mov al, ah
        out 40h, al
        sti
        call sync_tick
        mov word [count], 0
        mov cx, 18
        call wait_ticks
        mov ax, [count]
        mov [result], ax
        ; channel 0 back to 18.2 Hz and the vector back to the BIOS
        cli
        mov al, 36h
        out 43h, al
        xor al, al
        out 40h, al
        out 40h, al
        sti
        push ds
        lds dx, [old8]
        mov ax, 2508h
        int 21h
        pop ds
        ; read-back of the counter must move
        mov al, 0
        out 43h, al
        in al, 40h
        mov ah, al
        in al, 40h
        xchg al, ah
        mov bx, ax
        mov cx, 20000
.d:     loop .d
        mov al, 0
        out 43h, al
        in al, 40h
        mov ah, al
        in al, 40h
        xchg al, ah
        mov [lat2], ax
        mov [lat1], bx
        PRINT m_lat
        mov ax, [lat1]
        call printhex16
        mov al, ' '
        call putc
        mov ax, [lat2]
        call printhex16
        call crlf
        mov ax, [lat2]
        cmp ax, [lat1]
        clc
        jne .mv
        stc
.mv:    mov dx, n_latch
        call report
        PRINT m_count
        mov ax, [result]
        call printdec
        call crlf
        mov ax, [result]
        cmp ax, 640
        jb .bad
        cmp ax, 745
        ja .bad
        clc
        jmp .r
.bad:   stc
.r:     mov dx, n_rate
        call report
        jmp finish

int8:   push ax
        inc word [cs:count]
        add word [cs:acc], DIVISOR
        jc .chain
        mov al, 20h
        out 20h, al
        pop ax
        iret
.chain: pop ax
        jmp far [cs:old8]

old8    dd 0
acc     dw 0
count   dw 0
result  dw 0
lat1    dw 0
lat2    dw 0
m_lat   db 'counter latched twice: $'
m_title db 'PIT 700 Hz test', 13, 10, '$'
m_count db 'IRQ 0 count in 18 BIOS ticks: $'
n_latch db 'counter latch moves$'
n_rate  db 'IRQ 0 rate near 700 Hz$'

%include "TEST.INC"
