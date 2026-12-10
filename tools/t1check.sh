#!/bin/sh
# t1check.sh - src/kernel/t1.c on the host, against fontTools.
#
#   sh tools/t1check.sh FONT.PFB ...
#
# Every glyph's width and outline compared with what fontTools' own Type 1
# interpreter draws. Needs python3-fonttools. No font is in this tree;
# ATM's own, which Acrobat installs, are what it was written against.
set -e
cd "$(dirname "$0")/.."
mkdir -p build
cc -m32 -O1 -Wall -Wextra -std=gnu11 -idirafter include -o build/t1check \
    tools/t1check.c src/kernel/t1.c
rc=0
for f in "$@"; do
    build/t1check "$f" > build/t1check.txt || { cat build/t1check.txt; rc=1; continue; }
    head -1 build/t1check.txt
    if grep -q "WeightVector" "$f"; then
        echo "$f: a multiple master font - fontTools does not blend, so not compared"
        grep -c "^GLYPH" build/t1check.txt | sed 's/$/ glyphs drawn/'
        grep "FAILED" build/t1check.txt || true
        continue
    fi
    python3 tools/t1check.py build/t1check.txt "$f" || rc=1
done
exit $rc
