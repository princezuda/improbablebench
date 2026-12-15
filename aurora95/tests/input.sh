#!/bin/sh
set -eu
gcc -DHOST -Isrc -O2 -Wall -Wextra tests/input.c -o build/check-input
build/check-input
