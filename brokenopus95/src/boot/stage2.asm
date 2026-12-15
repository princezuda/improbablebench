; Infinity 95 - stage 2 loader (INFLDR)
;
; Loaded by the VBR at 0000:8000 in real mode. Responsibilities:
;   * enable the A20 gate (BIOS, keyboard controller, fast A20) and verify it
;   * collect the E820 memory map, the VGA ROM fonts and the VBE mode list
;   * offer the F8 boot menu (normal / safe mode / logged / text prompt)
;   * set a linear-framebuffer VBE mode
;   * find KERNEL.SYS in the FAT32 root directory and copy it to 1 MB using
;     unreal mode
;   * build the GDT, set CR0.PE and far-jump into 32-bit protected mode, then
;     enter the kernel with EAX = 'I95B' and EBX = boot info address.
bits 16
org 0x8000

BOOTINFO        equ 0x1000
BI_MAGIC        equ BOOTINFO + 0x000
BI_DRIVE        equ BOOTINFO + 0x004
BI_PARTLBA      equ BOOTINFO + 0x008
BI_KSIZE        equ BOOTINFO + 0x00C
BI_E820CNT      equ BOOTINFO + 0x010
BI_FLAGS        equ BOOTINFO + 0x014
BI_VBEMODE      equ BOOTINFO + 0x018
BI_FBPHYS       equ BOOTINFO + 0x01C
BI_FBW          equ BOOTINFO + 0x020
BI_FBH          equ BOOTINFO + 0x024
BI_FBPITCH      equ BOOTINFO + 0x028
BI_FBBPP        equ BOOTINFO + 0x02C
BI_MASKS        equ BOOTINFO + 0x030   ; rpos rsize gpos gsize bpos bsize
BI_VBEMEM       equ BOOTINFO + 0x038
BI_A20          equ BOOTINFO + 0x03C
BI_VBECNT       equ BOOTINFO + 0x040
BI_MENU         equ BOOTINFO + 0x044
BI_BIOSTICKS    equ BOOTINFO + 0x048
BI_EQUIP        equ BOOTINFO + 0x04C
BI_E820         equ BOOTINFO + 0x100   ; 64 x 24 bytes
BI_VBELIST      equ BOOTINFO + 0x700   ; 64 x 16 bytes
BI_FONT16       equ BOOTINFO + 0x1000
BI_FONT8        equ BOOTINFO + 0x2000
BI_FONT14       equ BOOTINFO + 0x2800
BOOTINFO_SIZE   equ 0x3600

FLAG_VBE        equ 1
FLAG_A20        equ 2
FLAG_SAFE       equ 4
FLAG_LOGGED     equ 8
FLAG_TEXTONLY   equ 16

VBE_CTRL        equ 0x5000      ; 512 bytes
VBE_MODEINFO    equ 0x5200      ; 256 bytes
DISKBUF_SEG     equ 0x2000      ; 64 KB buffer at 0x20000
FATBUF          equ 0x5400      ; 512 bytes, one FAT sector
KERNEL_LOAD     equ 0x100000

COM1            equ 0x3F8

    jmp short start
    db "INFL"

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7BF0
    sti
    cld
    mov [boot_drive], dl

    ; clear the boot info block
    mov di, BOOTINFO
    mov cx, BOOTINFO_SIZE / 2
    xor ax, ax
    rep stosw
    mov dword [BI_MAGIC], 'I95B'
    movzx eax, byte [boot_drive]
    mov [BI_DRIVE], eax
    mov eax, [0x7C00 + 0x1C]           ; hidden sectors from the VBR's BPB
    mov [BI_PARTLBA], eax
    int 0x11
    mov [BI_EQUIP], ax

    call serial_init
    mov si, msg_banner
    call print

    call enable_a20
    call boot_menu
    call get_e820
    call get_fonts

    test dword [BI_FLAGS], FLAG_TEXTONLY
    jnz .novbe
    call setup_vbe
