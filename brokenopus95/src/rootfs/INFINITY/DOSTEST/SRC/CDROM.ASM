; MSCDEX: the INT 2Fh AH=15h CD-ROM extensions and the MSCD001 driver.
; Expects two CD drives: the ATAPI drive holding the MSCDEX test ISO (with
; README.TXT) and a virtual drive holding a disc with a data track and at
; least one audio track (run_mscdex.sh mounts AUDIO.CUE with ISOMOUNT.EXE).
        org 100h
        cpu 386
%include "MACROS.INC"
%macro CHECK 1          ; after cmp: equal-or-above passes (jb fails)
        mov dx, %1
        call report_log
%endmacro
%macro CHECKC 1         ; CF set = failure
        mov dx, %1
        call report_log
%endmacro
%macro CHECKZ 1         ; ZF clear = failure (after cmp for equality)
        jz %%ok
        stc
        jmp %%r
%%ok:   clc
%%r:    mov dx, %1
        call report_log
%endmacro

start:
        PRINT m_title
        ; ---- installation check: BX drives, CX first letter
        xor bx, bx
        mov ax, 1500h
        int 2Fh
        mov [ncd], bx
        mov [first], cl
        cmp bx, 2
        CHECK n_install
        ; ---- version 2.23
        mov ax, 150Ch
        int 2Fh
        cmp bx, 0217h
        CHECKZ n_version
        ; ---- drive letters: the first matches 1500h
        push ds
        pop es
        mov bx, letters
        mov ax, 150Dh
        int 2Fh
        mov al, [letters]
        cmp al, [first]
        CHECKZ n_letters
        ; ---- drive check: yes for the CD, no for C:
        mov ax, 150Bh
        xor cx, cx
        mov cl, [first]
        int 2Fh
        cmp bx, 0ADADh
        jne .dcf
        or ax, ax
        jz .dcf
        mov ax, 150Bh
        mov cx, 2
        int 2Fh
        or ax, ax
        jnz .dcf
        clc
        jmp .dcr
.dcf:   stc
.dcr:   CHECKC n_drvchk
        ; ---- find the audio drive: the one whose disc has more than one track
        mov si, 0
.fa:    cmp si, [ncd]
        jae .fad
        mov al, [letters + si]
        mov [drive], al
        mov al, 10
        call ioctl_in
        jc .fan
        mov al, [cbuf + 2]
        cmp al, [cbuf + 1]
        jbe .fan
        mov al, [drive]
        mov [adrive], al
        mov byte [have_audio], 1
        jmp .fan2
.fan:   mov al, [drive]
        cmp byte [have_data], 0
        jne .fan2
        mov [ddrive], al
        mov byte [have_data], 1
.fan2:  inc si
        jmp .fa
.fad:   cmp byte [have_data], 1
        CHECK n_finddata
        cmp byte [have_audio], 1
        CHECK n_findaudio
        mov al, [ddrive]
        mov [drive], al

        ; ---- 1505h: volume descriptor 0 is the primary one
        push ds
        pop es
        mov bx, sector
        xor cx, cx
        mov cl, [drive]
        xor dx, dx
        mov ax, 1505h
        int 2Fh
        jc .vf
        cmp ax, 1
        jne .vf
        call is_cd001
        jmp .vr
.vf:    stc
.vr:    CHECKC n_vtoc
        ; ---- 1508h: absolute read of sector 16 is the same descriptor
        mov di, sector
        mov cx, 2048
        xor al, al
        rep stosb
        mov bx, sector
        xor cx, cx
        mov cl, [drive]
        xor si, si
        mov di, 16
        mov dx, 1
        mov ax, 1508h
        int 2Fh
        jc .af
        call is_cd001
        jmp .ar
.af:    stc
.ar:    CHECKC n_absread
        ; ---- 1502h: copyright file name (may be empty, must not fail)
        mov bx, cbuf
        xor cx, cx
        mov cl, [drive]
        mov ax, 1502h
        int 2Fh
        CHECKC n_copyright
        ; ---- 150Fh: directory entry of \README.TXT
        mov bx, p_readme
        mov si, ds
        mov di, sector
        xor cx, cx
        mov cl, [drive]
        mov ax, 150Fh
        int 2Fh
        jc .def
        cmp ax, 1
        jne .def
        cmp byte [sector + 32], 10      ; "README.TXT" or "README.TXT;1"
        jb .def
        cmp dword [sector + 33], 'READ'
        jne .def
        mov eax, [sector + 10]          ; data length
        cmp eax, readme_len
        jne .def
        clc
        jmp .der
.def:   stc
.der:   CHECKC n_dirent
        ; ---- IOCTL input 0: the device header is MSCD001
        mov al, 0
        call ioctl_in
        jc .hf
        les di, [cbuf + 1]
        mov [devhdr], di
        mov [devhdr + 2], es
        cmp dword [es:di + 10], 'MSCD'
        jne .hf
        cmp word [es:di + 14], '00'
        jne .hf
        push ds
        pop es
        clc
        jmp .hr
