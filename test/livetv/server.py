#!/usr/bin/env python3
"""server.py -- a small Live TV server for the tests: twelve channels of test
pictures and tones, made here (no films). Python's standard library only.

    python3 test/livetv/server.py [--host 127.0.0.1] [--port 8111] [--ptv PARROTTV.PTV]

It answers as PROTOCOL.md says: /tv/lineup, /tv/guide and /tv/play/N. With
--host (this computer's address at home) and --ptv it works with a real cart
too, to see whether the trouble is in the plugin or in the computer's app.

A bank is 0.1 s: 580 packets, two sound samples each. Each bank has a tone of
its own (levels()), so the test can tell if a single sample went missing. The
picture is a still one with a strip across it that changes in every bank,
about as many bytes a second as a film has.
"""
import argparse
import bisect
import http.server
import json
import math
import os
import socket
import threading
import time

CODE = "0123456789"                        # the address's pairing code (a real one is made up by the app)
RATE = 3579545 / 614 * 2                   # samples a second
PACKETS = 580                              # a bank's
PACE, AHEAD = 0.097, 120                   # seconds for a bank (the cart takes 0.0995), banks sent at once
HERE = os.path.dirname(os.path.abspath(__file__))
AMP = json.load(open(os.path.join(HERE, "../../tools/ladder.json")))["amp"]
COLORS = ["Color", "Black and white"]
SIZES = ["half", "3/4", "full"]
WINDOW = [(1, 2), (3, 4), (1, 1)]

# ---- the sound: three attenuators as one converter -----------------------------------------
_by_level = sorted((AMP[0][a] + AMP[1][b] + AMP[2][c], a, b, c) for a in range(16) for b in range(16) for c in range(16))
_levels = [x[0] for x in _by_level]
SINE = []                                  # 256 steps of a tone: (level, the three bytes)
for _i in range(256):
    _v, _a, _b, _c = _by_level[bisect.bisect_left(_levels, 1.275 + 0.45 * math.sin(2 * math.pi * _i / 256))]
    SINE.append((_v, bytes((0xD0 | _c, 0xB0 | _b, 0x90 | _a))))


def steps(dial, bank):                     # which of SINE's steps each of a bank's samples is
    f = 220 + 9 * ((bank * 37 + dial * 13) % 101)
    return [int(f * i / RATE * 256) & 255 for i in range(PACKETS * 2)]


def levels(dial, bank):                    # what the console's sound chip should put out
    return [SINE[i][0] for i in steps(dial, bank)]


# ---- the picture ---------------------------------------------------------------------------
BLACK, GREEN, LGREEN, BLUE, LBLUE, DRED, CYAN, RED, LRED, YELLOW, LYELLOW, DGREEN, MAGENTA, GREY, WHITE = range(1, 16)
BARS = [WHITE, YELLOW, CYAN, GREEN, MAGENTA, RED, BLUE, GREY]
DIGITS = ["111101101101111", "010110010010111", "111001111100111", "111001111001111", "101101111001001",
          "111100111001111", "111100111101111", "111001001001001", "111101111101111", "111101111001111"]


def number(dial, x, y):                    # a dial number, 3x5 squares a digit, x and y in squares
    s = str(dial)
    k = x // 4
    return 0 <= k < len(s) and x % 4 < 3 and 0 <= y < 5 and DIGITS[int(s[k])][y * 3 + x % 4] == "1"


