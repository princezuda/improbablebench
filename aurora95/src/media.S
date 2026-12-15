.section .rodata
.global demo_start,demo_end,dll_start,dll_end,com_start,com_end
demo_start: .incbin "build/demo.exe"
demo_end:
dll_start: .incbin "build/greeting.dll"
dll_end:
.code16
com_start:
 mov $9,%ah
 mov $(com_string-com_start+256),%dx
 int $0x21
 mov $0x4c00,%ax
 int $0x21
com_string: .ascii "Greetings from a 16-bit COM program!\r\n$"
com_end:
