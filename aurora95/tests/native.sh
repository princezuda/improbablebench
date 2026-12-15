#!/bin/sh
set -eu
gcc -DHOST -g -O1 -fno-builtin -ffunction-sections -fdata-sections -fno-pie -no-pie -Isrc -c tests/native.c -o build/check-native.o
gcc -DHOST -g -O1 -fno-pie -no-pie -fno-builtin -Wl,--gc-sections,-Ttext-segment=0x2000000,--section-start=.userarea=0x400000,--section-start=.dosarea=0x90000 -Isrc build/check-native.o src/lib.c -o build/check-native
build/check-native
