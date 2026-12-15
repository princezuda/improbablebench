#!/bin/sh
set -eu
gcc -DHOST -Isrc -O1 -fno-pie -no-pie -fno-builtin -Wl,-z,noexecstack,-Ttext-segment=0x2000000,--section-start=.userarea=0x400000 tests/ne.c src/lib.c src/ne_demo.S -o build/check-ne
build/check-ne
