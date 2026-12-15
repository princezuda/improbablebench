; DPMI host test, 16-bit client: the mode switch with AX=0, descriptors,
; 64 KB of linear memory through a selector, 0300h, a real-mode callback
; with a 16-bit IRET, a 16-bit protected-mode INT 8 handler, a 16-bit
; exception frame (#GP), DOS memory, INT 21h/09h and 40h translation with
; DS:DX, and INT 21h/4Ch from protected mode. Checks go to port E9h as
; "dpmi16: ok <name>" / "dpmi16: FAIL <name>"; exit code = failures.
        org 100h
        cpu 386
%include "MACROS.INC"

%macro CHK 1                    ; CF set = failure
        mov si, %1
        call check
%endmacro
%macro CHKZ 1
        jz %%ok
        stc
        jmp %%r
%%ok:   clc
%%r:    mov si, %1
        call check
%endmacro

start:
        PRINT m_title
        mov [rm_seg], cs
        mov ah, 4Ah
        mov bx, 1000h
        int 21h
        mov ax, 1687h
        int 2Fh
        or ax, ax
        jnz .no
        mov [entry], di
        mov [entry + 2], es
        mov bx, si
        mov ah, 48h
        int 21h
        jc .no
        mov es, ax
        xor ax, ax                      ; 16-bit client
        call far [entry]
        jnc pm
.no:    DEBUG m_noswitch
        mov ax, 4C01h
        int 21h

; ------------------------------------------------------------ protected mode
pm:
        push ds
        pop es
        mov [sel_ds], ds
        clc
        CHK n_switch
        ; ---- the code segment is 16-bit and based on the program
        mov ax, 6
        mov bx, cs
        int 31h
        jc .cs_f
        mov ax, [rm_seg]
        shl ax, 4
        cmp dx, ax
        jne .cs_f
        mov ax, [rm_seg]
        shr ax, 12
        cmp cx, ax
        jne .cs_f
        clc
        jmp .cs_r
.cs_f:  stc
.cs_r:  CHK n_segs

        ; ---- 0400h
        mov ax, 0400h
        int 31h
        cmp ax, 005Ah
        CHKZ n_version

        ; ---- 0501h: 64 KB of linear memory, a selector over it, filled and checked
        mov ax, 0501h
        mov bx, 1
        xor cx, cx
        int 31h
        jc .lm_f
        mov [lin], cx
        mov [lin + 2], bx
        mov [linh], di
        mov [linh + 2], si
        xor ax, ax
        mov cx, 1
        int 31h
        jc .lm_f
        mov [sel_lin], ax
        mov bx, ax
        mov cx, [lin + 2]
        mov dx, [lin]
        mov ax, 7
        int 31h
        jc .lm_f
        xor cx, cx
        mov dx, 0FFFFh
        mov ax, 8
        int 31h
        jc .lm_f
        mov es, [sel_lin]
        xor di, di
        mov cx, 8000h
        mov ax, 5AA5h
        cld
        rep stosw
        xor di, di
        mov cx, 8000h
        repe scasw
        jne .lm_f
        push ds
        pop es
        clc
        jmp .lm_r
.lm_f:  push ds
        pop es
        stc
.lm_r:  CHK n_linmem

        ; ---- 0100h: DOS memory
        mov ax, 0100h
        mov bx, 20h
        int 31h
        jc .dm_f
        mov [dseg], ax
        mov [dsel], dx
        mov es, dx
        mov word [es:10h], 0BEEFh
        push ds
        pop es
        ; the same memory through 0300h: real-mode ES:BX is what DOS sees? just check via 0002h
        mov ax, 2
        mov bx, [dseg]
        int 31h
        jc .dm_f
        mov es, ax
        cmp word [es:10h], 0BEEFh
        push ds
        pop es
        jne .dm_f
        mov ax, 0101h
        mov dx, [dsel]
        int 31h
        jc .dm_f
        clc
        jmp .dm_r
.dm_f:  stc
.dm_r:  CHK n_dosmem

        ; ---- 0300h: real-mode INT 21h/30h
        call clear_rmcs
        mov word [rmcs + 1Ch], 3000h
        mov di, rmcs
        mov ax, 0300h
        mov bx, 21h
        xor cx, cx
        int 31h
        jc .ri_f
        cmp byte [rmcs + 1Ch], 6
        jne .ri_f
        clc
        jmp .ri_r
.ri_f:  stc
.ri_r:  CHK n_simint

        ; ---- 0303h callback called by real-mode code run with 0301h
        push ds
        push cs
        pop ds
        mov si, cbproc
        mov di, cbrmcs
        mov ax, 0303h
        int 31h
        pop ds
        jc .cb_f
        mov [cbaddr], dx
        mov [cbaddr + 2], cx
        call clear_rmcs
        mov ax, [rm_seg]
        mov [rmcs + 2Ch], ax
        mov word [rmcs + 2Ah], rmproc
        mov di, rmcs
        mov ax, 0301h
        xor bx, bx
        xor cx, cx
        int 31h
        jc .cb_f
        cmp word [cbcount], 1
        jne .cb_f
        cmp word [rmcs + 1Ch], 4321h
        jne .cb_f
        clc
        jmp .cb_r
.cb_f:  stc
.cb_r:  CHK n_callback

        ; ---- INT 8 in protected mode, 16-bit frame, chained
        mov ax, 0204h
        mov bl, 8
        int 31h
        mov [old8], dx
        mov [old8 + 2], cx
        mov ax, 0205h
        mov bl, 8
        mov cx, cs
        mov dx, int8h
        int 31h
        jc .tk_f
        sti
        mov ax, 2
        mov bx, 40h
        int 31h
        mov fs, ax
        mov bx, [fs:6Ch]
.tk_a:  hlt
        cmp word [ticks], 4
        jae .tk_b
        mov ax, [fs:6Ch]
        sub ax, bx
        cmp ax, 40
        jb .tk_a
.tk_b:  mov ax, 0205h
        mov bl, 8
        mov cx, [old8 + 2]
        mov dx, [old8]
        int 31h
        cmp word [ticks], 4
        jb .tk_f
        clc
        jmp .tk_r
.tk_f:  stc
.tk_r:  CHK n_int8

        ; ---- #GP with a 16-bit exception frame
        mov ax, 0203h
        mov bl, 0Dh
        mov cx, cs
        mov dx, excdh
        int 31h
        jc .gp_f
        mov ax, 0FFF7h
        mov es, ax                      ; 8E C0
        push ds
        pop es
        cmp word [excdn], 1
        jne .gp_f
        cmp word [gperr], 0FFF4h
        jne .gp_f
        clc
        jmp .gp_r
.gp_f:  stc
.gp_r:  CHK n_excgp

        ; ---- INT 21h/40h with DS:DX = the linear block
        mov es, [sel_lin]
        mov si, m_lin
        xor di, di
        mov cx, m_lin_len
        rep movsb
        push ds
        pop es
        push ds
        mov ds, [sel_lin]
        xor dx, dx
        mov cx, m_lin_len
        mov bx, 1
        mov ah, 40h
        int 21h
        pop ds
        jc .wr_f
        cmp ax, m_lin_len
        jne .wr_f
        clc
        jmp .wr_r
.wr_f:  stc
.wr_r:  CHK n_write

        ; ---- 0502h, then exit from protected mode
        mov ax, 0502h
        mov si, [linh + 2]
        mov di, [linh]
        int 31h
        CHK n_linfree
        mov al, [failures]
        mov ah, 4Ch
        int 21h

; ------------------------------------------------------------ helpers (16-bit PM)
check:
        pusha
        pushf
        pop bx
        and bx, 1
        mov di, logok
        jz .p
        mov di, logfail
        inc byte [failures]
.p:     mov al, [di]
        or al, al
        jz .n
        out 0E9h, al
        inc di
        jmp .p
.n:     mov di, si
.q:     mov al, [di]
        cmp al, '$'
        je .e
        out 0E9h, al
        inc di
        jmp .q
.e:     mov al, 10
        out 0E9h, al
        mov dx, si
        mov ah, 9
        int 21h
        mov dx, s_ok
        or bx, bx
        jz .s
        mov dx, s_fail
.s:     mov ah, 9
        int 21h
        popa
        ret

clear_rmcs:
        push di
        push cx
        push ax
        mov di, rmcs
        mov cx, 26
        xor ax, ax
        rep stosw
        pop ax
        pop cx
        pop di
        ret

cbproc:
        mov ax, [si]
        mov [es:di + 2Ah], ax
        mov ax, [si + 2]
        mov [es:di + 2Ch], ax
        add word [es:di + 2Eh], 4
        mov word [es:di + 1Ch], 4321h
        inc word [es:cbcount]
        iret

int8h:
        push ds
        push ax
        mov ax, [cs:sel_ds]
        mov ds, ax
        inc word [ticks]
        pop ax
        pop ds
        jmp far [cs:old8]

; [sp] return to the host, +4 error code, +6 IP
excdh:
        push bp
        mov bp, sp
        push ds
        push ax
        mov ax, [cs:sel_ds]
        mov ds, ax
        inc word [excdn]
        mov ax, [bp + 2 + 4]
        mov [gperr], ax
        add word [bp + 2 + 6], 2
        pop ax
        pop ds
        pop bp
        retf

; real mode, run by 0301h
rmproc:
        call far [cs:cbaddr]
        retf

%include "TEST.INC"

logok   db 'dpmi16: ok ', 0
logfail db 'dpmi16: FAIL ', 0
m_title db 'DPMI host test, 16-bit client', 13, 10, '$'
m_noswitch db 'dpmi16: FAIL no DPMI host or the mode switch failed', 0
m_lin   db 'written by INT 21h/40h from a 16-bit selector over linear memory', 13, 10
m_lin_len equ $ - m_lin
n_switch db 'mode switch to 16-bit protected mode$'
n_segs  db 'code selector over the program$'
n_version db '0400h version$'
n_linmem db '0501h 64 KB through a selector$'
n_dosmem db '0100h/0101h DOS memory$'
n_simint db '0300h real-mode INT 21h$'
n_callback db '0303h callback, 16-bit IRET$'
n_int8  db 'protected-mode INT 8 handler, 16-bit frame$'
n_excgp db '0203h #GP, 16-bit exception frame$'
n_write db 'INT 21h/40h from DS:DX$'
n_linfree db '0502h free$'

entry   dd 0
rm_seg  dw 0
sel_ds  dw 0
sel_lin dw 0
lin     dd 0
linh    dd 0
dseg    dw 0
dsel    dw 0
cbaddr  dd 0
cbcount dw 0
ticks   dw 0
excdn   dw 0
gperr   dw 0
old8    dd 0
rmcs    times 52 db 0
cbrmcs  times 52 db 0