.novbe:
    call enter_unreal
    call load_kernel

    mov si, msg_pmode
    call log

    ; record the BIOS tick count so the kernel can seed its clock
    mov eax, [0x46C]
    mov [BI_BIOSTICKS], eax

    cli
    ; mask the PICs; the kernel reprograms them
    mov al, 0xFF
    out 0xA1, al
    out 0x21, al
    lgdt [gdt_desc]
    mov eax, cr0
    or eax, 1                           ; CR0.PE
    mov cr0, eax
    jmp 0x08:pm_entry                   ; the far jump

; ---------------------------------------------------------------- utilities
serial_init:
    mov dx, COM1 + 1
    xor al, al
    out dx, al                          ; no interrupts
    mov dx, COM1 + 3
    mov al, 0x80
    out dx, al                          ; DLAB
    mov dx, COM1
    mov al, 1
    out dx, al                          ; 115200 baud
    mov dx, COM1 + 1
    xor al, al
    out dx, al
    mov dx, COM1 + 3
    mov al, 3
    out dx, al                          ; 8N1
    mov dx, COM1 + 2
    mov al, 0xC7
    out dx, al                          ; FIFO
    mov dx, COM1 + 4
    mov al, 3
    out dx, al
    ret

serial_putc:                            ; AL = char
    push dx
    push ax
    push cx
    mov cx, 0xFFFF
    mov dx, COM1 + 5
.w: in al, dx
    test al, 0x20
    jnz .ok
    loop .w
.ok:
    pop cx
    pop ax
    mov dx, COM1
    out dx, al
    pop dx
    ret

; print DS:SI to screen and serial
print:
    pusha
.l: lodsb
    test al, al
    jz .d
    call serial_putc
    cmp al, 10
    jne .s
    push ax
    mov al, 13
    call serial_putc
    mov ah, 0x0E
    mov bx, 7
    int 0x10
    pop ax
.s: mov ah, 0x0E
    mov bx, 7
    int 0x10
    jmp .l
.d: popa
    ret

; log: serial always, screen only in logged boot mode
log:
    test dword [BI_FLAGS], FLAG_LOGGED
    jnz print
    pusha
.l: lodsb
    test al, al
    jz .d
    call serial_putc
    cmp al, 10
    jne .l
    mov al, 13
    call serial_putc
    jmp .l
.d: popa
    ret

print_hex32:                            ; EAX
    pushad
    mov cx, 8
.l: rol eax, 4
    push eax
    and al, 0x0F
    add al, '0'
    cmp al, '9'
    jbe .p
    add al, 7
.p: call serial_putc
    pop eax
    loop .l
    popad
    ret

fatal:
    call print
.h: cli
    hlt
    jmp .h

; ---------------------------------------------------------------- A20
a20_check:                              ; ZF clear = enabled
    push ds
    push es
    push si
    push di
    xor ax, ax
    mov ds, ax
    not ax
    mov es, ax
    mov si, 0x0500
    mov di, 0x0510
    mov al, [ds:si]
    push ax
    mov al, [es:di]
    push ax
    mov byte [ds:si], 0x00
    mov byte [es:di], 0xFF
    cmp byte [ds:si], 0xFF
    pop ax
    mov [es:di], al
    pop ax
    mov [ds:si], al
    pop di
    pop si
    pop es
    pop ds
    ret                                 ; ZF set => wrapped => disabled

enable_a20:
    call a20_check
    jne .done0
    mov ax, 0x2401                      ; method 1: BIOS
    int 0x15
    call a20_check
    jne .done1
    cli                                 ; method 2: keyboard controller
    call .kbc_wait
    mov al, 0xAD
    out 0x64, al
    call .kbc_wait
    mov al, 0xD0
    out 0x64, al
    call .kbc_wait2
    in al, 0x60
    push ax
    call .kbc_wait
    mov al, 0xD1
    out 0x64, al
    call .kbc_wait
    pop ax
    or al, 2
    out 0x60, al
    call .kbc_wait
    mov al, 0xAE
    out 0x64, al
    call .kbc_wait
    sti
    call a20_check
    jne .done2
    in al, 0x92                         ; method 3: fast A20
    test al, 2
    jnz .f
    or al, 2
    and al, 0xFE
    out 0x92, al
