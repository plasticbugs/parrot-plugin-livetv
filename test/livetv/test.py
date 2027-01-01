#!/usr/bin/env python3
"""test.py BUILD OUT WHAT -- Live TV on the console's model, with the Parrot
Wi-Fi adapter's model and the test server (server.py), in real time.

    play      a channel for 60 seconds: no dry spells, and every sound sample
              the server sent comes out of the console, in order
    channels  the stick, the keypad, a number that isn't there, the picture's
              color and size, the guide
    away      the computer stops sending, is gone for a while, and is back. And it refuses the cart
    menu      the way back to the menu: the controllers', with the cart missing
              the console's first 3 starts (MISS), and RESET, seen and missed

BUILD is what build.sh made. Exits 1 if anything is wrong. Everything stays
on this computer (127.0.0.1). Python's standard library only."""
import array
import os
import re
import struct
import subprocess
import sys
import tempfile
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import server as srv                       # noqa: E402

build, out, what = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3]
os.makedirs(out, exist_ok=True)
bad = 0


def check(good, say):
    global bad
    bad += not good
    print("  %s %s" % ("ok  " if good else "FAIL", say))


class Run:
    """the console for so many seconds; at: {second: what to do then, on this side}"""
    def __init__(self, name, secs, events, at=None, env=None, ptv=None):
        tv = self.tv = srv.Server()
        tv.start()
        self.base = os.path.join(out, name)
        with open(self.base + ".PTV", "w") as f: f.write(tv.url + "\n" if ptv is None else ptv(tv.url))
        with tempfile.TemporaryDirectory(prefix="ltv") as tmp:     # (a socket's path has to be short)
            sock = os.path.join(tmp, "s")
            wifi = subprocess.Popen([os.path.join(build, "parrotwifi-model"), "--socket", sock, "--online", "ParrotNet", "--join-ms", "300",
                                     "--rate", "356000", "--log", self.base + ".wifi"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            con = None
            try:
                for _ in range(200):
                    if os.path.exists(sock): break
                    time.sleep(0.05)
                with open(self.base + ".out", "w") as f:
                    con = subprocess.Popen([os.path.join(build, "console"), sock, self.base + ".PTV", self.base, str(secs), events],
                                           stdout=f, stderr=subprocess.STDOUT, env=dict(os.environ, STATES="1", **(env or {})))
                    t0 = time.monotonic()
                    for s, do in sorted((at or {}).items()):
                        time.sleep(max(0, t0 + s - time.monotonic()))
                        do(tv)
                    con.wait(timeout=secs * 4 + 60)
            finally:
                for p in (con, wifi):
                    if p and p.poll() is None: p.kill()
                    if p: p.wait()
                tv.stop()
        self.code = con.returncode
        self.log = open(self.base + ".out").read()
        m = re.search(r"^console: .*$", self.log, re.M)
        self.line = m.group(0) if m else ""
        if not m: print(self.log[-2000:])
        # (t, state, its card's two lines) at each change
        self.states = [(float(a), int(b), c, d) for a, b, c, d in
                       re.findall(r"^ *([\d.]+) state (\d+) typed '.*?' ch -?\d+ card '(.*?)' '(.*?)'$", self.log, re.M)]

    def stat(self, word):
        m = re.search(re.escape(word) + r" (\d+)", self.line)
        return int(m.group(1)) if m else -1

    def rows(self):
        with open(self.base + ".csv") as f:
            return [list(map(float, r.split(","))) for r in f.read().split("\n")[1:-1]]

    def healthy(self):
        check(self.stat("bad opcodes") == 0 and self.stat("cut banks") == 0 and self.stat("late windows") == 0,
              "every packet was whole: bad opcodes %d, cut banks %d, late windows %d" % tuple(map(self.stat, ("bad opcodes", "cut banks", "late windows"))))
        check(self.stat("reads elsewhere") == 0 and self.stat("writes to the cart") == 0,
              "the console read the cart at $8000-$9FFF only (%d elsewhere), and wrote it %d times" % (self.stat("reads elsewhere"), self.stat("writes to the cart")))

    def sound(self):                       # the samples' levels, as the console put them out
        d = open(self.base + ".wav", "rb").read()[44:]
        a = array.array("h", d[:len(d) // 2 * 2])
        if sys.byteorder == "big": a.byteswap()
        return a

    def vram(self, at): return open("%s-%g.vram" % (self.base, at), "rb").read()

    def shot(self, at, name):
        p = os.path.join(out, name + ".png")
        png(p, self.vram(at))
        return p


def png(path, v):                          # 16K of video RAM as a 256x192 picture
    sys.path.insert(0, os.path.join(srv.HERE, "../../tools"))
    from png256 import TMS
    rows = b""
    for y in range(192):
        row = bytearray()
        for cx in range(32):
            a = (y // 64 * 256 + v[0x1800 + y // 8 * 32 + cx]) * 8 + y % 8
            p, c = v[a], v[0x2000 + a]
            row += bytes(c >> 4 if p >> (7 - i) & 1 else c & 15 for i in range(8))
        rows += b"\0" + bytes(row)
    
    def k(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + k(b"IHDR", struct.pack(">IIBBBBB", 256, 192, 8, 3, 0, 0, 0)) +
                k(b"PLTE", b"".join(bytes(c) for c in TMS)) + k(b"IDAT", zlib.compress(rows, 9)) + k(b"IEND", b""))


def still(v, dial, color, size):           # is the channel's picture there, whole, but for the strip that moves?
    pat, col = srv.runs(dial, color, size)
    cells = [c for c in range(768) if c not in srv.STRIP]
    return all(v[c * 8:c * 8 + 8] == pat[c] and v[0x2000 + c * 8:0x2000 + c * 8 + 8] == col[c] for c in cells)


def heard(run, dial, first=0):             # every sample from the channel's first bank on is the server's: how many
    got = run.sound()
    want = array.array("h")
    bank = 0
    while len(want) < len(got): want.extend(int((v - 1.275) * 20000) for v in srv.levels(dial, bank)); bank += 1
    at, head = -1, want[:600].tobytes()
    raw = got.tobytes()
    while True:
        at = raw.find(head, at + 1)
        if at < 0: return 0, None
        if at % 2 == 0: break
    n = len(got) - at // 2
    for i in range(n):
        if got[at // 2 + i] != want[i]: return i, n
    return n, n


PLAY, GUIDE, WAIT = 6, 10, 7                # livetv.c's states

if what == "play":
    r = Run("play", 66, "64:snap")
    r.healthy()
    t0 = next((s[0] for s in r.states if s[1] == PLAY), None)
    check(t0 is not None and t0 < 6, "the first channel played after %s s" % t0)
    rows = [x for x in r.rows() if t0 is not None and x[0] > t0 + 0.2]
    check(rows and rows[-1][0] - rows[0][0] >= 59.5 and all(x[1] == PLAY for x in rows), "it played for %.1f s" % (rows[-1][0] - rows[0][0] if rows else 0))
    check(rows and rows[-1][6] == rows[0][6] and rows[-1][8] == rows[0][8] and r.stat("dry") == 0,
          "no dry spells: %d banks waited for, %d dry" % (rows[-1][6] - rows[0][6] if rows else -1, r.stat("dry")))
    settled = [x[3] for x in rows if x[0] > t0 + 20]
    check(settled and min(settled) >= 50, "at least %.1f s ahead once it has caught up" % (min(settled) / 10 if settled else 0))
    n, all_ = heard(r, 2)
    check(all_ and n == all_ and n > 59 * srv.RATE, "sound: %d of %s samples are the server's, in order, %.1f s (so no packet was lost)" % (n, all_, n / srv.RATE))
    check(still(r.vram(64), 2, 0, 1), "the picture is the server's, byte for byte")
    print("  " + r.line)
elif what == "channels":
    r = Run("channels", 47, "3:snap,6:up,6.5:snap,10:snap,11:down,15:k1,15.5:k3,16:snap,20:k9,20.5:k9,22:snap,27:left,31:right,35:snap,"
                            "36:hash,38:snap,38.2:down,38.6:down,39:right,39.4:left,40:rfire,44:snap,45:hash,46.5:hash")
    r.healthy()
    said = [s[2] for s in r.states]
    want = ["/tv/lineup", "/tv/play/2", "/tv/play/4", "/tv/play/2", "/tv/play/13", "/tv/play/13", "/tv/play/13?color=1&size=0", "/tv/play/13?color=0&size=1", "/tv/guide"]
    check(r.tv.asked[:len(want)] == want, "the stick, 13, 99 (not there), color and size asked for " + " ".join(r.tv.asked[:len(want)]))
    check(still(r.vram(10), 4, 0, 1), "up: channel 4's picture")
    check("No channel 99." in said, "99: \"No channel 99.\", and the channel before it again")
    check(still(r.vram(35), 13, 1, 2), "left and right: black and white, full screen")
    check(any(s[1] == GUIDE for s in r.states), "#: the guide")
    # from 13 (row 7): down, down, a page on (the last row), a page back (row 2): "Color Bars", 4
    after = r.tv.asked[len(want):]
    check(after == ["/tv/play/4", "/tv/guide", "/tv/play/4"], "the guide's right fire plays the row picked, and # twice goes to the guide and back: " + " ".join(after))
    check(still(r.vram(44), 4, 1, 2), "...and it's on")
    for at, name in ((3, "card"), (6.5, "tuning"), (10, "bars"), (16, "digits"), (22, "nochannel"), (38, "guide"), (44, "picked")): r.shot(at, name)
    print("  " + r.line)
elif what == "away":
    r = Run("away", 46, "44:snap", at={6: lambda tv: tv.stop(), 32: lambda tv: tv.start()})
    r.healthy()
    plays = [s[0] for s in r.states if s[1] == PLAY]
    waits = [s for s in r.states if s[1] == WAIT]
    check(waits and "stopped sending" in waits[0][2], "gone at 6 s, said at %s s: %s" % ((waits[0][0], waits[0][2]) if waits else ("-", "-")))
    check(waits and waits[0][0] > 12, "what was here already played first (10 s)")
    check(len(plays) == 2 and 32 < plays[1] < 42, "back at 32 s, playing again at %s s" % plays[1:])
    check(still(r.vram(44), 2, 0, 1), "the picture is whole again")
    print("  " + r.line)
    # an address file from before a new pairing code, and one with no address in it
    r = Run("refused", 8, "6:snap", ptv=lambda url: url[:-1] + "x\n")
    r.healthy()
    check(any(s[2] == "Refused: save a new PARROTTV.PTV" for s in r.states) and not r.tv.asked, "an old code: \"Refused: save a new PARROTTV.PTV\"")
    r.shot(6, "refused")
    r = Run("nofile", 5, "", ptv=lambda url: "")
    check("back to the menu: Open PARROTTV.PTV from the card" in r.log, "no address: the menu, with \"Open PARROTTV.PTV from the card\"")
elif what == "menu":
    r = Run("menu", 30, "5:menu", env={"MISS": "3"})
    r.healthy()
    m = re.search(r"([\d.]+) the cart saw the console start over, at try (\d+), ([\d.]+) s", r.log)
    check(m and 6.9 < float(m.group(1)) < 9 and m.group(2) == "4", "both fire buttons and * for 2 s: back to the BIOS at %s s, at try %s, %s s after the first" % (m.groups() if m else ("-",) * 3))
    check(r.code == 0 and "back to the menu:" in r.log, "then the menu")
    r = Run("reset", 20, "5:reset")
    r.healthy()
    check(r.code == 0 and "at try 1," in r.log and "back to the menu:" in r.log, "RESET: the menu")
    r = Run("again", 20, "5:reset,9:reset", env={"MISS": "1"})
    r.healthy()
    check(r.code == 0 and "at try 2," in r.log and "back to the menu:" in r.log, "RESET, missed once and pressed again: the menu")
else:
    sys.exit("test.py: play, channels, away or menu, not " + what)
sys.exit(1 if bad else 0)
