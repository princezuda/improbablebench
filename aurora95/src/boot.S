.code16
.section .text
.global _start
_start:
 jmp $0,$real
real:
 cli
 xor %ax,%ax
 mov %ax,%ds
 mov %ax,%es
 mov %ax,%ss
 mov $0x7c00,%sp
 sti
 cld
 mov %dl,drive
 mov $msg,%si
 call print
 movw $0x1000,seg
 movw $SECTORS,remain
next:
 movb $4,retries
again:
 sti
 mov drive,%dl
 .ifndef CD
 cmp $0x80,%dl
 jb chs
 .endif
 movw $1,dap+2
 mov $dap,%si
 mov $0x42,%ah
 int $0x13
 jmp result
chs:
 mov lba,%ax
 xor %dx,%dx
 mov $18,%bx
 div %bx
 mov %dl,%cl
 inc %cl
 mov %al,%dh
 and $1,%dh
 shr %ax
 mov %al,%ch
 mov drive,%dl
 mov seg,%es
 xor %bx,%bx
 mov $0x0201,%ax
 int $0x13
result:
 jnc good
 mov drive,%dl
 xor %ax,%ax
 int $0x13
 decb retries
 jnz again
 mov $error,%si
 call print
halt:
 cli
 hlt
 jmp halt
good:
 .ifdef CD
 addw $128,seg
 .else
 addw $32,seg
 .endif
 incw lba
 decw remain
 jnz next
 xor %ax,%ax
 mov %ax,%es
 mov drive,%dl
 ljmp $0x1000,$0
print:
 lodsb
 test %al,%al
 jz done
 mov $0xe,%ah
 mov $7,%bx
 int $0x10
 jmp print
done: ret
drive: .byte 0
retries: .byte 0
remain: .word 0
.balign 4
dap: .word 16,1,0
seg: .word 0
lba:
 .ifdef CD
 .quad 24
 .else
 .quad 1
 .endif
msg: .asciz "Infinity 95  /  Loading...\r\n"
error: .asciz "Disk read failed"
.org 510
.word 0xaa55
