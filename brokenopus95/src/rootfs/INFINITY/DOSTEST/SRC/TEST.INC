; Shared helpers for the Infinity 95 DOS VM test programs (16-bit .COM).
; Include at the END of a program; MACROS.INC goes right after "org 100h".
;
; Port E9h is the VM's debug port: a line written there is logged, and in a
; test VM a line starting with '!' is a harness command:
;   !shot <path>   save the current screen as a BMP
;   !text          log the text screen
;   !keys <hex..>  inject set-1 scancodes into the virtual keyboard
;   !stall <ms>    the host takes the CPU away for <ms> while the machine's
;                  clock runs on (every other command stops the clock)

; ds:dx -> '$'-terminated string
print:
        push ax
        mov ah, 9
        int 21h
        pop ax
        ret

; ds:si -> 0-terminated string, sent to the debug port followed by a newline
e9str:
        push ax
        push si
.l:     lodsb
        or al, al
        jz .d
        out 0E9h, al
        jmp .l
.d:     mov al, 10
        out 0E9h, al
        pop si
        pop ax
        ret

; al -> stdout
putc:
        push ax
        push dx
        mov dl, al
        mov ah, 2
        int 21h
        pop dx
        pop ax
        ret

crlf:
        push ax
        mov al, 13
        call putc
        mov al, 10
        call putc
        pop ax
        ret

; ax (unsigned) -> stdout in decimal
printdec:
        push ax
        push bx
        push cx
        push dx
        mov bx, 10
        xor cx, cx
.a:     xor dx, dx
        div bx
        push dx
        inc cx
        or ax, ax
        jnz .a
.b:     pop ax
        add al, '0'
        call putc
        loop .b
        pop dx
        pop cx
        pop bx
        pop ax
        ret

; al -> stdout as two hex digits
printhex8:
        push ax
        push cx
        mov ah, al
        mov cl, 4
        shr al, cl
        call .nib
        mov al, ah
        and al, 0Fh
        call .nib
        pop cx
        pop ax
        ret
.nib:   add al, '0'
        cmp al, '9'
        jbe .o
        add al, 7
.o:     call putc
        ret

; ax -> stdout as four hex digits
printhex16:
        push ax
        xchg al, ah
        call printhex8
        xchg al, ah
        call printhex8
        pop ax
        ret

; wait cx BIOS timer ticks (55 ms each), halting between interrupts
wait_ticks:
        push es
        push ax
        push bx
        mov ax, 40h
        mov es, ax
        mov bx, [es:6Ch]
.w:     sti
        hlt
        mov ax, [es:6Ch]
        sub ax, bx
        cmp ax, cx
        jb .w
        pop bx
        pop ax
        pop es
        ret

; wait for the start of the next BIOS timer tick
sync_tick:
        push es
        push ax
        mov ax, 40h
        mov es, ax
        mov ax, [es:6Ch]
.w:     sti
        hlt
        cmp ax, [es:6Ch]
        je .w
        pop ax
        pop es
        ret

; print "name: ok" or "name: FAIL" and count failures.
; ds:dx -> '$' name, CF set = failure
report:
        pushf
        call print
        popf
        jc .f
        PRINT s_ok
        ret
.f:     PRINT s_fail
        inc byte [failures]
        ret

s_ok    db ': ok', 13, 10, '$'
s_fail  db ': FAIL', 13, 10, '$'
failures db 0

; exit with the failure count as the return code
finish:
        mov al, [failures]
        mov ah, 4Ch
        int 21h
