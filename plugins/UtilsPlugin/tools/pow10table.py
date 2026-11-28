#!/usr/bin/env python3
"""pow10table.py -- writes src/engine/upPow10.h, the powers of ten of the
UtilsPlugin's decimal parser (upEngine.c, up_parse_number): for every q in
UP_POW10_MIN .. UP_POW10_MAX, the 128 bits t (2^127 <= t < 2^128) and the
exponent e with

    t * 2^e <= 10^q < (t + 1) * 2^e        (t is 10^q / 2^e rounded down)

and 10^q = t * 2^e exactly for 0 <= q <= 55 (5^55 < 2^128).  Python's
integers are exact, so the table is too.

    python3 tools/pow10table.py > src/engine/upPow10.h
    python3 tools/pow10table.py --check src/engine/upPow10.h

--check exits 1 when the file is not what this script writes
(tests/run-c-tests.sh runs it when python3 is there).
"""

import sys

MIN, MAX = -342, 308


def entry(q):
    """(t, e): t in [2^127, 2^128), t * 2^e <= 10^q < (t + 1) * 2^e"""
    if q >= 0:
        n = 10 ** q
        e = n.bit_length() - 128
        t = n >> e if e >= 0 else n << -e
    else:
        d = 10 ** -q
        # 10^q = 1 / d; t = floor(2^-e / d) with 2^127 <= t < 2^128
        e = -(d.bit_length() + 127)
        t = (1 << -e) // d
        if t >= 1 << 128:
            e += 1
            t = (1 << -e) // d
        assert 1 << 127 <= t < 1 << 128
    assert 1 << 127 <= t < 1 << 128
    # the bounds, exactly: t * 2^e <= 10^q < (t + 1) * 2^e
    if q >= 0 and e >= 0:
        assert t << e <= 10 ** q < (t + 1) << e
    elif q >= 0:
        assert t <= 10 ** q << -e < t + 1
    else:
        assert t * 10 ** -q <= 1 << -e < (t + 1) * 10 ** -q
    return t, e


def text():
    lines = [
        "/* upPow10.h -- written by tools/pow10table.py: do not edit.",
        " *",
        " * For q = UP_POW10_MIN + i, up_pow10[i] holds t = hi * 2^64 + lo and e,",
        " * with 2^127 <= t < 2^128 and t * 2^e <= 10^q < (t + 1) * 2^e (t is",
        " * 10^q / 2^e rounded down); 10^q = t * 2^e exactly for 0 <= q <= 55. */",
        "",
        "#define UP_POW10_MIN (%d)" % MIN,
        "#define UP_POW10_MAX %d" % MAX,
        "#define UP_POW10_EXACT_MAX 55",
        "",
        "static const struct { uint64_t hi, lo; int32_t e; } up_pow10[%d] = {" % (MAX - MIN + 1),
    ]
    for q in range(MIN, MAX + 1):
        t, e = entry(q)
        exact = q >= 0 and (e <= 0 or (10 ** q) % (1 << e) == 0)
        assert exact == (0 <= q <= 55), q
        lines.append("\t{ 0x%016xULL, 0x%016xULL, %d },\t/* 10^%d */"
                     % (t >> 64, t & ((1 << 64) - 1), e, q))
    lines.append("};")
    return "\n".join(lines) + "\n"


def main(argv):
    if len(argv) == 3 and argv[1] == "--check":
        with open(argv[2]) as f:
            ok = f.read() == text()
        print("upPow10.h: %s" % ("the table of tools/pow10table.py" if ok else "FAIL, not the table of tools/pow10table.py"))
        return 0 if ok else 1
    if len(argv) != 1:
        sys.stderr.write(__doc__)
        return 2
    sys.stdout.write(text())
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
