.section .start,"ax"
.code16
.global _start
_start:
 cli
 xor %ax,%ax
 mov %ax,%ss
 mov $0x7c00,%sp
 mov %ax,%ds
 mov %ax,%es
 cld
 sti
 mov %dl,0x5000
 # Require a usable contiguous low RAM region from 1 MiB to 64 MiB.
 xor %ebx,%ebx
 mov $128,%bp
memcheck:
 mov $0x5100,%di
 movl $1,20(%di)
 mov $24,%ecx
 mov $0xe820,%eax
 mov $0x534d4150,%edx
 int $0x15
 jc nomem
 cmp $0x534d4150,%eax
 jne nomem
 cmp $24,%ecx
 jb 1f
 testb $1,0x5114
 jz skip
1: cmpl $1,0x5110
 jne skip
 cmpl $0,0x5104
 jne skip
 mov 0x5100,%eax
 cmp $0x100000,%eax
 ja skip
 add 0x5108,%eax
 jc memok
 cmp $0x4000000,%eax
 jae memok
skip:
 test %ebx,%ebx
 jz nomem
 dec %bp
 jnz memcheck
nomem:
 mov $memmsg-_start,%si
 jmp failed
memok:
 mov $0x2401,%ax
 int $0x15
 in $0x92,%al
 and $0xfe,%al
 or $2,%al
 out %al,$0x92
 xor %ax,%ax
 mov %ax,%es
 mov %ax,%ds
 # verify A20 with two addresses 1MiB apart
 mov $0xffff,%ax
 mov %ax,%es
 movb $0,0x5500
 movb $1,%es:0x5510
 cmpb $0,0x5500
 je a20
 mov $a20msg-_start,%si
 jmp failed
a20:
 xor %ax,%ax
 mov %ax,%es
 mov $0x5200,%di
 movl $0x32454256,(%di)
 mov $0x4f00,%ax
 int $0x10
 cmp $0x4f,%ax
 jne novideo
 movw $800,0x5002
 movw $600,0x5004
modes:
 mov 0x520e,%si
 movw $512,0x5006
scan:
 mov 0x5210,%fs
 mov %fs:(%si),%cx
 add $2,%si
 cmp $0xffff,%cx
 je smaller
 decw 0x5006
 jz smaller
 push %si
 push %cx
 mov $0x5400,%di
 mov $0x4f01,%ax
 int $0x10
 pop %cx
 pop %si
 cmp $0x4f,%ax
 jne scan
 mov 0x5400,%ax
 and $0x91,%ax
 cmp $0x91,%ax
 jne scan
 mov 0x5412,%ax
 cmp 0x5002,%ax
 jne scan
 mov 0x5414,%ax
 cmp 0x5004,%ax
 jne scan
 cmpb $6,0x541b
 jne scan
 mov 0x5419,%al
 cmp $32,%al
 je setmode
 cmp $16,%al
 jne scan
setmode:
 cmpl $0x4000000,0x5428
 jb scan
 movzbw 0x5419,%ax
 shr $3,%ax
 imulw 0x5412,%ax
 cmp %ax,0x5410
 jb scan
 cmpw $0x300,0x5204
 jb 1f
 cmpw $0,0x5432
 je 1f
 cmp %ax,0x5432
 jb scan
1: mov %cx,%bx
 or $0x4000,%bx
 mov $0x4f02,%ax
 push %si
 int $0x10
 pop %si
 cmp $0x4f,%ax
 je enter
 jmp scan
smaller:
 cmpw $640,0x5002
 je novideo
 movw $640,0x5002
 movw $480,0x5004
 jmp modes
novideo:
 mov $vmsg-_start,%si
failed:
 mov %cs,%ax
 mov %ax,%ds
1: lodsb
 test %al,%al
 jz 2f
 mov $0xe,%ah
 mov $7,%bx
 int $0x10
 jmp 1b
2: cli
 hlt
 jmp 2b
memmsg: .asciz "Need E820 and 64 MiB contiguous RAM"
a20msg: .asciz "A20 failed"
vmsg: .asciz "Need linear VBE 640x480 or 800x600, 16/32 bit"
enter:
 cli
 cld
 lgdt %cs:(gdtr-_start)
 mov %cr0,%eax
 or $1,%eax
 mov %eax,%cr0
 ljmpl $8,$pm
.balign 8
.global gdt
gdt:
 .quad 0,0x00cf9a000000ffff,0x00cf92000000ffff
 .quad 0x00cffa000000ffff,0x00cff2000000ffff,0
 .space 33*8
gdtr: .word .-gdt-1
 .long gdt
.code32
pm:
 mov $16,%ax
 mov %ax,%ds
 mov %ax,%ss
 mov %ax,%es
 mov %ax,%fs
 mov %ax,%gs
 mov $0x3fff000,%esp
 xor %ebp,%ebp
 xor %eax,%eax
 mov $__bss_start,%edi
 mov $__bss_end,%ecx
 sub %edi,%ecx
 rep stosb
 call kernel
3: cli
 hlt
 jmp 3b