.hf:    push ds
        pop es
        stc
.hr:    CHECKC n_header
        ; ---- IOCTL input 8: volume size
        mov al, 8
        call ioctl_in
        jc .sf
        cmp dword [cbuf + 1], 17
        jb .sf
        mov eax, [cbuf + 1]
        mov [volsize], eax
        clc
        jmp .sr
.sf:    stc
.sr:    CHECKC n_volsize
        ; ---- IOCTL input 9: media not changed
        mov al, 9
        call ioctl_in
        jc .mf
        cmp byte [cbuf + 1], 1
        jmp .mr
.mf:    stc
.mr:    CHECKZ n_media
        ; ---- IOCTL input 6: status says a disc is present
        mov al, 6
        call ioctl_in
        jc .stf
        test word [cbuf + 1], 0800h
        jnz .stf
        clc
        jmp .str
.stf:   stc
.str:   CHECKC n_status
        ; ---- READ LONG through the device request
        mov di, sector
        mov cx, 2048
        xor al, al
        rep stosb
        call clear_req
        mov byte [req + 2], 128
        mov word [req + 0Eh], sector
        mov [req + 10h], ds
        mov word [req + 12h], 1
        mov dword [req + 14h], 16
        call send_req
        jc .rlf
        call is_cd001
        jmp .rlr
.rlf:   stc
.rlr:   CHECKC n_readlong
        ; ---- the driver called directly: strategy + interrupt, IOCTL input 8
        call clear_req
        mov byte [req + 2], 3
        mov byte [cbuf], 8
        mov dword [cbuf + 1], 0
        mov word [req + 0Eh], cbuf
        mov [req + 10h], ds
        mov word [req + 12h], 5
        mov byte [req + 1], 0           ; subunit 0 = the first drive
        les di, [devhdr]
        mov ax, [es:di + 6]
        mov [strat], ax
        mov ax, [es:di + 8]
        mov [intr], ax
        mov [strat + 2], es
        mov [intr + 2], es
        push ds
        pop es
        mov bx, req
        call far [strat]
        call far [intr]
        test word [req + 3], 8000h
        jnz .dcf2
        test word [req + 3], 0100h
        jz .dcf2
        cmp dword [cbuf + 1], 17
        jb .dcf2
        clc
        jmp .dcr2
.dcf2:  stc
.dcr2:  CHECKC n_direct
        ; ---- DOS file access on the CD letter
        mov al, [ddrive]
        add al, 'A'
        mov [p_file], al
        mov ax, 3D00h
        mov dx, p_file
        int 21h
        jc .ff
        mov bx, ax
        mov ah, 3Fh
        mov cx, 64
        mov dx, sector
        int 21h
        pushf
        push ax
        mov ah, 3Eh
        int 21h
        pop ax
        popf
        jc .ff
        cmp ax, readme_len
        jne .ff
        mov si, readme
        mov di, sector
        mov cx, readme_len
        repe cmpsb
        jne .ff
        clc
        jmp .fr
.ff:    stc
.fr:    CHECKC n_dosfile
        ; ---- IOCTL 4409h: the CD is a remote (redirector) drive
        mov ax, 4409h
        mov bl, [ddrive]
        inc bl
        int 21h
        jc .rf
        test dx, 1000h
        jz .rf
        clc
        jmp .rr
.rf:    stc
.rr:    CHECKC n_remote

        ; ================================================= audio drive
        cmp byte [have_audio], 1
        jne .done
        mov al, [adrive]
        mov [drive], al
        ; ---- track 2 is audio
        mov byte [cbuf + 1], 2
        mov al, 11
        call ioctl_in
        jc .t2f
        test byte [cbuf + 6], 40h       ; control bit 2 (data) in the high nibble
        jnz .t2f
        ; Red Book start -> HSG: (min*60 + sec)*75 + frame - 150
        movzx eax, byte [cbuf + 4]      ; minutes
        imul eax, 60
        movzx ebx, byte [cbuf + 3]      ; seconds
        add eax, ebx
        imul eax, 75
        movzx ebx, byte [cbuf + 2]      ; frames
        add eax, ebx
        sub eax, 150
        mov [t2start], eax
        clc
        jmp .t2r
.t2f:   stc
.t2r:   CHECKC n_track
        ; ---- play three seconds of track 2
        call clear_req
        mov byte [req + 2], 132
        mov eax, [t2start]
        mov [req + 0Eh], eax
        mov dword [req + 12h], 225
        call send_req
        CHECKC n_play
        mov cx, 18
        call wait_ticks
        ; ---- while playing: busy, and the Q channel is in track 2
        mov al, 12
        call ioctl_in
        test word [req + 3], 0200h
        jz .qf
        cmp byte [cbuf + 2], 02h        ; BCD track number
        jne .qf
        clc
        jmp .qr
