#!/bin/sh
# x86bench.sh - nanoseconds a guest instruction in src/kernel/x86.c, on the
# host at -O2 - 32-bit, as tools/x86check.sh builds, because the
# project's types.h and a 64-bit host's disagree. See tools/x86bench.c.
#
#   sh tools/x86bench.sh [ROUNDS]
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
cc -m32 -O2 -Wall -Wextra -Wno-unused-parameter -std=gnu11 -DX86_HOST \
    -idirafter include -o build/x86bench tools/x86bench.c src/kernel/x86.c || exit 1
./build/x86bench "$@"
