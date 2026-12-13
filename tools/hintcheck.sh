#!/bin/sh
# hintcheck.sh - src/kernel/ttfhint.c on the host, against FreeType.
#
#   sh tools/hintcheck.sh [FONT.TTF ...]
#
# Every glyph hinted at the sizes below by ttfhint.c and by FreeType's
# version 35 interpreter, called as a library, and compared point by
# point. Needs libfreetype6 and python3-fonttools; with no fonts named,
# the twelve Liberation faces in fonts/.
set -e
cd "$(dirname "$0")/.."
mkdir -p build
cc -m32 -O1 -Wall -Wextra -std=gnu11 -idirafter include -o build/hintcheck \
    tools/hintcheck.c src/kernel/ttf.c src/kernel/ttfhint.c
SIZES=${SIZES:-"9 10 11 12 13 14 16 18 20 24"}
[ $# -gt 0 ] || set -- fonts/Liberation*.ttf
rc=0
for f in "$@"; do
    echo "== $f"
    build/hintcheck "$f" $SIZES > build/hintcheck.txt 2> build/hintcheck.err || { cat build/hintcheck.err; rc=1; continue; }
    head -5 build/hintcheck.err
    python3 tools/hintcheck.py build/hintcheck.txt "$f" || rc=1
done
exit $rc
