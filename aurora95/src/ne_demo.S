# A small Win16 fixed-segment NE fixture. All offsets refer to this file.
.code16
.section .rodata
.global ne_demo,ne_end
ne_demo:
 .ascii "MZ"
 .word ne_end-ne_demo,1,0,4
 .org 60
 .long header-ne_demo
header:
 .ascii "NE"
 .byte 5,0
 .word entry-header,2
 .long 0
 .word 2,2,0,1024
 .word 0,1,0xfffc,2
 .word 2,2,0
 .word segments-header,resource-header,resident-header,modules-header,names-header
 .long 0
 .word 0,4,0
 .byte 2,0
 .org 128
segments:
 .word 16,code_end-code,0x100,code_end-code
 .word 24,data_end-strings,1,0
resource: .word 4,0
resident: .byte 5
 .ascii "ORBIT"
 .word 0
 .byte 0
modules: .word 0,5
names:
 .byte 4
 .ascii "USER"
 .byte 6
 .ascii "KERNEL"
entry: .word 0
 .org 256
code:
 push $0
 push %ds
 push $(message-strings)
 push %ds
 push $(title-strings)
 push $0
 .byte 0x9a
msgptr: .word 65535,0
 push $0
 .byte 0x9a
exitptr: .word 65535,0
code_end:
 .word 2
 .byte 3,1
 .word msgptr-code,1,1
 .byte 3,1
 .word exitptr-code,2,1
 .org 384
strings:
title: .asciz "Infinity / 16-bit"
message: .asciz "Greetings from segmented code!"
data_end:
ne_end:
