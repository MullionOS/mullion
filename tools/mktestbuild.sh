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
#
# CHANNEL=dev makes a DEV build instead, December 2026 - `make devbuild`,
# into build/devrel, from the `dev` branch, for `python tools/pubtest.py
# dev`. Same key, same numbering: a dev build is the test build's number
# for the dev branch. With no VERSION given, each refuses to be made from
# the other's branch, so that a test build is always main and a dev build
# always dev.

set -e
CHANNEL=${CHANNEL:-test}
OUT=${OUT:-build/${CHANNEL}rel}
KEY=${1:?usage: mktestbuild.sh KEY VERSION BASE KERNEL MODULE...}
VERSION=$2 BASE=$3
shift 3

[ -s "$KEY" ] || { echo "mktestbuild: no test key at $KEY" >&2; exit 1; }
if [ -z "$VERSION" ]; then
    git diff --quiet HEAD -- || {
        echo "mktestbuild: the tree has uncommitted changes - commit first" >&2
        exit 1; }
    WANT=main; [ "$CHANNEL" = dev ] && WANT=dev
    # The full ref with refs/heads/ taken off: the dev pre-release's tag
    # is also called `dev`, and with a tag and a branch of one name both
    # rev-parse --abbrev-ref and symbolic-ref --short answer "heads/dev".
    BRANCH=$(git symbolic-ref HEAD 2>/dev/null)
    BRANCH=${BRANCH#refs/heads/}
    [ "$BRANCH" = "$WANT" ] || {
        echo "mktestbuild: a $CHANNEL build is made from $WANT, and this is $BRANCH" >&2
        exit 1; }
    # A release is tagged on main's merge commit, which dev does not
    # contain until main is merged back - and until then dev counts from
    # the release BEFORE, so its builds sort below the release and every
    # machine ignores them (2026.12.6.19 after 2026.12.7, December 2026).
    NEWEST=$(git tag --list 'v20*' --sort=-v:refname | head -1)
    if [ -n "$NEWEST" ] && ! git merge-base --is-ancestor "$NEWEST" HEAD; then
        echo "mktestbuild: $NEWEST is not in this branch's history - merge main into it first" >&2
        exit 1
    fi
    VERSION=$(sh "$(dirname "$0")/buildver.sh")
    [ "$(echo "$VERSION" | tr -cd . | wc -c)" -eq 3 ] || {
        echo "mktestbuild: $VERSION is a release or unnumbered, not a $CHANNEL build" >&2
        exit 1; }
fi
EXPIRES=$(date -u -d '+30 days' +%Y-%m-%d)

sh "$(dirname "$0")/mkrelease.sh" "$OUT" "$VERSION" "$EXPIRES" \
    "$KEY" "$BASE" "$@"
echo "mktestbuild: $CHANNEL build $VERSION in $OUT, signed with the test key"
