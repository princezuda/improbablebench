; Wolfenstein 3-D style sound, memory and mouse, done the way its engine does:
;
;  * the timer reprogrammed to 560 Hz with the program's own INT 8 playing
;    AdLib music from it (register writes at given ticks), the BIOS clock
;    kept at 18.2 Hz through an accumulator
;  * digitized sound on the Sound Blaster at the same time: single-cycle
;    8-bit DMA (DSP 14h) in 512-byte blocks, the interrupt at the end of each
;    block programming the 8237 and the DSP for the next one at once. The
;    block interrupts are timed against the PIT (median interval and the
;    whole run), and the recording must hold the 868 Hz digitized tone and
;    the two music notes (440 then 659 Hz) after their marks
;  * EMS 4.0: a megabyte in 64 pages, every logical page written through the
;    page frame and read back in a different mapping order, map save/restore
;  * XMS 3.0: a megabyte block, conventional memory moved in and out of it
;  * the mouse through INT 33h: reset, limits, position, the motion counters
;    and an event handler (in the test VM, with motion and a click injected)
        org 100h
%include "MACROS.INC"
DIV560  equ 2131                        ; 1193182 / 2131 = 559.9 Hz
DMASEG  equ 7000h                       ; DMA buffer at linear 70000h
XBUF    equ 8000h                       ; XMS transfer buffer
TC      equ 70h                         ; 1000000 / (256 - 112) = 6944.4 Hz
BLOCK   equ 512
NBLOCKS equ 16
start:
        PRINT m_title
        call is_win
        setnz byte [win]
        call ems_test
        call xms_test
        call mouse_test
        call sound_test
        jmp finish

; ------------------------------------------------------------------ sound
sound_test:
        call sb_reset
        cmc
        cmc
        mov dx, n_reset
        call check
        ; a sine at 1/8 of the sample rate, +-64 around 80h
        push es
        mov ax, DMASEG
        mov es, ax
        xor di, di
        mov cx, BLOCK / 8
.sn:    mov si, sine8
        push cx
        mov cx, 8
        rep movsb
        pop cx
        loop .sn
        pop es
        ; AdLib channel 0: a sine voice; channel setup through the ISR's song
        mov si, voice
.v:     lodsw
        or ax, ax
        jz .v2
        call opl
        jmp .v
.v2:    ; timer and IRQ handlers
        mov al, 8
        mov dx, int8
        mov di, old8
        call hook
        mov al, SB_IRQ + 8
        mov dx, sbirq
        mov di, oldsb
        call hook
        mov cl, SB_IRQ
        call irq_unmask
        cli
        mov al, 34h                     ; rate generator, so its count is linear
        out 43h, al
        mov ax, DIV560
        out 40h, al
        mov al, ah
        out 40h, al
        sti
        mov al, 0D1h                    ; speaker on
        call dsp_w
        mov al, 40h
        call dsp_w
        mov al, TC
        call dsp_w
        call tick_sync
        ; music and the first block together
        mov word [songpos], song
        mov ax, [ticks]
        mov [songt0], ax
        mov byte [blocks], NBLOCKS
        call stamp560
        mov [tstart], eax
        call sb_block
        DEBUG c_mark1
        ; wait for the note change, mark it, then for the last block
        mov ax, [songt0]
        add ax, 280
.w1:    cmp [ticks], ax
        jb .w1
        DEBUG c_mark2
.w2:    cmp byte [blocks], 0
        jne .w2
        mov ax, [ticks]
        add ax, 400
.w3:    cmp byte [done], 0
        jne .w4
        cmp [ticks], ax
        jb .w3
.w4:    ; results
        movzx eax, word [nirq]
        mov si, v_nirq
        call e9val
        cmp word [nirq], NBLOCKS
        clc
        je .c1
        stc