.f: call a20_check
    jne .done3
    mov si, msg_a20
    jmp fatal
.done0: mov dword [BI_A20], 0
    jmp .ok
.done1: mov dword [BI_A20], 1
    jmp .ok
.done2: mov dword [BI_A20], 2
    jmp .ok
.done3: mov dword [BI_A20], 3
.ok:
    or dword [BI_FLAGS], FLAG_A20
    mov si, msg_a20ok
    call log
    ret
.kbc_wait:
    mov cx, 0xFFFF
.kw: in al, 0x64
    test al, 2
    jz .kr
    loop .kw
.kr: ret
.kbc_wait2:
    mov cx, 0xFFFF
.kw2: in al, 0x64
    test al, 1
    jnz .kr2
    loop .kw2
.kr2: ret

; ---------------------------------------------------------------- boot menu
; Waits about half a second for F8. If pressed, shows a menu.
boot_menu:
    mov eax, [0x46C]
    add eax, 9                          ; ~0.5 s
    mov [menu_deadline], eax
.poll:
    mov ah, 0x01
    int 0x16
    jz .nokey
    mov ah, 0x00
    int 0x16
    cmp ah, 0x42                        ; F8
    je .menu
.nokey:
    mov eax, [0x46C]
    cmp eax, [menu_deadline]
    jb .poll
    ret
.menu:
    mov si, msg_menu
    call print
.getkey:
    mov ah, 0x00
    int 0x16
    cmp al, '1'
    je .normal
    cmp al, 13
    je .normal
    cmp al, '2'
    je .safe
    cmp al, '3'
    je .logged
    cmp al, '4'
    je .text
    jmp .getkey
.normal:
    mov dword [BI_MENU], 1
    ret
.safe:
    mov dword [BI_MENU], 2
    or dword [BI_FLAGS], FLAG_SAFE
    ret
.logged:
    mov dword [BI_MENU], 3
    or dword [BI_FLAGS], FLAG_LOGGED
    ret
.text:
    mov dword [BI_MENU], 4
    or dword [BI_FLAGS], FLAG_TEXTONLY
    ret

; ---------------------------------------------------------------- E820
get_e820:
    xor ebx, ebx
    mov di, BI_E820
    xor bp, bp
.next:
    mov eax, 0xE820
    mov edx, 0x534D4150
    mov ecx, 24
    mov dword [di + 20], 1              ; ACPI 3 extended attributes: valid
    int 0x15
    jc .done
    cmp eax, 0x534D4150
    jne .done
    jcxz .skip
    inc bp
    add di, 24
    cmp bp, 64
    jae .done
.skip:
    test ebx, ebx
    jnz .next
.done:
    movzx eax, bp
    mov [BI_E820CNT], eax
    test bp, bp
    jnz .ok
    ; fallback: INT 15h E801
    mov ax, 0xE801
    int 0x15
    jc .ok
    test ax, ax
    jnz .e801
    mov ax, cx
    mov bx, dx
.e801:
    ; entry 0: 0 - 640K, entry 1: 1M - 16M (AX KB), entry 2: 16M+ (BX*64K)
    mov di, BI_E820
    mov dword [di], 0
    mov dword [di+4], 0
    mov dword [di+8], 0x9F000
    mov dword [di+12], 0
    mov dword [di+16], 1
    movzx eax, ax
    shl eax, 10
    mov dword [di+24], 0x100000
    mov dword [di+28], 0
    mov [di+32], eax
    mov dword [di+36], 0
    mov dword [di+40], 1
    movzx eax, bx
    shl eax, 16
    mov dword [di+48], 0x1000000
    mov dword [di+52], 0
    mov [di+56], eax
    mov dword [di+60], 0
    mov dword [di+64], 1
    mov dword [BI_E820CNT], 3
