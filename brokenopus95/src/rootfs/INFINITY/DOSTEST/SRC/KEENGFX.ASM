; Commander Keen 4-6 style EGA refresh, done the way its engine does it:
;
;  * mode 0Dh with a 512-pixel virtual buffer (CRTC offset 32 words)
;  * sixteen 16x16 tiles drawn plane by plane (map mask) into off-screen
;    video memory, then the play field built from them with LATCHED COPIES
;    (write mode 1, rep movsb from video memory to video memory; the bit
;    mask is ignored in that mode, so it is left at 0 on purpose)
;  * a masked sprite drawn per plane with the CPU (map mask + read map)
;  * a status bar at offset 0 drawn with write mode 2 and the bit mask,
;    shown below a split screen (line compare), with the pel panning
;    compatibility bit keeping it still while the play field pans
;  * smooth scrolling: CRTC start address written in display enable, pel
;    panning written in the following vertical retrace
;  * the start address is LATCHED at the vertical retrace: a frame saved
;    after only its high byte (and then both bytes) is written must still
;    show the old position; the new one appears after the retrace
;  * 3DAh timing: retrace rate against the RTC, pulse width, display
;    enable toggling during the frame
;
; Frames KGFX1..5 are compared by apps/dostest/gamecheck.py with its own
; rendering of the same picture, pixel for pixel.
        org 100h
%include "MACROS.INC"
LINE    equ 64
PLAY    equ 1000h
TILES   equ 8000h
STATUSH equ 40
PLAYH   equ 224
; scroll positions: start address and pel panning for virtual (x, y)
%define SA(x, y) (PLAY + (y) * LINE + ((x) >> 3))
S1X     equ 21
S1Y     equ 37
S2X     equ 100
S2Y     equ 67
S3X     equ 43
S3Y     equ 10
start:
        call pit0_linear
        mov ax, 0Dh
        int 10h
        call build_palette
        mov si, pal
        xor al, al
        mov cx, 16
        call dac_set
        mov al, 21h                     ; graphics, pel panning compatibility
        call attr_ident
        mov dx, 3D4h
        mov ax, (LINE / 2) << 8 | 13h   ; offset: 32 words
        out dx, ax
        mov ax, 0A000h
        mov es, ax
        ; clear all planes
        mov dx, 3C4h
        mov ax, 0F02h
        out dx, ax
        xor di, di
        xor ax, ax
        mov cx, 8000h
        rep stosw
        call draw_tiles
        call build_play
        call verify_play
        mov dx, n_latchcopy
        call check
        call draw_sprite
        call draw_status
        ; split screen: line compare 319 (row 160 of the double-scanned
        ; 200), bit 8 in CRTC 7 bit 4, bit 9 (CRTC 9 bit 6) cleared
        mov dx, 3D4h
        mov ax, 3F18h
        out dx, ax
        mov al, 7
        out dx, al
        inc dx
        in al, dx
        or al, 10h
        out dx, al
        dec dx
        mov ax, 8009h
        out dx, ax
        ; ---- scroll to S1 and save it
        mov bx, SA(S1X, S1Y)
        mov al, S1X & 7
        call set_screen
        call vr_wait
        call vr_wait
        DEBUG c_shot1
        ; ---- the start address latch
        mov byte [tries], 0
.att:   mov bx, SA(S1X, S1Y)
        mov al, S1X & 7
        call set_screen
        call vr_wait
        call vr_end
        call de_wait                    ; the first scanline of a frame
        call pit_stamp
        mov [t0], eax
        mov dx, 3D4h
        mov ax, (SA(S2X, S2Y) & 0FF00h) | 0Ch
        out dx, ax
        DEBUG c_shot2                   ; high byte only: must still be S1
        mov dx, 3D4h
        mov ax, (SA(S2X, S2Y) << 8) & 0FF00h | 0Dh
        out dx, ax
        DEBUG c_shot3                   ; both bytes, same frame: still S1
        call pit_stamp                  ; (the machine's clock stands still
        sub eax, [t0]                   ; while a frame is saved)
        cmp eax, 12 * 1193              ; well before the retrace at line 412
        jb .inframe
        inc byte [tries]
        cmp byte [tries], 20
        jb .att
        stc
        jmp .lat
