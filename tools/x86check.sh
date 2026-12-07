#!/bin/sh
# x86check.sh - src/kernel/x86.c against the physical processor.
#
#   sh tools/x86check.sh
#
# Built 32-bit, because 64-bit mode removed DAA, AAA and their relatives
# and the comparison needs the processor to run them. Needs gcc-multilib,
# which CLAUDE.md already lists for the kernel. See tools/x86check.c.
set -e
cd "$(dirname "$0")/.."
mkdir -p build
cc -m32 -O1 -Wall -Wextra -std=gnu11 -DX86_HOST -idirafter include -o build/x86check \
    tools/x86check.c src/kernel/x86.c
build/x86check
