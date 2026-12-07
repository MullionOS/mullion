#!/usr/bin/env python3
"""relsign.py - the release key and the manifest it signs, milestone 24.4.

    relsign.py genkey SECRET PUBLIC
        a new key: the 32-byte seed in hex to SECRET, which belongs on the
        encrypted stick and nowhere else, and the public key in hex to
        PUBLIC, which is keys/release.pub and is compiled into the kernel

    relsign.py check SECRET PUBLIC
        whether SECRET is the key PUBLIC is the public half of - for a
        backup copy as much as for the original. Prints nothing secret

    relsign.py manifest DIR VERSION EXPIRES SECRET [BASE]
        DIR/MANIFEST.TXT over every file in DIR, signed with SECRET.
        EXPIRES is YYYY-MM-DD; BASE is the URL the files are fetched from
        when it is not the manifest's own directory

    relsign.py header PUBLIC OUT [NAME]
        the public key as C, into OUT - all zeros when PUBLIC does not
        exist, which the kernel reads as "no key of that kind in this
        build". NAME is the array's, g_release_key unless it is given:
        the test channel's key is g_test_key. OUT is rewritten only when
        it would change

    relsign.py vectors
        the signed manifests update.c's self-check is built from, with
        RFC 8032's first test key

The manifest is lines of text, and the signature covers every byte
before its own line:

    mullion-release 1
    version 2026.12.2
    expires 2027-01-15
    base https://github.com/OWNER/REPO/releases/download/v2026.12.2/
    file kernel.elf 2470088 <sha-256 in hex>
    ...
    signature <128 hex digits: Ed25519 over everything above>

Ed25519 is RFC 8032, written out here the way ed25519.c is in the
kernel, and checked against the RFC's own vector before it signs
anything. It is not constant-time; it runs on the machine of whoever
holds the key, offline, which is the threat model it is written for.
"""

import hashlib
import os
import sys

