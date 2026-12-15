#!/bin/sh
# Builds the headless harness with the host compiler.
#   host_linux/build.sh [output]
cd "$(dirname "$0")/.." || exit 1
OUT=${1:-host_linux/qbhost}
exec gcc -O2 -g -Wall -Wno-unused-function -Wno-sign-compare -Wno-unused-variable \
    -Wno-unused-but-set-variable -fno-builtin -fno-strict-aliasing \
    -o "$OUT" host_linux/qbhost.c core/*.c