def test_card(dial, x, y):                 # a circle, a grid and colour bars
    dx, dy = x - 128, y - 96
    r = dx * dx + dy * dy
    if 84 * 84 <= r <= 87 * 87: return WHITE
    if r < 84 * 84:
        if y < 44: return LBLUE
        if y < 84: return BARS[min(7, max(0, (x - 48) // 20))]
        if y < 120:
            n = 4 * (len(str(dial)) * 4 - 1)
            return WHITE if number(dial, (x - 128 + n) // 8 if x >= 128 - n else -1, (y - 88) // 6 if y >= 88 else -1) else BLACK
        if y < 144: return BLACK if x // (2 + (x - 44) // 24) % 2 else WHITE
        return RED if x < 128 else BLUE
    return WHITE if x % 16 == 0 or y % 16 == 0 else GREY if (x // 16 + y // 16) % 2 else BLUE


def color_bars(dial, x, y):
    return BARS[x // 32] if y < 128 else BARS[7 - x // 32] if y < 144 else BLACK if x // 16 % 2 else GREY


def checks(dial, x, y):
    c = [RED, BLUE, DGREEN, MAGENTA, DRED][dial % 5]
    return WHITE if (x // 16 + y // 16) % 2 else c


def rings(dial, x, y):
    return [CYAN, BLUE, LBLUE, WHITE][int(math.hypot(x - 128, y - 96)) // 12 % 4]


CHANNELS = [                               # dial, name, about it, what's on, its picture
    (2, "Test Card", "A circle, a grid and a tone.", "The Test Card", test_card),
    (4, "Color Bars", "Eight colors, all day.", "Morning Bars", color_bars),
    (5, "Red Checks", "Squares, in red.", "Squares at Noon", checks),
    (7, "Rings", "Round and round.", "Ring Around the Tube", rings),
    (9, "Test Card Two", "The same circle on another number.", "The Test Card, Again", test_card),
    (11, "More Bars", "For people who like bars.", "Bars After Dark", color_bars),
    (13, "Magenta Checks", "Squares, in magenta.", "Checkmate", checks),
    (21, "Green Checks", "Squares, in green.", "A Green Afternoon", checks),
    (30, "Test Card Three", "Still a circle.", "", test_card),
    (42, "Night Rings", "Rings for the small hours.", "Rings Until Dawn", rings),
    (64, "Late Bars", "Bars for the small hours.", "", color_bars),
    (101, "The Last Card", "The end of the dial.", "Sign-Off", test_card),
]
TITLES = {c[0]: c for c in CHANNELS}


def runs(dial, color, size):               # the still picture: 768 cells of 8 pattern bytes, and 8 colour bytes
    draw = TITLES[dial][4]
    num, den = WINDOW[size]
    w, h = 256 * num // den, 192 * num // den
    x0, y0 = (256 - w) // 2, (192 - h) // 2
    gray = {WHITE: WHITE, GREY: GREY, YELLOW: WHITE, LYELLOW: WHITE, CYAN: WHITE, LGREEN: GREY, GREEN: GREY, MAGENTA: GREY, LBLUE: GREY, LRED: GREY}
    pat, col = [], []
    for cell in range(768):
        cx, cy = cell % 32, cell // 32
        p, c = bytearray(), bytearray()
        for r in range(8):
            y = cy * 8 + r
            px = []
            for x in range(cx * 8, cx * 8 + 8):
                v = draw(dial, (x - x0) * den // num, (y - y0) * den // num) if x0 <= x < x0 + w and y0 <= y < y0 + h else BLACK
                px.append(gray.get(v, BLACK) if color else v)
            two = sorted(sorted(set(px)), key=lambda v: -px.count(v))[:2]
            b = two[0]
            f = two[1] if len(two) > 1 else b
            p.append(sum(0x80 >> i for i, v in enumerate(px) if v == f and f != b))
            c.append(f << 4 | b)
        pat.append(bytes(p))
        col.append(bytes(c))
    return pat, col


STRIP = range(16 * 32, 21 * 32)            # cells that are sent again in every bank


def strip(size, bank):                     # ...a green wave on black, moving along
    num, den = WINDOW[size]
    x0, y0 = 16 - 16 * num // den, 12 - 12 * num // den
    p, c = {}, {}
    for cell in STRIP:
        cx, cy = cell % 32, cell // 32
        if not (x0 <= cx < 32 - x0 and y0 <= cy < 24 - y0): continue
        mid = [20 - 14 * math.sin((cx + i / 8 + bank) * 0.55) for i in range(9)]
        p[cell] = bytes(sum(0x80 >> i for i in range(8) if min(mid[i], mid[i + 1]) - 1.5 <= (cy - 16) * 8 + r <= max(mid[i], mid[i + 1]) + 1.5) for r in range(8))
        c[cell] = bytes([LGREEN << 4 | BLACK] * 8)
    return p, c


class Show:
    """a channel's banks from its first: bank() gives the next one's bytes"""
    def __init__(self, dial, color, size):
        self.dial, self.size, self.n = dial, size, 0
        self.pat, self.col = runs(dial, color, size)
        self.todo = [(c * 8, self.pat[c]) for c in range(768)] + [(0x2000 + c * 8, self.col[c]) for c in range(768)]

    def bank(self):
        if not self.todo:                  # (the strip, once the whole picture has gone)
            p, c = strip(self.size, self.n)
            self.todo = [(k * 8, v) for k, v in p.items()] + [(0x2000 + k * 8, v) for k, v in c.items()]
        out, at = bytearray(), None
        s = [SINE[i][1] for i in steps(self.dial, self.n)]
        for k in range(PACKETS):
            a, b = s[2 * k], s[2 * k + 1]
            if k == PACKETS - 1: out += a + b"\x03" + b
            elif self.todo:
                va, d = self.todo.pop(0)
                if va == at: out += a + b"\x02" + d[:3] + b + d[3:]
                else: out += a + bytes((0, va & 255, va >> 8 | 0x40)) + d[:3] + b + d[3:]
                at = va + 8
            else: out += a + b"\x01" + b
        self.n += 1
        return bytes(out)


# ---- the answers ---------------------------------------------------------------------------
def text(s, n):
    return s.encode("ascii")[:n - 1].ljust(n, b"\0")


def logo(dial):
    draw = TITLES[dial][4]
    px = [draw(dial, x * 8 + 4, y * 6 + 3) for y in range(32) for x in range(32)]
    return bytes(px[i] << 4 | px[i + 1] for i in range(0, 1024, 2))


def lineup():
    out = b"PCTV" + bytes((1, len(CHANNELS)))
    for k, (dial, name, about, _, _) in enumerate(CHANNELS):
        out += dial.to_bytes(2, "little") + bytes((BARS[k % 5], 0)) + text(name, 24) + text(about, 60) + logo(dial)
    return out


def guide(now):
    out = b"PCTG" + bytes((1, len(CHANNELS), now, 0))
    for k, (dial, name, about, on, _) in enumerate(CHANNELS):
        out += dial.to_bytes(2, "little") + bytes((BARS[k % 5], 0)) + text(name, 24) + text(on, 40)
        out += text(about + " One of the twelve test channels that come with this plugin.", 160)
    return out


class Server:
    """host, port 0: any free one. start() and stop() (every connection cut) as often as you like"""
    def __init__(self, host="127.0.0.1", port=0):
        self.host, self.port = host, port
        self.color, self.size, self.now = 0, 1, 0
        self.asked = []                    # the paths asked for
        self.conns, self.http = set(), None

    @property
    def url(self): return "http://%s:%d/%s" % (self.host, self.port, CODE)

    def start(self):
        tv = self

        class H(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a): pass

            def setup(self):
                super().setup()
                tv.conns.add(self.connection)

            def finish(self):
                tv.conns.discard(self.connection)
                try: super().finish()
                except OSError: pass

            def say(self, code, body=b"", stream=False):
                self.send_response(code)
                self.send_header("Content-Type", "application/octet-stream")
                if not stream: self.send_header("Content-Length", str(len(body)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                try: self.answer()
                except OSError: pass       # (the cart hung up: another channel)

            def answer(self):
                path, _, query = self.path.partition("?")
                head, _, rest = path[1:].partition("/")
                if head != CODE: return self.say(403)
                tv.asked.append("/" + rest + ("?" + query if query else ""))
                if rest == "tv/lineup": return self.say(200, lineup())
                if rest == "tv/guide": return self.say(200, guide(tv.now))
                if not rest.startswith("tv/play/") or not rest[8:].isdigit() or int(rest[8:]) not in TITLES: return self.say(404)
                dial = int(rest[8:])
                for kv in query.split("&"):
                    k, _, v = kv.partition("=")
                    if k == "color" and v.isdigit(): tv.color = (tv.color + int(v)) % len(COLORS)
                    if k == "size" and v.isdigit(): tv.size = (tv.size + int(v)) % len(SIZES)
                tv.now = [c[0] for c in CHANNELS].index(dial)
                _, name, _, on, _ = TITLES[dial]
                words = "%s, %s" % (COLORS[tv.color], SIZES[tv.size])
                h = b"PCTS" + bytes((2, 0)) + dial.to_bytes(2, "little") + (1500).to_bytes(2, "little") + text(on or name, 54) + text("", 54) + text(words, 26)
                self.say(200, h.ljust(512, b"\0"), stream=True)
                show = Show(dial, tv.color, tv.size)
                t0 = time.monotonic()
                while True:
                    # 12 s ahead and no more, a little faster than the cart plays: this computer's network
                    # may hold megabytes, and a server that's gone would go on playing from there
                    time.sleep(max(0, t0 + (show.n - AHEAD) * PACE - time.monotonic()))
                    b = show.bank()
                    self.wfile.write(b"B\0" + len(b).to_bytes(2, "little") + b)

        class S(http.server.ThreadingHTTPServer):
            daemon_threads = True
            allow_reuse_address = True

            def handle_error(self, request, client_address): pass

        self.http = S((self.host, self.port), H)
        self.port = self.http.server_address[1]
        threading.Thread(target=self.http.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True).start()

    def stop(self):
        self.http.shutdown()
        self.http.server_close()
        for c in list(self.conns):
            try: c.shutdown(socket.SHUT_RDWR)
            except OSError: pass


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8111)
    ap.add_argument("--ptv", help="write the address file for the SD card here")
    a = ap.parse_args()
    tv = Server(a.host, a.port)
    tv.start()
    if a.ptv:
        with open(a.ptv, "w") as f: f.write(tv.url + "\n")
    print("Live TV at", tv.url, flush=True)
    try: threading.Event().wait()
    except KeyboardInterrupt: pass
