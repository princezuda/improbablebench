; Trap cost probe (not part of a suite): how many port reads, planar EGA
; writes and BIOS calls the machine does in half a second.
        org 100h
%include "MACROS.INC"
start:
        call sync_tick
        push es
        push 40h
        pop es
        mov bx, [es:6Ch]
        add bx, 9
        xor ebp, ebp
.l:     in al, 61h
        inc ebp
        cmp [es:6Ch], bx
        jb .l
        pop es
        mov eax, ebp
        mov si, v1
        call e9val
        mov ax, 0Dh
        int 10h
        mov dx, 3CEh
        mov ax, 0205h
        out dx, ax
        call sync_tick
        push es
        push 40h
        pop fs
        mov ax, 0A000h
        mov es, ax
        mov bx, [fs:6Ch]
        add bx, 9
        xor ebp, ebp
        xor di, di
.m:     mov byte [es:di], 5
        inc di
        and di, 1FFFh
        inc ebp
        cmp [fs:6Ch], bx
        jb .m
        pop es
        mov ax, 3
        int 10h
        mov eax, ebp
        mov si, v2
        call e9val
        ; Mode X pixels, a map mask per pixel (a dissolve)
        mov ax, 13h
        int 10h
        mov dx, 3C4h
        mov ax, 0604h
        out dx, ax
        call sync_tick
        push es
        push 40h
        pop fs
        mov ax, 0A000h
        mov es, ax
        mov bx, [fs:6Ch]
        add bx, 9
        xor ebp, ebp
        xor si, si
.p:     mov cx, si
        and cl, 3
        mov ah, 1
        shl ah, cl
        mov al, 2
        mov dx, 3C4h
        out dx, ax
        mov di, si
        shr di, 2
        mov byte [es:di], 7
        add si, 1237
        inc ebp
        cmp [fs:6Ch], bx
        jb .p
        mov [pix], ebp
        ; Wolfenstein columns: a map mask, then 100 bytes down the column
        call sync_tick
        mov bx, [fs:6Ch]
        add bx, 9
        xor ebp, ebp
        xor si, si
.c:     mov cx, si
        and cl, 3
        mov ah, 1
        shl ah, cl
        mov al, 2
        mov dx, 3C4h
        out dx, ax
        mov di, si
        shr di, 2
        mov cx, 100
.cl:    mov byte [es:di], 9
        add di, 80
        loop .cl
        inc si
        cmp si, 320
        jb .c2
        xor si, si
.c2:    inc ebp
        cmp [fs:6Ch], bx
        jb .c
        mov [cols], ebp
        ; Wolfenstein's fizzle: per pixel a map mask, a read map, a read from
        ; the hidden page and a write to the shown one
        call sync_tick
        mov bx, [fs:6Ch]
        add bx, 9
        xor ebp, ebp
        xor si, si
.f:     mov cx, si
        and cl, 3
        mov ah, 1
        shl ah, cl
        mov al, 2
        mov dx, 3C4h
        out dx, ax
        mov ah, cl
        mov al, 4
        mov dx, 3CEh
        out dx, ax
        mov di, si
        shr di, 2
        mov al, [es:di + 4000h]
        mov [es:di], al
        add si, 1237
        inc ebp
        cmp [fs:6Ch], bx
        jb .f
        mov [fizz], ebp
        pop es
        mov ax, 3
        int 10h
        mov eax, [pix]
        mov si, v4
        call e9val
        mov eax, [cols]
        mov si, v5
        call e9val
        mov eax, [fizz]
        mov si, v6
        call e9val
        call sync_tick
        push es
        push 40h
        pop es
        mov bx, [es:6Ch]
        add bx, 9
        xor ebp, ebp
.n:     mov ah, 0
        int 1Ah
        inc ebp
        cmp [es:6Ch], bx
        jb .n
        pop es
        mov eax, ebp
        mov si, v3
        call e9val
        jmp finish
v1 db 'io_traps_per_halfsec', 0
v2 db 'planar_writes_per_halfsec', 0
v3 db 'int1a_per_halfsec', 0
v4 db 'modex_mask_pixels_per_halfsec', 0
v5 db 'modex_columns_per_halfsec', 0
cols dd 0
fizz dd 0
v6 db 'fizzle_pixels_per_halfsec', 0
pix dd 0
%include "TEST.INC"
%include "HW.INC"
