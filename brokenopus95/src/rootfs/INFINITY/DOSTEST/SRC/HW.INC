; Hardware helpers for the game-technique test programs (KEENGFX, KEENSND,
; WOLFGFX, WOLFSND, LEMM, SCI, OTD, TIMING). Include after TEST.INC.
;
; Everything here talks to the ports directly, the way the engines being
; imitated do: the RTC for an independent clock, the 8254 channel 0 and 2,
; the VGA status register, the OPL2 with its register delays, the Sound
; Blaster DSP and the 8237.
;
; Result lines for the host-side checker go to the debug port:
;   "val <name> <number>"      a measurement (apps/dostest/gamecheck.py)
;   "check <name>: ok|FAIL"    every report made through check
;   "!mark <text>"             a point in the recorded sound
;   "!shot <path>"             a saved frame

        cpu 386

; ------------------------------------------------------------------ results
; like report, and the same line to the debug port.  ds:dx -> '$' name, CF = fail
check:
        pushf
        push si
        push ax
        mov si, s_check
        call e9raw
        mov si, dx
.n:     lodsb
        cmp al, '$'
        je .e
        out 0E9h, al
        jmp .n
.e:     pop ax
        pop si
        popf
        pushf
        push si
        mov si, s_okfail + 5
        jc .f
        mov si, s_okfail
.f:     call e9str
        pop si
        ; in a graphics mode the console would draw into the picture: count only
        push es
        push ax
        push 40h
        pop es
        mov al, [es:49h]
        cmp al, 3
        jbe .txt
        cmp al, 7
        je .txt
        pop ax
        pop es
        popf
        jnc .r
        inc byte [failures]
.r:     ret
.txt:   pop ax
        pop es
        popf
        jmp report

s_check  db 'check ', 0
s_okfail db ': ok', 0, ': FAIL', 0

; ds:si -> 0-terminated, no newline
e9raw:
        push ax
        push si
.l:     lodsb
        or al, al
        jz .d
        out 0E9h, al
        jmp .l
.d:     pop si
        pop ax
        ret

; eax (unsigned) -> debug port in decimal, no newline
e9dec:
        pushad
        mov ebx, 10
        xor cx, cx
.a:     xor edx, edx
        div ebx
        push dx
        inc cx
        or eax, eax
        jnz .a
.b:     pop ax
        add al, '0'
        out 0E9h, al
        loop .b
        popad
        ret

; "val <name> <eax>" to the debug port.  ds:si -> 0-terminated name
e9val:
        push si
        push ax
        mov si, s_val
        call e9raw
        pop ax
        pop si
        call e9raw
        push ax
        mov al, ' '
        out 0E9h, al
        pop ax
        call e9dec
        push ax
        mov al, 10
        out 0E9h, al
        pop ax
        ret
s_val   db 'val ', 0

; CF = eax outside [ebx, ecx]
range:
        cmp eax, ebx
        jb .no
        cmp eax, ecx
        ja .no
        clc
        ret
.no:    stc
        ret

; ------------------------------------------------------------------ command tail
; ZF clear if the command tail contains "win" (running in DOSWIN: no test
; harness behind the debug port, so nothing is injected)
is_win:
        push si
        push cx
        mov si, 81h
        movzx cx, byte [80h]
.l:     cmp cx, 3
        jb .no
        mov al, [si]
        or al, 20h
        cmp al, 'w'
        jne .nx
        mov al, [si + 1]
        or al, 20h
        cmp al, 'i'
        jne .nx
        mov al, [si + 2]
        or al, 20h
        cmp al, 'n'
        jne .nx
        or al, 1                        ; ZF clear
        jmp .d
.nx:    inc si
        dec cx
        jmp .l
.no:    xor al, al                      ; ZF set
.d:     pop cx
        pop si
        ret

; ------------------------------------------------------------------ RTC
; al <- CMOS register al (binary if the RTC is in BCD, for 0..59 values)
rtc_read:
        push dx
        mov dl, al
.u:     mov al, 0Ah
        out 70h, al
        in al, 71h
        test al, 80h                    ; update in progress
        jnz .u
        mov al, dl
        out 70h, al
        in al, 71h
        pop dx
        ret

; wait for the RTC seconds register to change (the start of a second)
rtc_sync:
        push ax
        push bx
        xor al, al
        call rtc_read
        mov bl, al
.w:     xor al, al
        call rtc_read
        cmp al, bl
        je .w
        pop bx
        pop ax
        ret

