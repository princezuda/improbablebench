#!/bin/sh
set -eu
mkdir -p build
gcc -DHOST -Isrc -ffunction-sections -fdata-sections -Wl,--gc-sections -no-pie -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all tests/dos.c src/files.c -o build/dos_test
build/dos_test
