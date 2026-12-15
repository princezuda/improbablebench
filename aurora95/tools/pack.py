"""Build raw BIOS images and a no-emulation El Torito CD, without a bootloader dependency."""
from pathlib import Path
from struct import pack, unpack
out = Path('build')
boot = (out/'boot.bin').read_bytes()
cd = (out/'cdboot.bin').read_bytes()
kernel = (out/'kernel.bin').read_bytes()
assert len(boot)==len(cd)==512 and boot[-2:]==cd[-2:]==b'\x55\xaa'
assert 0<len(kernel)<=0x70000
(out/'infinity.img').write_bytes((boot+kernel).ljust(1440*1024,b'\0'))
disk = bytearray(boot)
disk[446:462]=pack('<B3sB3sII',128,b'\0\2\0',0xda,b'\xfe\xff\xff',1,32767)
(out/'infinity-usb.img').write_bytes((disk+kernel).ljust(16*1024**2,b'\0'))

B=2048
blocks=512
iso=bytearray(B*blocks)
def at(sector,offset,data):
    a=B*sector+offset
    iso[a:a+len(data)]=data
def dual(n,size=4):
    return n.to_bytes(size,'little')+n.to_bytes(size,'big')
def record(name,sector,length,flags=0):
    n=len(name)
    rec=bytearray(33+n+(n%2==0))
    rec[0]=len(rec)
    rec[2:10]=dual(sector)
    rec[10:18]=dual(length)
    rec[18:25]=bytes([126,12,14,0,0,0,0])
    rec[25]=flags
    rec[28:32]=dual(1,2)
    rec[32]=n
    rec[33:33+n]=name
    return rec
root=record(b'\0',21,B,2)
at(16,0,b'\1CD001\1\0'+b'INFINITY'.ljust(32)+b'INFINITY_95'.ljust(32))
at(16,80,dual(blocks))
at(16,120,dual(1,2)*2+dual(B,2)+dual(10))
at(16,140,pack('<I',19))
at(16,148,pack('>I',20))
at(16,156,root)
at(16,190,b' '*623)
at(16,813,(b'2026121400000000\0')*2+(b'0'*16+b'\0')*2+b'\1')
at(17,0,b'\0CD001\1'+b'EL TORITO SPECIFICATION'.ljust(32,b'\0'))
at(17,71,pack('<I',22))
at(18,0,b'\xffCD001\1')
for sector,end in [(19,'<'),(20,'>')]:
    at(sector,0,pack(end+'BBIHBB',1,0,21,1,0,0))
check=bytearray(b'\1\0\0\0'+b'INFINITY 95'.ljust(24)+b'\0\0\x55\xaa')
check[28:30]=pack('<H',-sum(unpack('<16H',check))&65535)
at(22,0,check)
at(22,32,pack('<BBHBBHI',0x88,0,0,0,0,4,23))
at(23,0,cd)
at(24,0,kernel)
items={b'BOOT.CAT;1':(22,B),b'BOOT.BIN;1':(23,B),b'KERNEL.BIN;1':(24,len(kernel))}
for sector,name,data in [(256,b'README.TXT;1',b'Infinity 95 CD-ROM import test.\r\n'),
                         (257,b'HELLO.BAS;1',b'PRINT "Hello from the Infinity CD!"\r\nBEEP\r\n'),
                         (258,b'DEMO.EXE;1',(out/'demo.exe').read_bytes()),
                         (259,b'GREETING.DLL;1',(out/'greeting.dll').read_bytes())]:
    assert len(data)<=B
    at(sector,0,data)
    items[name]=(sector,len(data))
at(21,0,root+record(b'\1',21,B,2)+b''.join(record(k,*v) for k,v in sorted(items.items())))
(out/'infinity.iso').write_bytes(iso)
