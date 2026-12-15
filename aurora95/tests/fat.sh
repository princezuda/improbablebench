#!/bin/sh
set -eu
bin=$(mktemp tests/fat.XXXXXX)
trap 'rm -f "$bin"' EXIT
${CC:-gcc} -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -DHOST -DFAT_TEST \
    -fno-builtin -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Dmemcpy=inf_memcpy -Dmemset=inf_memset -Dmemcmp=inf_memcmp \
    -Dmemmove=inf_memmove -Dstrlen=inf_strlen -Dstrcmp=inf_strcmp \
    -O1 -no-pie -fsanitize=address,undefined -fno-sanitize-recover=all \
    tests/fat.c src/files.c src/lib.c -o "$bin"
"$bin"
