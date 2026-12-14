#!/bin/sh
# rt21check.sh - src/kernel/rt21.c on the host against ffmpeg's decoding;
# see tools/rt21check.c. Needs ffmpeg, somebody's own Indeo 2.1 films and
# their own IR21_R.DLL - none is in the tree.
#
#   IR21=path/IR21_R.DLL sh tools/rt21check.sh FILM.AVI ...
#
# Each film is checked twice: rounding as ffmpeg does, where every frame
# must match, and as the driver does, where the key frames must.
set -e
[ -n "$IR21" ] || { echo "set IR21 to an IR21_R.DLL"; exit 2; }
cc -m32 -O2 -Wall -Wextra -idirafter include -o build/rt21check \
    tools/rt21check.c src/kernel/avi.c src/kernel/rt21.c
bad=0
for f in "$@"; do
    ffmpeg -v error -i "$f" -map 0:v -f rawvideo -pix_fmt yuv410p -y build/rt21check.yuv
    build/rt21check "$f" build/rt21check.yuv "$IR21" --floor || bad=1
    build/rt21check "$f" build/rt21check.yuv "$IR21" || bad=1
done
rm -f build/rt21check.yuv
exit $bad
