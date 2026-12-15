; A Win16 window: register a class, create an overlapped window with a menu,
; run the message loop; the window paints text, a rectangle and an ellipse and
; its menu's Exit item quits. All strings live in CS; DGROUP holds the message
; buffer, the WNDCLASS and the PAINTSTRUCT.
bits 16
org 0
%include "wincommon.inc"

; DGROUP variables (DS = DGROUP at run time)
vHinst  equ 0
vShow   equ 2
vHwnd   equ 4
msgbuf  equ 6           ; MSG16, 18 bytes
wc      equ 26          ; WNDCLASS16, 26 bytes
ps      equ 54          ; PAINTSTRUCT16, 40 bytes

entry:
    mov [vHinst], di
    mov [vShow], dx
    ; LoadCursor(NULL, IDC_ARROW)
    xor ax, ax
    push ax                     ; hInstance = NULL
    push ax                     ; MAKEINTRESOURCE: segment 0
    mov ax, IDC_ARROW
    push ax
    CALLF LOADCURSOR
    mov bx, ax                  ; hCursor
    ; fill WNDCLASS16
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
    mov word [wc+18], 1         ; lpszMenuName = MAKEINTRESOURCE(1)
    mov word [wc+20], 0
    mov word [wc+22], classname
    mov [wc+24], cs
    ; RegisterClass(&wc)
    push ds
    mov ax, wc
    push ax
    CALLF REGISTERCLASS
    ; CreateWindowEx(0, class, title, style, x,y,w,h, 0,0, hInst, 0)
    xor ax, ax
    push ax                     ; exStyle hi
    push ax                     ; exStyle lo
    push cs                     ; class seg
    mov ax, classname
    push ax
    push cs                     ; title seg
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
    push ax                     ; width
    mov ax, 240
    push ax                     ; height
    xor ax, ax
    push ax                     ; parent
    push ax                     ; menu (class menu)
    mov ax, [vHinst]
    push ax                     ; hInstance
    xor ax, ax
    push ax                     ; lpParam seg
    push ax                     ; lpParam off
    CALLF CREATEWINDOWEX
    mov [vHwnd], ax
    ; ShowWindow(hwnd, SW_SHOWNORMAL=1)
    push ax
    mov ax, 1
    push ax
    CALLF SHOWWINDOW
    ; UpdateWindow(hwnd)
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
    mov ax, [msgbuf+4]          ; WM_QUIT wParam (exit code)
    retf

; LRESULT FAR PASCAL WndProc(HWND, UINT msg, WPARAM, LPARAM)
; params: [bp+6]=lParam lo, [bp+8]=lParam hi, [bp+10]=wParam, [bp+12]=msg, [bp+14]=hwnd
wndproc:
    push bp
    mov bp, sp
    push ds
    push si
    mov ax, [bp+12]
    cmp ax, WM_DESTROY
    je .destroy
    cmp ax, WM_PAINT
    je .paint
    cmp ax, WM_COMMAND
    je .command
    jmp .def
.paint:
    mov ax, [bp+14]
    push ax
    push ds
    mov ax, ps
    push ax
    CALLF BEGINPAINT
    mov si, ax                  ; hdc
    push si
    mov ax, 16
    push ax
    push ax                     ; y = 16
    push cs
    mov ax, paintmsg
    push ax
    mov ax, paintmsg_len
    push ax
    CALLF TEXTOUT
    push si
    mov ax, 20
    push ax
    mov ax, 44
    push ax
    mov ax, 200
    push ax
    mov ax, 120
    push ax
    CALLF RECTANGLE
    push si
    mov ax, 60
    push ax
    mov ax, 60
    push ax
    mov ax, 160
    push ax
    mov ax, 110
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
.command:
    mov ax, [bp+10]
    cmp ax, 101                 ; Exit
    jne .def
    xor ax, ax
    push ax
    CALLF POSTQUITMESSAGE
    xor ax, ax
    xor dx, dx
    jmp .ret
.destroy:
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
    pop si
    pop ds
    mov sp, bp
    pop bp
    retf 10

classname: db "InfWinTest", 0
title:     db "Infinity 95 - Win16 window", 0
paintmsg:  db "Painted by 16-bit code"
paintmsg_len equ $ - paintmsg