.qf:    stc
.qr:    CHECKC n_qchan
        ; ---- STOP pauses: audio status paused
        call clear_req
        mov byte [req + 2], 133
        call send_req
        mov al, 15
        call ioctl_in
        jc .pf
        test word [cbuf + 1], 1
        jz .pf
        cmp dword [cbuf + 3], 0         ; start of the last play, Red Book
        je .pf
        clc
        jmp .pr
.pf:    stc
.pr:    CHECKC n_pause
        ; ---- RESUME: busy again
        call clear_req
        mov byte [req + 2], 136
        call send_req
        jc .rsf
        test word [req + 3], 0200h
        jz .rsf
        clc
        jmp .rsr
.rsf:   stc
.rsr:   CHECKC n_resume
        ; ---- STOP twice: stopped, not paused, not busy
        call clear_req
        mov byte [req + 2], 133
        call send_req
        call clear_req
        mov byte [req + 2], 133
        call send_req
        test word [req + 3], 0200h
        jnz .s2f
        mov al, 15
        call ioctl_in
        jc .s2f
        test word [cbuf + 1], 1
        jnz .s2f
        clc
        jmp .s2r
.s2f:   stc
.s2r:   CHECKC n_stop
.done:
        call finish

; ---------------------------------------------------------------- helpers
; CF = not "CD001" at sector+1
is_cd001:
        cmp byte [sector + 1], 'C'
        jne .n
        cmp dword [sector + 2], 'D001'
        jne .n
        clc
        ret
.n:     stc
        ret

clear_req:
        push di
        push cx
        push ax
        mov di, req
        mov cx, 32
        xor al, al
        rep stosb
        mov byte [req], 1Ah
        pop ax
        pop cx
        pop di
        ret

; INT 2Fh 1510h for [drive]; CF = error bit in the status
send_req:
        push bx
        push cx
        push es
        push ds
        pop es
        mov bx, req
        xor cx, cx
        mov cl, [drive]
        mov ax, 1510h
        int 2Fh
        pop es
        pop cx
        pop bx
        jc .e
        test word [req + 3], 8000h
        jnz .e
        clc
        ret
.e:     stc
        ret

; IOCTL input code al on [drive], control block cbuf (cbuf+1.. kept for inputs)
ioctl_in:
        mov [cbuf], al
        call clear_req
        mov byte [req + 2], 3
        mov word [req + 0Eh], cbuf
        mov [req + 10h], ds
        mov word [req + 12h], 16
        jmp send_req

; report the check named by the '$' string: CF set = failure; also logged
report_log:
        pushf
        push si
        mov si, dx
        mov di, logline
.c:     lodsb
        cmp al, '$'
        je .e
        stosb
        jmp .c
.e:     mov byte [di], 0
        pop si
        popf
        pushf
        jnc .ok
        mov si, logfail
        call e9str
        jmp .x
.ok:    mov si, logok
        call e9str
.x:     mov si, logline
        call e9str
        popf
        jmp report

m_title db 'MSCDEX test', 13, 10, '$'
n_install db '1500h two CD drives$'
n_version db '150Ch version 2.23$'
n_letters db '150Dh drive letters$'
n_drvchk db '150Bh drive check$'
n_finddata db 'data disc found$'
n_findaudio db 'audio disc found$'
n_vtoc  db '1505h primary volume descriptor$'
n_absread db '1508h absolute read$'
n_copyright db '1502h copyright file name$'
n_dirent db '150Fh directory entry$'
n_header db 'IOCTL device header MSCD001$'
n_volsize db 'IOCTL volume size$'
n_media db 'IOCTL media not changed$'
n_status db 'IOCTL device status$'
n_readlong db 'READ LONG$'
n_direct db 'driver strategy/interrupt call$'
n_dosfile db 'INT 21h read of a CD file$'
n_remote db '4409h remote drive$'
n_track db 'IOCTL audio track 2 info$'
n_play  db 'PLAY AUDIO$'
n_qchan db 'busy + Q channel in track 2$'
n_pause db 'STOP pauses$'
n_resume db 'RESUME AUDIO$'
n_stop  db 'second STOP stops$'
logok   db 'cdrom: ok', 0
logfail db 'cdrom: FAIL', 0
p_readme db '\README.TXT', 0
p_file  db 'X:\README.TXT', 0
readme  db 'MSCDEX test disc', 13, 10
readme_len equ $ - readme
ncd     dw 0
first   db 0
drive   db 0
ddrive  db 0
adrive  db 0
have_data db 0
have_audio db 0
volsize dd 0
t2start dd 0
devhdr  dd 0
strat   dd 0
intr    dd 0
letters times 26 db 0
req     times 32 db 0
cbuf    times 64 db 0
logline times 80 db 0
sector  times 2048 db 0

%include "TEST.INC"
