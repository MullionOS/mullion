#!/bin/sh
# oplcheck.sh - src/kernel/opl.c measured on the host.
#
#   sh tools/oplcheck.sh
#
# Built 32-bit because types.h is the kernel's. See tools/oplcheck.c.
set -e
cd "$(dirname "$0")/.."
mkdir -p build
cc -m32 -O1 -Wall -Wextra -std=gnu11 -DOPL_HOST -idirafter include -o build/oplcheck \
    tools/oplcheck.c src/kernel/opl.c src/kernel/opl_tab.c -lm
build/oplcheck
