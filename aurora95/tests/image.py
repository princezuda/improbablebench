from pathlib import Path
from struct import unpack_from
from subprocess import check_output
b=Path('build')
k=(b/'kernel.bin').read_bytes()
raw=(b/'infinity.img').read_bytes()
usb=(b/'infinity-usb.img').read_bytes()
iso=(b/'infinity.iso').read_bytes()
assert len(raw)==1474560 and len(usb)==16777216
assert usb[446]==128 and unpack_from('<II',usb,454)==(1,32767)
assert len(iso)%2048==0
read=lambda lba:iso[lba*2048:][:2048]
assert read(16)[:7]==b'\1CD001\1'
assert read(17)[7:30]==b'EL TORITO SPECIFICATION'
catalog=read(unpack_from('<I',read(17),71)[0])
assert sum(unpack_from('<16H',catalog))%65536==0
assert catalog[32:34]==b'\x88\0' and unpack_from('<H',catalog,38)[0]==4
cd=read(unpack_from('<I',catalog,40)[0])
for medium,loader,bs,lba in [(usb,usb,512,1),(raw,raw,512,1),(iso,cd,2048,24)]:
    assert loader[:1]==b'\xea' and loader[510:512]==b'\x55\xaa'
    assert medium[bs*lba:bs*lba+len(k)]==k
    assert (b'\x10\0\1\0\0\0\0\0'+lba.to_bytes(8,'little')) in loader[:446]
    n=(len(k)+bs-1)//bs
    assert n.to_bytes(2,'little')+b'\xc6\x06' in loader[:446]
    assert bs*n<=0x70000
symbols={s[2]:int(s[0],16) for ln in check_output(['nm',b/'kernel.elf'],text=True).splitlines() if len(s:=ln.split())==3}
assert symbols['_start']==65536 and symbols['__bss_start']==0x1000000 and symbols['__bss_end']<0x3e00000
assert b'\x66\xea'+symbols['pm'].to_bytes(4,'little')+b'\x08\0' in k[:1024]
assert unpack_from('<HI',k,symbols['gdtr']-65536)==(311,symbols['gdt'])
assert not check_output(['nm','-u',b/'kernel.elf'])
for key in ['demo.exe','greeting.dll']:
    assert (b/key).read_bytes() in k
print('BIOS signatures, payloads, disk ranges, El Torito, GDT, PE assets and ELF link verified')