.ok:
    mov si, msg_e820
    call log
    mov eax, [BI_E820CNT]
    call print_hex32
    mov si, msg_nl
    call log
    ret

; ---------------------------------------------------------------- fonts
get_fonts:
    push ds
    push es
    mov ax, 0x1130
    mov bh, 6                           ; 8x16
    int 0x10
    push es
    pop ds
    mov si, bp
    xor ax, ax
    mov es, ax
    mov di, BI_FONT16
    mov cx, 4096 / 2
    rep movsw
    pop es
    pop ds

    push ds
    push es
    mov ax, 0x1130
    mov bh, 3                           ; 8x8, characters 0-127
    int 0x10
    push es
    pop ds
    mov si, bp
    xor ax, ax
    mov es, ax
    mov di, BI_FONT8
    mov cx, 1024 / 2
    rep movsw
    pop es
    pop ds

    push ds
    push es
    mov ax, 0x1130
    mov bh, 4                           ; 8x8, characters 128-255
    int 0x10
    push es
    pop ds
    mov si, bp
    xor ax, ax
    mov es, ax
    mov di, BI_FONT8 + 1024
    mov cx, 1024 / 2
    rep movsw
    pop es
    pop ds

    push ds
    push es
    mov ax, 0x1130
    mov bh, 2                           ; 8x14
    int 0x10
    push es
    pop ds
    mov si, bp
    xor ax, ax
    mov es, ax
    mov di, BI_FONT14
    mov cx, 3584 / 2
    rep movsw
    pop es
    pop ds
    ret

; ---------------------------------------------------------------- VBE
setup_vbe:
    mov ax, VBE_CTRL >> 4
    mov es, ax
    xor di, di
    mov dword [es:0], 'VBE2'
    mov ax, 0x4F00
    int 0x10
    push 0
    pop es
    cmp ax, 0x004F
    jne .fail
    mov ax, [VBE_CTRL + 18]             ; total memory in 64K units
    movzx eax, ax
    mov [BI_VBEMEM], eax

    ; walk the mode list
    mov si, [VBE_CTRL + 14]
    mov ax, [VBE_CTRL + 16]
    mov [modeseg], ax
    mov word [nmodes], 0
    mov di, BI_VBELIST
.modes:
    push ds
    mov ds, [modeseg]
    lodsw
    pop ds
    cmp ax, 0xFFFF
    je .chosen
    mov [curmode], ax
    push si
    push di
    mov cx, ax
    mov ax, VBE_MODEINFO >> 4
    mov es, ax
    xor di, di
    mov ax, 0x4F01
    int 0x10
    push 0
    pop es
    pop di
    pop si
    cmp ax, 0x004F
    jne .modes
    mov ax, [VBE_MODEINFO]              ; attributes
    and ax, 0x0099                      ; supported, color, graphics, LFB
    cmp ax, 0x0099
    jne .modes
    mov al, [VBE_MODEINFO + 27]         ; memory model
    cmp al, 4
    je .modelok
    cmp al, 6
    jne .modes
.modelok:
    mov al, [VBE_MODEINFO + 25]         ; bpp
    cmp al, 8
    je .bppok
    cmp al, 15
    je .bppok
    cmp al, 16
    je .bppok
    cmp al, 24
    je .bppok
    cmp al, 32
    jne .modes
.bppok:
    cmp word [nmodes], 64
    jae .modes
    mov ax, [curmode]
    mov [di], ax
    mov ax, [VBE_MODEINFO + 18]
    mov [di + 2], ax                    ; width
    mov ax, [VBE_MODEINFO + 20]
    mov [di + 4], ax                    ; height
    mov al, [VBE_MODEINFO + 25]
    mov [di + 6], al                    ; bpp
    mov al, [VBE_MODEINFO + 27]
    mov [di + 7], al                    ; model
    mov ax, [VBE_MODEINFO + 16]
    mov [di + 8], ax                    ; pitch
    mov eax, [VBE_MODEINFO + 40]
    mov [di + 10], eax                  ; LFB
    add di, 16
    inc word [nmodes]
    jmp .modes

