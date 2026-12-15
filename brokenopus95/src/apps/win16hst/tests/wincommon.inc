; Shared macros for the Win16 test programs.
; CALLF <IMPORTNAME> emits a far call whose 4-byte operand is a sentinel the
; NE builder turns into an imported-ordinal relocation.
%macro CALLF 1
    db 0x9A
    dd 0xE1E20000 + %1
%endmacro

; window messages
WM_CREATE       equ 0x0001
WM_DESTROY      equ 0x0002
WM_PAINT        equ 0x000F
WM_COMMAND      equ 0x0111
WM_TIMER        equ 0x0113
WM_LBUTTONDOWN  equ 0x0201

; styles
WS_OVERLAPPEDWINDOW equ 0x00CF0000
WS_VISIBLE          equ 0x10000000
CW_USEDEFAULT       equ 0x8000
CS_HREDRAW          equ 0x0002
CS_VREDRAW          equ 0x0001
IDC_ARROW           equ 32512
COLOR_WINDOW        equ 5
WHITE_BRUSH         equ 0
BLACK_PEN           equ 7
MB_OK               equ 0
