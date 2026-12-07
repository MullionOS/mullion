#!/bin/sh
#
# mktestbuild.sh - a test build, milestone 24.6: one slot's files and a
# manifest signed with the TEST key, into build/testrel.
#
#   make testbuild [TESTKEY=~/.mullion/test.key] [TESTVERSION=...]
#
#   usage: tools/mktestbuild.sh KEY VERSION BASE KERNEL MODULE...
#
# The version is worked out when it is not given: the last release tag
# and how many commits have come since, so the seventh commit after
# v2026.12.1 is 2026.12.1.7 - after that release and before the next,
# which is the order update.c compares in. It refuses a tree with changes
# that are not committed, because two different builds would otherwise
# carry one number, and it refuses a commit that IS a release.
#
# A test build expires in thirty days: a test machine that has heard
# nothing newer by then is told so rather than held on it. tools/pubtest.py
# puts it on the `test` pre-release, which is the builder's action.

set -e
KEY=${1:?usage: mktestbuild.sh KEY VERSION BASE KERNEL MODULE...}
VERSION=$2 BASE=$3
shift 3

[ -s "$KEY" ] || { echo "mktestbuild: no test key at $KEY" >&2; exit 1; }
if [ -z "$VERSION" ]; then
    git diff --quiet HEAD -- || {
        echo "mktestbuild: the tree has uncommitted changes - commit first" >&2
        exit 1; }
    TAG=$(git describe --tags --abbrev=0 --match 'v20*') || {
        echo "mktestbuild: no release tag to number after" >&2; exit 1; }
    N=$(git rev-list --count "$TAG..HEAD")
    [ "$N" -gt 0 ] || {
        echo "mktestbuild: HEAD is release ${TAG#v} itself, not a test build" >&2
        exit 1; }
    VERSION=${TAG#v}.$N
fi
EXPIRES=$(date -u -d '+30 days' +%Y-%m-%d)

sh "$(dirname "$0")/mkrelease.sh" build/testrel "$VERSION" "$EXPIRES" \
    "$KEY" "$BASE" "$@"
echo "mktestbuild: test build $VERSION, signed with the test key"
