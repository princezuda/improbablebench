#!/bin/sh
set -eu
mkdir -p build
gcc -O2 -g -fwrapv -Wall -Wextra -Werror tests/basic.c -o build/basic-test
build/basic-test
