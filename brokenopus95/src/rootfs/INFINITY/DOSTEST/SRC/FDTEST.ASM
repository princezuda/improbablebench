; Floppy disks from DOS: INT 11h, INT 13h (AH=00/01/02/03/04/05/08/15/16/18),
; INT 1Eh, INT 25h, INT 21h on the floppy drive, the change line across a disk
; swap, and critical errors (INT 24h). Run by FLOPPYTEST.EXE, which swaps and
; ejects the disks while this program waits for it.
;   FDTEST <drive> <label> <label after the swap> [E]
; E: the disk is writable (INT 13h write, verify and format, INT 21h writes),
; and after the swap the test waits for the disk to be ejected, checks INT 24h
; - the program's handler answering Fail, the built-in "Abort, Retry, Fail?"
; answered F, a handler answering Retry until the disk is back - and the first
; disk coming back. Exit code = number of failures.
        org 100h
%include "MACROS.INC"

; the check passes when the code falls into PASS; failure paths jump to <name>_bad
%macro PASS 1
        clc
        jmp %%r
%1_bad: stc
%%r:    mov dx, %1
        call report
%endmacro

start:
        cld
        PRINT m_title
        call parse
        jnc .p
        PRINT m_usage
        mov byte [failures], 99
        jmp finish
.p:     mov ax, 3524h
        int 21h
        mov [old24], bx
        mov [old24+2], es
        push cs
        pop es

        ; ---------------------------------------------------- BIOS: the drive
        int 11h
        test al, 1
        jz n_equip_bad
        mov cl, 6
        shr ax, cl
        and al, 3
        cmp al, [unit]
        jb n_equip_bad
        PASS n_equip

        mov ah, 15h
        mov dl, [unit]
        int 13h
        jc n_type_bad
        cmp ah, 2
        jne n_type_bad
        PASS n_type

        mov ah, 08h
        mov dl, [unit]
        push es
        int 13h
        mov [p08es], es
        pop es
        jc n_parm_bad
        cmp bl, 4
        jne n_parm_bad
        cmp ch, 79
        jne n_parm_bad
        cmp cl, 18
        jne n_parm_bad
        cmp dh, 1
        jne n_parm_bad
        push ds
        mov ds, [p08es]
        mov al, [di+4]
        pop ds
        cmp al, 18
        jne n_parm_bad
        PASS n_parm

        push es
        xor ax, ax
        mov es, ax
        les bx, [es:1Eh*4]
        mov al, [es:bx+4]
        mov ah, [es:bx+8]
        pop es
        cmp al, 18
        jne n_dpt_bad
        cmp ah, 0F6h
        jne n_dpt_bad
        PASS n_dpt

        mov ah, 16h
        mov dl, [unit]
        int 13h
        jc n_chg0_bad
        cmp ah, 0
        jne n_chg0_bad
        PASS n_chg0

        mov al, 1
        mov cx, 0001h
        xor dh, dh
        mov bx, secbuf
        call readsec
        jc n_boot_bad
        cmp word [secbuf+510], 0AA55h
        jne n_boot_bad
        mov si, secbuf+43
        mov di, label1
        mov cx, 11
        repe cmpsb
        jne n_boot_bad
        PASS n_boot

        mov al, 18
        mov cx, 0001h
        xor dh, dh
        mov bx, trackbuf
        call readsec
        jc n_trk_bad
        cmp al, 18
        jne n_trk_bad
        mov si, trackbuf
        mov di, secbuf
        mov cx, 512
        repe cmpsb
        jne n_trk_bad
        PASS n_trk

        mov ax, 0201h
        mov cx, 0013h
        xor dh, dh
        mov dl, [unit]
        mov bx, secbuf2
        int 13h
        jnc n_s19_bad
        cmp ah, 04h
        jne n_s19_bad
        PASS n_s19

        cmp byte [eflag], 0
        jne do_writes
        jmp no_writes
do_writes:
        mov di, wbuf
        xor ax, ax
        mov cx, 512
