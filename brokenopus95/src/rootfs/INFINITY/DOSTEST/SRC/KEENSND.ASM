; Commander Keen 4-6 style input and sound, done the way the id engine does:
;
;  * its own INT 9 handler reading port 60h, acknowledging through port 61h
;    and the PIC, fed with scancodes (extended ones too) injected through
;    the keyboard controller's "write output buffer" command (D2h) and, in
;    the test VM, from the host keyboard path ("!keys"); a second handler
;    peeks at port 60h and chains to the BIOS, which must still see the key
;  * the timer reprogrammed to 140 Hz with the program's INT 8 driving PC
;    speaker sound effects: every tick writes a new channel 2 divisor, the
;    BIOS still gets its 18.2 Hz through an accumulator. The OUT2 bit of
;    port 61h is counted to measure the tone, and the recording is checked
;    for the two notes (523.25 and 783.99 Hz) after their marks
;  * AdLib detection exactly as SD_Startup does it: timer 1 at FFh started
;    with 21h, a 100 us delay from a loop calibrated against the timer, the
;    status must go from 00h to C0h; timer 2 measured against the 140 Hz
;    clock; then a pure 440 Hz sine note on channel 0
        org 100h
%include "MACROS.INC"
RATE    equ 140
DIV140  equ 8523                        ; 1193182 / 140
start:
        PRINT m_title
        call is_win
        setnz byte [win]
        ; ---------------------------------------------------------- keyboard
        mov al, 9
        mov dx, int9
        mov di, old9
        call hook
        mov si, keys1
        mov cx, 8
.k1:    lodsb
        call kbc_inject
        loop .k1
        call settle
        mov si, codes
        mov di, keys1
        mov cx, 8
        push ds
        pop es
        repe cmpsb
        je .k1ok
        stc
.k1ok:  mov dx, n_kbc
        call check
        mov al, [same]
        cmp al, 0
        clc
        je .k2
        stc
.k2:    mov dx, n_twice
        call check
        movzx eax, word [count]
        mov si, v_codes
        call e9val
        cmp byte [win], 0
        jne .nohost
        mov word [count], 0
        DEBUG c_keys
        mov cx, 4
        call wait_ticks
        cmp word [count], 2
        jne .hbad
        cmp word [codes], 9F1Fh
        je .hok
.hbad:  stc
.hok:   mov dx, n_host
        call check
.nohost:
        ; the chaining handler: 'a' make and break through the BIOS
        mov al, 9
        mov di, old9
        call unhook
        mov al, 9
        mov dx, int9c
        mov di, old9
        call hook
        mov ah, 0Ch                     ; flush the BIOS buffer
        xor al, al
        int 21h
        mov al, 1Eh
        call kbc_inject
        mov al, 9Eh
        call kbc_inject
        call settle
        mov ah, 1
        int 16h
        jz .cbad
        xor ah, ah
        int 16h
        cmp ax, 1E61h
        jne .cbad
        cmp byte [peek], 1Eh
        je .cok
.cbad:  stc
.cok:   mov dx, n_chain
        call check
        mov al, 9
        mov di, old9
        call unhook
        ; ---------------------------------------------------------- speaker
        mov al, 8
        mov dx, int8
        mov di, old8
        call hook
        cli
        mov al, 34h                     ; channel 0: rate generator, 140 Hz
        out 43h, al
        mov ax, DIV140
        out 40h, al
        mov al, ah
        out 40h, al
        sti
        mov al, 0B6h                    ; channel 2: square wave, set once
        out 43h, al
        mov ax, [tone]
        out 42h, al
        mov al, ah
        out 42h, al
        call tick_sync
        mov word [sndpos], tone
        DEBUG c_mark1
        ; time OUT2's rising edges between ticks 10 and 60 of the first note
        ; with channel 0; the median interval is the period (an edge lost
        ; while the host had the CPU only makes one interval longer)
        mov ax, [ticks]
        add ax, 10