.c1:    mov dx, n_nirq
        call check
        call median
        movzx eax, ax
        mov si, v_med
        call e9val
        ; 512 / 6944.4 s = 87970 counts; the median skips host stalls
        mov eax, ebx
        mov si, v_medpit
        call e9val
        mov ecx, 87970 * 101 / 100
        mov ebx, 87970 * 99 / 100
        call range
        mov dx, n_med
        call check
        mov eax, [tlast]
        sub eax, [tstart]
        mov si, v_total
        call e9val
        ; 16 blocks = 1407520 counts; restarting at once costs almost nothing
        mov ebx, NBLOCKS * 87970 * 99 / 100
        mov ecx, NBLOCKS * 87970 * 103 / 100
        call range
        mov dx, n_total
        call check
        ; the AdLib music ran from the 560 Hz ISR: its events all happened
        cmp word [songpos], 0
        clc
        je .c2
        stc
.c2:    mov dx, n_song
        call check
        ; restore
        mov al, 0D3h
        call dsp_w
        mov cl, SB_IRQ
        call irq_mask
        xor ax, ax
        call pit0_set
        mov al, 8
        mov di, old8
        call unhook
        mov al, SB_IRQ + 8
        mov di, oldsb
        call unhook
        ret

; program DMA and the DSP for one single-cycle block
sb_block:
        push ax
        push bx
        push cx
        push dx
        mov dl, DMASEG >> 12
        xor ax, ax
        mov cx, BLOCK
        mov bl, 49h                     ; single, increment, read (memory to DSP), channel 1
        call dma1_prog
        mov al, 14h
        call dsp_w
        mov al, (BLOCK - 1) & 0FFh
        call dsp_w
        mov al, (BLOCK - 1) >> 8
        call dsp_w
        pop dx
        pop cx
        pop bx
        pop ax
        ret

sbirq:  pushad
        mov dx, SB_BASE + 0Eh
        in al, dx                       ; acknowledge
        call stamp560
        mov ebx, eax
        xchg ebx, [cs:tlast]
        mov bx, [cs:nirq]
        cmp bx, 0
        je .first
        sub eax, [cs:tprev]
        cmp bx, 64
        jae .first
        shl bx, 2
        mov [cs:ivals + bx - 4], eax
.first: mov eax, [cs:tlast]
        mov [cs:tprev], eax
        inc word [cs:nirq]
        dec byte [cs:blocks]
        jz .last
        call sb_block                   ; the next block at once
        jmp .eoi
.last:  mov byte [cs:done], 1
.eoi:   mov al, 20h
        out 20h, al
        popad
        iret

int8:   push ax
        push bx
        inc word [cs:ticks]
        ; music: events (tick offset, register, value) until offset FFFFh
.ev:    mov bx, [cs:songpos]
        or bx, bx
        jz .ns
        cmp word [cs:bx], 0FFFFh
        je .end
        mov ax, [cs:ticks]
        sub ax, [cs:songt0]
        cmp ax, [cs:bx]
        jb .ns
        mov ax, [cs:bx + 2]
        call opl
        add word [cs:songpos], 4
        jmp .ev
.end:   mov word [cs:songpos], 0
.ns:    add word [cs:acc], DIV560
        jc .chain
        mov al, 20h
        out 20h, al
        pop bx
        pop ax
        iret
.chain: pop bx
        pop ax
        jmp far [cs:old8]

; eax <- channel 0 counts since the 560 Hz clock started
stamp560:
        pushf
        cli
        push ebx
        push cx
        push edx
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
        add ebx, DIV560
        movzx eax, word [cs:ticks]
        test cl, 1
        jz .n
        cmp ebx, DIV560 / 2
        jae .n
        inc eax
.n:     mov edx, DIV560
        mul edx
        add eax, ebx
        pop edx
        pop cx
        pop ebx
        popf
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

; median of the interval dwords -> ebx (ax = how many)
median:
        mov cx, [nirq]
        dec cx                          ; intervals = interrupts - 1
        cmp cx, 64
        jbe .n
        mov cx, 64
