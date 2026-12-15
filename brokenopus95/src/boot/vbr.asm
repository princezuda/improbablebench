; Infinity 95 - FAT32 Volume Boot Record
; The BPB fields are written by tools/mkimage.py. The boot code loads the
; stage-2 loader (INFLDR) from reserved sectors 8.. of this volume to 0000:8000
; and jumps to it with DL = boot drive.
bits 16
org 0x7C00

STAGE2_SECTOR   equ 8
STAGE2_COUNT    equ 112          ; 56 KB, loaded at 0x8000 .. 0x15FFF
STAGE2_SEG      equ 0x0800

    jmp short boot
    nop
bpb_oem         db "INFIN95 "
bpb_bps         dw 512
bpb_spc         db 8
bpb_reserved    dw 128
bpb_nfats       db 2
bpb_rootents    dw 0
bpb_total16     dw 0
bpb_media       db 0xF8
bpb_fatsz16     dw 0
bpb_spt         dw 63
bpb_heads       dw 16
bpb_hidden      dd 0
bpb_total32     dd 0
bpb_fatsz32     dd 0
bpb_extflags    dw 0
bpb_fsver       dw 0
bpb_rootclus    dd 2
bpb_fsinfo      dw 1
bpb_backup      dw 6
bpb_res         times 12 db 0
bpb_drive       db 0x80
bpb_res1        db 0
bpb_bootsig     db 0x29
bpb_volid       dd 0x19950824
bpb_label       db "INFINITY95 "
bpb_fstype      db "FAT32   "

boot:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti
    cld
    mov [bpb_drive], dl

    mov ah, 0x41
    mov bx, 0x55AA
    int 0x13
    jc .noext
    cmp bx, 0xAA55
    jne .noext
    mov byte [use_ext], 1
.noext:
    ; load stage 2
    mov eax, [bpb_hidden]
    add eax, STAGE2_SECTOR
    mov cx, STAGE2_COUNT
    mov bx, STAGE2_SEG
.next:
    push cx
    push eax
    push bx
    call read_sector
    pop bx
    pop eax
    pop cx
    add bx, 0x20            ; 512 bytes further
    inc eax
    loop .next

    cmp dword [0x8000 + 2], 'INFL'   ; stage2 signature after its 2-byte jmp
    jne .bad
    mov dl, [bpb_drive]
    jmp 0:0x8000
.bad:
    mov si, msg_bad
    jmp fatal

; read one sector: EAX = LBA, BX = destination segment (offset 0)
read_sector:
    mov di, 4
.retry:
    pushad
    cmp byte [use_ext], 0
    je .chs
    mov [dap_lba], eax
    mov [dap_seg], bx
    mov si, dap
    mov ah, 0x42
    mov dl, [bpb_drive]
    int 0x13
    jmp .done
.chs:
    ; LBA -> CHS using the BPB geometry
    mov es, bx
    xor edx, edx
    movzx ecx, word [bpb_spt]
    div ecx                 ; eax = track, edx = sector-1
    inc dl
    mov cl, dl              ; sector
    xor edx, edx
    movzx ebx, word [bpb_heads]
    div ebx                 ; eax = cylinder, edx = head
    mov dh, dl
    mov ch, al
    shl ah, 6
    or cl, ah
    xor bx, bx
    mov ax, 0x0201
    mov dl, [bpb_drive]
    int 0x13
    push 0
    pop es
.done:
    popad
    jnc .ok
    pushad
    xor ah, ah
    mov dl, [bpb_drive]
    int 0x13
    popad
    dec di
    jnz .retry
    mov si, msg_err
    jmp fatal
.ok:
    ret

fatal:
    lodsb
    test al, al
    jz .h
    mov ah, 0x0E
    mov bx, 7
    int 0x10
    jmp fatal
.h: hlt
    jmp .h

use_ext db 0
dap:
    db 0x10, 0
    dw 1
    dw 0
dap_seg dw 0
dap_lba dd 0, 0

msg_err db "INFLDR read error", 0
msg_bad db "INFLDR missing", 0

    times 510 - ($ - $$) db 0
    dw 0xAA55
