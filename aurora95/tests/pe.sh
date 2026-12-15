#!/bin/sh
set -eu
python3 tests/pe_demo.py
gcc -DHOST -Isrc -no-pie -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all tests/pe.c src/pe.c -o build/pe_test
build/pe_test
if [ "${1:-}" = native ]; then
    gcc -m32 -march=i486 -Os -ffreestanding -fno-pic -fno-stack-protector -nostdlib -static -Wl,--section-start=.testarena=0x400000 -DNATIVE_DEMO -Isrc tests/pe.c src/pe.c -o build/pe_native
    build/pe_native
    echo "Native i386 demo executed through greeting.dll and both host callbacks"
fi
