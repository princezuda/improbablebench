; Win16 hello world: a single MessageBox, then the entry returns and the
; task ends. Built into an NE by build_tests.py. Import call sites carry a
; sentinel dword (E1E2xxxx) that the builder turns into a relocation.
bits 16
org 0

; the loader calls the entry with DS = DGROUP, ES = PSP.
entry:
    xor ax, ax
    push ax                 ; hWnd = NULL
    push cs                 ; lpText segment (strings live in CS)
    push text               ; lpText offset
    push cs                 ; lpCaption segment
    push caption            ; lpCaption offset
    push ax                 ; wType = MB_OK
    db 0x9A                  ; call far MESSAGEBOX (USER.1)
    dd 0xE1E20000 + MESSAGEBOX
    xor ax, ax
    retf                    ; end the task

text:    db "Hello from a 16-bit Windows program running in Infinity 95!", 0
caption: db "Win16 Host", 0