.chosen:
    movzx eax, word [nmodes]
    mov [BI_VBECNT], eax
    ; choose by preference table
    mov bx, pref_normal
    test dword [BI_FLAGS], FLAG_SAFE
    jz .pref
    mov bx, pref_safe
.pref:
    mov ax, [bx]
    test ax, ax
    jz .fail
    mov si, BI_VBELIST
    mov cx, [nmodes]
    test cx, cx
    jz .fail
.search:
    mov ax, [bx]
    cmp [si + 2], ax
    jne .nx
    mov ax, [bx + 2]
    cmp [si + 4], ax
    jne .nx
    mov al, [bx + 4]
    cmp [si + 6], al
    jne .nx
    jmp .setmode
.nx:
    add si, 16
    loop .search
    add bx, 6
    jmp .pref

.setmode:
    mov cx, [si]
    mov [curmode], cx
    ; fetch full info for masks
    push si
    mov ax, VBE_MODEINFO >> 4
    mov es, ax
    xor di, di
    mov ax, 0x4F01
    int 0x10
    push 0
    pop es
    pop si
    mov bx, [curmode]
    or bx, 0x4000                       ; linear framebuffer
    mov ax, 0x4F02
    int 0x10
    cmp ax, 0x004F
    jne .fail
    mov ax, [curmode]
    mov [BI_VBEMODE], ax
    mov eax, [VBE_MODEINFO + 40]
    mov [BI_FBPHYS], eax
    movzx eax, word [VBE_MODEINFO + 18]
    mov [BI_FBW], eax
    movzx eax, word [VBE_MODEINFO + 20]
    mov [BI_FBH], eax
    movzx eax, word [VBE_MODEINFO + 16]
    ; VBE 3 linear bytes per scanline, if present
    cmp word [VBE_CTRL + 4], 0x0300
    jb .p2
    movzx edx, word [VBE_MODEINFO + 50]
    test edx, edx
    jz .p2
    mov eax, edx
.p2:
    mov [BI_FBPITCH], eax
    movzx eax, byte [VBE_MODEINFO + 25]
    mov [BI_FBBPP], eax
    mov al, [VBE_MODEINFO + 32]         ; red position
    mov [BI_MASKS + 0], al
    mov al, [VBE_MODEINFO + 31]         ; red size
    mov [BI_MASKS + 1], al
    mov al, [VBE_MODEINFO + 34]
    mov [BI_MASKS + 2], al
    mov al, [VBE_MODEINFO + 33]
    mov [BI_MASKS + 3], al
    mov al, [VBE_MODEINFO + 36]
    mov [BI_MASKS + 4], al
    mov al, [VBE_MODEINFO + 35]
    mov [BI_MASKS + 5], al
    or dword [BI_FLAGS], FLAG_VBE
    mov si, msg_vbeok
    call log
    mov eax, [BI_FBW]
    call print_hex32
    mov eax, [BI_FBH]
    call print_hex32
    mov eax, [BI_FBBPP]
    call print_hex32
    mov si, msg_nl
    call log
    ret
.fail:
    push 0
    pop es
    mov si, msg_vbefail
    call log
    ret

; ---------------------------------------------------------------- unreal mode
enter_unreal:
    cli
    push ds
    push es
    lgdt [gdt_desc]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp 0x18:.pm16                      ; 16-bit protected mode code
.pm16:
    mov bx, 0x10                        ; 4 GB flat data
    mov ds, bx
    mov es, bx
    and al, 0xFE
    mov cr0, eax
    jmp 0:.rm
.rm:
    pop es
    pop ds
    sti
    ret

; ---------------------------------------------------------------- FAT32
; read_sectors: EAX = LBA, CX = count (<=127), ES:BX = buffer
read_sectors:
    pushad
    mov [dap_count], cx
    mov [dap_off], bx
    mov [dap_seg], es
    mov [dap_lba], eax
    mov di, 4
