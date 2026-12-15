; FAULTTEST: corrupts its own interrupt vector table. Every vector is
; pointed at garbage (and the BIOS data area is scribbled over), then the
; program asks DOS for something and gets the timer interrupt delivered
; through the broken table. Whatever the VM does with that (a crash report,
; a hang that has to be closed), it must stay inside the VM.
        org 100h
%include "MACROS.INC"
start:
        DEBUG m_title
        cli
        xor ax, ax
        mov es, ax
        xor di, di
        mov cx, 512                     ; 256 vectors, 2 words each
        mov ax, 0FFFFh
        rep stosw
        mov di, 400h                    ; BIOS data area
        mov cx, 128
        mov ax, 0DEADh
        rep stosw
        sti
        mov ah, 9                       ; INT 21h through a vector to FFFF:FFFF
        mov dx, m_title
        int 21h
.wait:  jmp .wait                       ; the next timer tick goes the same way

m_title db 'ftivt: wiping the interrupt vector table$', 0

%include "TEST.INC"