.inframe:
        call vr_wait                    ; the retrace latches S2
        mov dx, 3DAh
        in al, dx
        mov dx, 3C0h
        mov al, 33h
        out dx, al
        mov al, S2X & 7
        out dx, al
        call vr_end
        call de_wait
        DEBUG c_shot4                   ; S2
        clc
.lat:   mov dx, n_latch
        call check
        movzx eax, byte [tries]
        mov si, v_tries
        call e9val
        ; ---- panning compatibility off: the split part pans too
        mov dx, 3DAh
        in al, dx
        mov dx, 3C0h
        mov al, 30h
        out dx, al
        mov al, 01h
        out dx, al
        mov al, 20h
        out dx, al
        mov bx, SA(S3X, S3Y)
        mov al, S3X & 7
        call set_screen
        call vr_wait
        call vr_wait
        DEBUG c_shot5
        call timing
        mov ax, 3
        int 10h
        PRINT m_title
        jmp finish

; ------------------------------------------------------------------ drawing
; colour of pixel (cl, ch) of tile bl -> al
tile_colour:
        push cx
        push dx
        mov al, cl
        shr al, 2
        add al, bl
        mov dl, ch
        shr dl, 2
        shl dl, 1
        add al, dl
        mov dl, cl
        xor dl, ch
        and dl, 1
        shl dl, 3
        add al, dl
        and al, 15
        pop dx
        pop cx
        ret

draw_tiles:
        xor bh, bh                      ; plane
.pl:    mov cl, bh
        mov ah, 1
        shl ah, cl
        mov al, 2
        mov dx, 3C4h
        out dx, ax                      ; map mask = this plane
        mov di, TILES
        xor bl, bl                      ; tile
.t:     xor ch, ch                      ; py
.y:     xor cl, cl                      ; px
.b:     xor ah, ah                      ; the byte being built
        mov dh, 8
.bit:   call tile_colour
        push cx
        mov cl, bh
        shr al, cl
        pop cx
        and al, 1
        add ah, ah
        or ah, al
        inc cl
        dec dh
        jnz .bit
        mov [es:di], ah
        inc di
        cmp cl, 16
        jb .b
        inc ch
        cmp ch, 16
        jb .y
        inc bl
        cmp bl, 16
        jb .t
        inc bh
        cmp bh, 4
        jb .pl
        mov dx, 3C4h
        mov ax, 0F02h
        out dx, ax
        ret

; tile number at (tx = bl, ty = bh) -> al
tile_at:
        push dx
        mov al, bh
        mov dl, 3
        mul dl
        mov dl, al
        mov al, bl
        mov ah, 7
        mul ah
        add al, dl
        and al, 15
        pop dx
        ret

build_play:
        mov dx, 3CEh
        mov ax, 0105h                   ; write mode 1
        out dx, ax
        mov ax, 0008h                   ; bit mask 0: write mode 1 ignores it
        out dx, ax
        push ds
        push es
        pop ds
        xor bh, bh                      ; ty
.ty:    xor bl, bl                      ; tx
.tx:    call tile_at
        xor ah, ah
        shl ax, 5
        add ax, TILES
        mov si, ax
        movzx ax, bh
        shl ax, 10                      ; ty * 16 lines * 64
        add ax, PLAY
        movzx dx, bl
        shl dx, 1
        add ax, dx
        mov di, ax
        mov cx, 16
.ln:    movsb                           ; each read loads the latches,
        movsb                           ; each write stores them
        add di, LINE - 2
        loop .ln
        inc bl
        cmp bl, 32
        jb .tx
        inc bh
        cmp bh, PLAYH / 16
        jb .ty
        pop ds
        mov dx, 3CEh
        mov ax, 0005h
        out dx, ax
        mov ax, 0FF08h
        out dx, ax
        ret

; every play field byte of every plane against its tile: CF = mismatch
verify_play:
        mov word [bad], 0
        xor bp, bp                      ; plane
.pl:    mov dx, 3CEh
        mov ax, bp
        mov ah, al
        mov al, 4
        out dx, ax                      ; read map select
        xor bh, bh
.ty:    xor bl, bl
.tx:    call tile_at
        xor ah, ah
        shl ax, 5
        add ax, TILES
        mov si, ax
        movzx ax, bh
        shl ax, 10
        add ax, PLAY
        movzx dx, bl
        shl dx, 1
        add ax, dx
        mov di, ax
        mov cx, 16
.ln:    mov ax, [es:si]
        cmp ax, [es:di]
        je .eq
        inc word [bad]