.retry:
    push di
    mov si, dap
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    pop di
    jnc .ok
    xor ah, ah
    mov dl, [boot_drive]
    int 0x13
    dec di
    jnz .retry
    mov si, msg_diskerr
    jmp fatal
.ok:
    popad
    ret

; EAX = cluster -> EAX = next cluster
fat_next:
    push ebx
    push ecx
    push edx
    push es
    mov ebx, eax
    shl ebx, 2                          ; byte offset in FAT
    mov eax, ebx
    shr eax, 9
    add eax, [fat_start]
    cmp eax, [fat_cached]
    je .cached
    mov [fat_cached], eax
    push bx
    xor cx, cx
    mov es, cx
    mov cx, 1
    mov bx, FATBUF
    call read_sectors
    pop bx
.cached:
    and ebx, 511
    mov eax, [FATBUF + bx]
    and eax, 0x0FFFFFFF
    pop es
    pop edx
    pop ecx
    pop ebx
    ret

; EAX = cluster -> EAX = LBA
clus_lba:
    sub eax, 2
    movzx ecx, byte [0x7C00 + 13]
    mul ecx
    add eax, [data_start]
    ret

load_kernel:
    ; geometry from the BPB
    mov eax, [0x7C00 + 0x1C]            ; hidden
    movzx ebx, word [0x7C00 + 0x0E]     ; reserved
    add eax, ebx
    mov [fat_start], eax
    movzx ecx, byte [0x7C00 + 0x10]     ; nfats
    mov eax, [0x7C00 + 0x24]            ; fat size
    mul ecx
    add eax, [fat_start]
    mov [data_start], eax
    movzx eax, byte [0x7C00 + 13]
    shl eax, 9
    mov [clus_bytes], eax
    mov dword [fat_cached], 0xFFFFFFFF

    ; scan the root directory
    mov eax, [0x7C00 + 0x2C]
.dirclus:
    mov [cur_clus], eax
    call clus_lba
    movzx cx, byte [0x7C00 + 13]
    mov bx, DISKBUF_SEG
    mov es, bx
    xor bx, bx
    call read_sectors
    push 0
    pop es
    ; iterate entries in the cluster (ES = buffer segment, DS = 0)
    mov ecx, [clus_bytes]
    shr ecx, 5
    xor si, si
.ent:
    mov ax, DISKBUF_SEG
    mov es, ax
    mov al, [es:si]
    test al, al
    jz .notfound
    cmp al, 0xE5
    je .skipent
    mov al, [es:si + 11]
    cmp al, 0x0F
    je .skipent
    test al, 0x18                       ; volume label / directory
    jnz .skipent
    push si
    push cx
    mov di, kname
    mov cx, 11
.cmp:
    mov al, [es:si]
    cmp al, [di]
    jne .ne
    inc si
    inc di
    loop .cmp
    pop cx
    pop si
    mov ax, [es:si + 0x14]
    shl eax, 16
    mov ax, [es:si + 0x1A]
    mov edx, [es:si + 0x1C]
    push 0
    pop es
    mov [k_clus], eax
    mov [BI_KSIZE], edx
    jmp .found
.ne:
    pop cx
    pop si
.skipent:
    add si, 32
    dec cx
    jnz .ent
    push 0
    pop es
    ; next directory cluster
    mov eax, [cur_clus]
    call fat_next
    cmp eax, 0x0FFFFFF8
    jb .dirclus
.notfound:
    push 0
    pop es
    mov si, msg_nokernel
    jmp fatal

.found:
    mov si, msg_kfound
    call log
    mov eax, [BI_KSIZE]
    call print_hex32
    mov si, msg_nl
    call log
    mov dword [k_dest], KERNEL_LOAD
    mov eax, [k_clus]
