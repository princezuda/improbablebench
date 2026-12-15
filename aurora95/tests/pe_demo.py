"""Build two original, tiny 32-bit PE fixtures with no linker or runtime."""
from pathlib import Path
from struct import pack

def dword(n):
    return pack("<I", n)

def make(dll):
    base = 0x10000000 if dll else 0x400000
    size = 0x4000 if dll else 0x3000
    image = bytearray(2048 if dll else 1536)

    def put(off, data):
        assert off + len(data) <= len(image)
        image[off:off+len(data)] = data

    put(0, b'MZ')
    put(60, dword(64))
    put(64, b'PE\0\0'+pack('<HHIIIHH', 332, 3 if dll else 2, 0, 0, 0, 224,
                             0x2102 if dll else 0x103))
    opt = 88
    put(opt, pack('<HBB9I6H4I2H6I', 0x10b, 1, 0, 512, 1024 if dll else 512, 0,
                  0 if dll else 4096, 4096, 8192, base, 4096, 512,
                  4, 0, 1, 0, 4, 0, 0, size, 512, 0, 2, 0,
                  65536, 4096, 65536, 4096, 0, 16))

    def directory(index, rva, length):
        put(opt+96+index*8, pack('<II',rva,length))

    def section(i, name, flags):
        put(opt+224+40*i, pack('<8sIIIIIIHHI', name, 512, 4096*(i+1), 512,
                               512*(i+1), 0, 0, 0, 0, flags))

    section(0,b'.text',0x60000020)
    section(1,b'.idata',0xc0000040)
    imports = [(b'USER32.dll',b'MessageBoxA')] if dll else [
        (b'KERNEL32.dll',b'ExitProcess'),(b'greeting.dll',b'Greet')]
    directory(1, 0x2000, 20*(len(imports)+1))
    directory(12,0x2080,8+16*(len(imports)-1))
    for i,(library,symbol) in enumerate(imports):
        put(1024+20*i,pack('<IIIII',0x2040+16*i,0,0,0x20a0+16*i,0x2080+16*i))
        put(0x440+16*i,dword(0x20c0+32*i))
        put(0x480+16*i,dword(0x20c0+32*i))
        put(0x4a0+16*i,library+b'\0')
        put(0x4c0+32*i,b'\0\0'+symbol+b'\0')
    if dll:
        # MessageBoxA(NULL, message, title, 0), return zero
        put(512,b'\x6a\x00\x68'+dword(base+0x1080)+b'\x68'+dword(base+0x10a0)+
            b'\x6a\x00\xff\x15'+dword(base+0x2080)+b'\x31\xc0\xc3')
        put(0x280,b'Infinity 95\0')
        put(0x2a0,b'Hello from greeting.dll!\0')
        directory(0,0x2100,0x80)
        put(0x500,pack('<10I',0,0,0,0x2140,1,1,1,0x2130,0x2134,0x2138))
        put(0x530,dword(4096)+dword(0x2150)+b'\x00\x00')
        put(0x540,b'greeting.dll\0')
        put(0x550,b'Greet\0')
        section(2,b'.reloc',0x42000040)
        directory(5,0x3000,16)
        put(0x600,pack('<IIHHHH',4096,16,0x3003,0x3008,0x3010,0))
    else:
        # ExitProcess(Greet())
        put(512,b'\xff\x15'+dword(base+0x2090)+b'\x50\xff\x15'+dword(base+0x2080))
    return image

if __name__ == '__main__':
    out=Path('build')
    out.mkdir(exist_ok=True)
    (out/'demo.exe').write_bytes(make(False))
    (out/'greeting.dll').write_bytes(make(True))
