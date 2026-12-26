#!/bin/sh
# acpicacheck.sh - are the ACPICA files in src/acpica still byte-identical
# with the release they came from? Milestone 40; see src/acpica/NOTICE.md.
#
#   sh tools/acpicacheck.sh acpica-unix-20261217.tar.gz
#
# Every upstream file here is compared with its original; compat/ and
# glue/, which are this project's, are skipped. Exits non-zero, naming
# the files, if any differs or is missing from the release.

set -e
TAR=${1:?usage: sh tools/acpicacheck.sh acpica-unix-VERSION.tar.gz}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
tar xzf "$TAR" -C "$TMP"
SRC=$(ls -d "$TMP"/acpica-unix-*)/source
HERE=$(cd "$(dirname "$0")/../src/acpica" && pwd)

n=0; bad=0
for f in $(cd "$HERE" && find include components -type f); do
    n=$((n + 1))
    if ! cmp -s "$HERE/$f" "$SRC/$f"; then
        echo "DIFFERS: src/acpica/$f"
        bad=$((bad + 1))
    fi
done
if ! cmp -s "$HERE/LICENSE.BSD-3-Clause" "$(dirname "$SRC")/LICENSE.BSD-3-Clause"; then
    echo "DIFFERS: src/acpica/LICENSE.BSD-3-Clause"
    bad=$((bad + 1))
fi
echo "acpicacheck: $n files compared, $bad differ"
[ "$bad" -eq 0 ]