.kclus:
    mov [cur_clus], eax
    call clus_lba
    movzx cx, byte [0x7C00 + 13]
    mov bx, DISKBUF_SEG
    mov es, bx
    xor bx, bx
    call read_sectors
    push 0
    pop es
    call enter_unreal                   ; BIOS may have reloaded segments
    ; copy cluster to high memory
    mov esi, DISKBUF_SEG << 4
    mov edi, [k_dest]
    mov ecx, [clus_bytes]
    shr ecx, 2
    a32 rep movsd
    mov eax, [clus_bytes]
    add [k_dest], eax
    mov eax, [k_dest]
    sub eax, KERNEL_LOAD
    cmp eax, [BI_KSIZE]
    jae .kdone
    mov eax, [cur_clus]
    call fat_next
    cmp eax, 0x0FFFFFF8
    jb .kclus
.kdone:
    ; checksum the first dword for the log
    mov esi, KERNEL_LOAD
    a32 mov eax, [esi]
    mov si, msg_kloaded
    call log
    call print_hex32
    mov si, msg_nl
    call log
    ret

; ---------------------------------------------------------------- 32-bit
bits 32
pm_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x7BF0
    mov eax, 'I95B'
    mov ebx, BOOTINFO
    jmp 0x08:KERNEL_LOAD

; ---------------------------------------------------------------- data
bits 16
align 8
gdt:
    dq 0
    dq 0x00CF9A000000FFFF               ; 0x08 code32 flat
    dq 0x00CF92000000FFFF               ; 0x10 data32 flat
    dq 0x00009A000000FFFF               ; 0x18 code16
    dq 0x000092000000FFFF               ; 0x20 data16
gdt_end:
gdt_desc:
    dw gdt_end - gdt - 1
    dd gdt

dap:
    db 0x10, 0
dap_count dw 0
dap_off   dw 0
dap_seg   dw 0
dap_lba   dd 0, 0

; preference: width, height, bpp(byte), pad
pref_normal:
    dw 1024, 768
    db 32, 0
    dw 800, 600
    db 32, 0
    dw 1024, 768
    db 24, 0
    dw 800, 600
    db 24, 0
    dw 1024, 768
    db 16, 0
    dw 800, 600
    db 16, 0
pref_safe:
    dw 640, 480
    db 32, 0
    dw 640, 480
    db 24, 0
    dw 640, 480
    db 16, 0
    dw 640, 480
    db 15, 0
    dw 800, 600
    db 8, 0
    dw 640, 480
    db 8, 0
    dw 0, 0

kname           db "KERNEL  SYS"
boot_drive      db 0
modeseg         dw 0
nmodes          dw 0
curmode         dw 0
menu_deadline   dd 0
fat_start       dd 0
data_start      dd 0
clus_bytes      dd 0
fat_cached      dd 0
cur_clus        dd 0
k_clus          dd 0
k_dest          dd 0

msg_banner  db "Starting Infinity 95...", 13, 10, 0
msg_a20     db "INFLDR: cannot enable A20", 0
msg_a20ok   db "INFLDR: A20 enabled", 10, 0
msg_e820    db "INFLDR: E820 entries ", 0
msg_vbeok   db "INFLDR: VBE mode set ", 0
msg_vbefail db "INFLDR: no usable VBE LFB mode", 10, 0
msg_diskerr db "INFLDR: disk read error", 0
msg_nokernel db "INFLDR: KERNEL.SYS not found", 0
msg_kfound  db "INFLDR: KERNEL.SYS size ", 0
msg_kloaded db "INFLDR: kernel loaded, first dword ", 0
msg_pmode   db "INFLDR: entering protected mode", 10, 0
msg_nl      db 10, 0
msg_menu    db 13, 10, "Infinity 95 Startup Menu", 13, 10
            db "  1. Normal", 13, 10
            db "  2. Safe mode (640x480)", 13, 10
            db "  3. Logged (boot log on screen)", 13, 10
            db "  4. Command prompt only (text mode)", 13, 10
            db "Enter a choice: ", 0
