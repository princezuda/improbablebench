; File I/O through the KERNEL file APIs: create C:\INF16.TXT, write a line,
; close, reopen, read it back and show it in a MessageBox.
bits 16
org 0
%include "wincommon.inc"

buf equ 0               ; 128-byte read buffer in DGROUP

entry:
    ; _lcreat(name, 0)
    push cs
    mov ax, fname
    push ax
    xor ax, ax
    push ax
    CALLF LCREAT
    mov bx, ax
    ; _lwrite(bx, text, textlen)
    push bx
    push cs
    mov ax, text
    push ax
    mov ax, textlen
    push ax
    CALLF LWRITE
    ; _lclose(bx)
    push bx
    CALLF LCLOSE
    ; _lopen(name, 0)
    push cs
    mov ax, fname
    push ax
    xor ax, ax
    push ax
    CALLF LOPEN
    mov bx, ax
    ; _lread(bx, ds:buf, 127)
    push bx
    push ds
    mov ax, buf
    push ax
    mov ax, 127
    push ax
    CALLF LREAD
    mov si, ax
    mov byte [buf+si], 0
    push bx
    CALLF LCLOSE
    ; MessageBox(NULL, ds:buf, cs:caption, MB_OK)
    xor ax, ax
    push ax
    push ds
    mov ax, buf
    push ax
    push cs
    mov ax, caption
    push ax
    xor ax, ax
    push ax
    CALLF MESSAGEBOX
    xor ax, ax
    retf

fname:   db "C:\INF16.TXT", 0
text:    db "Infinity 95 Win16 file I/O works.", 13, 10
textlen  equ $ - text
caption: db "File read back", 0