.s0:    cmp [ticks], ax
        jb .s0
        add ax, 50
        mov [tend], ax
        xor bp, bp                      ; intervals stored
        mov dword [lastedge], 0
        in al, 61h
        and al, 20h
        mov [lvl], al
.s1:    in al, 61h
        and al, 20h
        cmp al, [lvl]
        je .s2
        mov [lvl], al
        or al, al
        jz .s2
        call stamp140
        mov ebx, eax
        xchg ebx, [lastedge]
        or ebx, ebx
        jz .s2
        sub eax, ebx
        cmp bp, 255
        jae .s2
        mov di, bp
        add di, di
        mov [ivals + di], ax
        inc bp
.s2:    mov ax, [ticks]
        cmp ax, [tend]
        jb .s1
        mov [nivals], bp
        movzx eax, bp
        mov si, v_out2n
        call e9val
        call median
        movzx eax, ax
        mov si, v_out2
        call e9val
        mov ebx, 2257                   ; 2280 counts (523.3 Hz) +- 1%
        mov ecx, 2303
        call range
        jnc .s2ok
        stc
.s2ok:  mov dx, n_out2
        call check
.s3:    cmp word [sndpos], tone + 2 * 70
        jb .s3
        DEBUG c_mark2
.s4:    cmp word [sndpos], 0
        jne .s4
        call spk_off
        ; ---------------------------------------------------------- AdLib
        call calibrate
        mov ax, 0460h                   ; reset both timers
        call opl
        mov ax, 0480h                   ; reset the IRQ flags
        call opl
        mov dx, 388h
        in al, dx
        mov [ostat1], al
        mov ax, 02FFh                   ; timer 1 = FFh
        call opl
        mov ax, 0421h                   ; start timer 1
        call opl
        mov cx, 100
        call udelay
        mov dx, 388h
        in al, dx
        mov [ostat2], al
        mov ax, 0460h
        call opl
        mov ax, 0480h
        call opl
        movzx eax, byte [ostat2]
        mov si, v_st2
        call e9val
        mov al, [ostat1]
        and al, 0E0h
        jnz .abad
        mov al, [ostat2]
        and al, 0E0h
        cmp al, 0C0h
        je .aok
.abad:  stc
.aok:   mov dx, n_detect
        call check
        ; timer 2: (256 - 1) * 320 us = 81.6 ms = 11.4 ticks at 140 Hz
        mov ax, 0301h
        call opl
        call tick_sync
        mov bx, [ticks]
        mov ax, 0442h                   ; start timer 2, timer 1 masked
        call opl
        mov dx, 388h
        mov cx, [ticks]
.t2:    in al, dx
        test al, 20h
        jnz .t2d
        mov ax, [ticks]
        sub ax, bx
        cmp ax, 40
        jb .t2
.t2d:   mov ax, [ticks]
        sub ax, bx
        movzx eax, ax
        mov [t2ticks], ax
        mov si, v_t2
        call e9val
        mov ebx, 10
        mov ecx, 13
        call range
        mov dx, n_t2
        call check
        mov ax, 0460h
        call opl
        mov ax, 0480h
        call opl
        ; a sine: carrier only (additive, modulator silent), 440 Hz
        mov si, note
.n:     lodsw
        or ax, ax
        jz .np
        call opl
        jmp .n
.np:    mov ax, 0B032h                  ; key on, block 4, F-number 244h
        call opl
        DEBUG c_mark3
        mov cx, 84                      ; 0.6 s
        call wait140
        mov ax, 0B012h
        call opl
        mov cx, 20
        call wait140
        ; ---------------------------------------------------------- restore
        xor ax, ax
        call pit0_set
        mov al, 8
        mov di, old8
        call unhook
        jmp finish

; ------------------------------------------------------------------ keyboard
; al -> the keyboard controller's output buffer (as if the keyboard sent it),
; then wait for our handler to take it
kbc_inject:
        push ax
        push bx
        push cx
        mov bl, al
        mov bh, [count]
.w1:    in al, 64h
        test al, 2
        jnz .w1
        mov al, 0D2h
        out 64h, al
.w2:    in al, 64h
        test al, 2
        jnz .w2
        mov al, bl
        out 60h, al
        mov cx, 18
.w3:    cmp [count], bh
        jne .d
        push cx
        mov cx, 1
        call wait_ticks
        pop cx
        loop .w3
.d:     pop cx
        pop bx
        pop ax
        ret

int9:   push ax
        push bx
        in al, 60h
        mov ah, al
        in al, 60h                      ; a second read returns the same byte
        cmp al, ah
        je .s
        mov byte [cs:same], 1
.s:     mov bx, [cs:count]
        cmp bx, 32
        jae .full
        mov [cs:codes + bx], al
        inc word [cs:count]
.full:  in al, 61h
        or al, 80h
        out 61h, al
        and al, 7Fh
        out 61h, al
        mov al, 20h
        out 20h, al
        pop bx
        pop ax
        iret

int9c:  push ax
        in al, 60h
        inc word [cs:count]
        cmp al, 80h
        jae .c
        mov [cs:peek], al
.c:     pop ax
        jmp far [cs:old9]

; ------------------------------------------------------------------ timer
int8:   push ax
        push bx
        inc word [cs:ticks]
        mov bx, [cs:sndpos]
        or bx, bx
        jz .ns
        mov ax, [cs:bx]
        or ax, ax
        jz .off
        out 42h, al
        mov al, ah
        out 42h, al
        in al, 61h
        or al, 3
        out 61h, al
        add word [cs:sndpos], 2
        jmp .ns
.off:   in al, 61h
        and al, 0FCh
        out 61h, al
        mov word [cs:sndpos], 0
.ns:    add word [cs:acc], DIV140
        jc .chain
        mov al, 20h
        out 20h, al
        pop bx
        pop ax
        iret
.chain: pop bx
        pop ax
        jmp far [cs:old8]

; eax <- channel 0 counts since the 140 Hz clock started (mode 2, linear)
stamp140:
        pushf
        cli
        push ebx
        push cx
        xor al, al
        out 43h, al
        in al, 40h
        mov bl, al
        in al, 40h
        mov bh, al
        mov al, 0Ah
        out 20h, al
        in al, 20h
        mov cl, al
        movzx ebx, bx
        neg ebx
        add ebx, DIV140                 ; counts into this period
        movzx eax, word [ticks]
        test cl, 1
        jz .n
        cmp ebx, DIV140 / 2
        jae .n
        inc eax                         ; the counter wrapped, the tick is pending
.n:     push edx
        mov edx, DIV140
        mul edx
        pop edx
        add eax, ebx
        pop cx
        pop ebx
        popf
        ret

; median of the nivals words at ivals -> ax (insertion sort in place)
median:
        mov cx, [nivals]
        cmp cx, 1
        jbe .one
        mov si, 2
.o:     mov ax, [ivals + si]
        mov di, si
.i:     or di, di
        jz .put
        cmp [ivals + di - 2], ax
        jbe .put
        mov bx, [ivals + di - 2]
        mov [ivals + di], bx
        sub di, 2
        jmp .i
.put:   mov [ivals + di], ax
        add si, 2
        mov ax, cx
        add ax, ax
        cmp si, ax
        jb .o
.one:   ; an edge lost while the host had the CPU makes an interval of two
        ; or three periods: the period is the median of the shortest
        ; cluster, the intervals within half of the tenth percentile's value
        mov ax, cx
        xor dx, dx
        mov bx, 10
        div bx
        mov si, ax
        add si, si
        mov bx, [ivals + si]            ; p10
        mov ax, bx
        shr ax, 1
        mov dx, bx
        add dx, ax                      ; 1.5 p10
        sub bx, ax                      ; 0.5 p10
        xor si, si                      ; first index in the cluster
.lo:    cmp si, cx
        jae .mid
        mov di, si
        add di, di
        cmp [ivals + di], bx
        jae .hi0
        inc si
        jmp .lo
