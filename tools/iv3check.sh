#!/bin/sh
# iv3check.sh - src/kernel/iv3.c on the host against ffmpeg's decoding;
# see tools/iv3check.c. Needs ffmpeg and somebody's own Indeo 3 films -
# none is in the tree - and the generated tables, `make iv3tab`.
#
#   sh tools/iv3check.sh FILM.AVI ...
#   IR32=path/IR32.DLL sh tools/iv3check.sh FILM.AVI ...
#
# With IR32 the driver's own tables are taken from the DLL, as the kernel
# takes them from a machine's own copy; without it, the rules alone.
set -e
cc -m32 -O2 -Wall -Wextra -idirafter include -o build/iv3check \
    tools/iv3check.c src/kernel/avi.c src/kernel/iv3.c \
    src/kernel/iv3tab_gen.c
bad=0
for f in "$@"; do
    ffmpeg -v error -i "$f" -f rawvideo -pix_fmt yuv410p -y build/iv3check.yuv
    build/iv3check "$f" build/iv3check.yuv ${IR32:+"$IR32"} || bad=1
done
rm -f build/iv3check.yuv
exit $bad
