; A program that crashes: an undefined opcode with nobody hooking INT 6.
; The VM must log the crash to FAULT.LOG and DOS.LOG and end with code 255
; while the rest of the system carries on. Given any argument it divides by
; zero instead, which the default INT 0 handler answers the DOS way: it
; prints "Divide overflow" and ends the program with code 255.
        org 100h
%include "MACROS.INC"
start:
        PRINT m_title
        cmp byte [80h], 0
        je .ud
        xor ax, ax
        xor cx, cx
        div cx                          ; divide by zero
        jmp finish
.ud:    ud2
        jmp finish

m_title db 'Crash test: this program is about to fail', 13, 10, '$'

%include "TEST.INC"
