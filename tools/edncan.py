# A signature that verifies for a NON-CANONICAL public key - the point
# (sqrt(-1), 0), of order four, written with y = p rather than y = 0 - so
# that only the canonical-encoding check refuses it. After RFC 8032's own
# reference code (section 6), transcribed for this test.
import hashlib

p = 2**255 - 19
L = 2**252 + 27742317777372353535851937790883648493
d = -121665 * pow(121666, p - 2, p) % p
I = pow(2, (p - 1) // 4, p)


def add(P, Q):
    A = (P[1] - P[0]) * (Q[1] - Q[0]) % p
    B = (P[1] + P[0]) * (Q[1] + Q[0]) % p
    C = 2 * P[3] * Q[3] * d % p
    D = 2 * P[2] * Q[2] % p
    E, F, G, H = B - A, D - C, D + C, B + A
    return (E * F % p, G * H % p, F * G % p, E * H % p)


def mul(s, P):
    Q = (0, 1, 1, 0)
    while s:
        if s & 1:
            Q = add(Q, P)
        P = add(P, P)
        s >>= 1
    return Q


def enc(P):
    zi = pow(P[2], p - 2, p)
    x, y = P[0] * zi % p, P[1] * zi % p
    return (y | ((x & 1) << 255)).to_bytes(32, 'little')


def recover_x(y, sign):
    x2 = (y * y - 1) * pow(d * y * y + 1, p - 2, p) % p
    x = pow(x2, (p + 3) // 8, p)
    if (x * x - x2) % p:
        x = x * I % p
    if (x & 1) != sign:
        x = p - x
    return x


By = 4 * pow(5, p - 2, p) % p
Bx = recover_x(By, 0)
B = (Bx, By, 1, Bx * By % p)

Ax = recover_x(0, 0)                    # y = 0: x = +-sqrt(-1)
A = (Ax, 0, 1, 0)
assert enc(mul(4, A)) == enc((0, 1, 1, 0)) and enc(mul(2, A)) != enc((0, 1, 1, 0))
A_nc = ((p) | (0 << 255)).to_bytes(32, 'little')   # y = p, the sign bit clear
assert A_nc == bytes([0xed]) + b'\xff' * 30 + bytes([0x7f])

M = b"mullion"
for r in range(1, 1000):
    R = enc(mul(r, B))
    k = int.from_bytes(hashlib.sha512(R + A_nc + M).digest(), 'little') % L
    if k % 4 == 0:
        S = r % L
        sig = R + S.to_bytes(32, 'little')
        # what a verifier with no canonical check computes: [S]B = R + [k]A
        assert enc(mul(S, B)) == enc(add(mul(r, B), mul(k, A)))
        print("r", r)
        print("key", A_nc.hex())
        print("sig", sig.hex())
        break