p = 2 ** 255 - 19
L = 2 ** 252 + 27742317777372353535851937790883648493
d = -121665 * pow(121666, p - 2, p) % p
SQRTM1 = pow(2, (p - 1) // 4, p)


def H(m):
    return hashlib.sha512(m).digest()


def xrecover(y):
    xx = (y * y - 1) * pow(d * y * y + 1, p - 2, p) % p
    x = pow(xx, (p + 3) // 8, p)
    if (x * x - xx) % p:
        x = x * SQRTM1 % p
    if x % 2:
        x = p - x
    return x


BY = 4 * pow(5, p - 2, p) % p
BX = xrecover(BY)
BASE = (BX, BY, 1, BX * BY % p)


def add(P, Q):
    X1, Y1, Z1, T1 = P
    X2, Y2, Z2, T2 = Q
    A = (Y1 - X1) * (Y2 - X2) % p
    B = (Y1 + X1) * (Y2 + X2) % p
    C = T1 * 2 * d * T2 % p
    D = Z1 * 2 * Z2 % p
    E, F, G, Hh = B - A, D - C, D + C, B + A
    return (E * F % p, G * Hh % p, F * G % p, E * Hh % p)


def mul(s, P):
    Q = (0, 1, 1, 0)
    while s:
        if s & 1:
            Q = add(Q, P)
        P = add(P, P)
        s >>= 1
    return Q


def enc(P):
    X, Y, Z, _ = P
    zi = pow(Z, p - 2, p)
    x, y = X * zi % p, Y * zi % p
    return (y | ((x & 1) << 255)).to_bytes(32, 'little')


def scalar(seed):
    h = H(seed)
    a = int.from_bytes(h[:32], 'little')
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public(seed):
    return enc(mul(scalar(seed)[0], BASE))


def sign(seed, m):
    a, prefix = scalar(seed)
    A = enc(mul(a, BASE))
    r = int.from_bytes(H(prefix + m), 'little') % L
    R = enc(mul(r, BASE))
    k = int.from_bytes(H(R + A + m), 'little') % L
    return R + ((r + k * a) % L).to_bytes(32, 'little')


def selfcheck():
    """RFC 8032 section 7.1, TEST 1 and TEST 2."""
    for seed, pub, msg, sig in (
        ('9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60',
         'd75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a',
         '',
         'e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155'
         '5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b'),
        ('4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb',
         '3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c',
         '72',
         '92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da'
         '085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00')):
        s = bytes.fromhex(seed)
        if public(s).hex() != pub or sign(s, bytes.fromhex(msg)).hex() != sig:
            sys.exit('relsign: Ed25519 does not match RFC 8032 - refusing to sign')


def read_hex(path, n):
    with open(path) as f:
        v = bytes.fromhex(f.read().strip())
    if len(v) != n:
        sys.exit('relsign: %s is not %d bytes of hex' % (path, n))
    return v


def body_for(files, version, expires, base):
    out = 'mullion-release 1\nversion %s\nexpires %s\n' % (version, expires)
    if base:
        out += 'base %s\n' % base
    for name, data in files:
        out += 'file %s %d %s\n' % (name, len(data),
                                    hashlib.sha256(data).hexdigest())
    return out.encode()


def signed(seed, body):
    return body + b'signature ' + sign(seed, body).hex().encode() + b'\n'


def unsafe_place(path):
    """Where a secret key must never be written: inside this repository,
    where a commit would publish it, or in a folder a cloud service syncs."""
    full = os.path.abspath(path).lower()
    repo = os.path.abspath(os.path.join(os.path.dirname(__file__), '..')).lower()
    if full.startswith(repo + os.sep):
        return 'inside the repository, where a commit would publish it'
    for synced in ('onedrive', 'dropbox', 'google drive', 'icloud'):
        if synced in full:
            return 'in a folder %s copies to the internet' % synced
    return None


def cmd_genkey(secret, public_path):
    why = unsafe_place(secret)
    if why:
        sys.exit('relsign: refusing to write the secret key %s' % why)
    if os.path.exists(secret):
        sys.exit('relsign: %s exists - a release key is never overwritten' % secret)
    selfcheck()
    seed = os.urandom(32)
    fd = os.open(secret, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, 'w') as f:
        f.write(seed.hex() + '\n')
    with open(public_path, 'w') as f:
        f.write(public(seed).hex() + '\n')
    print('relsign: public key %s written to %s' % (public(seed).hex(), public_path))


def cmd_check(secret, public_path):
    selfcheck()
    seed = read_hex(secret, 32)
    if public(seed) == read_hex(public_path, 32):
        print('relsign: %s matches %s' % (secret, public_path))
    else:
        sys.exit('relsign: %s does NOT match %s' % (secret, public_path))


def cmd_manifest(dirname, version, expires, secret, base=None):
    selfcheck()
    seed = read_hex(secret, 32)
    names = sorted(n for n in os.listdir(dirname)
                   if n != 'MANIFEST.TXT' and n != 'VERSION'
                   and os.path.isfile(os.path.join(dirname, n)))
    # the kernel first and modules.cfg last, so a reader of the manifest
    # sees what boots before what loads
    names.sort(key=lambda n: (n != 'kernel.elf', n == 'modules.cfg', n))
    files = []
    for n in names:
        with open(os.path.join(dirname, n), 'rb') as f:
            files.append((n, f.read()))
    out = signed(seed, body_for(files, version, expires, base))
    with open(os.path.join(dirname, 'MANIFEST.TXT'), 'wb') as f:
        f.write(out)
    print('relsign: %s/MANIFEST.TXT, %d files, version %s, expires %s'
          % (dirname, len(files), version, expires))


def cmd_header(public_path, out, name='g_release_key'):
    key = read_hex(public_path, 32) if os.path.exists(public_path) else bytes(32)
    text = ('/* GENERATED by tools/relsign.py from %s - do not hand-edit.\n'
            '   All zeros: no such key was built in. */\n'
            'static const uint8_t %s[32] = {\n    %s\n};\n'
            % (public_path if os.path.exists(public_path) else 'nothing',
               name, ', '.join('0x%02x' % b for b in key)))
    try:
        with open(out) as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(out, 'w') as f:
        f.write(text)


def c_string(b):
    lines = b.decode().split('\n')
    return '\n'.join('    "%s\\n"' % l for l in lines if l)


def cmd_vectors():
    selfcheck()
    seed = bytes.fromhex('9d61b19deffd5a60ba844af492ec2cc4'
                         '4449c5697b326919703bac031cae7f60')
    good = [('kernel.elf', b'abc'), ('modules.cfg', b'')]
    cases = (
        ('good', good, '2027-01-15'),
        ('expired', good, '2026-01-01'),
        ('badname', [('kernel.elf', b'abc'), ('../x', b''),
                     ('modules.cfg', b'')], '2027-01-15'),
        ('nocfg', [('kernel.elf', b'abc')], '2027-01-15'),
    )
    for name, files, exp in cases:
        print('static const char T_%s[] =' % name.upper())
        print(c_string(signed(seed, body_for(files, '2026.12.2', exp, None))) + ';')


def main(a):
    if len(a) == 3 and a[0] == 'genkey':
        cmd_genkey(a[1], a[2])
    elif len(a) == 3 and a[0] == 'check':
        cmd_check(a[1], a[2])
    elif len(a) in (5, 6) and a[0] == 'manifest':
        cmd_manifest(*a[1:])
    elif len(a) in (3, 4) and a[0] == 'header':
        cmd_header(*a[1:])
    elif a == ['vectors']:
        cmd_vectors()
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main(sys.argv[1:])
