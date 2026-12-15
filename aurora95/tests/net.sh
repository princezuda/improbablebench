#!/bin/sh
set -eu
bin=$(mktemp tests/net.XXXXXX)
trap 'rm -f "$bin"' EXIT
${CC:-gcc} -std=c11 -Wall -Wextra -Werror -DHOST -DNET_TEST -fno-builtin \
    -Dmemcpy=inf_memcpy -Dmemset=inf_memset -Dmemcmp=inf_memcmp \
    -Dmemmove=inf_memmove -Dstrlen=inf_strlen -Dstrcmp=inf_strcmp \
    -O1 -no-pie -fsanitize=address,undefined -fno-sanitize-recover=all \
    tests/net.c src/lib.c -o "$bin"
"$bin"
