; Infinity 95 - Master Boot Record
; Loaded by the BIOS at 0000:7C00. Relocates itself to 0000:0600, finds the
; active partition, loads its volume boot record to 0000:7C00 and jumps to it
; with DL = boot drive and DS:SI -> the partition table entry.
bits 16
org 0x0600

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti
    cld
    mov si, 0x7C00          ; relocate 512 bytes to 0x0600
    mov di, 0x0600
    mov cx, 256
    rep movsw
    jmp 0:relocated

relocated:
    mov [boot_drive], dl
    mov si, part_table
    mov cx, 4
.scan:
    test byte [si], 0x80
    jnz .found
    add si, 16
    loop .scan
    mov si, msg_noactive
    jmp fatal

.found:
    mov [part_ptr], si
    mov eax, [si + 8]       ; LBA start
    mov [dap_lba], eax
    ; try INT 13h extensions first
    mov ah, 0x41
    mov bx, 0x55AA
    mov dl, [boot_drive]
    int 0x13
    jc .chs
    cmp bx, 0xAA55
    jne .chs
    mov di, 3               ; retries
.lba_retry:
    mov si, dap
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    jnc .loaded
    xor ah, ah
    int 0x13
    dec di
    jnz .lba_retry
    ; fall through to CHS
.chs:
    mov si, [part_ptr]
    mov dh, [si + 1]        ; head
    mov cx, [si + 2]        ; cyl/sector
    mov bx, 0x7C00
    mov di, 3
.chs_retry:
    mov ax, 0x0201
    mov dl, [boot_drive]
    int 0x13
    jnc .loaded
    xor ah, ah
    int 0x13
    dec di
    jnz .chs_retry
    mov si, msg_readerr
    jmp fatal

.loaded:
    cmp word [0x7DFE], 0xAA55
    je .go
    mov si, msg_nosig
    jmp fatal
.go:
    mov si, [part_ptr]
    mov dl, [boot_drive]
    jmp 0:0x7C00

fatal:
    lodsb
    test al, al
    jz .halt
    mov ah, 0x0E
    mov bx, 7
    int 0x10
    jmp fatal
.halt:
    hlt
    jmp .halt

boot_drive  db 0
part_ptr    dw 0
dap:
    db 0x10, 0
    dw 1                    ; sectors
    dw 0x7C00, 0            ; offset, segment
dap_lba:
    dd 0, 0

msg_noactive db "Infinity 95: no active partition", 0
msg_readerr  db "Infinity 95: disk read error", 0
msg_nosig    db "Infinity 95: missing boot signature", 0

    times 0x1B8 - ($ - $$) db 0
disk_sig    dd 0x1995C0DE
            dw 0
part_table:
    times 64 db 0           ; filled in by mkimage.py
    dw 0xAA55
