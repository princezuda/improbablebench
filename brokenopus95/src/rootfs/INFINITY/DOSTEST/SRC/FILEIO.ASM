; INT 21h file I/O: create, write, close, open, seek, read, find, rename,
; delete, directories, FCB open/read. Exit code = number of failures.
        org 100h
%include "MACROS.INC"
start:
        PRINT m_title
        ; create
        mov ah, 3Ch
        xor cx, cx
        mov dx, f_name1
        int 21h
        jc .cf
        mov [handle], ax
.cf:    mov dx, n_create
        call report
        ; write 26 bytes
        mov ah, 40h
        mov bx, [handle]
        mov cx, 26
        mov dx, alpha
        int 21h
        jc .wf
        cmp ax, 26
        je .wf
        stc
.wf:    mov dx, n_write
        call report
        mov ah, 3Eh
        mov bx, [handle]
        int 21h
        mov dx, n_close
        call report
        ; open for reading
        mov ax, 3D00h
        mov dx, f_name1
        int 21h
        jc .of
        mov [handle], ax
.of:    mov dx, n_open
        call report
        ; seek to 10 and read 5
        mov ax, 4200h
        mov bx, [handle]
        xor cx, cx
        mov dx, 10
        int 21h
        mov ah, 3Fh
        mov bx, [handle]
        mov cx, 5
        mov dx, buf
        int 21h
        jc .rf
        cmp ax, 5
        jne .rbad
        mov si, buf
        mov di, alpha+10
        mov cx, 5
        repe cmpsb
        je .rf
.rbad:  stc
.rf:    mov dx, n_read
        call report
        ; seek to the end: size 26
        mov ax, 4202h
        mov bx, [handle]
        xor cx, cx
        xor dx, dx
        int 21h
        jc .sf
        cmp ax, 26
        je .sf
        stc
.sf:    mov dx, n_seek
        call report
        mov ah, 3Eh
        mov bx, [handle]
        int 21h
        ; find first *.TMP
        mov ah, 1Ah
        mov dx, dta
        int 21h
        mov ah, 4Eh
        xor cx, cx
        mov dx, f_wild
        int 21h
        jc .ff
        cmp word [dta+1Ah], 26
        jne .ffbad
        mov si, dta+1Eh
        mov di, f_name1
        mov cx, 10
        repe cmpsb
        je .ff
.ffbad: stc
.ff:    mov dx, n_find
        call report
        ; rename
        mov ah, 56h
        mov dx, f_name1
        push ds
        pop es
        mov di, f_name2
        int 21h
        mov dx, n_rename
        call report
        ; FCB open + sequential read of the renamed file
        mov ah, 0Fh
        mov dx, fcb
        int 21h
        cmp al, 0
        jne .fcbf
        mov ah, 1Ah
        mov dx, buf
        int 21h
        mov word [fcb+0Eh], 128         ; record size
        mov ah, 14h
        mov dx, fcb
        int 21h
        cmp al, 3                       ; partial record
        jne .fcbf
        cmp byte [buf], 'A'
        jne .fcbf
        mov ah, 10h
        mov dx, fcb
        int 21h
        clc
        jmp .fcbd
.fcbf:  stc
.fcbd:  mov dx, n_fcb
        call report
        ; delete, then it must be gone
        mov ah, 41h
        mov dx, f_name2
        int 21h
        mov dx, n_delete
        call report
        mov ah, 1Ah
        mov dx, dta
        int 21h
        mov ah, 4Eh
        xor cx, cx
        mov dx, f_name2
        int 21h
        cmc                             ; must fail
        mov dx, n_gone
        call report
        ; directories
        mov ah, 39h
        mov dx, d_name
        int 21h
        mov dx, n_mkdir
        call report
        mov ah, 3Bh
        mov dx, d_name
        int 21h
        mov dx, n_chdir
        call report
        mov ah, 47h
        xor dl, dl
        mov si, buf
        int 21h
        PRINT m_cwd
        mov si, buf
.p:     lodsb
        or al, al
        jz .p2
        call putc
        jmp .p
.p2:    call crlf
        mov ah, 3Bh
        mov dx, d_up
        int 21h
        mov ah, 3Ah
        mov dx, d_name
        int 21h
        mov dx, n_rmdir
        call report
        ; free disk space
        mov ah, 36h
        xor dl, dl
        int 21h
        cmp ax, 0FFFFh
        cmc
        mov dx, n_free
        call report
        jmp finish

m_title db 'File I/O test', 13, 10, '$'
m_cwd   db 'current directory: $'
n_create db 'create$'
n_write db 'write$'
n_close db 'close$'
n_open  db 'open$'
n_read  db 'seek+read$'
n_seek  db 'seek end$'
n_find  db 'find first$'
n_rename db 'rename$'
n_fcb   db 'FCB open/read$'
n_delete db 'delete$'
n_gone  db 'deleted file not found$'
n_mkdir db 'mkdir$'
n_chdir db 'chdir$'
n_rmdir db 'rmdir$'
n_free  db 'free space$'
f_name1 db 'TEST1.TMP', 0
f_name2 db 'TEST2.TMP', 0
f_wild  db '*.TMP', 0
d_name  db 'TSTDIR', 0
d_up    db '..', 0
alpha   db 'ABCDEFGHIJKLMNOPQRSTUVWXYZ'
fcb     db 0, 'TEST2   TMP'
        times 37-($-fcb) db 0
handle  dw 0
dta     times 128 db 0
buf     times 128 db 0

%include "TEST.INC"
