#!/bin/sh
set -eu
mkdir -p build
if ! test -s build/demo.exe || ! test -s build/greeting.dll; then
  python3 tests/pe_demo.py
fi
gcc -DHOST -g -O1 -fno-builtin -Wall -Wextra -Wno-unused-parameter \
  -Wl,-z,noexecstack ${DESKTOP_TEST_FLAGS:-} tests/desktop.c src/lib.c \
  src/gfx.c src/font.c src/apps.c src/dib.c src/files.c src/basic.c \
  src/dos.c src/media.S src/ne_demo.S -o build/desktop-test
build/desktop-test