.fill:  stosb
        inc al
        loop .fill
        mov ax, 0301h
        mov cx, (79 << 8) | 18
        mov dh, 1
        mov dl, [unit]
        mov bx, wbuf
        int 13h
        jc n_wr_bad
        mov al, 1
        mov cx, (79 << 8) | 18
        mov dh, 1
        mov bx, secbuf2
        call readsec
        jc n_wr_bad
        mov si, wbuf
        mov di, secbuf2
        mov cx, 512
        repe cmpsb
        jne n_wr_bad
        mov ax, 0401h
        mov cx, (79 << 8) | 18
        mov dh, 1
        mov dl, [unit]
        int 13h
        jc n_wr_bad
        PASS n_wr

        mov ah, 01h
        mov dl, [unit]
        int 13h
        jc n_st_bad
        cmp ah, 0
        jne n_st_bad
        PASS n_st

        mov ah, 18h
        mov cx, (79 << 8) | 18
        mov dl, [unit]
        push es
        int 13h
        pop es
        jc n_fmt_bad
        mov di, afields
        mov cx, 18
        mov al, 1
.af:    mov byte [di], 79
        mov byte [di+1], 1
        mov [di+2], al
        mov byte [di+3], 2
        add di, 4
        inc al
        loop .af
        mov ax, 0512h
        mov cx, (79 << 8) | 1
        mov dh, 1
        mov dl, [unit]
        mov bx, afields
        int 13h
        jc n_fmt_bad
        mov al, 1
        mov cx, (79 << 8) | 5
        mov dh, 1
        mov bx, secbuf2
        call readsec
        jc n_fmt_bad
        mov di, secbuf2
        mov al, 0F6h
        mov cx, 512
        repe scasb
        jne n_fmt_bad
        PASS n_fmt
no_writes:

        ; ---------------------------------------------------- DOS on the drive
        mov ah, 19h
        int 21h
        mov [olddrv], al
        mov ah, 0Eh
        mov dl, [unit]
        int 21h
        mov ah, 19h
        int 21h
        cmp al, [unit]
        jne n_seld_bad
        PASS n_seld

        mov ah, 36h
        mov dl, [unit]
        inc dl
        int 21h
        cmp ax, 1
        jne n_free_bad
        cmp cx, 512
        jne n_free_bad
        cmp dx, 2847
        jne n_free_bad
        PASS n_free

        mov ax, 3D00h
        mov dx, f_hello
        int 21h
        jc n_open_bad
        mov [handle], ax
        mov bx, ax
        mov ah, 3Fh
        mov cx, 64
        mov dx, secbuf2
        int 21h
        jc n_open_bad
        or ax, ax
        jz n_open_bad
        mov ah, 3Eh
        mov bx, [handle]
        int 21h
        PASS n_open

        mov ah, 1Ah
        mov dx, dta
        int 21h
        mov ah, 4Eh
        xor cx, cx
        mov dx, f_wild
        int 21h
        jc n_find_bad
        PASS n_find

        cmp byte [eflag], 0
        jne do_dosw
        jmp no_dosw
do_dosw:  mov ah, 3Ch
        xor cx, cx
        mov dx, f_dosfile
        int 21h
        jc n_dosw_bad
        mov [handle], ax
        mov bx, ax
        mov ah, 40h
        mov cx, 1000
        mov dx, trackbuf
        int 21h
        jc n_dosw_bad
        cmp ax, 1000
        jne n_dosw_bad
        mov ah, 3Eh
        mov bx, [handle]
        int 21h
        mov ax, 3D00h
        mov dx, f_dosfile
        int 21h
        jc n_dosw_bad
        mov [handle], ax
        mov bx, ax
        mov ah, 3Fh
        mov cx, 1000
        mov dx, trackbuf+4096
        int 21h
        jc n_dosw_bad
        cmp ax, 1000
        jne n_dosw_bad
        mov ah, 3Eh
        mov bx, [handle]
        int 21h
        mov si, trackbuf
        mov di, trackbuf+4096
        mov cx, 1000
        repe cmpsb
        jne n_dosw_bad
        mov ah, 41h
        mov dx, f_dosfile
        int 21h
        jc n_dosw_bad
        PASS n_dosw
no_dosw:

        mov al, [unit]
        mov cx, 1
        xor dx, dx
        mov bx, secbuf2
        int 25h
        pop dx                  ; the flags INT 25h leaves on the stack
        jc n_i25_bad
        mov si, secbuf
        mov di, secbuf2
        mov cx, 512
        repe cmpsb
        jne n_i25_bad
        PASS n_i25

        mov ah, 0Eh
        mov dl, [olddrv]
        int 21h

        ; ---------------------------------------------------- the swap
        PRINT m_wait
        mov word [tries], 300
.cw:    mov ah, 16h
        mov dl, [unit]
        int 13h
        jc .cw_c
        mov cx, 2
        call wait_ticks
        dec word [tries]
        jnz .cw
        jmp n_chg1_bad
