#!/bin/sh
# gen.sh OUT -- the handoff, the pin order and the quiet player as headers
set -e
here=$(cd "$(dirname "$0")" && pwd)
rev=$here/../../sdk/firmware/revc
cd "$1"
sjasmplus --nologo --msg=war "$rev/midihello/handoff.asm"
python3 "$rev/sdplayer/bin2c.py" handoff.bin handoff_bin handoff.h
python3 "$rev/sdk/mkpins.py" pins.h
sjasmplus --nologo --msg=war --sym=quiet_av2.sym "$here/quiet_av2.asm"
python3 "$here/qgen.py" quiet_av2.bin quiet_av2.sym qkernel_av2.h