.n:     mov ax, cx
        cmp cx, 1
        jbe .one
        mov si, 4
.o:     mov edx, [ivals + si]
        mov di, si
.i:     or di, di
        jz .put
        cmp [ivals + di - 4], edx
        jbe .put
        mov ebx, [ivals + di - 4]
        mov [ivals + di], ebx
        sub di, 4
        jmp .i
.put:   mov [ivals + di], edx
        add si, 4
        mov bx, cx
        shl bx, 2
        cmp si, bx
        jb .o
.one:   mov si, cx
        shr si, 1
        shl si, 2
        mov ebx, [ivals + si]
        ret

; ------------------------------------------------------------------ EMS
ems_test:
        mov ah, 46h
        int 67h
        movzx eax, al
        mov si, v_emsver
        call e9val
        cmp al, 40h
        clc
        je .v
        stc
.v:     mov dx, n_emsver
        call check
        mov ah, 41h
        int 67h
        mov [frame], bx
        mov ah, 43h
        mov bx, 64
        int 67h
        mov [ehandle], dx
        cmp ah, 1
        cmc
        mov dx, n_ealloc
        call check
        jc .ret
        ; write every logical page through physical page 0
        xor bp, bp                      ; logical page
.wr:    mov ax, 4400h
        mov bx, bp
        mov dx, [ehandle]
        int 67h
        or ah, ah
        jnz .bad
        push es
        mov es, [frame]
        xor di, di
        mov cx, 2000h
.wf:    mov ax, di
        xor ax, bp
        xor ah, 5Ah
        stosw
        loop .wf
        pop es
        inc bp
        cmp bp, 64
        jb .wr
        ; read back four at a time, logical 4k+3-p in physical p
        xor bp, bp                      ; group
.rd:    xor si, si                      ; physical page
.rm:    mov ax, bp
        shl ax, 2
        add ax, 3
        sub ax, si
        mov bx, ax
        mov ax, si
        mov ah, 44h
        mov dx, [ehandle]
        int 67h
        or ah, ah
        jnz .bad
        inc si
        cmp si, 4
        jb .rm
        xor si, si
.rp:    mov ax, si
        shl ax, 10
        add ax, [frame]
        push es
        mov es, ax
        mov bx, bp
        shl bx, 2
        add bx, 3
        sub bx, si                      ; logical page in this physical page
        xor di, di
        mov cx, 2000h
.rv:    mov ax, di
        xor ax, bx
        xor ah, 5Ah
        scasw
        jne .rvbad
        loop .rv
        pop es
        inc si
        cmp si, 4
        jb .rp
        inc bp
        cmp bp, 16
        jb .rd
        clc
        jmp .rr
.rvbad: pop es
.bad:   stc
.rr:    mov dx, n_epages
        call check
        ; save the mapping, map something else, restore, check
        mov ah, 47h
        mov dx, [ehandle]
        int 67h
        mov ax, 4400h
        mov bx, 40
        mov dx, [ehandle]
        int 67h
        mov ah, 48h
        mov dx, [ehandle]
        int 67h
        push es
        mov es, [frame]
        mov ax, [es:2]                  ; physical 0 holds logical 63 again
        pop es
        mov bx, 2
        xor bx, 63
        xor bh, 5Ah
        cmp ax, bx
        clc
        je .sr
        stc
.sr:    mov dx, n_esave
        call check
        mov ah, 45h
        mov dx, [ehandle]
        int 67h
.ret:   ret

; ------------------------------------------------------------------ XMS
xms_test:
        mov ax, 4300h
        int 2Fh
        cmp al, 80h
        clc
        je .p
        stc
