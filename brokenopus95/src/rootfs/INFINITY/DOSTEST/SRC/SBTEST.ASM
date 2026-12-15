; Sound Blaster: BLASTER variable, DSP reset and version, then 8-bit
; auto-initialised DMA playback at 22050 Hz in 256-byte blocks with the
; program's own IRQ handler. Counts block interrupts for 18 BIOS ticks
; (0.989 s): expect about 85.
        org 100h
%include "MACROS.INC"
BLOCK   equ 256
start:
        PRINT m_title
        call parse_blaster
        PRINT m_base
        mov ax, [base]
        call printhex16
        PRINT m_irq
        mov al, [irq]
        xor ah, ah
        call printdec
        PRINT m_dma
        mov al, [dma]
        xor ah, ah
        call printdec
        call crlf
        ; reset
        mov dx, [base]
        add dx, 6
        mov al, 1
        out dx, al
        mov cx, 50
.rd:    in al, dx
        loop .rd
        xor al, al
        out dx, al
        mov cx, 1000
.rw:    mov dx, [base]
        add dx, 0Eh
        in al, dx
        test al, 80h
        jz .rn
        sub dx, 4
        in al, dx
        cmp al, 0AAh
        je .rok
.rn:    loop .rw
        stc
        jmp .rr
.rok:   clc
.rr:    mov dx, n_reset
        call report
        mov al, 0E1h
        call dsp_write
        call dsp_read
        mov [ver+1], al
        call dsp_read
        mov [ver], al
        PRINT m_ver
        mov ax, [ver]
        call printhex16
        call crlf
        cmp byte [ver+1], 4
        jae .v
        stc
.v:     mov dx, n_ver
        call report
        ; a square wave in a buffer that does not cross a 64 KB page
        mov ax, cs
        mov dx, cs
        shl ax, 4
        shr dx, 12
        add ax, buffer
        adc dx, 0
        mov bx, ax
        add bx, BLOCK*2
        jnc .pg
        add ax, BLOCK*2                 ; use the second copy instead
        adc dx, 0
.pg:    mov [dma_lo], ax
        mov [dma_page], dl
        mov di, ax
        sub di, [lin_base]
        push ds
        pop es
        mov cx, BLOCK*2
        xor bx, bx
.sq:    mov al, 0C0h
        test bl, 20h
        jz .sq2
        mov al, 40h
.sq2:   stosb
        inc bx
        loop .sq
        ; IRQ vector and PIC mask
        mov al, [irq]
        add al, 8
        mov [vec], al
        mov ah, 35h
        int 21h
        mov [oldv], bx
        mov [oldv+2], es
        mov al, [vec]
        mov ah, 25h
        mov dx, sbirq
        int 21h
        mov cl, [irq]
        mov ah, 1
        shl ah, cl
        not ah
        in al, 21h
        and al, ah
        out 21h, al
        mov ax, [base]
        add ax, 0Eh
        mov [ackport], ax
        ; DMA channel 1: single mode, auto-init, memory to device
        mov al, [dma]
        or al, 4
        out 0Ah, al                     ; mask
        xor al, al
        out 0Ch, al                     ; clear the flip-flop
        mov al, [dma]
        or al, 58h
        out 0Bh, al
        movzx dx, byte [dma]
        shl dx, 1                       ; address port = channel * 2
        mov ax, [dma_lo]
        out dx, al
        mov al, ah
        out dx, al
        inc dx                          ; count port
        mov ax, BLOCK*2 - 1
        out dx, al
        mov al, ah
        out dx, al
        movzx bx, byte [dma]
        shl bx, 1
        mov dx, [page_ports + bx]
        and dx, 0FFh
        mov al, [dma_page]
        out dx, al
        mov al, [dma]
        out 0Ah, al                     ; unmask
        ; DSP: speaker on, time constant, block size, start
        mov al, 0D1h
        call dsp_write
        mov al, 40h
        call dsp_write
        mov al, 256 - 1000000 / 22050
        call dsp_write
        mov al, 48h
        call dsp_write
        mov al, (BLOCK - 1) & 0FFh
        call dsp_write
        mov al, (BLOCK - 1) >> 8
        call dsp_write
        call sync_tick
        mov word [count], 0
        mov al, 1Ch
        call dsp_write
        mov cx, 18
        call wait_ticks
        mov ax, [count]
        mov [result], ax
        ; the DMA current address must be moving through the buffer
        xor al, al
        out 0Ch, al
        movzx dx, byte [dma]
        shl dx, 1
        in al, dx
        mov ah, al
        in al, dx
        xchg al, ah
        mov [dma_now], ax
        ; stop: exit auto-init, halt, speaker off
        mov al, 0DAh
        call dsp_write
        mov al, 0D0h
        call dsp_write
        mov al, 0D3h
        call dsp_write
        mov al, [dma]
        or al, 4
        out 0Ah, al
        mov cl, [irq]
        mov ah, 1
        shl ah, cl
        in al, 21h
        or al, ah
        out 21h, al
        push ds
        mov al, [vec]
        lds dx, [oldv]
        mov ah, 25h
        int 21h
        pop ds
        PRINT m_count
        mov ax, [result]
        call printdec
        call crlf
        mov ax, [result]
        cmp ax, 70
        jb .bad
        cmp ax, 100
        ja .bad
        clc
        jmp .r