.eq:    add si, 2
        add di, LINE
        loop .ln
        inc bl
        cmp bl, 32
        jb .tx
        inc bh
        cmp bh, PLAYH / 16
        jb .ty
        inc bp
        cmp bp, 4
        jb .pl
        movzx eax, word [bad]
        mov si, v_bad
        call e9val
        cmp word [bad], 1
        cmc
        ret

; a 16x16 diamond at virtual (40, 50), colour (dx + dy) & 15, drawn plane
; by plane with the CPU doing the masking (read map = map mask plane)
SPRX    equ 40
SPRY    equ 50
draw_sprite:
        xor bp, bp                      ; plane
.pl:    mov cx, bp
        mov ah, 1
        shl ah, cl
        mov al, 2
        mov dx, 3C4h
        out dx, ax
        mov ax, bp
        mov ah, al
        mov al, 4
        mov dx, 3CEh
        out dx, ax
        xor ch, ch                      ; dy
.y:     xor cl, cl                      ; dx
.b:     xor bx, bx                      ; bl = mask byte, bh = data byte
        mov dh, 8
.bit:   add bl, bl
        add bh, bh
        ; inside if |2dx-15| + |2dy-15| <= 14
        mov al, cl
        add al, al
        sub al, 15
        jns .p1
        neg al
.p1:    mov ah, ch
        add ah, ah
        sub ah, 15
        jns .p2
        neg ah
.p2:    add al, ah
        cmp al, 14
        ja .out
        or bl, 1
        mov al, cl
        add al, ch
        and al, 15
        push cx
        mov cx, bp
        shr al, cl
        pop cx
        and al, 1
        or bh, al
.out:   inc cl
        dec dh
        jnz .bit
        ; the byte: (screen AND NOT mask) OR data
        movzx di, ch
        shl di, 6
        add di, PLAY + SPRY * LINE + SPRX / 8
        movzx ax, cl
        dec ax
        shr ax, 3
        add di, ax
        mov al, [es:di]
        not bl
        and al, bl
        or al, bh
        mov [es:di], al
        cmp cl, 16
        jb .b
        inc ch
        cmp ch, 16
        jb .y
        inc bp
        cmp bp, 4
        jb .pl
        mov dx, 3C4h
        mov ax, 0F02h
        out dx, ax
        mov dx, 3CEh
        mov ax, 0004h
        out dx, ax
        ret

; status bar at offset 0: write mode 2, first every pixel of a byte in
; colour A = ((x + y / 8) & 7) | 8, then the right four in colour B =
; (3x + y) & 7 through the bit mask (the latches keep the left four)
draw_status:
        mov dx, 3CEh
        mov ax, 0205h
        out dx, ax
        mov ax, 0FF08h
        out dx, ax
        xor di, di
        xor ch, ch                      ; y
.y1:    xor cl, cl                      ; byte x
.x1:    mov al, ch
        shr al, 3
        add al, cl
        and al, 7
        or al, 8
        mov ah, [es:di]
        stosb
        inc cl
        cmp cl, LINE
        jb .x1
        inc ch
        cmp ch, STATUSH
        jb .y1
        mov dx, 3CEh
        mov ax, 0F08h
        out dx, ax
        xor di, di
        xor ch, ch
.y2:    xor cl, cl
.x2:    mov al, cl
        mov ah, 3
        mul ah
        add al, ch
        and al, 7
        mov ah, [es:di]                 ; latches
        stosb
        inc cl
        cmp cl, LINE
        jb .x2
        inc ch
        cmp ch, STATUSH
        jb .y2
        mov ax, 0FF08h
        out dx, ax
        mov ax, 0005h
        out dx, ax
        ret

build_palette:
        mov di, pal
        xor cx, cx
.l:     mov al, cl
        shl al, 2
        and al, 63
        stosb
        mov al, cl
        mov ah, 13
        mul ah
        add al, 7
        and al, 63
        stosb
        mov al, cl
        mov ah, 29
        mul ah
        add al, 3
        and al, 63
        stosb
        inc cx
        cmp cx, 16
        jb .l
        ret

; ------------------------------------------------------------------ timing
timing:
        ; the retrace period: 64 frames timed with the PIT, the median
        ; interval (a frame lost while the host had the CPU only makes one
        ; interval longer): 17022 counts at 70.086 Hz
        call vr_wait
        call pit_stamp
        mov [t0], eax
        xor bx, bx
