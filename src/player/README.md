# src/player: the movie player

These files are from the cart's own firmware, where they play movies from the
SD card (Movies 1.1.9), by the Parrot Cart contributors, MIT. They are copies
of the cart's, byte for byte. The timing in `megaserve.h` was worked out on
real consoles, so please leave its loops as they are.

| File | What |
|---|---|
| `quiet_av2.asm` | the program the ColecoVision runs: two sound samples and up to 8 bytes of picture in each packet. It reads the cart at $8000-$9FFF only |
| `megaserve.h` | core 1's loop, which answers the console's reads (`serve_quiet`, `on_select_q`). `serve_mega` is the one for older movies, and isn't used here |
| `bankmap.h` | which bank the console gets next |
| `qconv.h` | lays a bank out for the player |
| `qgen.py`, `ctlgen.py` | make the player's header, with the tables for the controller |
| `gen.sh` | runs them for the build. This one is Live TV's own |

Their comments name files that are only in the cart's repository, such as
`cvplay.c`, `CVSERVE.md`, `test/loopcmp.py` and `test/qcheck.py`.
