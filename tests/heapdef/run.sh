#!/bin/sh
# Host tests of runtime/services/heapdef.c (the game's HeapDef, grown): builds with the host compiler and runs them.
set -e
cd "$(dirname "$0")/../.."
out=${TMPDIR:-/tmp}/heapdef_test
gcc -std=gnu11 -Wall -Wextra -Werror -O1 -g -Iruntime/services -Ithird_party/zstd -o "$out" \
    tests/heapdef/test_heapdef.c runtime/services/heapdef.c runtime/services/restbl.c third_party/zstd/zstddeclib.c
"$out"
