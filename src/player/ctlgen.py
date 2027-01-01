#!/usr/bin/env python3
"""ctlgen.py -- Movies 1.1's controls patch, from the assembled kernel and the
kernel with ctl_av2.asm in it, into a C header for cvplay.c.

    ctlgen.py megakernel3.bin ctl_av2.bin ctl_av2.sym ctlpatch_av2.h

The header has the kernel's code as assembled (cvplay.c checks the file's
is the same, byte for byte, before it changes anything), and what the patch
changes, as runs of bytes: the dispatch's three jumps, the new paths at
$BA00, and the report tables below. test/ctlcheck.py imports the tables.
"""
import sys

BANK = 0x4000
T3, T1, T2 = 0x3B00, 0x3C00, 0x3D00        # (from $8000; ctl_av2.asm's EQUs)
CTL_AT, CTL_TOP = 0x3A00, 0x3E00           # the patch's own room, empty in the file


def t1(j):                                 # the joystick now: $E0, + 10 for left fire (bit 6 low)
    return 0xE0 + (0 if j & 0x40 else 10)


def t2(k):                                 # the keypad now: 5 for * (lines 9), + 10 for right fire
    return (5 if k & 15 == 9 else 0) + (0 if k & 0x40 else 10)


def t3(e):                                 # presses since the last bank: one direction, else none
    return {8: 1, 2: 2, 1: 3, 4: 4}.get(e & 15, 0)   # left, right, up, down


def report(code):                          # code (0..29) -> (direction, star, fires)
    return code % 5, code // 5 % 2, code // 10


def syms(path):
    d = {}
    for line in open(path):
        if ": EQU " in line:
            k, v = line.split(": EQU ")
            d[k.strip()] = int(v.strip(), 16)
    return d


def tables():
    return {T3: bytes(t3(i) for i in range(256)), T1: bytes(t1(i) for i in range(256)),
            T2: bytes(t2(i) for i in range(256))}


def patched(ctl_bin):
    """the patched bank as the cart serves it: the assembled patch + the tables"""
    b = bytearray(open(ctl_bin, "rb").read())
    for at, t in tables().items():
        b[at:at + 256] = t
    return bytes(b)


def main(kernel, ctl, sym, out):
    k = open(kernel, "rb").read()
    p = patched(ctl)
    s = syms(sym)
    assert len(k) == BANK and len(p) == BANK
    code_len = s["codeend"] - 0x8000
    diff = [i for i in range(BANK) if k[i] != p[i]]
    for i in diff:                         # only the dispatch's jumps and the patch's room
        assert i < code_len or CTL_AT <= i < CTL_TOP, hex(0x8000 + i)
    assert all(k[i] == 0 for i in range(CTL_AT, CTL_TOP)), "the kernel isn't empty where the patch goes"
    runs, i = [], 0
    while i < len(diff):
        j = i
        while j + 1 < len(diff) and diff[j + 1] == diff[j] + 1 and diff[j + 1] - diff[i] < 255:
            j += 1
        runs.append((diff[i], p[diff[i]:diff[j] + 1]))
        i = j + 1
    exit_at = s["ctl_exit"] - 0x8000
    assert p[exit_at] == 0xCA and p[exit_at + 1] | p[exit_at + 2] << 8 == s["leave"]
    hexes = lambda b: ",".join("0x%02X" % x for x in b)
    with open(out, "w") as f:
        f.write("// %s: made by ctlgen.py from megademo3.asm and ctl_av2.asm. Don't edit.\n" % out.split("/")[-1])
        f.write("#pragma once\n#include <stdint.h>\n")
        f.write("#define CTL_AV2_CODE_LEN 0x%X   // the kernel's code, $8000 to codeend\n" % code_len)
        f.write("#define CTL_AV2_ROOM     0x%X   // the patch's room (offsets from $8000), empty in the file\n" % CTL_AT)
        f.write("#define CTL_AV2_ROOM_END 0x%X\n" % CTL_TOP)
        f.write("#define CTL_AV2_EXIT     0x%X   // ctl_exit: jp z,leave (CA), the cart's exit\n" % exit_at)
        f.write("#define CTL_AV2_BANK     0x%X   // ctl_bank (where a bad opcode goes too)\n" % s["ctl_bank"])
        f.write("#define CTL_AV2_P_BANK   0x%X   // the kernel's own p_bank\n" % s["p_bank"])
        f.write("static const uint8_t ctl_av2_code[CTL_AV2_CODE_LEN] = {%s};\n" % hexes(k[:code_len]))
        f.write("// the changes: offset (2 bytes, little-endian), length, bytes; a length of 0 ends them\n")
        f.write("static const uint8_t ctl_av2_edit[] = {\n")
        for at, b in runs:
            f.write("    0x%02X,0x%02X,%d, %s,\n" % (at & 0xFF, at >> 8, len(b), hexes(b)))
        f.write("    0,0,0};\n")


if __name__ == "__main__":
    main(*sys.argv[1:5])
