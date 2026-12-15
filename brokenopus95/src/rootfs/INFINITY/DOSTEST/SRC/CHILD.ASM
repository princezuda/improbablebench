; Child for EXECT: shows its command tail and environment, returns 42.
        org 100h
start:
        mov sp, 0FFFEh
        mov dx, m_tail
        mov ah, 9
        int 21h
        mov si, 81h
        mov cl, [80h]
        xor ch, ch
        jcxz .n
.t:     lodsb
        mov dl, al
        mov ah, 2
        int 21h
        loop .t
.n:     mov dx, m_end
        mov ah, 9
        int 21h
        ; first environment string
        mov es, [2Ch]
        xor si, si
.e:     mov dl, [es:si]
        or dl, dl
        jz .e2
        mov ah, 2
        int 21h
        inc si
        jmp .e
.e2:    mov dx, m_crlf
        mov ah, 9
        int 21h
        mov ax, 4C2Ah
        int 21h
m_tail  db 'child: tail=[$'
m_end   db ']', 13, 10, 'child: env[0]=$'
m_crlf  db 13, 10, '$'
