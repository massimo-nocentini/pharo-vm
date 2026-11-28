"""Independent oracle: Python big integers check the vectors `kernels_test dump N` prints.
M a b resLen res : res == (a * b) mod 2^(32 resLen)       (liDigitMultiply)
D a b q r        : q == a // b and r == a % b              (liDigitDiv, remainder unshifted)
G a b m n res    : with R = 2^(32 n), U = -a b / m mod R and T = (a b + U m) / R,
                   res == T - m if T >= m else T, mod R       (liDigitMontgomery, m odd)
C a b g          : g == gcd(a, b)                          (liDigitGcd)
P rcv | arg => answer : primDigitGcd through the mock VM (plugin_harness gcd): the
                   gcd of the magnitudes, a SmallInteger when it fits, else a
                   LargePositiveInteger of its significant bytes; FAIL 3 for an
                   argument that is no Integer and for a LargeInteger that is not
                   normalized (a zero top byte, or a SmallInteger's value), FAIL 1
                   for a receiver that is no Integer; 'same rcv' ('same arg') after
                   the answer when it is the receiver (argument) itself, which it
                   must be when that is a LargePositiveInteger of the gcd's value
                   and of the smaller magnitude (the argument for equal magnitudes,
                   as Integer>>gcd: answers the argument's abs then: a new Integer
                   for a negative argument), and only then
usage: plugin_harness gcd plugin.so | python3 -I oracle.py
usage: ./kernels_fast dump 2000 | python3 -I oracle.py"""
import math
import sys
MAXSI = (1 << 60) - 1


def operand(t):
    """(is an Integer, is normalized, value) of 'SI v', 'LPI n hex', 'LNI n hex', 'nil', ..."""
    if t[0] == 'SI':
        return True, True, int(t[1])
    if t[0] in ('LPI', 'LNI'):
        n, h = int(t[1]), t[2]
        v = 0 if h == '-' else int(h, 16)
        normalized = n > 0 and h[:2] != '00' and v > (MAXSI if t[0] == 'LPI' else MAXSI + 1)
        return True, normalized, -v if t[0] == 'LNI' else v
    return False, False, None


def expectedGcd(rcv, arg):
    if not arg[0]:
        return ['FAIL', '3']
    if not rcv[0]:
        return ['FAIL', '1']
    if not (rcv[1] and arg[1]):
        return ['FAIL', '3']
    g = math.gcd(rcv[2], arg[2])
    if g <= MAXSI:
        return ['SI', str(g)]
    h = '%x' % g
    h = '0' * (len(h) % 2) + h
    same = ['same', 'arg'] if arg[2] == g else ['same', 'rcv'] if rcv[2] == g and abs(arg[2]) != g else []
    return ['LPI', str(len(h) // 2), h] + same


n = bad = 0
kinds = {}
for line in sys.stdin:
    f = line.split()
    kinds[f[0]] = kinds.get(f[0], 0) + 1
    if f[0] == 'M':
        a, b, rl, r = int(f[1], 16), int(f[2], 16), int(f[3]), int(f[4], 16)
        ok = r == (a * b) % (1 << (32 * rl))
    elif f[0] == 'D':
        a, b, q, r = (int(x, 16) for x in f[1:5])
        ok = (q, r) == divmod(a, b)
    elif f[0] == 'G':
        a, b, m, digits, r = int(f[1], 16), int(f[2], 16), int(f[3], 16), int(f[4]), int(f[5], 16)
        R = 1 << (32 * digits)
        u = (-a * b * pow(m, -1, R)) % R
        t, low = divmod(a * b + u * m, R)
        ok = low == 0 and r == ((t - m) % R if t >= m else t)
    elif f[0] == 'P':
        bar, arrow = f.index('|'), f.index('=>')
        rcv, arg, ans = operand(f[1:bar]), operand(f[bar + 1:arrow]), f[arrow + 1:]
        ok = ans == expectedGcd(rcv, arg)
    elif f[0] == 'C':
        a, b, g = (int(x, 16) for x in f[1:4])
        ok = g == math.gcd(a, b)
    else:
        continue
    n += 1
    if not ok:
        bad += 1
        if bad < 5: print('MISMATCH', line[:200])
print('oracle: %d vectors (%s), %d mismatches' % (n, ', '.join('%s %d' % kv for kv in sorted(kinds.items())), bad))
sys.exit(1 if bad or n == 0 else 0)
