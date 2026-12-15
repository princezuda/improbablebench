#!/bin/sh
set -eu
mkdir -p build
testdir=$(mktemp -d build/files.XXXXXX)
trap 'rm -f "$testdir/volume.img" "$testdir/check"; rmdir "$testdir"' EXIT
python3 tools/volume.py "$testdir/volume.img"
gcc -DHOST -fno-pie -no-pie -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -fsanitize=address,undefined -fno-sanitize-recover=all tests/files.c src/persist.c -o "$testdir/check"
"$testdir/check" "$testdir/volume.img"
