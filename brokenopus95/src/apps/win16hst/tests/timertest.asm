; Timer animation: a window sets a 100 ms timer, moves a filled circle on each
; WM_TIMER by invalidating and repainting. Exercises SetTimer/KillTimer, the
; WM_TIMER callback path, and repeated BeginPaint/EndPaint.
bits 16
org 0
%include "wincommon.inc"

vHinst  equ 0
vShow   equ 2
vHwnd   equ 4
vStep   equ 6
msgbuf  equ 8           ; 18 bytes
wc      equ 28          ; 26 bytes
ps      equ 56          ; 40 bytes

entry:
    mov [vHinst], di
    mov [vShow], dx
    mov word [vStep], 0
    xor ax, ax
    push ax                     ; hInstance = NULL
    push ax                     ; MAKEINTRESOURCE: segment 0
    mov ax, IDC_ARROW
    push ax
    CALLF LOADCURSOR
    mov bx, ax
    mov word [wc+0], CS_HREDRAW | CS_VREDRAW
    mov word [wc+2], wndproc
    mov [wc+4], cs
    mov word [wc+6], 0
    mov word [wc+8], 0
    mov ax, [vHinst]
    mov [wc+10], ax
    mov word [wc+12], 0
    mov [wc+14], bx
    mov word [wc+16], COLOR_WINDOW+1
    mov word [wc+18], 0
    mov word [wc+20], 0
    mov word [wc+22], classname
    mov [wc+24], cs
    push ds
    mov ax, wc
    push ax
    CALLF REGISTERCLASS
    xor ax, ax
    push ax
    push ax
    push cs
    mov ax, classname
    push ax
    push cs
    mov ax, title
    push ax
    mov ax, (WS_OVERLAPPEDWINDOW | WS_VISIBLE) >> 16
    push ax
    mov ax, (WS_OVERLAPPEDWINDOW | WS_VISIBLE) & 0xFFFF
    push ax
    mov ax, CW_USEDEFAULT
    push ax
    push ax
    mov ax, 320
    push ax
    mov ax, 200
    push ax
    xor ax, ax
    push ax
    push ax
    mov ax, [vHinst]
    push ax
    xor ax, ax
    push ax
    push ax
    CALLF CREATEWINDOWEX
    mov [vHwnd], ax
    push ax
    mov ax, 1
    push ax
    CALLF SHOWWINDOW
    mov ax, [vHwnd]
    push ax
    CALLF UPDATEWINDOW
.loop:
    push ds
    mov ax, msgbuf
    push ax
    xor ax, ax
    push ax
    push ax
    push ax
    CALLF GETMESSAGE
    or ax, ax
    jz .done
    push ds
    mov ax, msgbuf
    push ax
    CALLF TRANSLATEMESSAGE
    push ds
    mov ax, msgbuf
    push ax
    CALLF DISPATCHMESSAGE
    jmp .loop
.done:
    mov ax, [msgbuf+4]
    retf

wndproc:
    push bp
    mov bp, sp
    push ds
    push si
    push di
    mov ax, [bp+12]
    cmp ax, WM_CREATE
    je .create
    cmp ax, WM_DESTROY
    je .destroy
    cmp ax, WM_TIMER
    je .timer
    cmp ax, WM_PAINT
    je .paint
    jmp .def
.create:
    ; SetTimer(hwnd, 1, 100, NULL)
    mov ax, [bp+14]
    push ax
    mov ax, 1
    push ax
    mov ax, 100
    push ax
    xor ax, ax
    push ax                     ; proc seg
    push ax                     ; proc off
    CALLF SETTIMER
    xor ax, ax
    xor dx, dx
    jmp .ret
.timer:
    mov ax, [vStep]
    inc ax
    cmp ax, 60
    jb .noreset
    xor ax, ax
.noreset:
    mov [vStep], ax
    ; InvalidateRect(hwnd, NULL, TRUE)
    mov ax, [bp+14]
    push ax
    xor ax, ax
    push ax                     ; lpRect seg (NULL)
    push ax                     ; lpRect off
    mov ax, 1
    push ax                     ; bErase
    CALLF INVALIDATERECT
    xor ax, ax
    xor dx, dx
    jmp .ret
.paint:
    mov ax, [bp+14]
    push ax
    push ds
    mov ax, ps
    push ax
    CALLF BEGINPAINT
    mov si, ax                  ; hdc
    ; CreateSolidBrush(RGB(220,40,40)) and select it
    ; COLORREF 0x002828DC: a dword is pushed high word first
    mov ax, 0x0028
    push ax                     ; hi word
    mov ax, 0x28DC
    push ax                     ; lo word
    CALLF CREATESOLIDBRUSH
    mov di, ax                  ; brush
    push si
    push di
    CALLF SELECTOBJECT          ; old object in AX (ignored)
    ; Ellipse(hdc, x, 60, x+40, 100) where x = step*4 + 10
    mov ax, [vStep]
    shl ax, 2
    add ax, 10
    mov bx, ax
    push si
    push bx
    mov ax, 60
    push ax
    lea ax, [bx+40]
    push ax
    mov ax, 100
    push ax
    CALLF ELLIPSE
    mov ax, [bp+14]
    push ax
    push ds
    mov ax, ps
    push ax
    CALLF ENDPAINT
    xor ax, ax
    xor dx, dx
    jmp .ret
.destroy:
    mov ax, [bp+14]
    push ax
    mov ax, 1
    push ax
    CALLF KILLTIMER
    xor ax, ax
    push ax
    CALLF POSTQUITMESSAGE
    xor ax, ax
    xor dx, dx
    jmp .ret
.def:
    mov ax, [bp+14]
    push ax
    mov ax, [bp+12]
    push ax
    mov ax, [bp+10]
    push ax
    mov ax, [bp+8]
    push ax
    mov ax, [bp+6]
    push ax
    CALLF DEFWINDOWPROC
.ret:
    pop di
    pop si
    pop ds
    mov sp, bp
    pop bp
    retf 10

classname: db "InfTimerTest", 0
title:     db "Infinity 95 - Win16 timer", 0
