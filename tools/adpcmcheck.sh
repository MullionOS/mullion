#!/bin/sh
# adpcmcheck.sh - riff.c's Microsoft ADPCM decoder on the host; see
# tools/adpcmcheck.c for what it measures and why.
#
#   sh tools/adpcmcheck.sh FILE.WAV ...
set -e
cc -m32 -O2 -Wall -Iinclude -o build/adpcmcheck tools/adpcmcheck.c src/kernel/riff.c
build/adpcmcheck "$@"