.hi0:   mov di, si                      ; one past the last in it
.hi:    cmp di, cx
        jae .mid
        push di
        add di, di
        cmp [ivals + di], dx
        pop di
        ja .mid
        inc di
        jmp .hi
.mid:   cmp di, si
        ja .m1
        mov di, cx                      ; no cluster: the plain median
        xor si, si
.m1:    add si, di
        and si, 0FFFEh                  ; (first + end) / 2 entries, as bytes
        mov ax, [ivals + si]
        ret

tick_sync:
        push ax
        mov ax, [ticks]
.w:     sti
        hlt
        cmp ax, [ticks]
        je .w
        pop ax
        ret

; wait cx ticks of the 140 Hz clock
wait140:
        push ax
        mov ax, [ticks]
.w:     sti
        hlt
        push ax
        neg ax
        add ax, [ticks]
        cmp ax, cx
        pop ax
        jb .w
        pop ax
        ret

; the delay loop the id engine calibrates: iterations of a memory-polling
; loop per timer tick
calibrate:
        call tick_sync
        mov bx, [ticks]
        xor ecx, ecx
.l:     inc ecx
        cmp [ticks], bx
        je .l
        mov [loops], ecx
        mov eax, ecx
        mov si, v_loops
        call e9val
        ret

; wait cx microseconds with the calibrated loop
udelay:
        push eax
        push ecx
        push edx
        movzx eax, cx
        mul dword [loops]               ; us * loops per tick
        mov ecx, 1000000 / RATE
        div ecx
        mov ecx, eax
        inc ecx
        mov bx, [ticks]
.l:     dec ecx
        jz .d
        cmp [ticks], bx
        jmp .l
.d:     pop edx
        pop ecx
        pop eax
        ret

win     db 0
lvl     db 0
tend    dw 0
nivals  dw 0
lastedge dd 0
same    db 0
peek    db 0
ostat1     db 0
ostat2     db 0
old9    dd 0
old8    dd 0
acc     dw 0
ticks   dw 0
sndpos  dw 0
t2ticks dw 0
loops   dd 0
count   dw 0
codes   times 32 db 0
keys1   db 1Eh, 9Eh, 0E0h, 4Bh, 0E0h, 0CBh, 2Ah, 0AAh
tone    times 70 dw 2280                ; 523.3 Hz
        times 70 dw 1522                ; 783.9 Hz
        dw 0
note    dw 2001h, 2321h                 ; multiple 1, carrier sustained
        dw 403Fh, 4300h                 ; modulator silent, carrier full
        dw 60F0h, 63F0h                 ; attack 15, decay 0
        dw 8000h, 8300h                 ; sustain level max, release 0
        dw 0E000h, 0E300h               ; sine
        dw 0C001h                       ; additive, no feedback
        dw 0A044h                       ; F-number low byte
        dw 0
m_title db 'Keen-style keyboard / PC speaker / AdLib test', 13, 10, '$'
n_kbc   db 'scancodes from the controller through our own INT 9$'
n_twice db 'port 60h reads the same byte twice$'
n_host  db 'host keys through our own INT 9$'
n_chain db 'peek and chain to the BIOS INT 9$'
n_out2  db 'PC speaker OUT2 toggles at 523 Hz$'
n_detect db 'AdLib detected through timer 1 (00h then C0h)$'
n_t2    db 'OPL timer 2 period (81.6 ms)$'
v_codes db 'keensnd_kbc_codes', 0
v_out2  db 'keensnd_out2_period_pit', 0
v_out2n db 'keensnd_out2_edges', 0
v_st2   db 'keensnd_opl_status', 0
v_t2    db 'keensnd_opl_t2_ticks', 0
v_loops db 'keensnd_delay_loops_per_tick', 0
c_keys  db '!keys 1F 9F', 0
c_mark1 db '!mark keen speaker 523', 0
c_mark2 db '!mark keen speaker 784', 0
c_mark3 db '!mark keen adlib 440', 0

%include "TEST.INC"
%include "HW.INC"
ivals   times 256 dw 0
