# Live TV: Live TV on your ColecoVision, from a computer on your home network.
#
#   cmake -B build -G Ninja -DPICO_SDK_PATH=$HOME/pico-sdk
#   ninja -C build                     -> build/LIVETV.CVP
#
# and copy the .CVP into the card's /PLUGINS folder (docs/getting-started.md).
cmake_minimum_required(VERSION 3.13)
include(cmake/parrotcart.cmake)
project(live_tv C CXX ASM)
parrotcart_init()

# The same source makes the same file, whenever and wherever it's built (your
# Mac today, GitHub's release build tomorrow): __DATE__ and __TIME__ come from
# SOURCE_DATE_EPOCH, fixed here (2027-01-01).
set(BUILD_EPOCH 1798761600)
set(CMAKE_C_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env SOURCE_DATE_EPOCH=${BUILD_EPOCH})
set(CMAKE_CXX_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env SOURCE_DATE_EPOCH=${BUILD_EPOCH})

# The cart's Movies player (src/player, README.md there): its Z80 program and
# the handoff back to the menu, assembled into headers.
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN})
add_custom_command(OUTPUT ${GEN}/handoff.h ${GEN}/pins.h ${GEN}/qkernel_av2.h
    COMMAND sh ${CMAKE_CURRENT_LIST_DIR}/src/player/gen.sh ${GEN}
    DEPENDS src/player/gen.sh src/player/quiet_av2.asm src/player/qgen.py src/player/ctlgen.py
            ${PARROTCART_SDK}/midihello/handoff.asm
    VERBATIM)

# Everything is in SRAM. Core 1 runs the player's own bus loop
# (src/player/megaserve.h), so neither of the SDK's kernels is used.
add_executable(live_tv src/livetv.c ${GEN}/handoff.h ${GEN}/pins.h ${GEN}/qkernel_av2.h)
target_include_directories(live_tv PRIVATE ${GEN} src/player ${PARROTCART_SDK}/sdk ${PARROTCART_SDK}/sdplayer)
target_compile_definitions(live_tv PRIVATE PICO_CORE1_STACK_SIZE=0x400)   # (core 1's code shares scratch X)
target_link_libraries(live_tv pico_stdlib pico_multicore hardware_watchdog)
_parrotcart_common(live_tv)                # warnings, no serial console, the RAM left after the link

# The features (docs/features.md): the Wi-Fi adapter and pads on the hub, the
# PSRAM for the 10 seconds kept ahead, the card for the .PTV file.
cvcart_features(live_tv NET PADS PSRAM CARD)
cvfont_use(live_tv)                        # the 6x8 font

# The plugin (docs/plugin-rules.md): the ID is yours for good; the version
# is the release's tag without its v.
cvcart_plugin(live_tv ID parrotcart.livetv NAME "Live TV" VERSION 0.0.4 BY "Parrot Cart"
              ICON src/icon.txt README CART-README.md FILE LIVETV.CVP
              HOME "/Live TV" OPENS .ptv)
