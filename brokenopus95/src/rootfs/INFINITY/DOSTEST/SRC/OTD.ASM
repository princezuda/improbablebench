; Oregon Trail Deluxe style (MECC, 1992): a large MZ executable with data
; overlaid at its end, VGA 256 colours, the mouse, and Sound Blaster
; digitized sound played continuously with auto-init DMA:
;
;  * a 120 KB load image in three segments (code, two 64 KB-class data
;    segments reached through relocated segment values), checked word by
;    word; the stack and work areas in the uninitialized memory the header
;    asks for
;  * an overlay appended after the load image: the program finds its own
;    file through the environment, reads the MZ header to learn where the
;    image ends, and reads the overlay from there
;  * mode 13h drawn and a palette programmed, saved as a frame (OTD1)
;  * the mouse: reset, an event handler, motion and a click (injected by the
;    test harness), the position in mode 13h's 640-wide virtual screen
;  * the Sound Blaster at 22222 Hz, auto-init DMA (DSP 48h block size and
;    1Ch), a 600 Hz tone refilled half a buffer at a time from the block
;    interrupt; the DMA current count polled the way players find the play
;    position, against the interrupt count and the recording
        cpu 386
%include "MACROS.INC"
%define OVLEN 16384                     ; the overlay's data
HDRPARA equ 32                          ; a 512-byte header
STACKSZ equ 2000h
BSSPARA equ 0C00h                       ; 48 KB after the image
RATE_TC equ 211                         ; 1000000 / 45 = 22222 Hz
STEP    equ 113246                      ; 600 Hz through a 64-entry sine, 16.16
BLOCK   equ 2048                        ; half the DMA buffer

section header start=0 vstart=0
hdr:    db 'MZ'
        dw IMG_END % 512
        dw (IMG_END + 511) / 512
        dw NRELOC
        dw HDRPARA
        dw BSSPARA                      ; minimum extra paragraphs
        dw 0FFFFh
        dw (BSS_OFF >> 4)               ; SS, relative (fixed up by the loader)
        dw STACKSZ                      ; SP
        dw 0
        dw main                         ; IP
        dw 0                            ; CS, relative
        dw relocs - hdr
        dw 0
relocs: dw fix1 + 1, 0
        dw fix2 + 1, 0
        dw fix3 + 1, 0
        dw fix4 + 1, 0
NRELOC  equ ($ - relocs) / 4
        times HDRPARA * 16 - ($ - hdr) db 0

; ------------------------------------------------------------------ code
section code follows=header vstart=0
main:
        ; DS = ES = PSP here
        call is_win
        setnz byte [cs:win]
        mov ax, [2Ch]                   ; the environment
        mov [cs:envseg], ax
        mov [cs:pspseg], ds
fix1:   mov ax, 0                       ; our code segment (relocated)
        mov ds, ax
        PRINT m_title
        ; the stack really is where the header put it
        mov ax, ss
fix2:   mov bx, BSS_OFF >> 4
        cmp ax, bx
        jne .ssb
        cmp sp, STACKSZ
        ja .ssb
        clc
        jmp .ssr
.ssb:   stc
.ssr:   mov dx, n_stack
        call check
        call image_test
        call overlay_test
        call vga_test
        call mouse_test
        call sound_test
        mov ax, 3
        int 10h
        jmp finish

; ------------------------------------------------------------------ the image
image_test:
        push es
fix3:   mov ax, DATA1_OFF >> 4
        mov es, ax
        xor di, di
        xor cx, cx                      ; word i = i xor 5A5Ah, 32768 of them
        xor bp, bp
.a:     mov ax, cx
        xor ax, 5A5Ah
        cmp [es:di], ax
        je .a1
        inc bp
.a1:    add di, 2
        inc cx
        cmp cx, 32768
        jb .a
fix4:   mov ax, DATA2_OFF >> 4
        mov es, ax
        xor di, di
        xor ecx, ecx                    ; dword i = i * 2654435761, 12288 of them
.b:     mov eax, ecx
        imul eax, eax, -1640531535      ; 2654435761
        cmp [es:di], eax
        je .b1
        inc bp
.b1:    add di, 4
        inc ecx
        cmp ecx, 12288
        jb .b
        pop es
        movzx eax, bp
        mov si, v_img
        call e9val
        cmp bp, 1
        cmc
        mov dx, n_img
        call check
        ret

