#!/bin/sh
# avicheck.sh - avi.c and the video codecs on the host against ffmpeg;
# see tools/avicheck.c. Needs ffmpeg, and somebody's own AVI files -
# none is in the tree.
#
#   sh tools/avicheck.sh FILE.AVI ...
set -e
cc -m32 -O2 -Wall -Iinclude -o build/avicheck tools/avicheck.c \
    src/kernel/avi.c src/kernel/cvid.c src/kernel/vdec.c \
    src/kernel/iv3.c src/kernel/iv3tab_gen.c src/kernel/rt21.c
bad=0
for f in "$@"; do
    ffmpeg -v error -i "$f" -f rawvideo -pix_fmt rgb24 -y build/avicheck.rgb
    build/avicheck "$f" build/avicheck.rgb || bad=1
done
rm -f build/avicheck.rgb
exit $bad