.bad:   stc
.r:     mov dx, n_irq
        call report
        PRINT m_now
        mov ax, [dma_now]
        call printhex16
        mov al, ' '
        call putc
        mov ax, [dma_lo]
        call printhex16
        call crlf
        mov ax, [dma_now]
        sub ax, [dma_lo]
        cmp ax, BLOCK*2
        cmc                             ; CF = outside the buffer
.in:    mov dx, n_addr
        call report
        jmp finish

sbirq:  push ax
        push dx
        mov dx, [cs:ackport]
        in al, dx                       ; acknowledge the 8-bit interrupt
        inc word [cs:count]
        mov al, 20h
        out 20h, al
        pop dx
        pop ax
        iret

dsp_write:
        push cx
        push dx
        push ax
        mov dx, [base]
        add dx, 0Ch
        mov cx, 0FFFFh
.w:     in al, dx
        test al, 80h
        jz .ok
        loop .w
.ok:    pop ax
        out dx, al
        pop dx
        pop cx
        ret

dsp_read:
        push cx
        push dx
        mov dx, [base]
        add dx, 0Eh
        mov cx, 0FFFFh
.w:     in al, dx
        test al, 80h
        jnz .ok
        loop .w
.ok:    sub dx, 4
        in al, dx
        pop dx
        pop cx
        ret

; BLASTER=A220 I5 D1 ... from the environment
parse_blaster:
        mov ax, cs
        shl ax, 4
        mov [lin_base], ax
        mov es, [2Ch]
        xor di, di
.var:   cmp byte [es:di], 0
        je .none
        mov si, s_blaster
        push di
        mov cx, 8
        repe cmpsb
        je .found
        pop di
.skip:  inc di
        cmp byte [es:di - 1], 0
        jne .skip
        jmp .var
.found: add sp, 2
.tok:   mov al, [es:di]
        or al, al
        jz .done
        inc di
        and al, 0DFh
        cmp al, 'A'
        je .a
        cmp al, 'I'
        je .i
        cmp al, 'D'
        je .d
        jmp .tok
.a:     call hexnum
        mov [base], ax
        jmp .tok
.i:     call decnum
        mov [irq], al
        jmp .tok
.d:     call decnum
        mov [dma], al
        jmp .tok
.none:
.done:  ret

hexnum: xor ax, ax
.l:     mov bl, [es:di]
        cmp bl, '0'
        jb .e
        cmp bl, '9'
        jbe .dig
        and bl, 0DFh
        cmp bl, 'A'
        jb .e
        cmp bl, 'F'
        ja .e
        sub bl, 'A' - 10
        jmp .n
.dig:   sub bl, '0'
.n:     shl ax, 4
        or al, bl
        inc di
        jmp .l
.e:     ret

decnum: xor ax, ax
.l:     mov bl, [es:di]
        sub bl, '0'
        cmp bl, 9
        ja .e
        mov bh, 10
        mul bh
        add al, bl
        inc di
        jmp .l
.e:     ret

base    dw 220h
irq     db 5
dma     db 1
vec     db 0
ver     dw 0
oldv    dd 0
ackport dw 0
count   dw 0
result  dw 0
dma_lo  dw 0
dma_now dw 0
dma_page db 0
lin_base dw 0
page_ports dw 87h, 83h, 81h, 82h
s_blaster db 'BLASTER='
m_title db 'Sound Blaster test', 13, 10, '$'
m_base  db 'BLASTER: base $'
m_irq   db ' irq $'
m_dma   db ' dma $'
m_ver   db 'DSP version: $'
m_count db 'block interrupts in 18 ticks: $'
m_now   db 'DMA current address: $'
n_reset db 'DSP reset$'
n_ver   db 'DSP version 4.xx$'
n_irq   db 'auto-init DMA interrupts near 86 per second$'
n_addr  db 'DMA address inside the buffer$'

%include "TEST.INC"
        align 2
buffer  times BLOCK*4 db 80h
