#!/bin/sh
#
# mkrelease.sh - a release: one slot's files and the signed manifest the
# updater reads (update.h). Milestone 24.4.
#
#   make release RELEASE=2026.12.2 SIGNKEY=/media/stick/mullion-release.key \
#                [RELEASE_EXPIRES=2027-03-01] [RELEASE_BASE=https://...]
#
#   usage: tools/mkrelease.sh OUTDIR VERSION EXPIRES SIGNKEY BASE KERNEL MODULE...
#
# OUTDIR is then every file to attach to the GitHub release, MANIFEST.TXT
# among them. EXPIRES defaults to ninety days on: a release is expected
# well before then, and a machine that has heard nothing newer by then
# is told so rather than held on this one.
#
# **NOTHING OF MICROSOFT'S IS EVER IN ONE** (decision 9). The Makefile
# leaves the builder's own copies out of RELEASE_MODULES; this refuses
# any of their names again, so that a list edited in one place is still
# caught in the other.

set -e
OUT=${1:?usage: mkrelease.sh OUTDIR VERSION EXPIRES SIGNKEY BASE KERNEL MODULE...}
VERSION=$2 EXPIRES=$3 SIGNKEY=$4 BASE=$5 KERNEL=$6
shift 6
TOOLS=$(cd "$(dirname "$0")" && pwd)

# YYYY.M.N for a release; a test build adds a fourth part, the commits
# since the release it follows (mktestbuild.sh).
echo "$VERSION" | grep -Eq '^20[0-9][0-9]\.[0-9]{1,2}\.[0-9]{1,3}(\.[0-9]{1,5})?$' \
    || { echo "mkrelease: RELEASE=YYYY.M.N, e.g. 2026.12.2" >&2; exit 1; }
# SIGNKEY=later builds every file and signs nothing, and prints the one
# command that signs them: for a key that is mounted on another system's
# drive letter, so that the key is read by the person holding it and by
# nothing that built the files.
[ "$SIGNKEY" = later ] || [ -s "$SIGNKEY" ] \
    || { echo "mkrelease: SIGNKEY names no key file" >&2; exit 1; }
[ -n "$EXPIRES" ] || EXPIRES=$(date -u -d '+90 days' +%Y-%m-%d)

FOREIGN="calc.exe cardfile.exe charmap.exe clipbrd.exe clock.exe commctrl.dll
control.exe ddeml.dll mplayer.exe nddeapi.dll notepad.exe packager.exe
pbrush.dll pbrush.exe pifedit.exe recorder.dll recorder.exe regedit.exe
sol.exe soundrec.exe sysedit.exe terminal.exe winhelp.exe winmine.exe
wintutor.exe winver.exe write.exe"
for m in "$@"; do
    b=$(basename "$m" | tr 'A-Z' 'a-z')
    for f in $FOREIGN; do
        [ "$b" = "$f" ] && { echo "mkrelease: $m is Microsoft's - REFUSED" >&2; exit 1; }
    done
done

rm -rf "$OUT"
sh "$TOOLS/mkslot.sh" "$OUT" "$VERSION" "$KERNEL" "$@"
if [ "$SIGNKEY" = later ]; then
    echo "mkrelease: $OUT holds release $VERSION, unsigned. To sign it:"
    echo "  python3 tools/relsign.py manifest $OUT $VERSION $EXPIRES KEYFILE $BASE"
    exit 0
fi
python3 -I "$TOOLS/relsign.py" manifest "$OUT" "$VERSION" "$EXPIRES" "$SIGNKEY" $BASE
echo "mkrelease: $OUT holds release $VERSION, $(ls "$OUT" | wc -l) files to attach"
