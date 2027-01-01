# Live TV: what the cart asks for, and what it gets

Plain HTTP, GET only, one request at a time, through Parrot Wi-Fi. The plugin's
side is `src/livetv.c`. PTV (<https://github.com/plasticbugs/parrot-cart-ptv>)
is the server people use, and `test/livetv/server.py` is a small one for the
tests, with a picture and a sound made in a few lines.

## The .PTV file

One line: the base URL, `http://192.0.2.5:8111/ab12cd34` (127 characters at
most, `http://` only). The path is the pairing code: a server answers 403 to
any other. Requests are the base URL and a path below. Numbers are
little-endian, texts ASCII padded with 0 and always ending in one.

## GET /tv/lineup

6 bytes: `PCTV`, 1, how many channels (1 to 64). Then 600 bytes a
channel, in the order up and down go through them:

| Bytes | |
|---|---|
| 2 | dial number, 0 to 999. Gaps are fine |
| 1 | the name's colour, a TMS9918 colour 2 to 15 |
| 1 | flags, the first channel's count: bit 0, any number may be asked for. Bit 1, the numbers aren't shown |
| 24, 60 | name, description |
| 512 | logo, 32x32, a TMS9918 colour a nibble (left pixel high), 1 black. Shown doubled, two colours to each 4 pixels across |

## GET /tv/guide

Asked for each time the guide is opened, with nothing playing. 8 bytes:
`PCTG`, 1, how many (1 to 64), which of them is on now (from 0), 0. Then 228
bytes a channel: dial (2), the name's colour (1), 0, name (24), what's on
now (40, may be empty: else it's listed in place of the name), about the channel or the show (160, may be empty).
The one picked is asked for as a typed number is. A 404 says there is none.

## GET /tv/play/DIAL

Answered at once with 512 bytes: `PCTS`, 2, 0, dial (2), seconds left in the
show (2, 0: not shown), title (54), what's next (54), the picture's settings in words (26,
"Color detail, 3/4", shown after the minutes left), then 0s. The tuning card shows the
title from it, so send it before the conversion starts.

Then blocks, for as long as the cart reads: type (1), 0, length (2), and that
many bytes. Type `B` (0x42) is a bank. Other types are passed over.

A bank is packets, as in the cart's movies, at most 580 of them (0.1 s) and
10,236 bytes, the last one BANK. Not padded, no LOOP. The first bank starts
with a whole picture (12,288 bytes in ADDR and CONT packets).

- A packet is 614 Z80 cycles of 3,579,545 a second: 5,829.9 a second, two
  sound samples each, 11,659.8 a second. Samples are the PSG's bytes, ch2,
  ch1, ch0. Silence is `E4 E4 E4`
- `A 0 lo hi d0 d1 d2 B d3..d7` 8 bytes at a new address, `A 2 d0 d1 d2 B
  d3..d7` 8 more, `A 1 B` nothing, `A 3 B` BANK (A and B are 3 bytes)
- Pictures have no marks of their own: a frame is the bytes that change. One
  that can't be drawn in time is left out whole and the next is compared with
  what was last sent, so the sound never waits (12 a second here)

The stick's left and right change the picture. The server keeps the settings:
the cart asks for the channel again with `?color=1&size=0` on the end, how
many settings on from the present ones each is to go (round to the first
after the last). It's sent once, so a retry changes nothing.

Pace: the cart plays after 12 banks (1.2 s), then reads until it has 100 (10
s) and lets the connection wait. A server with files sends as fast as it's
taken. A live source sends as it comes: the console's clock isn't the
computer's, so over a long time the cart runs dry (it waits up to 4 s, then
asks again) or fills up (about 80 s, then asks again).

The end of the body, or 4 s with nothing left to play, shows a message and
asks again every 3 s. 25 s without 12 banks does too.

## Channel changes

The cart closes the connection and asks for the new one, 0.3 s after the last
press of the stick, 1.2 s after the last digit, at once after a third. A number not in the lineup
gets "No channel 5." and the channel before it, or with the flag above
`/tv/play/5`, and up and down go on from the channel before it.

## Trying a server without a cart

    sh test/livetv/build.sh OUT           # OUT/console and OUT/parrotwifi-model
    cd OUT
    ./parrotwifi-model --socket s.sock --online ParrotNet --join-ms 300 --rate 356000 &
    ./console s.sock YOUR.PTV run 60 "10:up,20:down,30:k1,30.4:k3,40:snap"

The model reaches 127.0.0.1 only, unless it gets `--allow HOST`. It writes
run.csv (how far ahead the cart is, every 0.1 s), run.wav (what the sound chip
plays) and run-40.vram (the console's video RAM at 40 s). `test/livetv/test.py`
turns one into a picture.

## Trying the plugin without PTV

    python3 test/livetv/server.py --host YOUR_ADDRESS --ptv PARROTTV.PTV

Put the file on the SD card and open it. There are twelve channels of test
pictures, each with a tone that changes ten times a second.
