; Typing numbers the way QuickBASIC programs read them. The QuickBASIC
; runtime hooks INT 9, peeks at port 60h itself (for ON KEY traps) and then
; chains to the BIOS handler, which reads port 60h again; INKEY$ takes the
; keys from the BIOS buffer through INT 16h. QBasic Gorillas also switches
; NumLock on in 40:17h first. The test types top-row digits, a dot and
; keypad digits with the keys overlapping as in fast typing, reads them back
; with INT 16h AH=01h/00h and AH=11h/10h, and checks that the program's own
; handler saw every byte. The second round has the host take the CPU away
; between the peek and the BIOS read ("!stall", the machine's clock runs on
; meanwhile): the byte in the keyboard controller must still be the one the
; interrupt was raised for, not the next one typed.
        org 100h
%include "MACROS.INC"
start:
        PRINT m_title
        mov ax, 40h
        mov es, ax
        or byte [es:17h], 20h           ; NumLock on, as Gorillas does
        mov ax, 3509h
        int 21h
        mov [old9], bx
        mov [old9+2], es
        mov ax, 2509h
        mov dx, int9
        int 21h
        mov ah, 2
        int 16h
        and al, 20h
        cmp al, 20h
        je .nl
        stc
.nl:    mov dx, n_numlock
        call report

        mov byte [fn], 0
        mov byte [stall], 0
        mov di, n_plain
        mov bp, n_plain_peek
        call round
        mov byte [fn], 10h
        mov byte [stall], 1
        mov di, n_stall
        mov bp, n_stall_peek
        call round

        push ds
        lds dx, [old9]
        mov ax, 2509h
        int 21h
        pop ds
        mov ax, 40h
        mov es, ax
        and byte [es:17h], 0DFh
        jmp finish

; one round: type the keys, read them through INT 16h function [fn],
; report under the names at di (the keys) and bp (the handler's peeks)
round:
        mov word [npeek], 0
        mov word [ngot], 0
        DEBUG c_keys
        mov ax, 40h
        mov es, ax
        mov bx, [es:6Ch]
.l:     mov ah, [fn]
        inc ah                          ; 01h / 11h: is there a key?
        int 16h
        jz .none
        mov ah, [fn]                    ; 00h / 10h: take it
        int 16h
        mov si, [ngot]
        shl si, 1
        mov [got + si], ax
        inc word [ngot]
        cmp word [ngot], NKEYS
        jb .l
        jmp .all
.none:  sti
        hlt
        mov ax, [es:6Ch]
        sub ax, bx
        cmp ax, 73                      ; 4 s
        jb .l
.all:   mov cx, 8                       ; the last break codes
        call wait_ticks
        PRINT m_got
        xor si, si
.p:     cmp si, [ngot]
        jae .p2
        push si
        shl si, 1
        mov ax, [got + si]
        pop si
        call printhex16
        mov al, ' '
        call putc
        inc si
        jmp .p
.p2:    call crlf
        clc
        cmp word [ngot], NKEYS
        jne .bad
        push ds
        pop es
        mov si, got
        push di
        mov di, expect
        mov cx, NKEYS
        repe cmpsw
        pop di
        je .k
.bad:   stc
.k:     mov dx, di
        call report

        PRINT m_peek
        xor si, si
.q:     cmp si, [npeek]
        jae .q2
        mov al, [peeks + si]
        call printhex8
        mov al, ' '
        call putc
        inc si
        jmp .q
.q2:    call crlf
        clc
        cmp word [npeek], NBYTES
        jne .bad2
        push ds
        pop es
        mov si, peeks
        push di
        mov di, typed
        mov cx, NBYTES
        repe cmpsb
        pop di
        je .k2
.bad2:  stc
.k2:    mov dx, bp
        call report
        ret

int9:   push ax
        push bx
        in al, 60h                      ; the runtime's look at the key
        mov bx, [cs:npeek]
        cmp bx, 64
        jae .s
        mov [cs:peeks + bx], al
        inc word [cs:npeek]
.s:     cmp byte [cs:stall], 0
        je .c
        push si
        push ds
        push cs
        pop ds
        mov si, c_stall
        call e9str
        pop ds
        pop si
.c:     pop bx
        pop ax
        jmp far [cs:old9]               ; the BIOS reads port 60h again

NKEYS   equ 7
NBYTES  equ 14
old9    dd 0
fn      db 0
stall   db 0
npeek   dw 0
ngot    dw 0
got     times 16 dw 0
peeks   times 64 db 0
; 4 down, 5 down, 4 up, 5 up, '.', 0 down, keypad 7 down, 0 up, keypad 7 up,
; keypad 8, Enter
typed   db 05h, 06h, 85h, 86h, 34h, 0B4h, 0Bh, 47h, 8Bh, 0C7h, 48h, 0C8h, 1Ch, 9Ch
expect  dw 0534h, 0635h, 342Eh, 0B30h, 4737h, 4838h, 1C0Dh
c_keys  db '!keys 05 06 85 86 34 B4 0B 47 8B C7 48 C8 1C 9C', 0
c_stall db '!stall 30', 0
m_title db 'QuickBASIC-style keyboard test', 13, 10, '$'
m_got   db 'INT 16h keys: $'
m_peek  db 'bytes the INT 9 hook saw: $'
n_numlock db 'NumLock set in 40:17h$'
n_plain db 'digits through INT 16h 01h/00h$'
n_stall db 'digits through INT 16h 11h/10h, host stalls$'
n_plain_peek db 'own INT 9 saw every byte$'
n_stall_peek db 'own INT 9 saw every byte, host stalls$'

%include "TEST.INC"
