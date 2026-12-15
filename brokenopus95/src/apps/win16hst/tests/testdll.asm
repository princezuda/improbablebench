; A tiny 16-bit DLL: LibMain at offset 0 returns success; Add(a,b) at the
; marked offset returns a+b. Exported as ADD (ordinal 2). The build script
; finds Add by the 90 90 EB 00 fence just before it.
bits 16
org 0

; BOOL FAR PASCAL LibMain(HINSTANCE, WORD wDataSeg, WORD cbHeap, LPSTR lpCmdLine)
libmain:
    mov ax, 1
    retf 10

    db 0x90, 0x90, 0xEB, 0x00       ; fence: build script locates Add after this
; int FAR PASCAL Add(int a, int b)
add_fn:
    push bp
    mov bp, sp
    mov ax, [bp+6]                  ; b (last pushed)
    add ax, [bp+8]                  ; a
    pop bp
    retf 4
