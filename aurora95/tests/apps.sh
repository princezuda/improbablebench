#!/bin/sh
set -eu
mkdir -p build
gcc -DHOST -g -O1 -ffunction-sections -fdata-sections -fno-builtin \
    -Wall -Wextra -Wno-unused-parameter -Wl,--gc-sections \
    ${APP_TEST_FLAGS:-} tests/apps.c src/lib.c src/files.c src/gfx.c src/font.c -o build/apps-test
build/apps-test