.cw_c:  cmp ah, 06h
        jne n_chg1_bad
        PASS n_chg1

        mov ah, 16h
        mov dl, [unit]
        int 13h
        jc n_chg2_bad
        PASS n_chg2

        mov al, 1
        mov cx, 0001h
        xor dh, dh
        mov bx, secbuf
        call readsec
        jc n_boot2_bad
        mov si, secbuf+43
        mov di, label2
        mov cx, 11
        repe cmpsb
        jne n_boot2_bad
        PASS n_boot2

        mov ax, 3D00h
        mov dx, f_hello_abs
        int 21h
        jc n_open2_bad
        mov bx, ax
        mov ah, 3Eh
        int 21h
        PASS n_open2

        cmp byte [eflag], 0
        jne do_eject
        jmp finish

        ; ---------------------------------------------------- no disk
do_eject: PRINT m_wait2
        mov word [tries], 300
.ew:    mov ax, 0201h
        mov cx, 0001h
        xor dh, dh
        mov dl, [unit]
        mov bx, secbuf2
        int 13h
        jc .ew_e
.ew_n:  mov cx, 2
        call wait_ticks
        dec word [tries]
        jnz .ew
        jmp n_ej_bad
.ew_e:  cmp ah, 80h
        jne .ew_n
        PASS n_ej

        ; the program's INT 24h handler answers Fail
        mov word [crit_calls], 0
        mov ax, 2524h
        mov dx, crit_fail
        int 21h
        mov ax, 3D00h
        mov dx, f_hello_abs
        int 21h
        jnc n_c24f_bad
        cmp ax, 21
        jne n_c24f_bad
        cmp word [crit_calls], 1
        jne n_c24f_bad
        mov al, [crit_al]
        cmp al, [unit]
        jne n_c24f_bad
        cmp byte [crit_di], 2
        jne n_c24f_bad
        test byte [crit_ah], 80h
        jnz n_c24f_bad
        PASS n_c24f

        ; the built-in handler: "Abort, Retry, Fail?" answered with F
        push ds
        lds dx, [old24]
        mov ax, 2524h
        int 21h
        pop ds
        mov si, k_fail
        call e9str
        mov ax, 3D00h
        mov dx, f_hello_abs
        int 21h
        jnc n_c24d_bad
        cmp ax, 21
        jne n_c24d_bad
        PASS n_c24d

        ; a handler answering Retry until the disk is back
        mov word [crit_calls], 0
        mov ax, 2524h
        mov dx, crit_retry
        int 21h
        PRINT m_wait3
        mov ax, 3D00h
        mov dx, f_hello_abs
        int 21h
        jc n_c24r_bad
        mov [handle], ax
        mov bx, ax
        mov ah, 3Fh
        mov cx, 64
        mov dx, secbuf2
        int 21h
        jc n_c24r_bad
        mov ah, 3Eh
        mov bx, [handle]
        int 21h
        cmp byte [secbuf2], 'v'
        jne n_c24r_bad
        cmp word [crit_calls], 0
        je n_c24r_bad
        PASS n_c24r

        mov ah, 16h
        mov dl, [unit]
        int 13h
        jnc n_chg3_bad
        cmp ah, 06h
        jne n_chg3_bad
        PASS n_chg3

        mov al, 1
        mov cx, 0001h
        xor dh, dh
        mov bx, secbuf
        call readsec
        jc n_boot3_bad
        mov si, secbuf+43
        mov di, label1
        mov cx, 11
        repe cmpsb
        jne n_boot3_bad
        PASS n_boot3
        jmp finish

; ------------------------------------------------------------ critical error handlers
crit_fail:
        inc word [cs:crit_calls]
        mov [cs:crit_al], al
        mov [cs:crit_ah], ah
        mov [cs:crit_di], di
        mov al, 3
        iret

crit_retry:
        inc word [cs:crit_calls]
        cmp word [cs:crit_calls], 200
        ja .give_up
        push cx
        mov cx, 2
        call wait_ticks
        pop cx
        mov al, 1
        iret
.give_up:
        mov al, 3
        iret

; ------------------------------------------------------------ helpers
; read AL sectors at CH/CL/DH of the drive into ES:BX, with the retries a
; BIOS caller makes (a disk change or spin-up error the first time)
readsec:
        mov [rs_cnt], al
        mov [rs_cx], cx
        mov [rs_dh], dh
        mov byte [rs_try], 3