; ------------------------------------------------------------------ the overlay
overlay_test:
        ; our own path: after the environment's double NUL and a word count
        push ds
        mov ds, [envseg]
        xor si, si
.e:     lodsb
        or al, al
        jnz .e
        lodsb
        or al, al
        jnz .e
        lodsw                           ; the string count
        mov dx, si
        mov ax, 3D00h
        int 21h
        pop ds
        jc .bad
        mov [fh], ax
        mov bx, ax
        mov ah, 3Fh                     ; the header's size fields
        mov cx, 6
        mov dx, hbuf
        int 21h
        jc .badc
        movzx eax, word [hbuf + 4]      ; pages of 512
        movzx edx, word [hbuf + 2]      ; bytes in the last one
        shl eax, 9
        or edx, edx
        jz .full
        sub eax, 512
        add eax, edx
.full:  mov [ovoff], eax
        mov dx, ax
        shr eax, 16
        mov cx, ax
        mov bx, [fh]
        mov ax, 4200h
        int 21h
        jc .badc
        mov bx, [fh]
        mov ah, 3Fh
        mov cx, OVLEN + 4
        push ds
        push ss                         ; into the work area
        pop ds
        mov dx, OVBUF_AT
        int 21h
        pop ds
        jc .badc
        cmp ax, OVLEN + 4
        jne .badc
        push es
        push ss
        pop es
        mov di, OVBUF_AT
        cmp dword [es:di], 'OVLY'
        jne .badv
        add di, 4
        xor cx, cx
.v:     mov al, cl
        mov ah, 31
        mul ah
        add al, 7
        cmp [es:di], al
        jne .badv
        inc di
        inc cx
        cmp cx, OVLEN
        jb .v
        pop es
        mov bx, [fh]
        mov ah, 3Eh
        int 21h
        mov eax, [ovoff]
        mov si, v_ovoff
        call e9val
        clc
        jmp .r
.badv:  pop es
.badc:  mov bx, [fh]
        mov ah, 3Eh
        int 21h
.bad:   stc
.r:     mov dx, n_ovl
        call check
        ret

; ------------------------------------------------------------------ VGA
vga_test:
        mov ax, 13h
        int 10h
        ; palette: entry i = (3i, 5i, 7i) mod 64
        mov dx, 3C8h
        xor al, al
        out dx, al
        inc dx
        xor cx, cx
.p:     mov al, cl
        mov ah, 3
        mul ah
        and al, 63
        out dx, al
        mov al, cl
        mov ah, 5
        mul ah
        and al, 63
        out dx, al
        mov al, cl
        mov ah, 7
        mul ah
        and al, 63
        out dx, al
        inc cx
        cmp cx, 256
        jb .p
        ; pixel (x, y) = (x / 4 + 5 * (y / 4)) mod 256
        push es
        push 0A000h
        pop es
        xor di, di
        xor dx, dx                      ; y
.y:     mov bx, dx
        shr bx, 2
        imul bx, bx, 5
        xor cx, cx                      ; x
.x:     mov ax, cx
        shr ax, 2
        add ax, bx
        stosb
        inc cx
        cmp cx, 320
        jb .x
        inc dx
        cmp dx, 200
        jb .y
        pop es
        call vr_wait
        DEBUG c_shot1
        ret

; ------------------------------------------------------------------ mouse
mouse_test:
        xor ax, ax
        int 33h
        cmp ax, 0FFFFh
        je .r1
        stc
.r1:    mov dx, n_mreset
        call check
        cmp byte [win], 0
        jne .ret
        mov ax, 0Ch                     ; motion, left press and release
        mov cx, 7
        push cs
        pop es
        mov dx, mhandler
        int 33h
        DEBUG c_move
        call settle
        DEBUG c_down
        call settle
        DEBUG c_up
        call settle
        mov ax, 3
        int 33h
        mov [mx], cx
        mov [my], dx
        mov ax, 0Ch
        xor cx, cx
        int 33h
        movzx eax, word [mx]
        mov si, v_mx
        call e9val
        movzx eax, word [my]
        mov si, v_my
        call e9val
        ; 16 x 8 mickeys from the centre (320, 100): x + 16, y + 4
        cmp word [mx], 336
        jne .pb
        cmp word [my], 104
        jne .pb
        test byte [mev], 2
        jz .pb
        test byte [mev], 4
        jz .pb
        test byte [mev], 1
        jz .pb
        clc
        jmp .pr
.pb:    stc
.pr:    mov dx, n_mouse
        call check
