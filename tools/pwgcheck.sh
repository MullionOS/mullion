#!/bin/sh
# pwgcheck.sh - src/kernel/pwg.c on the host, decoded by CUPS.
#
#   sh tools/pwgcheck.sh
#
# Built 32-bit because types.h is the kernel's. Needs libcups2, which
# carries CUPS's raster reader. See tools/pwgcheck.c.
set -e
cd "$(dirname "$0")/.."
mkdir -p build/pwgcheck
cc -m32 -O1 -Wall -Wextra -std=gnu11 -idirafter include -o build/pwgcheck/pwgcheck \
    tools/pwgcheck.c src/kernel/pwg.c
build/pwgcheck/pwgcheck build/pwgcheck
for f in build/pwgcheck/*.pwg; do
    python3 -I tools/pwgdecode.py "$f" "${f%.pwg}.pgm"
done
echo "pwgcheck: all pages identical"
