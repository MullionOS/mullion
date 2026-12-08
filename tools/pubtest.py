#!/usr/bin/env python3
"""pubtest.py - a test or dev build onto its GitHub pre-release, 24.6.

    python tools/pubtest.py [test|dev] [DIR]

`test` (the default) publishes what `make testbuild` made, build/testrel,
onto the `test` pre-release; `dev` publishes what `make devbuild` made,
build/devrel, onto the `dev` pre-release, December 2026. DIR overrides
the folder. This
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
CHANNELS = {
    'test': ('Test builds', 'main', (
        'Builds between releases, for machines whose Control Panel → '
        'Updates is set to **Releases and test builds** or to **Releases, '
        'test and dev builds**. They are signed with the test key '
        '(`keys/test.pub`), which a machine set to Releases only never '
        'believes.\n\nThis release is replaced by every test build. '
        'Download a full release instead unless you are testing.\n\n')),
    'dev': ('Dev builds', 'dev', (
        'Builds of the `dev` branch, for machines whose Control Panel → '
        'Updates is set to **Releases, test and dev builds**. Signed with '
        'the test key (`keys/test.pub`); a machine on either of the other '
        'settings never asks for them.\n\nThis release is replaced by every '
        'dev build, and the work in it is the newest and least tried. '
        'Download a full release instead unless you are developing.\n\n')),
}
TAG = 'test'
NOTES = CHANNELS['test'][2]


def gh(*args, capture=False):
    exe = shutil.which('gh') or r'C:\Program Files\GitHub CLI\gh.exe'
    r = subprocess.run([exe] + list(args), capture_output=capture, text=True)
    if r.returncode != 0:
        if capture:
            sys.stderr.write(r.stderr)
        sys.exit('pubtest: gh %s failed' % ' '.join(args[:2]))
    return r.stdout if capture else None


def main():
    global TAG, NOTES
    args = sys.argv[1:]
    if args and args[0] in CHANNELS:
        TAG = args.pop(0)
    title, branch, NOTES = CHANNELS[TAG]
    d = args[0] if args else os.path.join('build', TAG + 'rel')
    man = os.path.join(d, 'MANIFEST.TXT')
    if not os.path.isfile(man):
        sys.exit('pubtest: no %s - run make %sbuild first' % (man, TAG))
    text = open(man, encoding='ascii').read()
    version = next((l.split()[1] for l in text.splitlines()
                    if l.startswith('version ')), '')
    if version.count('.') != 3:
        sys.exit('pubtest: %s is %s, which is not a %s build number'
                 % (man, version or 'unnumbered', TAG))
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
           '--title', title, '--notes', NOTES + 'Empty so far.',
           '--target', branch)
        assets = []
    else:
        info = json.loads(have.stdout)
        if not info.get('isPrerelease'):
            sys.exit('pubtest: the %s release is not a pre-release - refusing '
                     'to put a %s build where the Release channel looks'
                     % (TAG, TAG))
        assets = [a['name'] for a in info.get('assets', [])]

    files = [os.path.join(d, n) for n in listed]
    print('pubtest: %s, %d files, then the manifest' % (version, len(files)))
    gh('release', 'upload', TAG, '-R', REPO, '--clobber', *files)
    gh('release', 'upload', TAG, '-R', REPO, '--clobber', man)
    stale = [a for a in assets if a not in listed and a != 'MANIFEST.TXT']
    for a in stale:
        gh('release', 'delete-asset', TAG, a, '-R', REPO, '--yes')
    gh('release', 'edit', TAG, '-R', REPO, '--notes',
       NOTES + 'Holds %s build **%s**.' % (TAG, version))
    print('pubtest: the %s channel now offers %s%s'
          % (TAG, version, ', %d old files removed' % len(stale) if stale else ''))


if __name__ == '__main__':
    main()