.r1:    call vr_wait
        call pit_stamp
        mov edx, eax
        sub eax, [t0]
        mov [t0], edx
        mov [ivals + bx], eax
        add bx, 4
        cmp bx, 64 * 4
        jb .r1
        ; insertion sort of the 64 dwords
        mov si, 4
.o:     mov edx, [ivals + si]
        mov di, si
.i:     or di, di
        jz .put
        cmp [ivals + di - 4], edx
        jbe .put
        mov ecx, [ivals + di - 4]
        mov [ivals + di], ecx
        sub di, 4
        jmp .i
.put:   mov [ivals + di], edx
        add si, 4
        cmp si, 64 * 4
        jb .o
        mov ebx, [ivals + 32 * 4]
        mov eax, 1193182 * 100
        xor edx, edx
        div ebx                         ; Hz x 100
        mov si, v_vrhz
        call e9val
        mov ebx, 7008 - 70
        mov ecx, 7008 + 70
        call range
        mov dx, n_rate
        call check
        ; vertical sync pulse width with the PIT (2 lines = 76 counts): the
        ; shortest of eight, as a poll can only make a pulse look longer
        mov ebp, 0FFFFFFFFh
        mov cx, 8
.pw:    push cx
        call vr_end
        mov dx, 3DAh
.pa:    in al, dx
        test al, 8
        jz .pa
        call pit0_read
        mov bx, ax
.pb:    in al, dx
        test al, 8
        jnz .pb
        call pit0_read
        sub bx, ax                      ; mode 2: down by one per count
        jc .pw2                         ; the counter reloaded: measure again
        movzx ebx, bx
        cmp ebx, ebp
        jae .pw1
        mov ebp, ebx
.pw1:   pop cx
        loop .pw
        jmp .pw3
.pw2:   pop cx
        jmp .pw
.pw3:   mov eax, ebp
        mov si, v_pulse
        call e9val
        mov ebx, 30
        mov ecx, 200
        call range
        mov dx, n_pulse
        call check
        ; display enable must toggle (horizontal blanking) inside the
        ; frame, and stay off during the retrace
        call vr_end
        xor bp, bp
        xor bl, bl
        mov dx, 3DAh
.de:    in al, dx
        test al, 8
        jnz .dedone
        and al, 1
        cmp al, bl
        je .de
        mov bl, al
        inc bp
        jmp .de
.dedone:
        mov cx, 20
        xor bh, bh
.dv:    in al, dx
        test al, 8
        jz .dvx
        test al, 1
        jnz .dvx
        inc bh                          ; display enabled during retrace
.dvx:   loop .dv
        movzx eax, bp
        mov si, v_de
        call e9val
        cmp bp, 20
        jb .debad
        cmp bh, 0
        jne .debad
        clc
        jmp .der
.debad: stc
.der:   mov dx, n_de
        call check
        call pit0_bios
        ret

tries   db 0
t0      dd 0
secs    db 0
lastsec db 0
lastvr  db 0
bad     dw 0
m_title db 'Keen-style EGA test', 13, 10, '$'
n_latchcopy db 'latched tile copies (write mode 1) match their tiles$'
n_latch db 'start address latched at the vertical retrace$'
n_rate  db 'vertical retrace at 70.09 Hz within 1%$'
n_pulse db 'vertical sync pulse about two lines$'
n_de    db 'display enable toggles in the frame, off in the retrace$'
v_bad   db 'keengfx_copy_mismatch', 0
v_tries db 'keengfx_latch_retries', 0
v_vrhz  db 'keengfx_retrace_hz_x100', 0
v_pulse db 'keengfx_vsync_pit', 0
v_de    db 'keengfx_de_toggles', 0
c_shot1 db '!shot C:\INFINITY\LOGS\KGFX1.BMP', 0
c_shot2 db '!shot C:\INFINITY\LOGS\KGFX2.BMP', 0
c_shot3 db '!shot C:\INFINITY\LOGS\KGFX3.BMP', 0
c_shot4 db '!shot C:\INFINITY\LOGS\KGFX4.BMP', 0
c_shot5 db '!shot C:\INFINITY\LOGS\KGFX5.BMP', 0

%include "TEST.INC"
%include "HW.INC"
pal     times 48 db 0
ivals   times 64 dd 0
