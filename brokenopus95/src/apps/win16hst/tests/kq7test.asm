; KQ7TEST: the Win16 paths a mid-90s Windows adventure game takes (written
; from the APIs' documentation, no game code): an identity palette built
; from the system palette with PC_NOCOLLAPSE, a 320x240 8 bpp WinG bitmap
; (76800 bytes: a huge pointer over two tiled selectors, written with
; __AHINCR) blitted with WinGBitBlt and WinGStretchBlt, a 300 KB moveable
; global block written and read back across 64 KB boundaries and grown with
; GlobalReAlloc, a full 64 KB segment, MIDI through MMSYSTEM (short and long
; messages), the MCI sequencer through mciSendString with MM_MCINOTIFY and
; through mciSendCommand, and an AVI through MCI avivideo in a child window.
; Every step logs "KQ7TEST: ..." with OutputDebugString; W16TEST checks the
; window's pixels when the title becomes "KQ7TEST drawn", and the recording
; (apps/w16test/w16check.py) for the notes. The exit code is the number of
; failed checks.
bits 16
org 0
%include "wincommon.inc"

%macro PUSHW 1
    push word %1
%endmacro
%macro PUSHD 1
    push word ((%1) >> 16) & 0xFFFF
    push word (%1) & 0xFFFF
%endmacro
%macro PUSHCS 1                 ; a far pointer to something in the code segment
    push cs
    push word %1
%endmacro
%macro PUSHDS 1                 ; a far pointer into DGROUP
    push ds
    push word %1
%endmacro
%macro LOG 1                    ; OutputDebugString(cs:%1)
    PUSHCS %1
    CALLF OUTPUTDEBUGSTRING
%endmacro
%macro CHECK 2                  ; CHECK cond-jump-if-ok, "text": logs ok/FAILED, counts failures
    j%1 near %%ok
    inc word [vFail]
    PUSHCS %%t_fail
    CALLF OUTPUTDEBUGSTRING
    jmp %%done
%%t_fail: db "KQ7TEST: FAILED ", %2, 0
%%t_ok: db "KQ7TEST: ok ", %2, 0
%%ok:
    PUSHCS %%t_ok
    CALLF OUTPUTDEBUGSTRING
%%done:
%endmacro

WS_POPUP_V      equ 0x90800000      ; WS_POPUP | WS_VISIBLE | WS_BORDER
WS_CHILD_V      equ 0x50000000
WM_QUERYNEWPALETTE equ 0x030F
WM_PALETTECHANGED  equ 0x0311
MM_MCINOTIFY    equ 0x03B9
PC_NOCOLLAPSE   equ 4
GMEM_MOVEABLE   equ 2
GMEM_FIXED      equ 0
PM_REMOVE       equ 1
BITSPIXEL       equ 12
RASTERCAPS      equ 38
RC_PALETTE      equ 0x0100
MCI_OPEN        equ 0x0803
MCI_CLOSE       equ 0x0804
MCI_PLAY        equ 0x0806
MCI_STATUS      equ 0x0814
MCI_WAIT        equ 0x00000002
MCI_OPEN_TYPE   equ 0x00002000
MCI_OPEN_ELEMENT equ 0x00000200
MCI_STATUS_ITEM equ 0x00000100
MCI_STATUS_LENGTH equ 1

; ---------------------------------------------------------------- DGROUP
vHinst   equ 0x00
vHwnd    equ 0x02
vAhincr  equ 0x04
vPal     equ 0x06
vWingDC  equ 0x08
vWingBmp equ 0x0A
vBitsOff equ 0x0C
vBitsSel equ 0x0E
vFail    equ 0x10
vNotify  equ 0x12
vNotCode equ 0x14
vHmo     equ 0x16
vT0      equ 0x18           ; dword
vHglob   equ 0x1C
vSeg     equ 0x1E
vErrs    equ 0x20
vDevId   equ 0x22
vCnt     equ 0x24
vChild   equ 0x26
vBpp     equ 0x28
vRaster  equ 0x2A
vOldPal  equ 0x2C
vX       equ 0x2E
vY       equ 0x30
msgbuf   equ 0x40           ; 18 bytes
wc       equ 0x60           ; 26 bytes
ps       equ 0x80           ; 32 bytes
mcip     equ 0xA0           ; MCI parameter blocks (32 bytes)
hmoslot  equ 0xC4
sysex    equ 0xC8           ; 8 bytes
midihdr  equ 0xD0           ; 26 bytes
buf      equ 0x100          ; 256: log lines
retbuf   equ 0x200          ; 128: MCI return strings
caps     equ 0x280          ; 64: MIDIOUTCAPS
cmd      equ 0x300          ; 256: MCI command strings
logpal   equ 0x400          ; 4 + 1024
bmi      equ 0x810          ; 40 + 1024

entry:
    mov [vHinst], di
    mov word [vFail], 0
    mov word [vNotify], 0
    LOG t_start
    ; __AHINCR, the selector increment of a huge block, from KERNEL's export 114
    PUSHCS s_kernel
    CALLF GETMODULEHANDLE
    push ax
    PUSHW 0
    PUSHW 114
    CALLF GETPROCADDRESS
    mov [vAhincr], ax
    cmp ax, 8
    CHECK e, "__AHINCR is 8"

    ; ------------------------------------------------ the display
    PUSHW 0
    CALLF GETDC
    mov si, ax
    push si
    PUSHW BITSPIXEL
    CALLF GETDEVICECAPS
    mov [vBpp], ax
    push si
    PUSHW RASTERCAPS
    CALLF GETDEVICECAPS
    mov [vRaster], ax
    PUSHW 0
    push si
    CALLF RELEASEDC
    mov ax, [vRaster]
    and ax, RC_PALETTE
    push ax
    push word [vBpp]
    PUSHCS f_display
    PUSHDS buf
    CALLF WSPRINTF
    add sp, 12
    PUSHDS buf
    CALLF OUTPUTDEBUGSTRING

    ; ------------------------------------------------ the window
    PUSHW 0
    PUSHW 0
    PUSHW IDC_ARROW
    CALLF LOADCURSOR
    mov bx, ax
    mov word [wc+0], 0
    mov word [wc+2], wndproc
    mov [wc+4], cs
    mov word [wc+6], 0
    mov word [wc+8], 0
    mov ax, [vHinst]
    mov [wc+10], ax
    mov word [wc+12], 0
    mov [wc+14], bx
    mov word [wc+16], 0          ; no background brush: the game paints everything
    mov word [wc+18], 0
    mov word [wc+20], 0
    mov word [wc+22], classname
    mov [wc+24], cs
    PUSHDS wc
    CALLF REGISTERCLASS
    PUSHD 0                      ; dwExStyle
    PUSHCS classname
    PUSHCS title
    PUSHD WS_POPUP_V
    PUSHW 16                     ; x, y, w, h
    PUSHW 16
    PUSHW 400
    PUSHW 300
    PUSHW 0                      ; parent
    PUSHW 0                      ; menu
    push word [vHinst]
    PUSHD 0
    CALLF CREATEWINDOWEX
    mov [vHwnd], ax
    or ax, ax
    CHECK nz, "CreateWindow"

    ; ------------------------------------------------ the identity palette
    PUSHW 0
    CALLF GETDC
    mov si, ax
    mov word [logpal], 0x300
    mov word [logpal+2], 256
    push si
    PUSHW 0
    PUSHW 256
    PUSHDS logpal+4
    CALLF GETSYSTEMPALETTEENTRIES
    PUSHW 0
    push si
    CALLF RELEASEDC
    ; entries 10..245: the game's colours (i, 255-i, 3i), PC_NOCOLLAPSE; the statics stay with flags 0
    mov cx, 0
.palloop:
    mov bx, cx
    shl bx, 2
    add bx, logpal+4
    cmp cx, 10
    jb .pstatic
    cmp cx, 246
    jae .pstatic
    mov [bx], cl                 ; red = i
    mov al, 255
    sub al, cl
    mov [bx+1], al               ; green = 255 - i
    mov al, cl
    mov ah, 3
    mul ah
    mov [bx+2], al               ; blue = 3i (mod 256)
    mov byte [bx+3], PC_NOCOLLAPSE
    jmp .pnext
.pstatic:
    mov byte [bx+3], 0
.pnext:
    inc cx
    cmp cx, 256
    jb .palloop
    PUSHDS logpal
    CALLF CREATEPALETTE
    mov [vPal], ax
    or ax, ax
    CHECK nz, "CreatePalette"
    push word [vHwnd]
    CALLF GETDC
    mov si, ax
    push si
    push word [vPal]
    PUSHW 0
    CALLF SELECTPALETTE
    push si
    CALLF REALIZEPALETTE
    push ax
    PUSHCS f_realized
    PUSHDS buf
    CALLF WSPRINTF
    add sp, 10
    PUSHDS buf
    CALLF OUTPUTDEBUGSTRING
    push word [vHwnd]
    push si
    CALLF RELEASEDC

    ; ------------------------------------------------ WinG
    PUSHDS bmi
    CALLF WINGRECOMMENDDIBFORMAT
    cmp word [bmi+8], 0xFFFF     ; biHeight -1: top-down is the fast way
    CHECK e, "WinGRecommendDIBFormat says top-down"
    mov word [bmi+4], 320        ; biWidth
    mov word [bmi+6], 0
    mov word [bmi+8], -240       ; biHeight, top-down
    mov word [bmi+10], 0xFFFF
    mov word [bmi+12], 1         ; biPlanes
    mov word [bmi+14], 8         ; biBitCount
    ; the colour table: the identity palette as RGBQUADs
    mov cx, 0
.ctloop:
    mov bx, cx
    shl bx, 2
    mov al, [logpal+4+bx]
    mov [bmi+40+bx+2], al        ; rgbRed
    mov al, [logpal+4+bx+1]
    mov [bmi+40+bx+1], al        ; rgbGreen
    mov al, [logpal+4+bx+2]
    mov [bmi+40+bx], al          ; rgbBlue
    mov byte [bmi+40+bx+3], 0
    inc cx
    cmp cx, 256
    jb .ctloop
    CALLF WINGCREATEDC
    mov [vWingDC], ax
    push ax
    PUSHDS bmi
    PUSHDS vBitsOff              ; the bits pointer comes back here (offset, selector)
    CALLF WINGCREATEBITMAP
    mov [vWingBmp], ax
    or ax, ax
    CHECK nz, "WinGCreateBitmap 320x240x8"
    push word [vWingDC]
    push word [vWingBmp]
    CALLF SELECTOBJECT
    ; fill it through the huge pointer: pixel (x, y) = 10 + (x + 2y) mod 236
    les di, [vBitsOff]
    mov word [vY], 0
.yloop:
    mov ax, [vY]
    shl ax, 1                    ; 2y
    xor dx, dx
    mov bx, 236
    div bx
    mov bl, dl                   ; (2y) mod 236
    mov cx, 320
.xloop:
    mov al, bl
    add al, 10
    stosb
    or di, di
    jnz .nowrap
    mov ax, es                   ; crossed a 64 KB boundary: the next tile
    add ax, [vAhincr]
    mov es, ax
.nowrap:
    inc bl
    cmp bl, 236
    jb .xok
    xor bl, bl
.xok:
    loop .xloop
    inc word [vY]
    cmp word [vY], 240
    jb .yloop
    ; read two pixels back through WinGGetDIBPointer: (0, 205) is past the first 64 KB
    push word [vWingBmp]
    PUSHD 0
    CALLF WINGGETDIBPOINTER
    mov [vX], ax
    mov [vY], dx
    les di, [vX]
    cmp byte [es:di], 10
    CHECK e, "WinGGetDIBPointer: pixel (0,0) reads back"
    ; offset 205*320 = 65600: selector + __AHINCR, offset 64; value 10 + 410 mod 236 = 184
    mov ax, [vY]
    add ax, [vAhincr]
    mov es, ax
    cmp byte [es:64], 184
    CHECK e, "pixel (0,205) in the second tile reads back"

    ; show it: WM_PAINT blits the WinG bitmap
    push word [vHwnd]
    PUSHW 1
    CALLF SHOWWINDOW
    push word [vHwnd]
    CALLF UPDATEWINDOW
    call paint_now
    push word [vHwnd]
    PUSHCS title_drawn
    CALLF SETWINDOWTEXT
    LOG t_drawn
    mov ax, 3000
    call pump_ms

    ; ------------------------------------------------ huge memory
    PUSHW GMEM_MOVEABLE
    PUSHD 200000
    CALLF GLOBALALLOC
    mov [vHglob], ax
    or ax, ax
    CHECK nz, "GlobalAlloc 200000 moveable"
    push word [vHglob]
    CALLF GLOBALLOCK
    mov [vX], ax
    mov [vY], dx
    or dx, dx
    CHECK nz, "GlobalLock gives a far pointer"
    les di, [vX]                 ; APIs may change ES: load the pointer after the log call
    ; byte i = (7i + 3) mod 256 for 200000 bytes
    mov word [vCnt], 0x0D40      ; 200000 = 0x30D40: 3 full 64 KB tiles and 0x0D40
    mov si, 3                    ; full tiles to go
    mov al, 3
.hw:
    stosb
    add al, 7
    or di, di
    jnz .hw_next
    mov bx, es
    add bx, [vAhincr]
    mov es, bx
    dec si
.hw_next:
    or si, si
    jnz .hw
    cmp di, [vCnt]
    jb .hw
    push word [vHglob]
    CALLF GLOBALUNLOCK
    ; grow it to 300000: the content must survive the move
    push word [vHglob]
    PUSHD 300000
    PUSHW GMEM_MOVEABLE
    CALLF GLOBALREALLOC
    mov [vHglob], ax             ; the handle may be new
    or ax, ax
    CHECK nz, "GlobalReAlloc to 300000"
    push word [vHglob]
    CALLF GLOBALSIZE
    cmp dx, 4                    ; 300000 = 0x493E0
    CHECK ae, "GlobalSize after GlobalReAlloc"
    push word [vHglob]
    CALLF GLOBALLOCK
    mov es, dx
    mov di, ax
    mov [vY], dx                 ; the block's first selector
    mov word [vErrs], 0
    mov si, 3
    mov al, 3
.hr:
    cmp [es:di], al
    je .hr_ok
    inc word [vErrs]
.hr_ok:
    add al, 7
    inc di
    jnz .hr_next
    mov bx, es
    add bx, [vAhincr]
    mov es, bx
    dec si
.hr_next:
    or si, si
    jnz .hr
    cmp di, [vCnt]
    jb .hr
    cmp word [vErrs], 0
    CHECK e, "200000 bytes read back across 64 KB tiles after the move"
    ; the last byte of the grown block: offset 299999 = tile 4, 0x93DF
    mov ax, [vAhincr]
    shl ax, 2
    add ax, [vY]
    mov es, ax
    mov [es:0x93DF], byte 0x5A
    cmp byte [es:0x93DF], 0x5A
    CHECK e, "the last byte of the grown block"
    push word [vHglob]
    CALLF GLOBALUNLOCK
    push word [vHglob]
    CALLF GLOBALFREE
    ; a full 64 KB segment: offset 0xFFFF is inside it
    PUSHW GMEM_FIXED
    PUSHD 65536
    CALLF GLOBALALLOC
    mov [vSeg], ax
    push ax
    CALLF GLOBALLOCK
    mov es, dx
    mov byte [es:0xFFFF], 0xA5
    mov byte [es:0], 0x5A
    cmp byte [es:0xFFFF], 0xA5
    CHECK e, "a 64 KB segment reaches offset FFFFh"
    push word [vSeg]
    CALLF GLOBALUNLOCK
    push word [vSeg]
    CALLF GLOBALFREE

    ; ------------------------------------------------ MIDI through MMSYSTEM
    CALLF MIDIOUTGETNUMDEVS
    cmp ax, 1
    CHECK ae, "midiOutGetNumDevs"
    PUSHW 0
    PUSHDS caps
    PUSHW 50
    CALLF MIDIOUTGETDEVCAPS
    or ax, ax
    CHECK z, "midiOutGetDevCaps"
    PUSHDS caps+6
    PUSHCS f_caps
    PUSHDS buf
    CALLF WSPRINTF
    add sp, 12
    PUSHDS buf
    CALLF OUTPUTDEBUGSTRING
    PUSHDS vHmo
    PUSHW 0xFFFF                 ; MIDI_MAPPER
    PUSHD 0
    PUSHD 0
    PUSHD 0
    CALLF MIDIOUTOPEN
    or ax, ax
    CHECK z, "midiOutOpen(MIDI_MAPPER)"
    ; a GM reset as a long message
    mov word [sysex], 0x7EF0
    mov word [sysex+2], 0x097F
    mov word [sysex+4], 0xF701
    push ds
    pop es
    mov di, midihdr              ; MIDIHDR16: 28 bytes, all zero but the data pointer and length
    mov cx, 14
    xor ax, ax
    rep stosw
    mov word [midihdr], sysex
    mov [midihdr+2], ds
    mov word [midihdr+4], 6
    push word [vHmo]
    PUSHDS midihdr
    PUSHW 28
    CALLF MIDIOUTPREPAREHEADER
    push word [vHmo]
    PUSHDS midihdr
    PUSHW 28
    CALLF MIDIOUTLONGMSG
    or ax, ax
    CHECK z, "midiOutLongMsg (GM reset)"
    test word [midihdr+16], 1    ; MHDR_DONE
    CHECK nz, "the long message's header is done"
    push word [vHmo]
    PUSHDS midihdr
    PUSHW 28
    CALLF MIDIOUTUNPREPAREHEADER
    push word [vHmo]
    PUSHD 0x00004FC0             ; program 79 (ocarina) on channel 0
    CALLF MIDIOUTSHORTMSG
    push word [vHmo]
    PUSHD 0x007F07B0             ; volume 127
    CALLF MIDIOUTSHORTMSG
    LOG t_note72
    mov ax, 0x7048
    call note
    LOG t_note76
    mov ax, 0x704C
    call note
    LOG t_note79
    mov ax, 0x704F
    call note
    push word [vHmo]
    CALLF MIDIOUTRESET
    push word [vHmo]
    CALLF MIDIOUTCLOSE
    or ax, ax
    CHECK z, "midiOutClose"
    mov ax, 400
    call pump_ms

    ; ------------------------------------------------ the MCI sequencer, by string
    PUSHCS m_open
    PUSHDS retbuf
    PUSHW 128
    PUSHW 0
    CALLF MCISENDSTRING
    call mci_log
    or ax, ax
    CHECK z, "mciSendString open sequencer"
    PUSHCS m_length
    PUSHDS retbuf
    PUSHW 128
    PUSHW 0
    CALLF MCISENDSTRING
    PUSHDS retbuf
    PUSHCS f_length
    PUSHDS buf
    CALLF WSPRINTF
    add sp, 12
    PUSHDS buf
    CALLF OUTPUTDEBUGSTRING
    cmp word [retbuf], '10'         ; "1000"
    CHECK e, "sequencer length 1000 ms"
    mov word [vNotify], 0
    LOG t_seqplay
    PUSHCS m_play
    PUSHDS retbuf
    PUSHW 128
    push word [vHwnd]
    CALLF MCISENDSTRING
    or ax, ax
    CHECK z, "play notify"
    ; wait for MM_MCINOTIFY (pumping), at most 4 s
    CALLF TIMEGETTIME
    mov [vT0], ax
    mov [vT0+2], dx
.seqwait:
    mov ax, 20
    call pump_ms
    cmp word [vNotify], 0
    jne .seqdone
    CALLF TIMEGETTIME
    sub ax, [vT0]
    cmp ax, 4000
    jb .seqwait
.seqdone:
    cmp word [vNotCode], 1       ; MCI_NOTIFY_SUCCESSFUL
    CHECK e, "MM_MCINOTIFY successful"
    PUSHCS m_close
    PUSHD 0
    PUSHW 0
    PUSHW 0
    CALLF MCISENDSTRING

    ; ------------------------------------------------ the MCI sequencer, by command
    mov word [mcip], 0           ; MCI_OPEN_PARMS16: dwCallback, wDeviceID, res, type, element, alias
    mov word [mcip+2], 0
    mov word [mcip+4], 0
    mov word [mcip+8], s_sequencer
    mov [mcip+10], cs
    mov word [mcip+12], s_midfile
    mov [mcip+14], cs
    mov word [mcip+16], 0
    mov word [mcip+18], 0
    PUSHW 0
    PUSHW MCI_OPEN
    PUSHD MCI_OPEN_TYPE | MCI_OPEN_ELEMENT
    PUSHDS mcip
    CALLF MCISENDCOMMAND
    or ax, ax
    CHECK z, "mciSendCommand MCI_OPEN"
    mov ax, [mcip+4]
    mov [vDevId], ax
    mov word [mcip], 0           ; MCI_STATUS_PARMS: dwCallback, dwReturn, dwItem, dwTrack
    mov word [mcip+2], 0
    mov word [mcip+4], 0
    mov word [mcip+6], 0
    mov word [mcip+8], MCI_STATUS_LENGTH
    mov word [mcip+10], 0
    push word [vDevId]
    PUSHW MCI_STATUS
    PUSHD MCI_STATUS_ITEM
    PUSHDS mcip
    CALLF MCISENDCOMMAND
    call mci_log
    cmp word [mcip+4], 1000
    CHECK e, "MCI_STATUS length 1000"
    mov word [mcip], 0           ; MCI_PLAY_PARMS, from the start, waiting
    mov word [mcip+2], 0
    mov word [mcip+4], 0
    mov word [mcip+6], 0
    mov word [mcip+8], 0
    mov word [mcip+10], 0
    LOG t_cmdplay
    push word [vDevId]
    PUSHW MCI_PLAY
    PUSHD MCI_WAIT
    PUSHDS mcip
    CALLF MCISENDCOMMAND
    call mci_log
    or ax, ax
    CHECK z, "mciSendCommand MCI_PLAY wait"
    push word [vDevId]
    PUSHW MCI_CLOSE
    PUSHD 0
    PUSHD 0
    CALLF MCISENDCOMMAND

    ; ------------------------------------------------ an AVI in a child window
    PUSHD 0
    PUSHCS s_static
    PUSHD 0
    PUSHD WS_CHILD_V
    PUSHW 40
    PUSHW 30
    PUSHW 160
    PUSHW 120
    push word [vHwnd]
    PUSHW 0
    push word [vHinst]
    PUSHD 0
    CALLF CREATEWINDOWEX
    mov [vChild], ax
    push ax
    PUSHCS m_aviopen_fmt
    PUSHDS cmd
    CALLF WSPRINTF
    add sp, 10
    PUSHDS cmd
    PUSHDS retbuf
    PUSHW 128
    PUSHW 0
    CALLF MCISENDSTRING
    call mci_log
    or ax, ax
    CHECK z, "open an AVI as avivideo, child of a window"
    PUSHCS m_avilength
    PUSHDS retbuf
    PUSHW 128
    PUSHW 0
    CALLF MCISENDSTRING
    PUSHDS retbuf
    PUSHCS f_avilength
    PUSHDS buf
    CALLF WSPRINTF
    add sp, 12
    PUSHDS buf
    CALLF OUTPUTDEBUGSTRING
    cmp byte [retbuf], '1'
    CHECK ae, "the AVI has a length"
    PUSHCS m_aviput
    PUSHDS retbuf
    PUSHW 128
    PUSHW 0
    CALLF MCISENDSTRING
    mov word [vNotify], 0
    PUSHCS m_aviplay
    PUSHDS retbuf
    PUSHW 128
    push word [vHwnd]
    CALLF MCISENDSTRING
    or ax, ax
    CHECK z, "play the AVI with notify"
    CALLF TIMEGETTIME
    mov [vT0], ax
.aviwait:
    mov ax, 20
    call pump_ms
    cmp word [vNotify], 0
    jne .avidone
    CALLF TIMEGETTIME
    sub ax, [vT0]
    cmp ax, 8000
    jb .aviwait
.avidone:
    cmp word [vNotCode], 1
    CHECK e, "the AVI played to the end (MM_MCINOTIFY successful)"
    PUSHCS m_aviclose
    PUSHD 0
    PUSHW 0
    PUSHW 0
    CALLF MCISENDSTRING
    push word [vChild]
    CALLF DESTROYWINDOW

    ; ------------------------------------------------ done
    push word [vFail]
    PUSHCS f_done
    PUSHDS buf
    CALLF WSPRINTF
    add sp, 10
    PUSHDS buf
    CALLF OUTPUTDEBUGSTRING
    push word [vHwnd]
    CALLF DESTROYWINDOW
.loop:
    PUSHDS msgbuf
    PUSHW 0
    PUSHW 0
    PUSHW 0
    CALLF GETMESSAGE
    or ax, ax
    jz .exit
    PUSHDS msgbuf
    CALLF TRANSLATEMESSAGE
    PUSHDS msgbuf
    CALLF DISPATCHMESSAGE
    jmp .loop
.exit:
    push word [vWingDC]
    CALLF DELETEDC
    push word [vWingBmp]
    CALLF DELETEOBJECT
    push word [vPal]
    CALLF DELETEOBJECT
    mov ax, [vFail]
    retf

; ---------------------------------------------------------------- helpers
; a note: AX = velocity << 8 | key on channel 0, 400 ms, then off
note:
    mov [vX], ax
    push word [vHmo]
    xor dx, dx
    mov dl, ah                   ; the message's high word: velocity in its low byte
    push dx
    mov ah, al                   ; low word: key << 8 | 90h (note on, channel 0)
    mov al, 0x90
    push ax
    CALLF MIDIOUTSHORTMSG
    mov ax, 400
    call pump_ms
    push word [vHmo]
    push word 0
    mov ax, [vX]
    mov ah, al
    mov al, 0x80                 ; note off
    push ax
    CALLF MIDIOUTSHORTMSG
    mov ax, 100
    call pump_ms
    ret

; pump messages for AX milliseconds
pump_ms:
    push si
    push di
    mov si, ax
    CALLF TIMEGETTIME
    mov di, ax
.p:
    PUSHDS msgbuf
    PUSHW 0
    PUSHW 0
    PUSHW 0
    PUSHW PM_REMOVE
    CALLF PEEKMESSAGE
    or ax, ax
    jz .idle
    PUSHDS msgbuf
    CALLF TRANSLATEMESSAGE
    PUSHDS msgbuf
    CALLF DISPATCHMESSAGE
    jmp .p
.idle:
    CALLF TIMEGETTIME
    sub ax, di
    cmp ax, si
    jb .p
    pop di
    pop si
    ret

; log an MCI error text for the code in AX (keeps AX)
mci_log:
    or ax, ax
    jz .none
    push ax
    push word 0
    push ax
    PUSHDS retbuf
    PUSHW 128
    CALLF MCIGETERRORSTRING
    PUSHDS retbuf
    PUSHCS f_mcierr
    PUSHDS buf
    CALLF WSPRINTF
    add sp, 12
    PUSHDS buf
    CALLF OUTPUTDEBUGSTRING
    pop ax
.none:
    ret

; select and realise the palette, WinGBitBlt the bitmap at (40,30), and a
; half-size WinGStretchBlt of its top-left quarter at (10,10)... into hdc SI
blit_into:
    push si
    push word [vPal]
    PUSHW 0
    CALLF SELECTPALETTE
    mov [vOldPal], ax
    push si
    CALLF REALIZEPALETTE
    push si
    PUSHW 40
    PUSHW 30
    PUSHW 320
    PUSHW 240
    push word [vWingDC]
    PUSHW 0
    PUSHW 0
    CALLF WINGBITBLT
    ; the top-left 40x20 of the bitmap stretched x2 into the border strip at (360,0)... (80x40, right of it)
    push si
    PUSHW 0
    PUSHW 272
    PUSHW 80
    PUSHW 24
    push word [vWingDC]
    PUSHW 0
    PUSHW 0
    PUSHW 40
    PUSHW 12
    CALLF WINGSTRETCHBLT
    ret

paint_now:
    push si
    push word [vHwnd]
    CALLF GETDC
    mov si, ax
    call blit_into
    push word [vHwnd]
    push si
    CALLF RELEASEDC
    pop si
    ret

; ---------------------------------------------------------------- the window procedure
wndproc:
    push bp
    mov bp, sp
    push ds
    push si
    push di
    mov ax, [bp+12]
    cmp ax, WM_PAINT
    je .paint
    cmp ax, WM_QUERYNEWPALETTE
    je .qnp
    cmp ax, MM_MCINOTIFY
    je .notify
    cmp ax, WM_DESTROY
    je .destroy
    jmp .def
.paint:
    push word [bp+14]
    PUSHDS ps
    CALLF BEGINPAINT
    mov si, ax
    cmp word [vWingBmp], 0
    je .nopaint
    call blit_into
.nopaint:
    push word [bp+14]
    PUSHDS ps
    CALLF ENDPAINT
    xor ax, ax
    xor dx, dx
    jmp .ret
.qnp:
    cmp word [vPal], 0
    je .def
    push word [bp+14]
    CALLF GETDC
    mov si, ax
    push si
    push word [vPal]
    PUSHW 0
    CALLF SELECTPALETTE
    push si
    CALLF REALIZEPALETTE
    mov di, ax
    push word [bp+14]
    push si
    CALLF RELEASEDC
    LOG t_qnp
    mov ax, di
    xor dx, dx
    jmp .ret
.notify:
    inc word [vNotify]
    mov ax, [bp+10]
    mov [vNotCode], ax
    push ax
    PUSHCS f_notify
    PUSHDS buf
    CALLF WSPRINTF
    add sp, 10
    PUSHDS buf
    CALLF OUTPUTDEBUGSTRING
    xor ax, ax
    xor dx, dx
    jmp .ret
.destroy:
    PUSHW 0
    CALLF POSTQUITMESSAGE
    xor ax, ax
    xor dx, dx
    jmp .ret
.def:
    push word [bp+14]
    push word [bp+12]
    push word [bp+10]
    push word [bp+8]
    push word [bp+6]
    CALLF DEFWINDOWPROC
.ret:
    pop di
    pop si
    pop ds
    mov sp, bp
    pop bp
    retf 10

; ---------------------------------------------------------------- strings
s_kernel:     db "KERNEL", 0
classname:    db "KQ7TestClass", 0
title:        db "KQ7TEST", 0
title_drawn:  db "KQ7TEST drawn", 0
s_static:     db "STATIC", 0
s_sequencer:  db "sequencer", 0
s_midfile:    db "C:\INFINITY\WIN16\KQ7.MID", 0
t_start:      db "KQ7TEST: start", 0
t_drawn:      db "KQ7TEST: drawn", 0
t_note72:     db "KQ7TEST: midi note 72 start", 0
t_note76:     db "KQ7TEST: midi note 76 start", 0
t_note79:     db "KQ7TEST: midi note 79 start", 0
t_seqplay:    db "KQ7TEST: sequencer string play start", 0
t_cmdplay:    db "KQ7TEST: sequencer command play start", 0
t_qnp:        db "KQ7TEST: WM_QUERYNEWPALETTE", 0
f_display:    db "KQ7TEST: display %d bpp, palette device %x", 0
f_realized:   db "KQ7TEST: RealizePalette mapped %d entries", 0
f_caps:       db "KQ7TEST: MIDI device %s", 0
f_length:     db "KQ7TEST: sequencer length %s", 0
f_avilength:  db "KQ7TEST: AVI length %s frames", 0
f_mcierr:     db "KQ7TEST: MCI error: %s", 0
f_notify:     db "KQ7TEST: MM_MCINOTIFY %d", 0
f_done:       db "KQ7TEST: finished, %d failed", 0
m_open:       db "open C:\INFINITY\WIN16\KQ7.MID type sequencer alias kqmusic", 0
m_length:     db "status kqmusic length", 0
m_play:       db "play kqmusic from 0 notify", 0
m_close:      db "close kqmusic", 0
m_aviopen_fmt: db "open C:\INFINITY\MEDIA\RLE8.AVI type avivideo alias kqmovie style child parent %d", 0
m_avilength:  db "status kqmovie length", 0
m_aviput:     db "put kqmovie destination at 0 0 160 120", 0
m_aviplay:    db "play kqmovie notify", 0
m_aviclose:   db "close kqmovie", 0
