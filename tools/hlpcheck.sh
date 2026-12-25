#!/bin/sh
# hlpcheck.sh - src/kernel/hlp.c against tools/hlpscan.py, file by file.
#
#   sh tools/hlpcheck.sh DIR [FILE.HLP ...]
#
# Builds tools/hlptest.c on the host with the kernel's own reader, prints
# every topic of every file both ways and compares them, then asks the
# reader's indexes whether every jump and keyword names a topic. One line
# per file; a file whose text differs says where.
set -e
cd "$(dirname "$0")/.."
mkdir -p build
cc -O1 -Wall -Wextra -DHLP_HOST -Iinclude -o build/hlptest \
    tools/hlptest.c src/kernel/hlp.c
dir=$1; shift
files="$*"
[ -n "$files" ] || files=$(ls "$dir"/*.HLP "$dir"/*.hlp 2>/dev/null || true)
same=0; diff=0
for f in $files; do
    # Latin-1 out, so that a byte above 0x7F is the same byte both ways.
    PYTHONIOENCODING=latin-1 python3 tools/hlpscan.py --text "$f" \
        > build/hlp_py.txt
    build/hlptest --text "$f" > build/hlp_c.txt
    if cmp -s build/hlp_py.txt build/hlp_c.txt; then
        same=$((same + 1))
    else
        diff=$((diff + 1))
        echo "TEXT DIFFERS: $f"
        diff build/hlp_py.txt build/hlp_c.txt | head -6
    fi
done
echo "text: $same identical, $diff different"
# And every picture, both ways: its header, a hash of its colours and of
# its unpacked bits, and its hotspots.
same=0; diff=0
for f in $files; do
    PYTHONIOENCODING=latin-1 python3 tools/hlpscan.py --pictures "$f" \
        > build/hlp_py.txt
    build/hlptest --pictures "$f" > build/hlp_c.txt
    if cmp -s build/hlp_py.txt build/hlp_c.txt; then
        same=$((same + 1))
    else
        diff=$((diff + 1))
        echo "PICTURES DIFFER: $f"
        diff build/hlp_py.txt build/hlp_c.txt | head -6
    fi
done
echo "pictures: $same identical, $diff different"
# And every table row: its columns, and each cell's column, format and
# text.
same=0; diff=0
for f in $files; do
    PYTHONIOENCODING=latin-1 python3 tools/hlpscan.py --tables "$f" \
        > build/hlp_py.txt
    build/hlptest --tables "$f" > build/hlp_c.txt
    if cmp -s build/hlp_py.txt build/hlp_c.txt; then
        same=$((same + 1))
    else
        diff=$((diff + 1))
        echo "TABLES DIFFER: $f"
        diff build/hlp_py.txt build/hlp_c.txt | head -6
    fi
done
echo "tables: $same identical, $diff different"
build/hlptest --check $files