.ret:   ret

mhandler:
        or [cs:mev], al
        retf

; ------------------------------------------------------------------ Sound Blaster
sound_test:
        call sb_reset
        jnc .ok
        stc
        mov dx, n_sbreset
        call check
        ret
.ok:    clc
        mov dx, n_sbreset
        call check
        ; a DMA buffer of 2 blocks that does not cross a 64 KB page
        mov ax, ss
        movzx eax, ax
        shl eax, 4
        add eax, DMA_AT
        mov ebx, eax
        add ebx, 2 * BLOCK - 1
        xor ebx, eax
        test ebx, 0FFFF0000h
        jz .nocross
        add eax, 2 * BLOCK              ; the area is 4 blocks long
.nocross:
        mov [dmalin], eax
        mov ebx, eax
        mov ax, ss
        movzx eax, ax
        shl eax, 4
        sub ebx, eax
        mov [dmaoff], bx
        ; both halves full of the tone
        mov word [phase], 0
        mov word [phase + 2], 0
        xor bx, bx
        call fill_half
        mov bx, 1
        call fill_half
        mov byte [nexthalf], 0
        mov word [nirq], 0
        mov al, SB_IRQ + 8
        mov dx, sbirq
        mov di, oldsb
        call hook
        mov cl, SB_IRQ
        call irq_unmask
        mov eax, [dmalin]
        mov dx, ax
        shr eax, 16
        xchg ax, dx                     ; dl:ax = linear address
        mov cx, 2 * BLOCK
        mov bl, 59h                     ; auto-init, memory to device, channel 1
        call dma1_prog
        mov al, 0D1h                    ; speaker on
        call dsp_w
        mov al, 40h
        call dsp_w
        mov al, RATE_TC
        call dsp_w
        mov al, 48h                     ; block size
        call dsp_w
        mov al, (BLOCK - 1) & 0FFh
        call dsp_w
        mov al, (BLOCK - 1) >> 8
        call dsp_w
        mov al, 1Ch                     ; auto-init 8-bit output
        call dsp_w
        DEBUG c_mark1
        ; two seconds of polling the DMA count, the way a player tracks the
        ; position it is playing
        call bios_ticks
        mov [t0], eax
        mov word [cmin], 0FFFFh
        mov word [cmax], 0
        mov word [wraps], 0
        mov word [lastc], 0FFFFh
.poll:  call dma1_count
        cmp ax, [cmin]
        jae .p1
        mov [cmin], ax
.p1:    cmp ax, [cmax]
        jbe .p2
        mov [cmax], ax
.p2:    cmp ax, [lastc]
        jbe .p3
        cmp word [lastc], 0FFFFh
        je .p3
        push ax
        sub ax, [lastc]
        cmp ax, BLOCK                   ; a jump up of more than a block: reloaded
        pop ax
        jb .p3
        inc word [wraps]
.p3:    mov [lastc], ax
        call bios_ticks
        sub eax, [t0]
        cmp eax, 36
        jb .poll
        mov ax, [nirq]
        mov [nirq2s], ax
        mov al, 0DAh                    ; leave auto-init at the end of the block
        call dsp_w
        mov cx, 3
        call wait_ticks
        mov al, 0D3h                    ; speaker off
        call dsp_w
        mov al, 5
        out 0Ah, al                     ; mask channel 1
        mov cl, SB_IRQ
        call irq_mask
        mov al, SB_IRQ + 8
        mov di, oldsb
        call unhook
        movzx eax, word [nirq2s]
        mov si, v_irq
        call e9val
        mov ebx, 19                     ; 36 ticks = 1.98 s at 10.85 per second = 21.5
        mov ecx, 24
        call range
        mov dx, n_irq
        call check
        movzx eax, word [wraps]
        mov si, v_wraps
        call e9val
        movzx eax, word [cmin]
        mov si, v_cmin
        call e9val
        movzx eax, word [cmax]
        mov si, v_cmax
        call e9val
        ; the count went through both halves and was reloaded several times
        cmp word [cmin], BLOCK
        jae .cb
        cmp word [cmax], BLOCK
        jb .cb
        cmp word [cmax], 2 * BLOCK
        jae .cb
        cmp word [wraps], 4
        jb .cb
        clc
        jmp .cr
.cb:    stc
.cr:    mov dx, n_count
        call check
        ret

