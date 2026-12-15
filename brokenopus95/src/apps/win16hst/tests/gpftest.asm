; Deliberately faults: stores through a null selector. The host must show
; the classic "General Protection Fault in module GPFTEST" message, write a
; FAULT.LOG entry and end only this task.
bits 16
org 0
%include "wincommon.inc"

entry:
    ; an INT 21h first (get DOS version): traps to the host and is emulated
    mov ah, 0x30
    int 0x21
    mov [0], ax                 ; DS = DGROUP: fine
    xor ax, ax
    mov es, ax
    mov byte [es:0x10], 1       ; null selector: #GP
    retf
