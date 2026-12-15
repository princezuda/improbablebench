; FAULTTEST: floods I/O ports. Every port from 0 to FFFFh gets a byte and a
; word written and read back, round after round, interrupts toggled in
; between. Every access traps to the VM monitor, which must emulate or ignore
; it: nothing may reach the real hardware (PIC masks, disk controller, the
; real keyboard controller) and the flood must not starve the system.
;
; The flood soon hits a machine-reset sequence (a word write lands on the
; system control port, or the keyboard controller's reset line): the monitor
; contains it and ends THIS VM alone, with exit code 0, while the rest of the
; system carries on. That containment is exactly what this program tests, so
; DOSTEST.CFG expects code 0. 64h/92h/CF9h are skipped only to make which
; write trips the reset deterministic.
        org 100h
%include "MACROS.INC"
start:
        DEBUG m_title
        mov bp, 1234h                   ; LCG state (survives mul)
.round: xor di, di                      ; di = port number
.port:  cmp di, 0E9h                    ; the debug port
        je .next
        cmp di, 060h                    ; keyboard data/command range: skip 60h..64h
        jb .notkbd
        cmp di, 064h
        jbe .next
.notkbd:
        cmp di, 092h                    ; system control port A
        je .next
        cmp di, 0CF9h                   ; reset control
        je .next
        mov ax, bp
        mov cx, 25173
        mul cx                          ; dx:ax = ax*cx  (dx clobbered, bp is safe)
        add ax, 13849
        mov bp, ax
        mov dx, di
        out dx, al
        in al, dx
        out dx, ax
        in ax, dx
        test di, 0Fh
        jnz .next
        cli
        sti
.next:  inc di
        jnz .port
        jmp .round

m_title db 'ftports: flooding every I/O port', 0

%include "TEST.INC"
