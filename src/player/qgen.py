#!/usr/bin/env python3
"""qgen.py -- Movies 1.1.3's quiet player (quiet_av2.asm) as a C header for
cvplay.c: its 4K at $8000-$8FFF with the report tables filled in, the
opcode the cart writes for each packet type (its handler's low address),
and where the exit's jp z is.

    qgen.py quiet_av2.bin quiet_av2.sym qkernel_av2.h

The report tables are ctl_av2.asm's (ctlgen.py), indexed as quiet_av2.asm's
BANK reads them: T2 by the keypad's byte, T13 by the presses since the
last bank (4 bits) and left fire (bit 6). test/qcheck.py and test/qconv.py
import this.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ctlgen                              # noqa: E402

LEN = 0x1000
ORG = 0x8000
# packet type -> its handler in quiet_av2.asm
HANDLERS = {"ADDR": "h_addr", "ADDRW": "h_addrw", "CONT": "h_cont", "CONTW0": "h_contw0",
            "CONTW4": "h_contw4", "IDLE": "h_idle", "IDLEW": "h_idlew", "BANK": "h_bank", "LOOP": "h_loop"}


def t13(i):                                # presses (bits 0-3) | left fire (bit 6, low: down)
    return 0xE0 + ctlgen.t3(i & 15) + (0 if i & 0x40 else 10)


def image(binpath, sym):
    b = bytearray(open(binpath, "rb").read())
    assert len(b) == LEN, len(b)
    t2, t13_ = sym["T2"] - ORG, sym["T13"] - ORG
    assert all(x == 0 for x in b[t2:t2 + 0x200]), "the tables' room isn't empty"
    b[t2:t2 + 256] = bytes(ctlgen.t2(k) for k in range(256))
    b[t13_:t13_ + 256] = bytes(t13(i) for i in range(256))
    return bytes(b)


def opcodes(sym):
    ops = {k: sym[v] - ORG for k, v in HANDLERS.items()}
    for k, v in ops.items():
        assert 0x100 <= v < 0x200, (k, hex(v))
    return {k: v & 0xFF for k, v in ops.items()}


def load(binpath, sympath):
    sym = ctlgen.syms(sympath)
    return image(binpath, sym), sym, opcodes(sym)


def main(binpath, sympath, out):
    img, sym, ops = load(binpath, sympath)
    exit_at = sym["bank_exit"] - ORG
    assert img[exit_at] == 0xCA and img[exit_at + 1] | img[exit_at + 2] << 8 == sym["leave"]
    assert img[sym["WSTEP"] - ORG] == 0x00 and all(x == 0x90 for x in img[sym["SEL"] - ORG:LEN])
    hexes = lambda b: ",".join("0x%02X" % x for x in b)
    with open(out, "w") as f:
        f.write("// %s: made by qgen.py from quiet_av2.asm. Don't edit.\n" % os.path.basename(out))
        f.write("#pragma once\n#include <stdint.h>\n")
        f.write("#define QAV2_LEN   0x%X    // $8000-$8FFF\n" % LEN)
        f.write("#define QAV2_EXIT  0x%X     // bank_exit: jp z,leave (CA), the cart's exit\n" % exit_at)
        for k, v in ops.items():
            f.write("#define QOP_%-7s 0x%02X     // %s\n" % (k, v, HANDLERS[k]))
        f.write("static const uint8_t qav2_image[QAV2_LEN] = {\n")
        for i in range(0, LEN, 32):
            f.write("    %s,\n" % hexes(img[i:i + 32]))
        f.write("};\n")


if __name__ == "__main__":
    main(*sys.argv[1:4])
