; Expanded (INT 67h, LIM 4.0) and extended (XMS 3.0) memory.
        org 100h
%include "MACROS.INC"
start:
        PRINT m_title
        ; ---- EMS: driver present?
        mov ax, 3567h
        int 21h
        mov di, 0Ah
        mov si, emmname
        mov cx, 8
        repe cmpsb
        je .d1
        stc
.d1:    mov dx, n_emmname
        call report
        mov ah, 40h
        int 67h
        cmp ah, 1
        cmc
        mov dx, n_status
        call report
        mov ah, 46h
        int 67h
        PRINT m_emsver
        call printhex8
        call crlf
        mov ah, 41h
        int 67h
        mov [frame], bx
        PRINT m_frame
        mov ax, bx
        call printhex16
        call crlf
        mov ah, 42h
        int 67h
        push dx
        PRINT m_pages
        mov ax, bx
        call printdec
        mov al, '/'
        call putc
        pop ax
        call printdec
        call crlf
        ; allocate 4 pages, write two logical pages through physical page 0
        mov ah, 43h
        mov bx, 4
        int 67h
        mov [ehandle], dx
        cmp ah, 1
        cmc
        mov dx, n_ealloc
        call report
        mov ax, 4400h
        xor bx, bx
        mov dx, [ehandle]
        int 67h
        mov es, [frame]
        mov byte [es:0], 'A'
        mov byte [es:3FFFh], 'a'
        mov ax, 4400h
        mov bx, 1
        mov dx, [ehandle]
        int 67h
        mov byte [es:0], 'B'
        ; logical page 0 into physical page 1 as well
        mov ax, 4401h
        xor bx, bx
        mov dx, [ehandle]
        int 67h
        mov ax, [frame]
        add ax, 400h
        mov fs, ax
        cmp byte [fs:0], 'A'
        jne .mf
        cmp byte [fs:3FFFh], 'a'
        jne .mf
        cmp byte [es:0], 'B'
        jne .mf
        clc
        jmp .md
.mf:    stc
.md:    mov dx, n_emap
        call report
        mov ah, 45h
        mov dx, [ehandle]
        int 67h
        cmp ah, 1
        cmc
        mov dx, n_efree
        call report

        ; ---- XMS
        mov ax, 4300h
        int 2Fh
        cmp al, 80h
        je .x1
        stc
.x1:    mov dx, n_xms
        call report
        mov ax, 4310h
        int 2Fh
        mov [xms], bx
        mov [xms+2], es
        xor ah, ah
        call far [xms]
        PRINT m_xver
        call printhex16
        call crlf
        mov ah, 8
        call far [xms]
        push dx
        PRINT m_xfree
        call printdec
        mov al, '/'
        call putc
        pop ax
        call printdec
        call crlf
        ; allocate 64 KB, copy 16 bytes out and back
        mov ah, 9
        mov dx, 64
        call far [xms]
        mov [xhandle], dx
        cmp ax, 1
        je .x2
        stc
.x2:    mov dx, n_xalloc
        call report
        mov word [mv_len], 16
        mov word [mv_len+2], 0
        mov word [mv_sh], 0
        mov word [mv_so], pattern
        mov [mv_so+2], cs
        mov ax, [xhandle]
        mov [mv_dh], ax
        mov word [mv_do], 1000h
        mov word [mv_do+2], 0
        mov ah, 0Bh
        mov si, mv
        call far [xms]
        cmp ax, 1
        jne .xf
        mov ax, [xhandle]
        mov [mv_sh], ax
        mov word [mv_so], 1000h
        mov word [mv_so+2], 0
        mov word [mv_dh], 0
        mov word [mv_do], back
        mov [mv_do+2], cs
        mov ah, 0Bh
        mov si, mv
        call far [xms]
        cmp ax, 1
        jne .xf
        push cs
        pop es
        mov si, pattern
        mov di, back
        mov cx, 16
        repe cmpsb
        je .xd
.xf:    stc
.xd:    mov dx, n_xmove
        call report
        mov ah, 0Ah
        mov dx, [xhandle]
        call far [xms]
        cmp ax, 1
        je .x3
        stc
.x3:    mov dx, n_xfree
        call report
        ; A20 and the HMA
        mov ah, 5
        call far [xms]
        mov ah, 7
        call far [xms]
        cmp ax, 1
        je .x4
        stc
.x4:    mov dx, n_a20
        call report
        mov ah, 6
        call far [xms]
        mov ah, 1
        mov dx, 0FFFFh
        call far [xms]
        cmp ax, 1
        je .x5
        stc
.x5:    mov dx, n_hma
        call report
        mov ah, 2
        call far [xms]
        jmp finish

m_title db 'EMS / XMS test', 13, 10, '$'
m_emsver db 'EMS version: $'
m_frame db 'page frame segment: $'
m_pages db 'free/total pages: $'
m_xver  db 'XMS version: $'
m_xfree db 'XMS largest/total KB: $'
n_emmname db 'EMMXXXX0 device$'
n_status db 'EMS status$'
n_ealloc db 'EMS allocate$'
n_emap  db 'EMS map pages$'
n_efree db 'EMS release$'
n_xms   db 'XMS installed$'
n_xalloc db 'XMS allocate$'
n_xmove db 'XMS move out and back$'
n_xfree db 'XMS free$'
n_a20   db 'A20 local enable$'
n_hma   db 'HMA request$'
emmname db 'EMMXXXX0'
pattern db 'extended memory!'
back    times 16 db 0
frame   dw 0
ehandle dw 0
xhandle dw 0
xms     dd 0
mv:
mv_len  dd 0
mv_sh   dw 0
mv_so   dd 0
mv_dh   dw 0
mv_do   dd 0

%include "TEST.INC"