.p:     mov dx, n_xms
        call check
        jc .ret
        mov ax, 4310h
        int 2Fh
        mov [xmsent], bx
        mov [xmsent + 2], es
        mov ah, 9
        mov dx, 1024
        call far [xmsent]
        mov [xhandle], dx
        cmp ax, 1
        jne .bad
        ; 32 chunks of 32 KB from XBUF, each with its own pattern
        xor bp, bp
.mi:    call xfill
        mov word [mv_len], 8000h
        mov word [mv_len + 2], 0
        mov word [mv_sh], 0
        mov word [mv_so], 0
        mov word [mv_so + 2], XBUF
        mov ax, [xhandle]
        mov [mv_dh], ax
        mov ax, bp
        shl ax, 15
        mov [mv_do], ax
        mov ax, bp
        shr ax, 1
        mov [mv_do + 2], ax
        mov si, mvblock
        mov ah, 0Bh
        call far [xmsent]
        cmp ax, 1
        jne .bad
        inc bp
        cmp bp, 32
        jb .mi
        ; back, in reverse order, into XBUF and compare
        mov bp, 31
.mo:    push es
        mov ax, XBUF
        mov es, ax
        xor di, di
        xor ax, ax
        mov cx, 4000h
        rep stosw
        pop es
        mov ax, [xhandle]
        mov [mv_sh], ax
        mov ax, bp
        shl ax, 15
        mov [mv_so], ax
        mov ax, bp
        shr ax, 1
        mov [mv_so + 2], ax
        mov word [mv_dh], 0
        mov word [mv_do], 0
        mov word [mv_do + 2], XBUF
        mov si, mvblock
        mov ah, 0Bh
        call far [xmsent]
        cmp ax, 1
        jne .bad
        call xcheck
        jc .bad
        dec bp
        jns .mo
        clc
        jmp .r
.bad:   stc
.r:     mov dx, n_xmove
        call check
        mov ah, 0Ah
        mov dx, [xhandle]
        call far [xmsent]
.ret:   ret

; XBUF:0..7FFF = pattern of chunk bp
xfill:
        push es
        mov ax, XBUF
        mov es, ax
        xor di, di
        mov cx, 4000h
.l:     mov ax, di
        add ax, bp
        xor ah, 0A5h
        stosw
        loop .l
        pop es
        ret

xcheck:
        push es
        mov ax, XBUF
        mov es, ax
        xor di, di
        mov cx, 4000h
.l:     mov ax, di
        add ax, bp
        xor ah, 0A5h
        scasw
        jne .b
        loop .l
        pop es
        clc
        ret
.b:     pop es
        stc
        ret

; ------------------------------------------------------------------ mouse
mouse_test:
        xor ax, ax
        int 33h
        cmp ax, 0FFFFh
        clc
        je .r
        stc
.r:     mov dx, n_mreset
        call check
        mov ax, 7
        mov cx, 0
        mov dx, 639
        int 33h
        mov ax, 8
        mov cx, 0
        mov dx, 199
        int 33h
        mov ax, 4
        mov cx, 100
        mov dx, 50
        int 33h
        mov ax, 4
        mov cx, 1000                    ; beyond the limit: clamped to 639
        mov dx, 50
        int 33h
        mov ax, 3
        int 33h
        cmp cx, 639
        jne .pb
        mov ax, 4
        mov cx, 100
        mov dx, 50
        int 33h
        mov ax, 3
        int 33h
        cmp cx, 100
        jne .pb
        cmp dx, 50
        je .pok
