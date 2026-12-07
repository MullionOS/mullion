#!/usr/bin/env python3
"""pubtest.py - a test build onto GitHub's `test` pre-release, 24.6.

    python tools/pubtest.py [DIR]

DIR is what `make testbuild` made, build/testrel unless it is given. This
PUBLISHES - it is the builder's action, run by them or with their go-ahead
- through the GitHub CLI (`gh`), signed in as somebody who may write to
MullionOS/mullion.

The `test` release is made the first time, marked as a pre-release, so
that GitHub's "latest" - the Release channel's address - never names it.
Its tag is fixed; each test build REPLACES its files:

  1  every file but MANIFEST.TXT, each replacing the asset of its name
  2  MANIFEST.TXT, last - a machine that reads the new manifest finds
     every file it names already there, and one that read the old
     manifest a moment before finds a file that is not what it listed,
     refuses it, and asks again in an hour
  3  any asset the new build does not list, removed
  4  the release's description, saying which build it holds

Nothing secret passes through here: the manifest was signed already.
"""
import json
import os
import shutil
import subprocess
import sys

REPO = 'MullionOS/mullion'
TAG = 'test'
NOTES = (
    'Builds between releases, for machines whose Control Panel → Updates '
    'is set to **Releases and test builds**. They are signed with the test '
    'key (`keys/test.pub`), which a machine set to Releases only never '
    'believes.\n\nThis release is replaced by every test build. Download a '
    'full release instead unless you are testing.\n\n')


def gh(*args, capture=False):
    exe = shutil.which('gh') or r'C:\Program Files\GitHub CLI\gh.exe'
    r = subprocess.run([exe] + list(args), capture_output=capture, text=True)
    if r.returncode != 0:
        if capture:
            sys.stderr.write(r.stderr)
        sys.exit('pubtest: gh %s failed' % ' '.join(args[:2]))
    return r.stdout if capture else None


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else os.path.join('build', 'testrel')
    man = os.path.join(d, 'MANIFEST.TXT')
    if not os.path.isfile(man):
        sys.exit('pubtest: no %s - run make testbuild first' % man)
    text = open(man, encoding='ascii').read()
    version = next((l.split()[1] for l in text.splitlines()
                    if l.startswith('version ')), '')
    if version.count('.') != 3:
        sys.exit('pubtest: %s is %s, which is not a test build number'
                 % (man, version or 'unnumbered'))
    listed = [l.split()[1] for l in text.splitlines() if l.startswith('file ')]
    missing = [n for n in listed if not os.path.isfile(os.path.join(d, n))]
    if missing:
        sys.exit('pubtest: the manifest lists files %s is missing: %s'
                 % (d, ', '.join(missing)))

    have = subprocess.run([shutil.which('gh') or 'gh', 'release', 'view', TAG,
                           '-R', REPO, '--json', 'assets,isPrerelease'],
                          capture_output=True, text=True)
    if have.returncode != 0:
        print('pubtest: making the %s pre-release' % TAG)
        gh('release', 'create', TAG, '-R', REPO, '--prerelease',
           '--title', 'Test builds', '--notes', NOTES + 'Empty so far.',
           '--target', 'main')
        assets = []
    else:
        info = json.loads(have.stdout)
        if not info.get('isPrerelease'):
            sys.exit('pubtest: the %s release is not a pre-release - refusing '
                     'to put a test build where the Release channel looks'
                     % TAG)
        assets = [a['name'] for a in info.get('assets', [])]

    files = [os.path.join(d, n) for n in listed]
    print('pubtest: %s, %d files, then the manifest' % (version, len(files)))
    gh('release', 'upload', TAG, '-R', REPO, '--clobber', *files)
    gh('release', 'upload', TAG, '-R', REPO, '--clobber', man)
    stale = [a for a in assets if a not in listed and a != 'MANIFEST.TXT']
    for a in stale:
        gh('release', 'delete-asset', TAG, a, '-R', REPO, '--yes')
    gh('release', 'edit', TAG, '-R', REPO, '--notes',
       NOTES + 'Holds test build **%s**.' % version)
    print('pubtest: the test channel now offers %s%s'
          % (version, ', %d old files removed' % len(stale) if stale else ''))


if __name__ == '__main__':
    main()