; refill half bx (0 or 1) of the DMA buffer with the next stretch of the tone
fill_half:
        pushad
        push es
        push ss
        pop es
        mov di, [cs:dmaoff]
        or bx, bx
        jz .h0
        add di, BLOCK
.h0:    mov cx, BLOCK
        mov edx, [cs:phase]
.l:     mov ebx, edx
        shr ebx, 16
        and bx, 63
        mov al, [cs:sine + bx]
        stosb
        add edx, STEP
        loop .l
        mov [cs:phase], edx
        pop es
        popad
        ret

sbirq:  push ax
        push bx
        push dx
        mov dx, SB_BASE + 0Eh           ; acknowledge the 8-bit interrupt
        in al, dx
        inc word [cs:nirq]
        movzx bx, byte [cs:nexthalf]    ; the half just played
        call fill_half
        xor byte [cs:nexthalf], 1
        mov al, 20h
        out 20h, al
        pop dx
        pop bx
        pop ax
        iret

sine    db 128, 138, 148, 157, 166, 175, 184, 191, 199, 205, 211, 216, 220, 224, 226, 228
        db 228, 228, 226, 224, 220, 216, 211, 205, 199, 191, 184, 175, 166, 157, 148, 138
        db 128, 118, 108, 99, 90, 81, 72, 65, 57, 51, 45, 40, 36, 32, 30, 28
        db 28, 28, 30, 32, 36, 40, 45, 51, 57, 65, 72, 81, 90, 99, 108, 118

; ------------------------------------------------------------------ data
win     db 0
envseg  dw 0
pspseg  dw 0
fh      dw 0
ovoff   dd 0
hbuf    times 6 db 0
mx      dw 0
my      dw 0
mev     db 0
dmalin  dd 0
dmaoff  dw 0
phase   dd 0
nexthalf db 0
nirq    dw 0
nirq2s  dw 0
oldsb   dd 0
t0      dd 0
cmin    dw 0
cmax    dw 0
wraps   dw 0
lastc   dw 0
m_title db 'Oregon Trail Deluxe style test', 13, 10, '$'
n_stack db 'stack where the header put it, after the image$'
n_img   db '120 KB load image in three segments, relocated$'
n_ovl   db 'overlay appended to the EXE read through its own path$'
n_mreset db 'mouse driver reset$'
n_mouse db 'mouse handler: motion, press, release; position in mode 13h$'
n_sbreset db 'Sound Blaster DSP reset$'
n_irq   db 'auto-init block interrupts at 22222 Hz / 2048$'
n_count db 'DMA current count runs through both halves and reloads$'
v_img   db 'otd_image_mismatch', 0
v_ovoff db 'otd_overlay_offset', 0
v_mx    db 'otd_mouse_x', 0
v_my    db 'otd_mouse_y', 0
v_irq   db 'otd_sb_irqs_2s', 0
v_wraps db 'otd_dma_reloads', 0
v_cmin  db 'otd_dma_count_min', 0
v_cmax  db 'otd_dma_count_max', 0
c_shot1 db '!shot C:\INFINITY\LOGS\OTD1.BMP', 0
c_move  db '!mouse 16 8 0', 0
c_down  db '!mouse 0 0 1', 0
c_up    db '!mouse 0 0 0', 0
c_mark1 db '!mark otd sb 600', 0
%include "TEST.INC"
%include "HW.INC"
code_end:

; ------------------------------------------------------------------ data segments
section data1 follows=code align=16 vstart=0
%assign i 0
%rep 32768
        dw i ^ 5A5Ah
%assign i i + 1
%endrep

section data2 follows=data1 align=16 vstart=0
%assign i 0
%rep 12288
        dd (i * 2654435761) & 0FFFFFFFFh
%assign i i + 1
%endrep

; the overlay, after the load image
section overlay follows=data2 vstart=0
        db 'OVLY'
%assign i 0
%rep OVLEN
        db (i * 31 + 7) & 0FFh
%assign i i + 1
%endrep

; offsets in the load image (relative to the code segment, which starts it)
DATA1_OFF equ ((code_end - main) + 15) & ~15
DATA2_OFF equ DATA1_OFF + 32768 * 2
BSS_OFF  equ DATA2_OFF + 12288 * 4
IMG_END  equ HDRPARA * 16 + BSS_OFF     ; header and load image: the overlay is not loaded
; the work areas in the uninitialized memory, above the stack (SS = BSS)
OVBUF_AT equ STACKSZ
DMA_AT   equ STACKSZ + OVLEN + 16
