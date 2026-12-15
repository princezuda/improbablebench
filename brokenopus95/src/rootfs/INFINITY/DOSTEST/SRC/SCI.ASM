; Sierra SCI1 style (King's Quest 5): the services its interpreter and its
; drivers take from the machine, done the way they use them:
;
;  * the timer at 60 Hz with the interpreter's own INT 8, the BIOS clock
;    kept at 18.2 Hz through an accumulator; both counted against the RTC
;  * a Roland MPU-401 at 330h: reset and UART mode acknowledged, then MIDI
;    (program change, controllers, notes, running status) that must reach
;    the synthesiser: the recording holds A4 and then E5 after their marks
;  * an AdLib note (the SCI AdLib driver's way: timer detection first)
;  * DOS files the way the resource manager uses them: the handle table
;    raised to 40 (INT 21h 67h), one 64000-byte write and read, the same
;    file open on 30 handles at once with a different position on each
;  * EMS 4.0 page maps saved and restored whole (INT 67h 4E00h/4E01h)
;  * overlays loaded with INT 21h 4B03h, an MZ one (relocated by the given
;    factor) and a plain image, and called
        org 100h
%include "MACROS.INC"
DIV60   equ 19886                       ; 1193182 / 19886 = 60.0 Hz
BUFPARA equ 4000                        ; 64000 bytes
NHANDLE equ 30
start:
        PRINT m_title
        call is_win
        setnz byte [win]
        ; give the rest of memory back, the way an EXE-sized program runs
        mov sp, stack_top
        mov ah, 4Ah
        mov bx, (prog_end - start + 100h + 15) / 16
        int 21h
        call timer_test
        call mpu_test
        call adlib_test
        call file_test
        call ems_test
        call overlay_test
        jmp finish

; ------------------------------------------------------------------ timer
timer_test:
        mov al, 8
        mov dx, int8
        mov di, old8
        call hook
        mov ax, DIV60
        call pit0_set
        mov cx, 18                      ; a second to settle, as the interpreter starts up
        call wait_ticks
        call rtc_sync_hlt
        mov word [cnt60], 0
        call bios_ticks
        mov [t0], eax
        mov cx, 3
.s:     call rtc_sync_hlt
        loop .s
        movzx eax, word [cnt60]
        mov [n60], eax
        call bios_ticks
        sub eax, [t0]
        mov [nbios], eax
        xor ax, ax
        call pit0_set
        mov al, 8
        mov di, old8
        call unhook
        mov eax, [n60]
        mov si, v_60
        call e9val
        mov ebx, 178                    ; 3 s at 60.0 Hz = 180
        mov ecx, 182
        call range
        mov dx, n_60
        call check
        mov eax, [nbios]
        mov si, v_bios
        call e9val
        mov ebx, 53                     ; 3 s at 18.2 Hz = 54.6
        mov ecx, 56
        call range
        mov dx, n_bios
        call check
        ret

int8:   push ax
        inc word [cs:cnt60]
        add word [cs:acc], DIV60
        jc .chain
        mov al, 20h
        out 20h, al
        pop ax
        iret
.chain: pop ax
        jmp far [cs:old8]

; ------------------------------------------------------------------ MPU-401
MPU_DATA equ 330h
MPU_STAT equ 331h

; al -> command port, after waiting for the interface to take it
mpu_cmd:
        push dx
        push cx
        push ax
        mov dx, MPU_STAT
        mov cx, 0FFFFh
.w:     in al, dx
        test al, 40h
        jz .ok
        loop .w
.ok:    pop ax
        out dx, al
        pop cx
        pop dx
        ret

; al -> data port
mpu_data:
        push dx
        push cx
        push ax
        mov dx, MPU_STAT
        mov cx, 0FFFFh
.w:     in al, dx
        test al, 40h
        jz .ok
        loop .w
.ok:    pop ax
        mov dx, MPU_DATA
        out dx, al
        pop cx
        pop dx
        ret

; al <- a byte from the interface, CF if none came
mpu_read:
        push dx
        push cx
        mov dx, MPU_STAT
        mov cx, 0FFFFh
.w:     in al, dx
        test al, 80h
        jz .ok
        loop .w
        stc
        jmp .r
.ok:    mov dx, MPU_DATA
        in al, dx
        clc
.r:     pop cx
        pop dx
        ret

; ds:si -> MIDI bytes, terminated by 0FFh
midi_out:
        push ax
        push si
.l:     lodsb
        cmp al, 0FFh
        je .d
        call mpu_data
        jmp .l
.d:     pop si
        pop ax
        ret

mpu_test:
        mov al, 0FFh                    ; reset
        call mpu_cmd
        call mpu_read
        jc .r1
        cmp al, 0FEh
        je .r1
        stc
.r1:    mov dx, n_mreset
        call check
        mov al, 3Fh                     ; UART mode
        call mpu_cmd
        call mpu_read
        jc .r2
        cmp al, 0FEh
        je .r2
        stc
.r2:    mov dx, n_uart
        call check
        mov si, midi_setup
        call midi_out
        mov si, midi_a4                 ; note on, A4
        call midi_out
        DEBUG c_mark1
        mov cx, 11                      ; 0.6 s
        call wait_ticks
        mov si, midi_a4off              ; running status: velocity 0
        call midi_out
        mov cx, 3
        call wait_ticks
        mov si, midi_e5                 ; running status: the next note on
        call midi_out
        DEBUG c_mark2
        mov cx, 11
        call wait_ticks
        mov si, midi_e5off
        call midi_out
        mov cx, 3
        call wait_ticks
        mov al, 0FFh                    ; back to intelligent mode, then reset
        call mpu_cmd
        call mpu_read
        ret

; channel 1: ocarina (program 80, a pure tone), volume, pan centre
midi_setup db 0C0h, 79, 0B0h, 7, 127, 0B0h, 10, 64, 0B0h, 11, 127, 0FFh
midi_a4    db 90h, 69, 120, 0FFh
midi_a4off db 69, 0, 0FFh
midi_e5    db 76, 120, 0FFh
midi_e5off db 76, 0, 0FFh

; ------------------------------------------------------------------ AdLib
adlib_test:
        ; the SCI driver's detection: timer 1 must run out
        mov ax, 0460h
        call opl
        mov ax, 0480h
        call opl
        mov dx, 388h
        in al, dx
        mov bl, al
        mov ax, 02FFh
        call opl
        mov ax, 0421h
        call opl
        mov cx, 100                     ; > 80 us
.d:     in al, dx
        loop .d
        in al, dx
        mov bh, al
        mov ax, 0460h
        call opl
        mov ax, 0480h
        call opl
        and bx, 0E0E0h
        cmp bx, 0C000h
        je .det
        stc
.det:   mov dx, n_adlib
        call check
        mov si, note
.n:     lodsw
        or ax, ax
        jz .np
        call opl
        jmp .n
.np:    mov ax, 0B031h                  ; key on, block 4, F-number 1B3h
        call opl
        DEBUG c_mark3
        mov cx, 11
        call wait_ticks
        mov ax, 0B011h
        call opl
        mov cx, 3
        call wait_ticks
        ret

note    dw 2001h, 2321h                 ; multiple 1, carrier sustained
        dw 403Fh, 4300h                 ; modulator silent, carrier full
        dw 60F0h, 63F0h                 ; attack 15, decay 0
        dw 8000h, 8300h                 ; sustain level max, release 0
        dw 0E000h, 0E300h               ; sine
        dw 0C001h                       ; additive, no feedback
        dw 0A0B3h                       ; F-number low byte (435: 330.0 Hz)
        dw 0

; ------------------------------------------------------------------ files
; the pattern: byte k of the file = (k * 7 + (k >> 8)) & 0FFh
pat_byte:                               ; eax = k -> al
        push edx
        mov edx, eax
        shr edx, 8
        imul eax, 7
        add eax, edx
        pop edx
        ret

file_test:
        mov ah, 67h                     ; 40 handles
        mov bx, 40
        int 21h
        mov dx, n_handles
        call check
        mov ah, 48h
        mov bx, BUFPARA
        int 21h
        jc .nomem
        mov [bufseg], ax
        ; the pattern into the buffer, then out in one write
        push es
        mov es, ax
        xor di, di
        xor ebx, ebx
.p:     mov eax, ebx
        call pat_byte
        stosb
        inc ebx
        cmp ebx, 64000
        jb .p
        pop es
        mov ah, 3Ch
        xor cx, cx
        mov dx, f_data
        int 21h
        jc .fail
        mov bx, ax
        push ds
        mov ds, [bufseg]
        xor dx, dx
        mov cx, 64000
        mov ah, 40h
        int 21h
        pop ds
        jc .fail
        cmp ax, 64000
        jne .fail
        mov ah, 3Eh
        int 21h
        ; clear the buffer, read it back in one call, compare
        push es
        mov es, [bufseg]
        xor di, di
        mov cx, 32000
        xor ax, ax
        rep stosw
        pop es
        mov ax, 3D00h
        mov dx, f_data
        int 21h
        jc .fail
        mov bx, ax
        push ds
        mov ds, [bufseg]
        xor dx, dx
        mov cx, 64000
        mov ah, 3Fh
        int 21h
        pop ds
        jc .fail
        mov [nread], ax
        mov ah, 3Eh
        int 21h
        cmp word [nread], 64000
        jne .fail
        push ds
        mov ds, [bufseg]
        xor si, si
        xor ebx, ebx
        xor bp, bp
.c:     mov eax, ebx
        call pat_byte
        cmp al, [si]
        je .c1
        inc bp
.c1:    inc si
        inc ebx
        cmp ebx, 64000
        jb .c
        pop ds
        movzx eax, bp
        mov si, v_bad
        call e9val
        cmp bp, 1
        cmc
        jmp .bigr
.fail:  stc
.bigr:  mov dx, n_big
        call check
        ; the same file on 30 handles, each at its own position
        mov word [nopen], 0
        mov di, handles
.o:     mov ax, 3D00h
        mov dx, f_data
        int 21h
        jc .od
        stosw
        inc word [nopen]
        cmp word [nopen], NHANDLE
        jb .o
.od:    movzx eax, word [nopen]
        mov si, v_open
        call e9val
        cmp word [nopen], NHANDLE
        je .oo
        stc
.oo:    mov dx, n_open
        call check
        ; seek handle i to 2000 * i + i
        xor bp, bp
.sk:    cmp bp, [nopen]
        jae .rd
        mov ax, 2000
        mul bp
        add ax, bp
        mov dx, ax
        xor cx, cx
        mov bx, bp
        add bx, bx
        mov bx, [handles + bx]
        mov ax, 4200h
        int 21h
        inc bp
        jmp .sk
        ; then read 4 bytes from each, in reverse order, and check them
.rd:    mov word [nbadh], 0
        mov bp, [nopen]
.rl:    or bp, bp
        jz .rdd
        dec bp
        mov bx, bp
        add bx, bx
        mov bx, [handles + bx]
        mov ah, 3Fh
        mov cx, 4
        mov dx, rbuf
        int 21h
        jc .rbad
        cmp ax, 4
        jne .rbad
        mov ax, 2000
        mul bp
        add ax, bp
        movzx ebx, ax
        xor si, si
.rc:    mov eax, ebx
        call pat_byte
        cmp al, [rbuf + si]
        jne .rbad
        inc ebx
        inc si
        cmp si, 4
        jb .rc
        jmp .rl
.rbad:  inc word [nbadh]
        jmp .rl
.rdd:   movzx eax, word [nbadh]
        mov si, v_badh
        call e9val
        cmp word [nbadh], 1
        cmc
        mov dx, n_pos
        call check
        ; close them all
        xor bp, bp
.cl:    cmp bp, [nopen]
        jae .cld
        mov bx, bp
        add bx, bx
        mov bx, [handles + bx]
        mov ah, 3Eh
        int 21h
        inc bp
        jmp .cl
.cld:   mov ah, 41h
        mov dx, f_data
        int 21h
        ret
.nomem: stc
        mov dx, n_big
        call check
        ret

; ------------------------------------------------------------------ EMS
ems_test:
        mov ah, 43h                     ; 4 pages
        mov bx, 4
        int 67h
        or ah, ah
        jnz .bad
        mov [ehandle], dx
        mov ah, 41h
        int 67h
        mov [frame], bx
        mov es, bx
        ; logical 0 and 1 through physical page 0, a mark in each
        mov ax, 4400h
        xor bx, bx
        mov dx, [ehandle]
        int 67h
        mov word [es:0], 'S0'
        mov ax, 4400h
        mov bx, 1
        int 67h
        mov word [es:0], 'S1'
        mov ax, 4400h
        xor bx, bx
        int 67h
        ; save the whole map, map logical 1, restore: logical 0 is back
        push es
        push ds
        pop es
        mov di, emap
        mov ax, 4E00h
        int 67h
        pop es
        or ah, ah
        jnz .bad
        mov ax, 4400h
        mov bx, 1
        mov dx, [ehandle]
        int 67h
        cmp word [es:0], 'S1'
        jne .bad
        mov si, emap
        mov ax, 4E01h
        int 67h
        or ah, ah
        jnz .bad
        cmp word [es:0], 'S0'
        jne .bad
        mov ax, 4E03h                   ; the size of a saved map
        int 67h
        or ah, ah
        jnz .bad
        or al, al
        jz .bad
        clc
        jmp .r
.bad:   stc
.r:     mov dx, n_emap
        call check
        push ds
        pop es
        mov ah, 45h
        mov dx, [ehandle]
        int 67h
        ret

; ------------------------------------------------------------------ overlays
overlay_test:
        ; the two overlay files
        mov dx, f_ovl
        mov si, ovl
        mov cx, ovl_end - ovl
        call write_file
        mov dx, f_raw
        mov si, raw
        mov cx, raw_end - raw
        call write_file
        mov ah, 48h
        mov bx, 100h
        int 21h
        jc .bad
        mov [ovseg], ax
        ; the MZ overlay at ovseg, relocated by ovseg
        mov [opb], ax
        mov [opb + 2], ax
        push ds
        pop es
        mov bx, opb
        mov dx, f_ovl
        mov ax, 4B03h
        int 21h
        jc .bad
        mov word [optr], 0
        mov ax, [ovseg]
        mov [optr + 2], ax
        xor dx, dx
        xor ax, ax
        call far [optr]
        cmp ax, 'OV'
        jne .bad
        mov bx, [ovseg]
        inc bx
        cmp dx, bx                      ; relative paragraph 1 + the factor
        jne .bad
        ; a plain image over it
        push ds
        pop es
        mov bx, opb
        mov dx, f_raw
        mov ax, 4B03h
        int 21h
        jc .bad
        xor ax, ax
        call far [optr]
        cmp ax, 1234h
        jne .bad
        clc
        jmp .r
.bad:   stc
.r:     mov dx, n_ovl
        call check
        mov ah, 41h
        mov dx, f_ovl
        int 21h
        mov ah, 41h
        mov dx, f_raw
        int 21h
        ret

; ds:dx -> name, ds:si -> data, cx = length
write_file:
        push si
        push cx
        mov ah, 3Ch
        xor cx, cx
        int 21h
        pop cx
        pop si
        jc .r
        mov bx, ax
        mov dx, si
        mov ah, 40h
        int 21h
        mov ah, 3Eh
        int 21h
.r:     ret

; an MZ overlay with one relocation: returns AX = 'OV', DX = paragraph 1
ovl:    db 'MZ'
        dw (ovl_end - ovl) % 512
        dw (ovl_end - ovl + 511) / 512
        dw 1                            ; relocations
        dw 2                            ; header paragraphs
        dw 0, 0FFFFh
        dw 0, 0, 0, 0, 0
        dw 1Ch                          ; relocation table
        dw 0
        dw ovl_fix + 1 - ovl_code, 0
        times 32 - ($ - ovl) db 0
ovl_code:
ovl_fix: mov dx, 1
        mov ax, 'OV'
        retf
ovl_end:
raw:    mov ax, 1234h
        retf
raw_end:

; ------------------------------------------------------------------ helpers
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

win     db 0
old8    dd 0
cnt60   dw 0
acc     dw 0
t0      dd 0
n60     dd 0
nbios   dd 0
bufseg  dw 0
nread   dw 0
nopen   dw 0
nbadh   dw 0
ehandle dw 0
frame   dw 0
ovseg   dw 0
opb     dw 0, 0
optr    dd 0
rbuf    dd 0
f_data  db 'SCITEST.DAT', 0
f_ovl   db 'SCIOVL.OVL', 0
f_raw   db 'SCIRAW.OVL', 0
m_title db 'Sierra SCI style test', 13, 10, '$'
n_60    db 'timer at 60 Hz with our own INT 8, against the RTC$'
n_bios  db 'BIOS clock still at 18.2 Hz through the accumulator$'
n_mreset db 'MPU-401 reset acknowledged (FEh)$'
n_uart  db 'MPU-401 UART mode acknowledged$'
n_adlib db 'AdLib detected by its timer$'
n_handles db 'handle table raised to 40 (INT 21h 67h)$'
n_big   db 'one 64000-byte write and read back$'
n_open  db 'the same file open on 30 handles$'
n_pos   db 'each handle keeps its own position$'
n_emap  db 'EMS page map saved and restored (4E00h / 4E01h)$'
n_ovl   db 'overlays loaded with 4B03h (MZ relocated, plain) and called$'
v_60    db 'sci_irq0_60hz_3s', 0
v_bios  db 'sci_bios_ticks_3s', 0
v_bad   db 'sci_big_read_mismatch', 0
v_open  db 'sci_handles_open', 0
v_badh  db 'sci_handle_mismatch', 0
c_mark1 db '!mark sci mpu 440', 0
c_mark2 db '!mark sci mpu 659', 0
c_mark3 db '!mark sci adlib 330', 0
%include "TEST.INC"
%include "HW.INC"
handles times NHANDLE dw 0
emap    times 256 db 0
        times 512 db 0
stack_top:
prog_end:
