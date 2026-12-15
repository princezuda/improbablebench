; FAULTTEST: a program that switches interrupts off and halts for good.
; In a real DOS box this freezes the machine; in a DOS virtual machine only
; the VM stops, the rest of the system carries on, and closing the VM (or
; ending its process) must still work. With an argument it spins with
; interrupts off instead of halting.
        org 100h
%include "MACROS.INC"
start:
        DEBUG m_title
        cmp byte [80h], 0
        jne .spin
.halt:  cli
        hlt
        jmp .halt
.spin:  cli
.l:     jmp .l

m_title db 'fthang: interrupts off, halting forever', 0

%include "TEST.INC"
