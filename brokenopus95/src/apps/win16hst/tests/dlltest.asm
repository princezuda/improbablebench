; Imports Add() from TESTDLL.DLL, formats the result with wsprintf and shows
; it. Exercises loading a real NE DLL from disk, its LibMain, an imported-name
; call across modules and a cdecl varargs API.
bits 16
org 0
%include "wincommon.inc"

buf equ 0               ; formatted output, in DGROUP

entry:
    ; Add(5, 37)  -> AX
    mov ax, 5
    push ax
    mov ax, 37
    push ax
    CALLF DLLADD
    ; wsprintf(buf, fmt, ax)   -- cdecl: push val, fmt(far), buf(far)
    push ax                     ; the value for %d
    push cs
    mov ax, fmt
    push ax
    push ds
    mov ax, buf
    push ax
    CALLF WSPRINTF
    add sp, 10                  ; cdecl caller cleanup
    ; MessageBox(NULL, buf, caption, MB_OK)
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

fmt:     db "TESTDLL.Add(5, 37) = %d", 0
caption: db "16-bit DLL import", 0
