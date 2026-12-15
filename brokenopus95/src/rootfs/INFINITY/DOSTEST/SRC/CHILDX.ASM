; Child for EXECT: a hand-built MZ executable with one relocation.
; Returns 43 if DS (set through the relocated immediate) equals CS.
        org 0
hdr:    db 'MZ'
        dw (fileend - hdr) % 512
        dw (fileend - hdr + 511) / 512
        dw 1                            ; relocation count
        dw 2                            ; header size in paragraphs
        dw 40h                          ; minimum extra paragraphs
        dw 0FFFFh                       ; maximum
        dw 0                            ; SS (relative)
        dw 400h                         ; SP
        dw 0                            ; checksum
        dw 0                            ; IP
        dw 0                            ; CS (relative)
        dw 1Ch                          ; relocation table offset
        dw 0                            ; overlay number
        dw fixup + 1 - code, 0          ; the relocation
        times 32 - ($ - hdr) db 0
code:
fixup:  mov ax, 0                       ; becomes the load segment
        mov ds, ax
        mov dx, msg - code
        mov ah, 9
        int 21h
        mov ax, cs
        mov bx, ds
        cmp ax, bx
        jne bad
        mov ax, 4C2Bh
        int 21h
bad:    mov ax, 4C01h
        int 21h
msg     db 'childx: EXE loaded, relocation applied', 13, 10, '$'
fileend:
