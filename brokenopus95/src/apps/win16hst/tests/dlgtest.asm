; A modal dialog from a DIALOG resource (#1): static text, an edit field and
; OK/Cancel buttons. The 16-bit dialog procedure initialises the edit text and
; ends the dialog on OK/Cancel; the result is shown in a MessageBox.
bits 16
org 0
%include "wincommon.inc"

WM_INITDIALOG equ 0x0110
IDOK     equ 1
IDCANCEL equ 2

vHinst equ 0

entry:
    mov [vHinst], di
    ; DialogBoxParam(hInst, MAKEINTRESOURCE(1), NULL, dlgproc, 0)
    push di
    xor ax, ax
    push ax                     ; template seg 0
    mov ax, 1
    push ax                     ; template id 1
    xor ax, ax
    push ax                     ; owner
    push cs
    mov ax, dlgproc
    push ax
    xor ax, ax
    push ax
    push ax                     ; lParam
    CALLF DIALOGBOXPARAM
    ; MessageBox(NULL, result text, caption, MB_OK)
    mov bx, txt_cancel
    cmp ax, IDOK
    jne .show
    mov bx, txt_ok
.show:
    xor ax, ax
    push ax
    push cs
    push bx
    push cs
    mov ax, caption
    push ax
    xor ax, ax
    push ax
    CALLF MESSAGEBOX
    xor ax, ax
    retf

; BOOL FAR PASCAL DlgProc(HWND, UINT, WPARAM, LPARAM)
dlgproc:
    push bp
    mov bp, sp
    push ds
    mov ax, [bp+12]
    cmp ax, WM_INITDIALOG
    je .init
    cmp ax, WM_COMMAND
    je .cmd
    xor ax, ax
    jmp .ret
.init:
    ; SetDlgItemText(hDlg, 101, "typed by 16-bit code")
    mov ax, [bp+14]
    push ax
    mov ax, 101
    push ax
    push cs
    mov ax, edittext
    push ax
    CALLF SETDLGITEMTEXT
    mov ax, 1
    jmp .ret
.cmd:
    mov ax, [bp+10]
    cmp ax, IDOK
    je .end
    cmp ax, IDCANCEL
    je .end
    xor ax, ax
    jmp .ret
.end:
    ; EndDialog(hDlg, id)
    mov bx, [bp+14]
    push bx
    push ax
    CALLF ENDDIALOG
    mov ax, 1
.ret:
    xor dx, dx
    pop ds
    mov sp, bp
    pop bp
    retf 10

edittext:   db "typed by 16-bit code", 0
txt_ok:     db "The dialog returned IDOK.", 0
txt_cancel: db "The dialog returned IDCANCEL.", 0
caption:    db "Win16 dialog result", 0
