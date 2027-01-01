#!/bin/sh
# build.sh OUT -- the console model with the plugin in it (OUT/console) and
# the Parrot Wi-Fi adapter's model (OUT/parrotwifi-model). The player's Z80
# program is assembled when sjasmplus is here, and must be what kernel/ has:
# without sjasmplus, kernel/'s copy is used.
set -e
here=$(cd "$(dirname "$0")" && pwd)
kit=$(cd "$here/../.." && pwd)
sdk=$kit/sdk/firmware/revc
mkdir -p "$1/gen"
o=$(cd "$1" && pwd)
if command -v sjasmplus >/dev/null 2>&1; then
    sh "$kit/src/player/gen.sh" "$o/gen" >/dev/null
    for f in handoff.h qkernel_av2.h; do
        cmp "$o/gen/$f" "$here/kernel/$f" || { echo "build.sh: test/livetv/kernel/$f isn't what the sources make: copy $o/gen/$f there" >&2; exit 1; }
    done
else
    cp "$here/kernel/handoff.h" "$here/kernel/qkernel_av2.h" "$o/gen/"
    (cd "$o/gen" && python3 "$sdk/sdk/mkpins.py" pins.h)
fi
# shellcheck disable=SC2086
${CC:-cc} -O2 -g -std=gnu11 -Wall -Wextra -Wno-unknown-warning-option -Wno-unused-function -Wno-macro-redefined -Wno-stringop-truncation -Wno-format-truncation $CFLAGS \
    -DLADDER="\"$kit/tools/ladder.json\"" -DOFF_US=3000000 -DPARK_US=60000 \
    -I"$here/stub" -I"$sdk/sdk/test/stub" -I"$o/gen" -I"$kit/src/player" -I"$sdk/sdk" -I"$sdk/sdplayer" -I"$kit/lib" \
    -o "$o/console" "$here/console.c" "$sdk/sdk/cvnet.c" "$sdk/sdk/cvfont.c" -lpthread -lm
"$kit/test/wifi/build.sh" "$o/parrotwifi-model" >/dev/null
