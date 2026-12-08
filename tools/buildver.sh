#!/bin/sh
#
# buildver.sh - the number a build of this tree carries, December 2026.
#
# The last release tag, and the commits since it: 2026.12.2.7 is the
# seventh commit after release 2026.12.2, on whichever branch is checked
# out. At the tag itself it is the release's own number. So every build
# made from this repository sorts against releases, test builds (from
# main) and dev builds (from dev) alike, and the updater can say which
# is newer - which an unnumbered "dev" could not, so a machine installed
# from one never updated. "dev" is still the answer where git or a tag
# is not to be had.

TAG=$(git describe --tags --abbrev=0 --match 'v20*' 2>/dev/null) \
    || { echo dev; exit 0; }
N=$(git rev-list --count "$TAG..HEAD" 2>/dev/null) || { echo dev; exit 0; }
if [ "$N" -gt 0 ]; then echo "${TAG#v}.$N"; else echo "${TAG#v}"; fi
