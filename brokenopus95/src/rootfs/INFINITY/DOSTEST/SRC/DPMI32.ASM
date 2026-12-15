; DPMI host test, 32-bit client: INT 2Fh/1687h and the mode switch, INT 31h
; descriptor, DOS memory, linear memory, version, VIF and FPU services,
; 0300h/0301h real-mode calls, a 0303h real-mode callback, a protected-mode
; INT 8 handler counting timer ticks, exception handlers (#DE, #GP), raw
; mode switches, and INT 21h translation (09h/3Dh/3Fh/40h/35h/4Ch) with
; buffers above 1 MB. Every check goes to port E9h as "dpmi32: ok <name>"
; or "dpmi32: FAIL <name>" and to the screen; the exit code is the number
; of failures.
        org 100h
        cpu 386
%include "MACROS.INC"

%macro CHK 1                    ; CF set = failure
        mov esi, %1
        call check
%endmacro
%macro CHKZ 1                   ; ZF clear = failure
        jz %%ok
        stc
        jmp %%r
%%ok:   clc
%%r:    mov esi, %1
        call check
%endmacro

; ============================================================ real mode
        bits 16
start:
        PRINT m_title
        mov [rm_seg], cs
        ; "DPMI32 gp" / "DPMI32 pf": end with an unhandled exception instead
        mov si, 81h
.arg:   lodsb
        cmp al, ' '
        je .arg
        mov [crashmode], al
        ; a .COM owns all memory: keep 64 KB, the host data comes from the rest
        mov ah, 4Ah
        mov bx, 1000h
        int 21h
        mov ax, 1687h
        int 2Fh
        or ax, ax
        jnz .no
        test bl, 1
        jz .no
        mov [entry], di
        mov [entry + 2], es
        mov bx, si
        mov ah, 48h
        int 21h
        jc .no
        mov es, ax
        mov ax, 1                       ; 32-bit client
        call far [entry]
        jc .no
        jmp pm16
.no:    DEBUG m_noswitch
        PRINT m_noswitch_s
        mov ax, 4C01h
        int 21h

; ============================================================ 16-bit protected mode
; CS/DS/SS are 64 KB selectors for the program's segment, ES the PSP
pm16:
        mov [sel_cs16], cs
        mov [sel_psp], es
        mov ax, 3                       ; selector increment
        int 31h
        mov [sel_inc], ax
        xor ax, ax
        mov cx, 5
        int 31h
        jc .f
        mov [sel_code], ax
        add ax, [sel_inc]
        mov [sel_data], ax
        add ax, [sel_inc]
        mov [sel_flat], ax
        add ax, [sel_inc]
        mov [sel_test], ax
        add ax, [sel_inc]
        mov [sel_lin], ax
        movzx edi, word [rm_seg]
        shl edi, 4
        mov bx, [sel_code]
        mov esi, 0FFFFh
        mov cx, 40FAh                   ; 32-bit code
        call mkseg
        jc .f
        mov bx, [sel_data]
        mov cx, 40F2h                   ; 32-bit data (big stack)
        call mkseg
        jc .f
        mov bx, [sel_flat]
        xor edi, edi
        mov esi, 0FFFFFFFFh
        mov cx, 0C0F2h                  ; flat, page granular
        call mkseg
        jc .f
        mov ax, [sel_code]
        mov [jvec + 2], ax
        jmp far [jvec]
.f:     DEBUG m_nosegs
        mov ax, 4C01h
        int 21h

; bx = selector, edi = base, esi = limit, cx = access rights (CH extended)
mkseg:
        push cx
        mov dx, di
        mov ecx, edi
        shr ecx, 16
        mov ax, 7
        int 31h
        jc .f
        mov dx, si
        mov ecx, esi
        shr ecx, 16
        mov ax, 8
        int 31h
        jc .f
        pop cx
        mov ax, 9
        int 31h
        ret
.f:     pop cx
        stc
        ret

; ============================================================ 32-bit protected mode
        bits 32
start32:
        mov ax, [cs:sel_data]
        mov ds, ax
        mov es, ax
        mov ss, ax
        mov esp, 0FFF0h
        clc
        CHK n_switch
        cmp byte [crashmode], 'g'
        je crash_gp
        cmp byte [crashmode], 'p'
        je crash_pf

        ; ---- 0400h: version 0.90, 32-bit host
        mov ax, 0400h
        int 31h
        jc .v_f
        cmp ax, 005Ah
        jne .v_f
        test bl, 1
        jz .v_f
        clc
        jmp .v_r
.v_f:   stc
.v_r:   CHK n_version

        ; ---- INT 2Fh/1686h: in protected mode
        mov ax, 1686h
        int 2Fh
        or ax, ax
        CHKZ n_1686

        ; ---- 0006h: our data selector's base is the program's segment
        mov ax, 6
        mov bx, [sel_data]
        int 31h
        jc .gb_f
        shl ecx, 16
        mov cx, dx
        movzx eax, word [rm_seg]
        shl eax, 4
        cmp ecx, eax
        jne .gb_f
        clc
        jmp .gb_r
.gb_f:  stc
.gb_r:  CHK n_getbase

        ; ---- 0007h/0008h then 000Bh: the raw descriptor says what was set
        mov bx, [sel_test]
        mov cx, 1
        mov dx, 2340h
        mov ax, 7
        int 31h
        jc .rd_f
        mov cx, 1
        mov dx, 0FFFFh
        mov ax, 8
        int 31h
        jc .rd_f
        mov edi, descbuf
        mov ax, 0Bh
        int 31h
        jc .rd_f
        cmp word [descbuf + 2], 2340h
        jne .rd_f
        cmp byte [descbuf + 4], 01h
        jne .rd_f
        cmp word [descbuf], 0FFFFh
        jne .rd_f
        mov al, [descbuf + 6]
        and al, 0Fh
        cmp al, 1
        jne .rd_f
        mov al, [descbuf + 5]
        and al, 0FEh                    ; the accessed bit is the host's
        cmp al, 0F2h
        jne .rd_f
        clc
        jmp .rd_r
.rd_f:  stc
.rd_r:  CHK n_rawdesc

        ; ---- 000Ch: a 4 KB segment over the text screen, read through it
        mov word [descbuf], 0FFFh
        mov word [descbuf + 2], 8000h
        mov byte [descbuf + 4], 0Bh
        mov byte [descbuf + 5], 0F2h
        mov byte [descbuf + 6], 0
        mov byte [descbuf + 7], 0
        mov bx, [sel_test]
        mov edi, descbuf
        mov ax, 0Ch
        int 31h
        jc .sd_f
        mov fs, [sel_test]
        mov gs, [sel_flat]
        mov eax, [fs:0]
        cmp eax, [gs:0B8000h]
        jne .sd_f
        clc
        jmp .sd_r
.sd_f:  stc
.sd_r:  CHK n_setdesc

        ; ---- 000Ah: a data alias of the code selector reads the code
        mov ax, 0Ah
        mov bx, [sel_code]
        int 31h
        jc .al_f
        mov fs, ax
        mov eax, [fs:start32]
        cmp eax, [cs:start32]
        jne .al_f
        clc
        jmp .al_r
.al_f:  stc
.al_r:  CHK n_alias

        ; ---- 0002h: segment to descriptor (BIOS data, memory size word)
        mov ax, 2
        mov bx, 40h
        int 31h
        jc .sg_f
        mov fs, ax
        mov ax, [fs:13h]
        cmp ax, [gs:413h]
        jne .sg_f
        cmp ax, 640
        jne .sg_f
        clc
        jmp .sg_r
.sg_f:  stc
.sg_r:  CHK n_seg2desc

        ; ---- 0001h: free, after which the selector is gone
        xor eax, eax
        mov fs, ax
        mov ax, 1
        mov bx, [sel_test]
        int 31h
        jc .fr_f
        mov ax, 6
        mov bx, [sel_test]
        int 31h
        jnc .fr_f
        clc
        jmp .fr_r
.fr_f:  stc
.fr_r:  CHK n_free

        ; ---- 000Dh: allocate a specific descriptor, use it, free it
        mov ax, 0Dh
        mov bx, 0Fh
        int 31h
        jc .sp_f
        mov ax, 0Dh
        mov bx, 0Fh
        int 31h
        jnc .sp_f                       ; twice must fail
        mov ax, 1
        mov bx, 0Fh
        int 31h
        jc .sp_f
        clc
        jmp .sp_r
.sp_f:  stc
.sp_r:  CHK n_specific

        ; ---- 0501h: 1 MB of linear memory, written and read back through the flat selector
        mov ax, 0501h
        mov bx, 10h
        xor cx, cx
        int 31h
        jc .lm_f
        shl ebx, 16
        mov bx, cx
        mov [lin], ebx
        shl esi, 16
        mov si, di
        mov [linh], esi
        cmp ebx, 110000h
        jb .lm_f
        mov es, [sel_flat]
        mov edi, ebx
        mov ecx, 256
        xor eax, eax
.lm_a:  mov edx, eax
        xor edx, 5A5A5A5Ah
        mov [es:edi], edx
        add edi, 4096
        inc eax
        loop .lm_a
        mov edi, [lin]
        add edi, 4
        mov ecx, 1023
        mov eax, 0C3C3C3C3h
        rep stosd
        mov esi, [lin]
        mov ecx, 256
        xor eax, eax
.lm_b:  mov edx, eax
        xor edx, 5A5A5A5Ah
        cmp [es:esi], edx
        jne .lm_f
        add esi, 4096
        inc eax
        loop .lm_b
        mov edi, [lin]
        add edi, 4
        mov ecx, 1023
        mov eax, 0C3C3C3C3h
        repe scasd
        jne .lm_f
        clc
        jmp .lm_r
.lm_f:  stc
.lm_r:  push ds
        pop es
        CHK n_linmem

        ; ---- a selector over the block
        mov bx, [sel_lin]
        mov edi, [lin]
        mov esi, 0FFFFFh
        mov cx, 40F2h
        call mkseg32
        jc .ls_f
        mov fs, [sel_lin]
        cmp dword [fs:4096 * 3], 3 ^ 5A5A5A5Ah
        jne .ls_f
        clc
        jmp .ls_r
.ls_f:  stc
.ls_r:  CHK n_linsel

        ; ---- 0503h: grow to 2 MB, contents kept
        xor eax, eax
        mov fs, ax
        mov ax, 0503h
        mov bx, 20h
        xor cx, cx
        mov si, [linh + 2]
        mov di, [linh]
        int 31h
        jc .rs_f
        shl ebx, 16
        mov bx, cx
        mov [lin], ebx
        mov es, [sel_flat]
        cmp dword [es:ebx + 4096 * 200], 200 ^ 5A5A5A5Ah
        jne .rs_f
        mov dword [es:ebx + 1FFFFCh], 12345678h
        cmp dword [es:ebx + 1FFFFCh], 12345678h
        jne .rs_f
        clc
        jmp .rs_r
.rs_f:  stc
.rs_r:  push ds
        pop es
        CHK n_resize

        ; ---- 0500h: free memory information
        mov edi, meminfo
        mov ax, 0500h
        int 31h
        jc .mi_f
        cmp dword [meminfo], 100000h
        jb .mi_f
        clc
        jmp .mi_r
.mi_f:  stc
.mi_r:  CHK n_meminfo

        ; ---- 0100h/0101h: DOS memory, seen from both sides
        mov ax, 0100h
        mov bx, 10h
        int 31h
        jc .dm_f
        mov [dseg], ax
        mov [dsel], dx
        mov fs, dx
        mov dword [fs:0], 1234ABCDh
        movzx eax, word [dseg]
        shl eax, 4
        mov es, [sel_flat]
        cmp dword [es:eax], 1234ABCDh
        jne .dm_f
        xor eax, eax
        mov fs, ax
        mov ax, 0101h
        mov dx, [dsel]
        int 31h
        jc .dm_f
        clc
        jmp .dm_r
.dm_f:  stc
.dm_r:  push ds
        pop es
        CHK n_dosmem

        ; ---- 0300h: simulate real-mode INT 21h/30h
        call clear_rmcs
        mov dword [rmcs + 1Ch], 3000h
        mov edi, rmcs
        mov ax, 0300h
        mov bx, 21h
        xor ecx, ecx
        int 31h
        jc .ri_f
        cmp byte [rmcs + 1Ch], 6
        jne .ri_f
        clc
        jmp .ri_r
.ri_f:  stc
.ri_r:  CHK n_simint

        ; ---- plain reflection: INT 21h/30h from protected mode
        mov ah, 30h
        int 21h
        cmp al, 6
        CHKZ n_reflect

        ; ---- 0303h + 0301h: real-mode code calls back into protected mode
        push ds
        mov ax, [sel_code]
        mov ds, ax
        mov esi, cbproc
        mov edi, cbrmcs
        mov ax, 0303h
        int 31h
        pop ds
        jc .cb_f
        mov [cbaddr], dx
        mov [cbaddr + 2], cx
        call clear_rmcs
        mov ax, [rm_seg]
        mov [rmcs + 2Ch], ax
        mov word [rmcs + 2Ah], rmproc
        mov edi, rmcs
        mov ax, 0301h
        xor bx, bx
        xor ecx, ecx
        int 31h
        jc .cb_f
        cmp dword [cbcount], 1
        jne .cb_f
        cmp word [rmcs + 1Ch], 1234h
        jne .cb_f
        cmp byte [rmflag], 1
        jne .cb_f
        mov ax, 0304h
        mov cx, [cbaddr + 2]
        mov dx, [cbaddr]
        int 31h
        jc .cb_f
        clc
        jmp .cb_r
.cb_f:  stc
.cb_r:  CHK n_callback

        ; ---- 0205h: a protected-mode software interrupt handler
        mov ax, 0205h
        mov bl, 60h
        mov cx, [sel_code]
        mov edx, int60h
        int 31h
        jc .si_f
        xor eax, eax
        int 60h
        cmp eax, 0C0FFEEh
        jne .si_f
        clc
        jmp .si_r
.si_f:  stc
.si_r:  CHK n_pmint

        ; ---- INT 21h/3508h: the protected-mode vector, same as 0204h
        mov ax, 0204h
        mov bl, 8
        int 31h
        mov [old8], edx
        mov [old8 + 4], cx
        mov ax, 3508h
        int 21h
        mov ax, es
        push ds
        pop es
        cmp ax, [old8 + 4]
        jne .gv_f
        cmp ebx, [old8]
        jne .gv_f
        clc
        jmp .gv_r
.gv_f:  stc
.gv_r:  CHK n_getvec

        ; ---- a protected-mode INT 8 handler counts timer ticks and chains
        mov ax, 0205h
        mov bl, 8
        mov cx, [sel_code]
        mov edx, int8h
        int 31h
        jc .tk_f
        sti
        mov gs, [sel_flat]
        mov ebx, [gs:46Ch]
.tk_a:  hlt
        cmp dword [ticks], 5
        jae .tk_b
        mov eax, [gs:46Ch]
        sub eax, ebx
        cmp eax, 40
        jb .tk_a
.tk_b:  mov eax, [gs:46Ch]
        sub eax, ebx
        mov [bticks], eax
        ; the handler also runs when the tick arrives in real mode: a 0300h
        ; INT 15h/86h wait of 300 ms spends its time there
        mov eax, [ticks]
        mov [ticks0], eax
        call clear_rmcs
        mov dword [rmcs + 1Ch], 8600h
        mov dword [rmcs + 18h], 4
        mov dword [rmcs + 14h], 93E0h
        mov edi, rmcs
        mov ax, 0300h
        mov bx, 15h
        xor ecx, ecx
        int 31h
        mov eax, [ticks]
        sub eax, [ticks0]
        mov [rmticks], eax
        mov ax, 0205h
        mov bl, 8
        mov cx, [old8 + 4]
        mov edx, [old8]
        int 31h
        cmp dword [rmticks], 3
        jb .tk_f
        mov eax, [bticks]
        cmp eax, 4                      ; the BIOS tick went on: the chain reached real mode
        jb .tk_f
        cmp dword [ticks], 5
        jb .tk_f
        clc
        jmp .tk_r
.tk_f:  stc
.tk_r:  CHK n_int8

        ; ---- exception 0: divide by zero, handled and skipped
        mov ax, 0202h
        mov bl, 0
        int 31h
        mov [oldexc], edx
        mov [oldexc + 4], cx
        mov ax, 0203h
        mov bl, 0
        mov cx, [sel_code]
        mov edx, exc0h
        int 31h
        jc .de_f
        mov eax, 1
        xor edx, edx
        xor ecx, ecx
        div ecx                         ; F7 F1: the handler skips 2 bytes
        cmp dword [exc0n], 1
        jne .de_f
        mov ax, 0203h
        mov bl, 0
        mov cx, [oldexc + 4]
        mov edx, [oldexc]
        int 31h
        clc
        jmp .de_r
.de_f:  stc
.de_r:  CHK n_excde

        ; ---- exception 13: loading a selector that does not exist
        mov ax, 0203h
        mov bl, 0Dh
        mov cx, [sel_code]
        mov edx, excdh
        int 31h
        jc .gp_f
        mov eax, 0FFF7h
        mov es, eax                     ; 8E C0
        push ds
        pop es
        cmp dword [excdn], 1
        jne .gp_f
        cmp word [gperr], 0FFF4h
        jne .gp_f
        clc
        jmp .gp_r
.gp_f:  stc
.gp_r:  CHK n_excgp

        ; ---- 0900h-0902h: virtual interrupt flag
        sti
        mov ax, 0900h
        int 31h
        mov bl, al
        mov ax, 0902h
        int 31h
        mov bh, al
        mov ax, 0901h
        int 31h
        mov cl, al
        mov ax, 0902h
        int 31h
        cmp bx, 0001h
        jne .vi_f
        cmp cl, 0
        jne .vi_f
        cmp al, 1
        jne .vi_f
        clc
        jmp .vi_r
.vi_f:  stc
.vi_r:  CHK n_vif

        ; ---- PUSHFD; CLI; POPFD: the POPF does not trap, the host must see it
        ;      anyway and let the timer interrupt in (spin, no HLT)
        pushfd
        cli
        nop
        popfd
        mov gs, [sel_flat]
        mov ebx, [gs:46Ch]
        mov ecx, 4000000h
.pf_a:  cmp ebx, [gs:46Ch]
        jne .pf_b
        dec ecx
        jnz .pf_a
.pf_b:  or ecx, ecx
        jz .pf_f
        mov ax, 0902h
        int 31h
        cmp al, 1
        jne .pf_f
        clc
        jmp .pf_r
.pf_f:  stc
.pf_r:  CHK n_popf

        ; ---- 0E00h: a coprocessor is present; 0A00h: no vendor API
        mov ax, 0E00h
        int 31h
        jc .fp_f
        test al, 4
        jz .fp_f
        mov ax, 0A00h
        mov esi, m_title
        int 31h
        jnc .fp_f
        clc
        jmp .fp_r
.fp_f:  stc
.fp_r:  CHK n_fpu

        ; ---- 0305h/0306h: state save (a no-op call) and a raw round trip to real mode
        mov ax, 0305h
        int 31h
        jc .rw_f
        mov [savepm], edi
        mov [savepm + 4], si
        xor al, al
        mov edi, descbuf
        call far [savepm]
        mov ax, 0306h
        int 31h
        jc .rw_f
        mov [rm2pm], cx
        mov [rm2pm + 2], bx
        mov [pm2rm], edi
        mov [pm2rm + 4], si
        mov [saved_esp], esp
        mov ax, [rm_seg]
        mov cx, ax
        mov dx, ax
        mov bx, 0F000h
        mov si, ax
        mov edi, rawrm
        jmp far [pm2rm]
..@rawpm: cmp byte [rawflag], 1
        jne .rw_f
        mov ax, ds
        cmp ax, [sel_data]
        jne .rw_f
        clc
        jmp .rw_r
.rw_f:  stc
.rw_r:  CHK n_raw

        ; ---- planar VGA written from protected mode: every access traps and is emulated
        mov ax, 12h
        int 10h
        mov es, [sel_flat]
        mov byte [es:0A0000h], 0FFh
        mov dword [es:0A0004h], 12345678h
        mov edi, 0A0010h
        mov ecx, 4
        mov eax, 0AABBCCDDh
        rep stosd
        mov dx, 3CEh
        mov ax, 0204h                   ; read map select: plane 2
        out dx, ax
        mov al, [es:0A0000h]
        cmp al, 0FFh
        jne .vg_f
        mov eax, [es:0A0004h]
        cmp eax, 12345678h
        jne .vg_f
        mov eax, [es:0A001Ch]
        cmp eax, 0AABBCCDDh
        jne .vg_f
        cmp edi, 0A0020h
        jne .vg_f
        clc
        jmp .vg_r
.vg_f:  stc
.vg_r:  pushfd
        push ds
        pop es
        mov ax, 3
        int 10h
        popfd
        CHK n_vga

        ; ---- INT 21h/40h from a buffer above 1 MB
        mov es, [sel_flat]
        mov edi, [lin]
        add edi, 80000h
        mov esi, m_high
        mov ecx, m_high_len
        rep movsb
        push ds
        pop es
        push ds
        mov ecx, m_high_len
        mov edx, [lin]
        add edx, 80000h
        mov ebx, 1
        mov ax, [sel_flat]
        mov ds, ax
        mov ah, 40h
        int 21h
        pop ds
        jc .wr_f
        cmp eax, m_high_len
        jne .wr_f
        clc
        jmp .wr_r
.wr_f:  stc
.wr_r:  CHK n_write

        ; ---- INT 21h/3Dh + 3Fh: read this program (12000 bytes, two transfer buffers) above 1 MB
        mov edx, fname
        mov ax, 3D00h
        int 21h
        jc .fl_f
        mov [fh], ax
        push ds
        mov bx, ax
        mov ecx, 12000
        mov edx, [lin]
        add edx, 100000h
        mov ax, [sel_flat]
        mov ds, ax
        mov ah, 3Fh
        int 21h
        pop ds
        pushfd
        mov [got], eax
        mov ah, 3Eh
        mov bx, [fh]
        int 21h
        popfd
        jc .fl_f
        cmp dword [got], 12000
        jne .fl_f
        mov es, [sel_flat]
        mov esi, 100h
        mov edi, [lin]
        add edi, 100000h
        mov ecx, 64
        repe cmpsd
        jne .fl_f
        mov esi, 100h + 12000 - 256
        mov edi, [lin]
        add edi, 100000h + 12000 - 256
        mov ecx, 64
        repe cmpsd
        jne .fl_f
        clc
        jmp .fl_r
.fl_f:  stc
.fl_r:  push ds
        pop es
        CHK n_read

        ; ---- 0502h: free the block
        mov ax, 0502h
        mov si, [linh + 2]
        mov di, [linh]
        int 31h
        CHK n_linfree

        ; ---- done: INT 21h/4Ch from protected mode
        mov edx, m_done
        mov ah, 9
        int 21h
        mov al, [failures]
        mov ah, 4Ch
        int 21h

; ------------------------------------------------------------ expected crashes
crash_gp:
        mov esi, m_crash
        call e9z
        mov eax, 0FFF7h
        mov es, eax                     ; no handler: the machine must end (255)
        mov ax, 4C00h
        int 21h
crash_pf:
        mov esi, m_crash
        call e9z
        mov gs, [sel_flat]
        mov eax, [gs:70000000h]         ; nothing is mapped there
        mov ax, 4C00h
        int 21h

; ------------------------------------------------------------ 32-bit helpers
; esi -> 0-terminated line for port E9h
e9z:
        lodsb
        or al, al
        jz .d
        out 0E9h, al
        jmp e9z
.d:     mov al, 10
        out 0E9h, al
        ret

; esi -> '$'-terminated check name, CF set = failure
check:
        pushad
        pushfd
        pop ebx
        and ebx, 1
        mov edi, logok
        jz .p
        mov edi, logfail
        inc byte [failures]
.p:     mov al, [edi]
        or al, al
        jz .n
        out 0E9h, al
        inc edi
        jmp .p
.n:     mov edi, esi
.q:     mov al, [edi]
        cmp al, '$'
        je .e
        out 0E9h, al
        inc edi
        jmp .q
.e:     mov al, 10
        out 0E9h, al
        mov edx, esi
        mov ah, 9
        int 21h
        mov edx, s_ok
        or ebx, ebx
        jz .s
        mov edx, s_fail
.s:     mov ah, 9
        int 21h
        popad
        ret

; bx = selector, edi = base, esi = limit, cx = access rights
mkseg32:
        push ecx
        mov dx, di
        mov ecx, edi
        shr ecx, 16
        mov ax, 7
        int 31h
        jc .f
        mov dx, si
        mov ecx, esi
        shr ecx, 16
        mov ax, 8
        int 31h
        jc .f
        pop ecx
        mov ax, 9
        int 31h
        ret
.f:     pop ecx
        stc
        ret

clear_rmcs:
        push edi
        push ecx
        push eax
        mov edi, rmcs
        mov ecx, 13
        xor eax, eax
        rep stosd
        pop eax
        pop ecx
        pop edi
        ret

; the protected-mode side of the real-mode callback: DS:ESI = real-mode
; stack, ES:EDI = call structure. Simulate the RETF, set AX, count.
cbproc:
        mov ax, [esi]
        mov [es:edi + 2Ah], ax
        mov ax, [esi + 2]
        mov [es:edi + 2Ch], ax
        add word [es:edi + 2Eh], 4
        mov dword [es:edi + 1Ch], 1234h
        inc dword [es:cbcount]
        iretd

int60h:
        mov eax, 0C0FFEEh
        iretd

int8h:
        push ds
        push eax
        mov ax, [cs:sel_data]
        mov ds, ax
        inc dword [ticks]
        pop eax
        pop ds
        jmp far [cs:old8]

; exception handlers: [esp] return to the host, +8 error code, +0Ch EIP
exc0h:
        push ds
        push eax
        mov ax, [cs:sel_data]
        mov ds, ax
        inc dword [exc0n]
        pop eax
        pop ds
        add dword [esp + 0Ch], 2
        retf

excdh:
        push ds
        push eax
        mov ax, [cs:sel_data]
        mov ds, ax
        inc dword [excdn]
        mov eax, [esp + 8 + 8]
        mov [gperr], eax
        pop eax
        pop ds
        add dword [esp + 0Ch], 2
        retf

; ============================================================ real-mode pieces
        bits 16
; called with 0301h: calls the callback, marks, returns
rmproc:
        call far [cs:cbaddr]
        mov byte [cs:rmflag], 1
        retf

; reached by the raw switch with DS = ES = SS = our segment
rawrm:
        mov byte [rawflag], 1
        mov ax, [sel_data]
        mov cx, ax
        mov dx, ax
        mov ebx, [saved_esp]
        mov si, [sel_code]
        mov edi, ..@rawpm
        jmp far [rm2pm]

%include "TEST.INC"

logok   db 'dpmi32: ok ', 0
logfail db 'dpmi32: FAIL ', 0
m_title db 'DPMI host test, 32-bit client', 13, 10, '$'
m_noswitch db 'dpmi32: FAIL no DPMI host or the mode switch failed', 0
m_noswitch_s db 'no DPMI host', 13, 10, '$'
m_nosegs db 'dpmi32: FAIL cannot build 32-bit segments', 0
m_done  db 'DPMI test finished', 13, 10, '$'
m_high  db 'written by INT 21h/40h from linear memory above 1 MB', 13, 10
m_high_len equ $ - m_high
fname   db 'C:\INFINITY\DOSTEST\DPMI32.COM', 0
n_switch db 'mode switch to 32-bit protected mode$'
n_version db '0400h version 0.90$'
n_1686  db 'INT 2Fh/1686h in protected mode$'
n_getbase db '0006h segment base$'
n_rawdesc db '0007h/0008h/000Bh descriptor$'
n_setdesc db '000Ch set descriptor, text screen read$'
n_alias db '000Ah code alias$'
n_seg2desc db '0002h segment to descriptor$'
n_free  db '0001h free descriptor$'
n_specific db '000Dh specific descriptor$'
n_linmem db '0501h 1 MB linear memory$'
n_linsel db 'selector over linear memory$'
n_resize db '0503h resize to 2 MB$'
n_meminfo db '0500h memory information$'
n_dosmem db '0100h/0101h DOS memory$'
n_simint db '0300h real-mode INT 21h$'
n_reflect db 'INT 21h reflected to real mode$'
n_callback db '0303h callback from 0301h real-mode call$'
n_pmint db '0205h protected-mode INT 60h$'
n_getvec db 'INT 21h/3508h protected-mode vector$'
n_int8  db 'protected-mode INT 8 handler, 5 ticks, 3 more during a real-mode wait$'
n_vga   db 'planar VGA memory written from protected mode$'
m_crash db 'dpmi32: unhandled exception next, the machine must end', 0
n_excde db '0203h divide error handled$'
n_excgp db '0203h general protection fault handled$'
n_vif   db '0900h-0902h virtual interrupt flag$'
n_popf  db 'PUSHFD/CLI/POPFD lets interrupts back in$'
n_fpu   db '0E00h coprocessor, 0A00h vendor API$'
n_raw   db '0305h/0306h raw mode switch round trip$'
n_write db 'INT 21h/40h from above 1 MB$'
n_read  db 'INT 21h/3Dh/3Fh 12000 bytes to above 1 MB$'
n_linfree db '0502h free linear memory$'

jvec    dw start32, 0
entry   dd 0
rm_seg  dw 0
sel_cs16 dw 0
sel_psp dw 0
sel_inc dw 0
sel_code dw 0
sel_data dw 0
sel_flat dw 0
sel_test dw 0
sel_lin dw 0
lin     dd 0
linh    dd 0
dseg    dw 0
dsel    dw 0
fh      dw 0
got     dd 0
cbaddr  dd 0
cbcount dd 0
rmflag  db 0
rawflag db 0
ticks   dd 0
ticks0  dd 0
rmticks dd 0
bticks  dd 0
crashmode db 0
exc0n   dd 0
excdn   dd 0
gperr   dd 0
old8    dd 0
        dw 0
oldexc  dd 0
        dw 0
savepm  dd 0
        dw 0
pm2rm   dd 0
        dw 0
rm2pm   dd 0
saved_esp dd 0
descbuf times 8 db 0
rmcs    times 52 db 0
cbrmcs  times 52 db 0
meminfo times 48 db 0
; padding so the file is longer than 12000 bytes for the read test
        times 12400 - ($ - $$) db 0A5h