.pb:    stc
.pok:   mov dx, n_mpos
        call check
        cmp byte [win], 0
        jne .ret
        mov ax, 0Bh                     ; clear the motion counters
        int 33h
        mov ax, 0Ch
        mov cx, 3                       ; motion and left press
        push cs
        pop es
        mov dx, mhandler
        int 33h
        DEBUG c_move
        call settle
        mov ax, 0Bh
        int 33h
        mov [mick], cx
        mov [mick + 2], dx
        mov ax, 3
        int 33h
        mov [mpos], cx
        mov [mpos + 2], dx
        DEBUG c_click
        call settle
        DEBUG c_rel
        call settle
        mov ax, 5
        xor bx, bx
        int 33h
        mov [presses], bx
        mov ax, 0Ch                     ; handler off
        xor cx, cx
        int 33h
        ; 16 x 8 mickeys: x + 16 (8 per 8 pixels), y + 4 (16 per 8)
        cmp dword [mick], 00080010h
        jne .mb
        cmp dword [mpos], (54 << 16) | 116
        jne .mb
        cmp word [presses], 1
        jne .mb
        cmp word [hcalls], 2            ; one motion, one press
        jne .mb
        cmp word [hlast], 2             ; left press bit
        jne .mb
        cmp word [hbtn], 1
        je .mok
.mb:    stc
.mok:   mov dx, n_mev
        call check
        movzx eax, word [hcalls]
        mov si, v_hcalls
        call e9val
.ret:   ret

mhandler:
        inc word [cs:hcalls]
        mov [cs:hlast], ax
        mov [cs:hbtn], bx
        retf

win     db 0
blocks  db 0
done    db 0
old8    dd 0
oldsb   dd 0
acc     dw 0
ticks   dw 0
songpos dw 0
songt0  dw 0
nirq    dw 0
tstart  dd 0
tlast   dd 0
tprev   dd 0
frame   dw 0
ehandle dw 0
xmsent  dd 0
xhandle dw 0
mvblock:
mv_len  dd 0
mv_sh   dw 0
mv_so   dd 0
mv_dh   dw 0
mv_do   dd 0
mick    dd 0
mpos    dd 0
presses dw 0
hcalls  dw 0
hlast   dw 0
hbtn    dw 0
sine8   db 80h, 0ADh, 0C0h, 0ADh, 80h, 53h, 40h, 53h
voice   dw 2001h, 2321h, 403Fh, 4304h, 60F0h, 63F0h, 8000h, 8300h
        dw 0E000h, 0E300h, 0C001h, 0
; (tick, register << 8 | value): A4 at 0, E5 at 280, off at 560
song    dw 0, 0A044h, 0, 0B032h
        dw 280, 0B012h, 280, 0A065h, 280, 0B033h
        dw 560, 0B013h
        dw 0FFFFh
m_title db 'Wolfenstein-style sound / EMS / XMS / mouse test', 13, 10, '$'
n_reset db 'DSP reset$'
n_nirq  db 'one interrupt per single-cycle block$'
n_med   db 'block interrupt interval (median) within 1%$'
n_total db 'sixteen blocks back to back within 3% of their length$'
n_song  db 'AdLib music events played from the 560 Hz ISR$'
n_emsver db 'EMS version 4.0$'
n_ealloc db 'EMS: 64 pages (1 MB) allocated$'
n_epages db 'EMS: every page reads back through the page frame$'
n_esave db 'EMS: page map saved and restored$'
n_xms   db 'XMS driver present$'
n_xmove db 'XMS: 1 MB moved in and out$'
n_mreset db 'mouse reset$'
n_mpos  db 'mouse limits and position$'
n_mev   db 'mouse motion counters, position, press count, event handler$'
v_nirq  db 'wolfsnd_block_irqs', 0
v_med   db 'wolfsnd_intervals', 0
v_medpit db 'wolfsnd_block_interval_pit', 0
v_total db 'wolfsnd_16_blocks_pit', 0
v_emsver db 'wolfsnd_ems_version', 0
v_hcalls db 'wolfsnd_mouse_handler_calls', 0
c_mark1 db '!mark wolf mix 1', 0
c_mark2 db '!mark wolf mix 2', 0
c_move  db '!mouse 16 8 0', 0
c_click db '!mouse 0 0 1', 0
c_rel   db '!mouse 0 0 0', 0

%include "TEST.INC"
%include "HW.INC"
ivals   times 64 dd 0
