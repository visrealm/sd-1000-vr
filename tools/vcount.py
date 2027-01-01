#!/usr/bin/env python3
"""Check the V counter on a real console with a PICO9918: python tools/vcount.py vcount.sg [seconds]

Needs firmware built with -DPICOLECO_DIAG=ON -DPICOLECO_STACK_SIZE=2816, and
Source/CVBasic/vcount.bas compiled like the menu (see mkmenu.py). The ROM reads port $7E
next to the PICO9918's own line number; this reads both back and compares them.
"""
import sys
import time
from collections import Counter

import sd1000

SMS_RAM = 0x2C000 - 0xC000          # from a console address to the cart's, as peek has it
PAIRS, ROUND = SMS_RAM + 0xD000, SMS_RAM + 0xCF00   # where vcount.bas leaves them
LINES = 216                         # the PICO9918 counts this far, then says 255 until the next picture


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    cart = sd1000.Cart(sd1000.find_port())

    def peek(at, n):
        return b"".join(bytes.fromhex(l[4:]) for l in cart.command("peek %d %d" % (at, n))[0] if l.startswith("hex="))

    data = open(sys.argv[1], "rb").read()
    sd1000.check_crc(cart.command("run %d %d" % (len(data), sd1000.MAPPERS["sms"]), data)[0], data)
    end = time.monotonic() + (float(sys.argv[2]) if len(sys.argv) > 2 else 30)
    total, seen = Counter(), set()
    while time.monotonic() < end:
        n = peek(ROUND, 1)[0]
        pairs = peek(PAIRS, 4096)
        if not n or n in seen or peek(ROUND, 1)[0] != n:
            continue
        seen.add(n)
        total += Counter((v - l + 128) % 256 - 128 for v, l in zip(pairs[::2], pairs[1::2]) if l < LINES)
    print("%d rounds, %d readings" % (len(seen), sum(total.values())))
    for off, count in sorted(total.items()):
        print("  %+d lines: %d" % (off, count))


if __name__ == "__main__":
    main()
