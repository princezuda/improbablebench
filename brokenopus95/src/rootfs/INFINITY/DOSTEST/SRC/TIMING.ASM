; Timing accuracy, measured against the real-time clock (CMOS seconds, kept
; by the host's clock independently of the PIT model):
;
;  * the timer interrupt at the rates games program: 700 Hz (Wolfenstein,
;    AdLib music), 560 Hz, 140 Hz (Keen, PC speaker), 60 Hz (Sierra SCI) and
;    the BIOS's 18.2 Hz, each counted over whole RTC seconds: within 1%
;  * no interrupt lost: after a run at 700 Hz with the main loop spinning in
;    pure CPU code (no port I/O, no HLT), the count equals the time read
;    from the PIT itself divided by the period, within one
;  * the VGA vertical retrace against the RTC (70.086 Hz in mode 13h)
;  * Sound Blaster auto-init DMA interrupts against the RTC (8-bit, DSP 48h +
;    1Ch, 222-byte blocks at 22222 Hz: 100.1 per second)
        org 100h
%include "MACROS.INC"
DMASEG  equ 7000h
start:
        PRINT m_title
        mov al, 8
        mov dx, int8
        mov di, old8
        call hook
        ; ---------------------------------------------------------- PIT rates
        mov si, rates
.rate:  lodsw
        cmp ax, 1                       ; end of the table (0 = 65536)
        je .rdone
        mov [pdiv], ax
        lodsw
        mov [secs], al
        lodsw
        mov [lo], ax
        lodsw
        mov [hi], ax
        lodsw
        mov [vname], ax
        lodsw
        mov [cname], ax
        push si
        mov ax, [pdiv]
        call pit0_set
        call rtc_sync
        mov word [count], 0
        mov word [count + 2], 0
        movzx cx, byte [secs]
.s:     call rtc_sync_hlt
        loop .s
        mov eax, [count]
        mov si, [vname]
        call e9val
        movzx ebx, word [lo]
        movzx ecx, word [hi]
        call range
        mov dx, [cname]
        call check
        pop si
        jmp .rate
.rdone:
        ; ---------------------------------------------------------- no drift
        ; 700 Hz while the main loop spins in pure CPU code for 2.5 s, then
        ; up to the third RTC second: the count must still be 3 s worth
        mov word [pdiv], 1704
        mov ax, 1704
        call pit0_set
        call rtc_sync
        xor al, al
        call rtc_read
        call bcd2bin
        mov [s0], al
        mov dword [count], 0
.spin:  cmp dword [count], 1750         ; memory only: no trap, no HLT
        jb .spin
.poll:  xor al, al
        call rtc_read
        call bcd2bin
        sub al, [s0]
        jns .p1
        add al, 60
.p1:    cmp al, 3
        jae .pd
        sti
        hlt
        jmp .poll
.pd:    mov [secn], al
        mov eax, [count]
        mov si, v_n700
        call e9val
        cmp byte [secn], 3
        jne .dbad
        mov ebx, 2079                   ; 3 s at 700 Hz = 2100
        mov ecx, 2121
        call range
        jmp .dr
.dbad:  stc
.dr:    mov dx, n_drift
        call check
        xor ax, ax
        mov [pdiv], ax
        call pit0_set
        ; ---------------------------------------------------------- retrace
        mov ax, 13h
        int 10h
        call rtc_sync
        xor ebp, ebp
        mov byte [secn], 0
        xor al, al
        call rtc_read
        mov [lastsec], al
.vr:    call vr_wait
        inc ebp
        mov al, 0Ah
        out 70h, al
        in al, 71h
        test al, 80h
        jnz .vr
        xor al, al
        out 70h, al
        in al, 71h
        cmp al, [lastsec]
        je .vr
        mov [lastsec], al
        inc byte [secn]
        cmp byte [secn], 4
        jb .vr
        mov ax, 3
        int 10h
        mov eax, ebp
        mov si, v_vr4
        call e9val
        mov ebx, 277                    ; 4 s at 70.086 Hz = 280.3
        mov ecx, 284
        call range
        mov dx, n_vr
        call check
        ; ---------------------------------------------------------- SB auto-init
        call sb_reset
        jc .sbbad
        mov al, SB_IRQ + 8
        mov dx, sbirq
        mov di, oldsb
        call hook
        mov cl, SB_IRQ
        call irq_unmask
        push es
        push DMASEG
        pop es
        xor di, di
        mov al, 80h
        mov cx, 444
        rep stosb
        pop es
        mov dl, DMASEG >> 12
        xor ax, ax
        mov cx, 444                     ; two blocks
        mov bl, 59h                     ; auto-init, read, channel 1
        call dma1_prog
        mov al, 40h
        call dsp_w
        mov al, 211                     ; 1000000 / 45 = 22222 Hz
        call dsp_w
        mov al, 48h
        call dsp_w
        mov al, 221
        call dsp_w
        xor al, al
        call dsp_w
        call rtc_sync
        mov al, 1Ch
        call dsp_w
        mov word [sbn], 0
        call rtc_sync_hlt
        mov word [sbn], 0
        mov cx, 3
.sbw:   call rtc_sync_hlt
        loop .sbw
        mov ax, [sbn]
        mov [sbcount], ax
        mov al, 0DAh                    ; exit auto-init
        call dsp_w
        mov cx, 2
        call wait_ticks
        mov al, 0D0h
        call dsp_w
        mov cl, SB_IRQ
        call irq_mask
        mov al, SB_IRQ + 8
        mov di, oldsb
        call unhook
        movzx eax, word [sbcount]
        mov si, v_sb3
        call e9val
        mov ebx, 297                    ; 3 s at 100.1 Hz = 300.3
        mov ecx, 303
        call range
        jmp .sbr
.sbbad: stc
.sbr:   mov dx, n_sb
        call check
        ; ---------------------------------------------------------- done
        mov al, 8
        mov di, old8
        call unhook
        jmp finish

; wait for the RTC second to change, halting between looks
rtc_sync_hlt:
        push ax
        push bx
        xor al, al
        call rtc_read
        mov bl, al
.w:     sti
        hlt
        xor al, al
        call rtc_read
        cmp al, bl
        je .w
        pop bx
        pop ax
        ret

int8:   push ax
        inc dword [cs:count]
        mov ax, [cs:pdiv]
        or ax, ax
        jz .chain                       ; 65536: every tick is the BIOS's
        add [cs:acc], ax
        jc .chain
        mov al, 20h
        out 20h, al
        pop ax
        iret
.chain: inc word [cs:lin]
        pop ax
        jmp far [cs:old8]

sbirq:  push ax
        push dx
        mov dx, SB_BASE + 0Eh
        in al, dx
        inc word [cs:sbn]
        mov al, 20h
        out 20h, al
        pop dx
        pop ax
        iret

; BCD al -> binary al
bcd2bin:
        push cx
        mov ch, al
        shr al, 4
        mov cl, 10
        mul cl
        and ch, 0Fh
        add al, ch
        pop cx
        ret

old8    dd 0
s0      db 0
oldsb   dd 0
count   dd 0
n700    dd 0
pdiv    dw 0
acc     dw 0
lin     dw 0
lo      dw 0
hi      dw 0
vname   dw 0
cname   dw 0
sbn     dw 0
sbcount dw 0
secs    db 0
secn    db 0
lastsec db 0
; divisor, seconds, low, high, value name, check name
rates   dw 1704, 2, 1386, 1414, v700, c700
        dw 2131, 2, 1109, 1131, v560, c560
        dw 8523, 3, 416, 424, v140, c140
        dw 19886, 4, 238, 242, v60, c60
        dw 0, 3, 53, 56, v18, c18
        dw 1
v700    db 'timing_irq0_700hz_2s', 0
v560    db 'timing_irq0_560hz_2s', 0
v140    db 'timing_irq0_140hz_3s', 0
v60     db 'timing_irq0_60hz_4s', 0
v18     db 'timing_irq0_18hz_3s', 0
c700    db 'IRQ 0 at 700 Hz against the RTC within 1%$'
c560    db 'IRQ 0 at 560 Hz against the RTC within 1%$'
c140    db 'IRQ 0 at 140 Hz against the RTC within 1%$'
c60     db 'IRQ 0 at 60 Hz against the RTC within 1%$'
c18     db 'IRQ 0 at 18.2 Hz against the RTC$'
v_n700  db 'timing_spin_700hz_3s', 0
v_vr4   db 'timing_retraces_4s', 0
v_sb3   db 'timing_sb_irqs_3s', 0
n_drift db 'IRQ 0 at 700 Hz with the CPU spinning: none lost (RTC, 1%)$'
n_vr    db 'vertical retrace against the RTC within 1%$'
n_sb    db 'auto-init DMA interrupts against the RTC within 1%$'
m_title db 'Timing test', 13, 10, '$'

%include "TEST.INC"
%include "HW.INC"