; ------------------------------------------------------------------ PIT
; channel 0: mode 3, divisor ax (0 = 65536)
pit0_set:
        push ax
        cli
        mov al, 36h
        out 43h, al
        pop ax
        push ax
        out 40h, al
        mov al, ah
        out 40h, al
        sti
        pop ax
        ret

; channel 0 at the BIOS rate (18.2 Hz) as a rate generator (mode 2), so
; its count runs down linearly once per tick and pit_stamp can use it
pit0_linear:
        push ax
        cli
        mov al, 34h
        out 43h, al
        xor al, al
        out 40h, al
        out 40h, al
        sti
        pop ax
        ret

; and back to the BIOS's square wave
pit0_bios:
        push ax
        xor ax, ax
        call pit0_set
        pop ax
        ret

; eax <- PIT counts since midnight, from the BIOS tick and channel 0 (which
; must be in pit0_linear's mode), exact to one count
pit_stamp:
        pushf
        cli
        push es
        push ebx
        push ecx
        push 40h
        pop es
        xor al, al
        out 43h, al
        in al, 40h
        mov bl, al
        in al, 40h
        mov bh, al                      ; bx = count, 65536 .. 1
        mov al, 0Ah
        out 20h, al
        in al, 20h                      ; IRR: a tick not yet taken?
        mov cl, al
        movzx eax, word [es:6Ch]
        shl eax, 16
        neg bx                          ; counts into this tick
        movzx ebx, bx
        add eax, ebx
        test cl, 1
        jz .d
        cmp ebx, 32768
        jae .d
        add eax, 65536
.d:     pop ecx
        pop ebx
        pop es
        popf
        ret

; ax <- channel 0 count (latched)
pit0_read:
        pushf
        cli
        xor al, al
        out 43h, al
        in al, 40h
        mov ah, al
        in al, 40h
        xchg al, ah
        popf
        ret

; channel 2 square wave, divisor ax, gate and speaker on
spk_on:
        push ax
        mov al, 0B6h
        out 43h, al
        pop ax
        push ax
        out 42h, al
        mov al, ah
        out 42h, al
        in al, 61h
        or al, 3
        out 61h, al
        pop ax
        ret

spk_off:
        push ax
        in al, 61h
        and al, 0FCh
        out 61h, al
        pop ax
        ret

; ------------------------------------------------------------------ interrupt vectors
; al = vector, dx = new handler (in cs), di -> dword to save the old one in
hook:
        push ax
        push bx
        push es
        push ax
        mov ah, 35h
        int 21h
        mov [di], bx
        mov [di + 2], es
        pop ax
        mov ah, 25h
        int 21h
        pop es
        pop bx
        pop ax
        ret

; al = vector, di -> saved dword
unhook:
        push ax
        push dx
        push ds
        mov ah, 25h
        lds dx, [di]
        int 21h
        pop ds
        pop dx
        pop ax
        ret

; unmask IRQ cl on the master PIC
irq_unmask:
        push ax
        mov ah, 1
        shl ah, cl
        not ah
        in al, 21h
        and al, ah
        out 21h, al
        pop ax
        ret

irq_mask:
        push ax
        mov ah, 1
        shl ah, cl
        in al, 21h
        or al, ah
        out 21h, al
        pop ax
        ret

; ------------------------------------------------------------------ VGA status
; start of the next vertical retrace
vr_wait:
        push ax
        push dx
        mov dx, 3DAh
.a:     in al, dx
        test al, 8
        jnz .a
.b:     in al, dx
        test al, 8
        jz .b
        pop dx
        pop ax
        ret

; end of the current (or next) vertical retrace
vr_end:
        push ax
        push dx
        mov dx, 3DAh
.a:     in al, dx
        test al, 8
        jz .a
.b:     in al, dx
        test al, 8
        jnz .b
        pop dx
        pop ax
        ret

; display enable (raster in the visible area)
de_wait:
        push ax
        push dx
        mov dx, 3DAh
.a:     in al, dx
        test al, 1
        jnz .a
        pop dx
        pop ax
        ret

; ZF clear if a vertical retrace has begun since the last status read
; (the status register reports a pulse that fell between two reads once)
vr_passed:
        push ax
        push dx
        mov dx, 3DAh
        in al, dx
        test al, 8
        pop dx
        pop ax
        ret

; CRTC start address = bx, written the Keen / Wolfenstein way: in display
; enable, both bytes, then the pel panning al during the next retrace
set_screen:
        push ax
        push dx
        push ax
        cli
        call de_wait
        mov dx, 3D4h
        mov al, 0Ch
        mov ah, bh
        out dx, ax
        mov al, 0Dh
        mov ah, bl
        out dx, ax
        sti
        call vr_wait
        mov dx, 3DAh
        in al, dx                       ; attribute flip-flop to index
        mov dx, 3C0h
        mov al, 33h                     ; pel panning, palette stays on
        out dx, al
        pop ax
        out dx, al
        pop dx
        pop ax
        ret

; ------------------------------------------------------------------ DAC
; program DAC entries: al = first, cx = count, ds:si -> r,g,b triples
dac_set:
        push ax
        push cx
        push dx
        push si
        mov dx, 3C8h
        out dx, al
        inc dx
        mov ax, cx
        add cx, cx
        add cx, ax
        rep outsb
        pop si
        pop dx
        pop cx
        pop ax
        ret

; attribute palette 0..15 = 0..15 and mode control al
attr_ident:
        push ax
        push cx
        push dx
        mov ah, al
        mov dx, 3DAh
        in al, dx
        mov dx, 3C0h
        xor cx, cx
.l:     mov al, cl
        out dx, al
        out dx, al
        inc cx
        cmp cx, 16
        jb .l
        mov al, 10h
        out dx, al
        mov al, ah
        out dx, al
        mov al, 20h                     ; palette on
        out dx, al
        pop dx
        pop cx
        pop ax
        ret

; ------------------------------------------------------------------ OPL2
; register ah = al, with the delays the AdLib needs (6 and 35 status reads)
opl:
        push ax
        push cx
        push dx
        mov dx, 388h
        xchg al, ah
        out dx, al
        mov cx, 6
.d1:    in al, dx
        loop .d1
        inc dx
        mov al, ah
        out dx, al
        dec dx
        mov cx, 35
.d2:    in al, dx
        loop .d2
        pop dx
        pop cx
        pop ax
        ret

; ------------------------------------------------------------------ Sound Blaster (220h, IRQ 5, DMA 1)
SB_BASE equ 220h
SB_IRQ  equ 5
SB_DMA  equ 1

; CF set if the DSP did not answer the reset
sb_reset:
        push ax
        push cx
        push dx
        mov dx, SB_BASE + 6
        mov al, 1
        out dx, al
        mov cx, 20
.d:     in al, dx
        loop .d
        xor al, al
        out dx, al
        mov cx, 2000
.w:     mov dx, SB_BASE + 0Eh
        in al, dx
        test al, 80h
        jz .n
        mov dx, SB_BASE + 0Ah
        in al, dx
        cmp al, 0AAh
        je .ok
.n:     loop .w
        stc
        jmp .r
.ok:    clc
.r:     pop dx
        pop cx
        pop ax
        ret

dsp_w:
        push cx
        push dx
        push ax
        mov dx, SB_BASE + 0Ch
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

dsp_r:
        push cx
        push dx
        mov dx, SB_BASE + 0Eh
        mov cx, 0FFFFh
.w:     in al, dx
        test al, 80h
        jnz .ok
        loop .w
.ok:    mov dx, SB_BASE + 0Ah
        in al, dx
        pop dx
        pop cx
        ret

; 8237 channel 1: linear address dl:ax (page dl), length cx bytes, mode bl
; (48h single cycle / 58h auto-init, memory to device)
dma1_prog:
        push ax
        push ax
        mov al, 5                       ; mask channel 1
        out 0Ah, al
        xor al, al
        out 0Ch, al
        mov al, bl
        out 0Bh, al
        pop ax
        out 02h, al
        mov al, ah
        out 02h, al
        mov al, dl
        out 83h, al
        mov ax, cx
        dec ax
        out 03h, al
        mov al, ah
        out 03h, al
        mov al, 1
        out 0Ah, al                     ; unmask
        pop ax
        ret

; ax <- channel 1 current count
dma1_count:
        pushf
        cli
        xor al, al
        out 0Ch, al
        in al, 03h
        mov ah, al
        in al, 03h
        xchg al, ah
        popf
        ret

; dl:ax <- linear address of ds:si
lin_ds:
        push bx
        mov ax, ds
        xor dx, dx
        mov bx, 16
        mul bx
        add ax, si
        adc dx, 0
        pop bx
        ret

; ------------------------------------------------------------------ misc
; 32-bit BIOS tick count -> eax
bios_ticks:
        push es
        push 40h
        pop es
        mov eax, [es:6Ch]
        pop es
        ret

; wait for "!keys" / mouse injection to be processed: a few ticks
settle:
        push cx
        mov cx, 2
        call wait_ticks
        pop cx
        ret