.again: mov ah, 02h
        mov al, [rs_cnt]
        mov cx, [rs_cx]
        mov dh, [rs_dh]
        mov dl, [unit]
        int 13h
        jnc .ok
        mov [rs_st], ah
        xor ah, ah
        mov dl, [unit]
        int 13h
        dec byte [rs_try]
        jnz .again
        mov ah, [rs_st]
        stc
.ok:    ret

parse:
        mov si, 81h
        call skipsp
        lodsb
        and al, 0DFh
        cmp al, 'A'
        jb .bad
        cmp al, 'B'
        ja .bad
        mov [f_hello_abs], al
        mov [f_dosfile], al
        sub al, 'A'
        mov [unit], al
        call skipsp
        mov di, label1
        call gettok
        call skipsp
        mov di, label2
        call gettok
        call skipsp
        lodsb
        and al, 0DFh
        cmp al, 'E'
        jne .noe
        mov byte [eflag], 1
.noe:   clc
        ret
.bad:   stc
        ret

skipsp: cmp byte [si], ' '
        jne .r
        inc si
        jmp skipsp
.r:     ret

; a word from DS:SI into ES:DI, 11 characters padded with spaces
gettok: mov cx, 11
.c:     mov al, [si]
        cmp al, ' '
        je .pad
        cmp al, 0Dh
        je .pad
        or al, al
        jz .pad
        movsb
        loop .c
        ret
.pad:   mov al, ' '
        rep stosb
        ret

m_title db 'Floppy disk test', 13, 10, '$'
m_usage db 'FDTEST drive label label2 [E]', 13, 10, '$'
m_wait  db 'waiting for the disk to be changed', 13, 10, '$'
m_wait2 db 'waiting for the disk to be ejected', 13, 10, '$'
m_wait3 db 'retrying until the disk is back', 13, 10, '$'
n_equip db 'INT 11h: diskette drives$'
n_type  db 'INT 13h AH=15h: diskette with change line$'
n_parm  db 'INT 13h AH=08h: 1.44 MB drive, 80/2/18, parameter table$'
n_dpt   db 'INT 1Eh: diskette parameter table$'
n_chg0  db 'INT 13h AH=16h: no change at start$'
n_boot  db 'INT 13h AH=02h: boot sector, label$'
n_trk   db 'INT 13h AH=02h: a whole track$'
n_s19   db 'INT 13h: sector 19 not found (04h)$'
n_wr    db 'INT 13h AH=03h/04h: write, read back, verify$'
n_st    db 'INT 13h AH=01h: status 00h$'
n_fmt   db 'INT 13h AH=18h/05h: format a track$'
n_seld  db 'INT 21h AH=0Eh/19h: select the drive$'
n_free  db 'INT 21h AH=36h: free space$'
n_open  db 'INT 21h: open and read HELLO.TXT$'
n_find  db 'INT 21h AH=4Eh: find *.TXT$'
n_dosw  db 'INT 21h: create, write, read back, delete$'
n_i25   db 'INT 25h: boot sector$'
n_chg1  db 'INT 13h AH=16h: disk changed (06h)$'
n_chg2  db 'INT 13h AH=16h: then quiet$'
n_boot2 db 'INT 13h: the new disk$'
n_open2 db 'INT 21h: the new disk$'
n_ej    db 'INT 13h: no disk (80h)$'
n_c24f  db 'INT 24h: handler answers Fail -> error 21$'
n_c24d  db 'INT 24h: built-in Abort, Retry, Fail? answered F$'
n_c24r  db 'INT 24h: handler answers Retry until the disk is back$'
n_chg3  db 'INT 13h AH=16h: changed again$'
n_boot3 db 'INT 13h: the first disk is back$'
k_fail  db '!keys 21 A1', 0
f_hello db 'HELLO.TXT', 0
f_hello_abs db 'A:\HELLO.TXT', 0
f_dosfile db 'A:\DOSFILE.TXT', 0
f_wild  db '*.TXT', 0
unit    db 0
eflag   db 0
olddrv  db 0
label1  times 11 db ' '
label2  times 11 db ' '
old24   dd 0
p08es   dw 0
handle  dw 0
tries   dw 0
crit_calls dw 0
crit_al db 0
crit_ah db 0
crit_di dw 0
rs_cnt  db 0
rs_try  db 0
rs_st   db 0
rs_dh   db 0
rs_cx   dw 0

%include "TEST.INC"

        align 16
dta:
secbuf   equ dta + 128
secbuf2  equ secbuf + 512
wbuf     equ secbuf2 + 512
afields  equ wbuf + 512
trackbuf equ afields + 128
