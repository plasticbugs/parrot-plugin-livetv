// megaserve.h -- core 1's bus loop for video streams (a MegaCart whose banks
// come from the card as they play: bankmap.h), with its selects' records.
//
// This is sdplayer.c's serve_mega and what it calls, as build 6 has them
// (9b8fd88): the loop samples the pins once and puts the byte out at once.
// Build 7 (1234797) made it wait for two agreeing samples, and on the
// console that locked movies up after 10 to 25 s (a byte now and then too
// late for an opcode fetch); build 6's played The Beatles to its end on the
// same console (2026-11-15). The compiled code is build 6's instruction for
// instruction (test/run.sh compares it, with the game loops, against
// test/build6_loops.txt): the timing was hard won, so don't tidy it. That is why the Game Boy mode's select (gb_select) is
// still here, though nothing sets MODE_GB any more: without it on_select
// would compile differently.
//
// The includer has: bm, rom_mode (MODE_*), t_commit, LED_BIT, perm.h.
#pragma once

// ---- core 1: bus loops ------------------------------------------------------
// diagnostics: the first NSEL bank selects after the ROM starts
#define NSEL 32                            // (RAM is short)
typedef struct {
    uint32_t t, in, exit_in, spins;        // when, GPIO at detection, GPIO that ended the wait
    uint32_t prev_play, play;              // bank before and after
    uint8_t n, prev_n, prev_stalled, kind; // kind: 0 pin, 1 fixed, 2 slot, 3 stall
} sel_rec_t;
static sel_rec_t sel_rec[NSEL];
static volatile uint32_t nsel, hdr_samples;

// The console's address lines settle at different times, tens of ns apart,
// while nCART is already low (seen on the console: a stream read of $FFBF
// sampled as $FFFF on the way, A6 not yet low; a select of $FFDE first
// sampled as $FFFF; the low lines all reading 0 on the way to a refresh
// address).  So a select, header read, CHOOSE or COMMIT counts only once the
// pins hold still for CONFIRM samples (~40 ns each) with nCART low.  A
// select is followed while it settles from one select-looking value to
// another, and counts with the value it settles on.  Until then the main
// loop serves it as an ordinary read.
#define CONFIRM 3
#define PINS    (ADDR_MASK | NCART_BIT)
static volatile uint32_t rejects, reject_hist[CONFIRM + 1], short_reads, followed;
#define NREJ 8                             // (RAM is short: .bss ends just under the switch's)
static struct { uint32_t t, in, s, idx; } rej_rec[NREJ];

// RESET: the BIOS starting over reads the header ($8000), settled, which the
// video kernel never does (the left-fire exit is a jp 0, the same thing).
// Not the BIOS booting the ROM just committed, though: that reads it at 9
// us and, for an AA 55 header, again at ~252 ms.  (A quiet-bus check costs
// the MegaCart loop 6 instructions a turn, and with them it missed selects.)
#define BOOT_US    1000000

static inline __attribute__((always_inline)) void note_reject(uint32_t in, uint32_t s, uint32_t i) {
    uint32_t k = rejects;
    if (k < NREJ) { rej_rec[k].t = timer_hw->timerawl; rej_rec[k].in = in; rej_rec[k].s = s; rej_rec[k].idx = i; }
    rejects = k + 1;
    reject_hist[i < CONFIRM ? i : CONFIRM]++;
}

// the settled pins of a select, or 0 if it settles on something else. s is
// serve_mega's second look, a select too: if it agrees with in, that is the
// first of the CONFIRM samples already (so a select is taken a sample sooner
// than in build 6, though serve_mega looks twice before calling).
static inline __attribute__((always_inline)) uint32_t settle_select(uint32_t in, uint32_t s) {
    uint32_t held = 0;
    if (__builtin_expect((s & PINS) == (in & PINS), 1)) held = 1;
    else { in = s; followed++; }           // another select value: still settling
    for (uint32_t i = 0; i < 32 && held < CONFIRM; i++) {
        uint32_t s = sio_hw->gpio_in;
        if ((s & PINS) == (in & PINS)) { held++; continue; }
        if ((s & NCART_BIT) && held && (s & ADDR_MASK) == (in & ADDR_MASK)) { short_reads++; return in; }   // the read ended
        if ((s & SEL_MASK) != SEL_ADDR) { note_reject(in, s, held); return 0; }
        in = s;                            // another select value: still settling
        held = 0;
        followed++;
    }
    return held >= CONFIRM ? in : 0;
}

static inline __attribute__((always_inline)) bool settled(uint32_t in) {
    for (uint32_t i = 0; i < CONFIRM; i++)
        if ((sio_hw->gpio_in & PINS) != (in & PINS)) return false;
    return true;
}

// Game Boy mode: core 1 <-> core 0.  Reads of $FFC0-$FFEF carry the
// controller (n >> 4 = joystick, fires, keypad; n & 15 as read).  A read of
// $FFF0+seq starts a TV frame: it puts the list core 0 has ready at $C000,
// or an empty one, and each list runs once.  gb_taken is set before
// gb_ready clears, so core 0 never writes the list the console is running.
static const uint8_t *volatile gb_ready, *volatile gb_taken;
static const uint8_t *gb_empty;
static volatile uint8_t gb_rep[3] = {0x0F, 0x03, 0x0F};
static volatile uint32_t gb_frames, gb_empties;

static inline __attribute__((always_inline)) const uint8_t *gb_select(uint32_t n, const uint8_t *cur) {
    if (n < 48) {
        gb_rep[n >> 4] = (uint8_t)(n & 15);
        return cur;
    }
    const uint8_t *b = gb_ready;
    if (b) {
        gb_taken = b;
        __dmb();
        gb_ready = 0;
    } else {
        b = gb_empty;
        gb_empties = gb_empties + 1;
    }
    gb_frames = gb_frames + 1;
    return b;
}

// a read of $FFC0+n: switch, then keep serving until the read ends, so each
// select is taken once (the kernel's restart can read the same n again)
static const uint8_t *__scratch_x("serve") __attribute__((noinline, used)) on_select(uint32_t in, const uint8_t *fixed, const uint8_t *cur, uint32_t s) {
    if (!(in = settle_select(in, s))) return cur;
    uint32_t in0 = in, prev_play = bm.play, prev_n = bm.last_n, prev_st = bm.stalled, spins = 0;
    cur = rom_mode == MODE_GB ? gb_select(SELECT_N(in), cur) : bm_select(&bm, SELECT_N(in));
    do {
        in = sio_hw->gpio_in;
        const uint8_t *b = in & A14_BIT ? cur : fixed;
        sio_hw->gpio_out = (uint32_t)b[MEGA_INDEX(in)] << PD_SHIFT | LED_BIT;
        spins++;
    } while ((in & SEL_MASK) == SEL_ADDR);
    uint32_t k = nsel;
    if (k < NSEL) {
        sel_rec_t *r = &sel_rec[k];
        r->t = timer_hw->timerawl; r->in = in0; r->exit_in = in; r->spins = spins;
        r->prev_play = prev_play; r->play = bm.play; r->n = (uint8_t)SELECT_N(in0);
        r->prev_n = (uint8_t)prev_n; r->prev_stalled = (uint8_t)prev_st;
        r->kind = cur == bm.pin ? 0 : cur == fixed ? 1 : cur == bm.stall ? 3 : 2;
        nsel = k + 1;
    }
    return cur;
}

// $8000, settled: the BIOS reading the header.  True if it is starting over
static bool __scratch_x("serve") __attribute__((noinline, used)) on_header(uint32_t in) {
    if (!settled(in)) return false;
    bm.last_n = BM_NONE;
    hdr_samples++;
    return timer_hw->timerawl - t_commit > BOOT_US;
}

// A sample that looks like a select ($FFC0-$FFFF) but isn't one: the first
// sample of a stream read as nCART falls, seen as $FFFF, with the real
// address on the next (the console's log, 2026-11-24: ~3 a bank select on
// the new cart, ~1.3 on the old). Build 6 sent it straight to on_select,
// whose call and first sample take ~50 cycles and whose way out ~65 more:
// ~0.75 us of the bank's $FFFF byte ($FF) on the pins, past the ~0.45 us
// the Z80 gives a read from nCART's fall. So each one was a wrong byte (a
// spot in the picture; at an opcode, the kernel's restart). serve_mega now
// looks once more first, and serves the second sample's byte at once if it
// is no select (test/megaserve_sim.py: no wrong bytes, where build 6's loop
// gives one each time). A real select costs the second look (5 cycles),
// and saves on_select a sample: that look counts as the first of its
// CONFIRM (settle_select), so it is taken ~9 cycles sooner than in build 6.
static volatile uint32_t false_selects;

// One sample of the pins, and the byte out at once: nothing may go between
// the two (CVSERVE.md, "Movies and the Game Boy"). A spoiled sample can't
// switch a bank: on_select and on_header take an address only on three
// matching samples, and serve_mega calls on_select only on two.
//
// In assembly so that the loop stays build 6's, instruction for instruction
// (the compiler re-allocated it around the second look: one more
// instruction between the sample and the byte). Lines 1: to the ldmia are
// build 6's as compiled from the C below; test/loopcmp.py checks them.
//   for (;;) {
//       uint32_t in = sio_hw->gpio_in;
//       const uint8_t *b = in & A14_BIT ? cur : fixed;
//       sio_hw->gpio_out = (uint32_t)b[MEGA_INDEX(in)] << PD_SHIFT | LED_BIT;
//       if ((in & SEL_MASK) == SEL_ADDR) {
//           uint32_t s = sio_hw->gpio_in;
//           if ((s & SEL_MASK) == SEL_ADDR) cur = on_select(in, fixed, cur, s);
//           else { serve s as above; false_selects++; }
//       } else if (!(in & PINS) && on_header(in)) return;
//   }
#ifdef CVPLAY_HOST                         // (test/host_play.c on the Mac: the same, in C)
static void serve_mega(void) {
    const uint8_t *fixed = bm.fixed, *cur = bm.pin;
    for (;;) {
        uint32_t in = sio_hw->gpio_in;
        const uint8_t *b = in & A14_BIT ? cur : fixed;
        sio_hw->gpio_out = (uint32_t)b[MEGA_INDEX(in)] << PD_SHIFT | LED_BIT;
        if ((in & SEL_MASK) == SEL_ADDR) {
            uint32_t s = sio_hw->gpio_in;
            if ((s & SEL_MASK) == SEL_ADDR) cur = on_select(in, fixed, cur, s);
            else {
                b = s & A14_BIT ? cur : fixed;
                sio_hw->gpio_out = (uint32_t)b[MEGA_INDEX(s)] << PD_SHIFT | LED_BIT;
                false_selects++;
            }
        } else if (!(in & PINS) && on_header(in)) return;
    }
}
#else
_Static_assert(SEL_MASK == 0xfda8u && SEL_ADDR == 0x7da8u && A14_BIT == 0x100u && PD_SHIFT == 16 &&
               LED_BIT == 0x2000000u && MEGA_INDEX(0xffffu) == 0x3fffu && PINS == 0xffffu,
               "serve_mega's assembly has these as numbers");
static void __scratch_x("serve") __attribute__((naked, noinline, aligned(4))) serve_mega(void) {
    __asm volatile(
        "       stmdb   sp!, {r4, r5, r6, r7, r8, lr}\n"
        "       mov.w   r6, #0xd0000000\n"     // SIO
        "       movw    r5, #0xfda8\n"         // SEL_MASK
        "       movw    r4, #0x7da8\n"         // SEL_ADDR
        "       ldr     r3, 8f\n"
        "       ldrd    r7, r8, [r3, #4]\n"    // fixed, cur = bm.fixed, bm.pin
        "1:     ldr     r0, [r6, #4]\n"        // in = the pins
        "       tst.w   r0, #256\n"
        "       ite     eq\n"
        "       moveq   r2, r7\n"
        "       movne   r2, r8\n"
        "       lsrs    r3, r0, #1\n"
        "       and.w   r3, r3, #16128\n"
        "       uxtb    r1, r0\n"
        "       orrs    r3, r1\n"
        "       ldrb    r3, [r2, r3]\n"
        "       and.w   r2, r0, r5\n"
        "       lsls    r3, r3, #16\n"
        "       orr.w   r3, r3, #33554432\n"
        "       cmp     r2, r4\n"
        "       str     r3, [r6, #16]\n"       // its byte out
        "       uxth    r3, r0\n"
        "       beq.n   3f\n"                  // a select, it seems
        "       cmp     r3, #0\n"
        "       bne.n   1b\n"
        "       bl      on_header\n"
        "       cmp     r0, #0\n"
        "       beq.n   1b\n"
        "       ldmia.w sp!, {r4, r5, r6, r7, r8, pc}\n"
        "3:     ldr     r3, [r6, #4]\n"        // s: a second look
        "       and.w   r2, r3, r5\n"
        "       cmp     r2, r4\n"
        "       bne.n   4f\n"
        "       mov     r2, r8\n"
        "       mov     r1, r7\n"
        "       bl      on_select\n"           // on_select(in, fixed, cur, s)
        "       mov     r8, r0\n"
        "       b.n     1b\n"
        "4:     tst.w   r3, #256\n"            // no select: its byte, now
        "       ite     eq\n"
        "       moveq   r2, r7\n"
        "       movne   r2, r8\n"
        "       lsrs    r0, r3, #1\n"
        "       and.w   r0, r0, #16128\n"
        "       uxtb    r1, r3\n"
        "       orrs    r0, r1\n"
        "       ldrb    r0, [r2, r0]\n"
        "       lsls    r0, r0, #16\n"
        "       orr.w   r0, r0, #33554432\n"
        "       str     r0, [r6, #16]\n"
        "       ldr     r3, 9f\n"
        "       ldr     r2, [r3]\n"
        "       adds    r2, #1\n"
        "       str     r2, [r3]\n"            // false_selects++
        "       b.n     1b\n"
        "       .align  2\n"
        "8:     .word   bm\n"
        "9:     .word   false_selects\n");
}
#endif

// ---- Movies 1.1.3: the quiet player's loop ---------------------------------
// The quiet player (quiet_av2.asm, qconv.h) keeps every read in /8000: its
// code at $8000-$8FFF from the fixed buffer, the stream at $9000-$9FFF from
// one 4K window of the bank being played, picked by A12 (GPIO 11) where
// serve_mega picks by A14. Its selects are $8FC0-$8FFF: A6-A11 high, A12-A14
// low (QSEL_ADDR). n = 0 is the window step, to the bank's next window: no
// bankmap, no record, the pointer only. Any other n is a bank select as
// bm_select_ctl has them, with n = 1 for the restart (the quiet player's
// $8FC1; bankmap's 0). A window is served as a pointer: window k of a bank
// is its 16K at bank offset k * $1000 (index bits A12, A13: q_off[k], from
// core 0), and cur is that less A12's index bit, as the console's index has
// it set. Core 0 lays the banks out so (qconv.h).
//
// serve_quiet is serve_mega's assembly with those three changes (A12 for
// A14, QSEL_ADDR for SEL_ADDR, on_select_q), and on_select_q is on_select's
// with settle_select_q: test/loopcmp.py keeps them as they are
// (kept_loops.txt) and test/qserve_sim.py times them against the quiet
// player's bus cycles.
#define QSEL_ADDR (BIT(6) | BIT(7) | BIT(8) | BIT(9) | BIT(10) | BIT(11))   // $8FC0-$8FFF
#define A12_BIT   BIT(12)
#define Q_A12_IDX (1u << (GPIO_A12 < 8 ? GPIO_A12 : GPIO_A12 - 1))           // A12's bit in MEGA_INDEX
#define Q_NWIN    4
static const uint8_t *q_bank;              // the bank being played (its buffer)
static uint32_t q_win;                     // ...its window
static uint32_t q_off[Q_NWIN];             // window k's index offset (core 0: bindex(k * $1000))
static volatile uint32_t q_steps, q_over, q_spins_max;

static inline __attribute__((always_inline)) uint32_t settle_select_q(uint32_t in, uint32_t s) {
    uint32_t held = 0;
    if (__builtin_expect((s & PINS) == (in & PINS), 1)) held = 1;
    else { in = s; followed++; }
    for (uint32_t i = 0; i < 32 && held < CONFIRM; i++) {
        uint32_t s = sio_hw->gpio_in;
        if ((s & PINS) == (in & PINS)) { held++; continue; }
        if ((s & NCART_BIT) && held && (s & ADDR_MASK) == (in & ADDR_MASK)) { short_reads++; return in; }
        if ((s & SEL_MASK) != QSEL_ADDR) { note_reject(in, s, held); return 0; }
        in = s;
        held = 0;
        followed++;
    }
    return held >= CONFIRM ? in : 0;
}

static const uint8_t *__scratch_x("serve") __attribute__((noinline, used)) on_select_q(uint32_t in, const uint8_t *fixed, const uint8_t *cur, uint32_t s) {
    if (!(in = settle_select_q(in, s))) return cur;
    uint32_t n = SELECT_N(in), spins = 0;
    if (n == 0) {                          // the window step: the bank's next window
        uint32_t w = q_win + 1;
        if (__builtin_expect(w < Q_NWIN, 1)) cur = q_bank + q_off[w] - Q_A12_IDX;
        else { q_bank = bm.stall; w = 0; cur = bm.stall - Q_A12_IDX; q_over = q_over + 1; }   // (one too many: the stall bank, then the next)
        q_win = w;
        do {
            in = sio_hw->gpio_in;
            const uint8_t *b = in & A12_BIT ? cur : fixed;
            sio_hw->gpio_out = (uint32_t)b[MEGA_INDEX(in)] << PD_SHIFT | LED_BIT;
            spins++;
        } while ((in & SEL_MASK) == QSEL_ADDR);
        q_steps = q_steps + 1;
        if (spins > q_spins_max) q_spins_max = spins;
        return cur;
    }
    uint32_t in0 = in, prev_play = bm.play, prev_n = bm.last_n, prev_st = bm.stalled;
    const uint8_t *b0 = bm_select_ctl(&bm, n == 1 ? 0 : n);
    if (b0 == fixed) b0 = bm.stall;        // (never with the controls: bm_goto's end of the file)
    q_bank = b0;
    q_win = 0;
    cur = b0 - Q_A12_IDX;
    do {
        in = sio_hw->gpio_in;
        const uint8_t *b = in & A12_BIT ? cur : fixed;
        sio_hw->gpio_out = (uint32_t)b[MEGA_INDEX(in)] << PD_SHIFT | LED_BIT;
        spins++;
    } while ((in & SEL_MASK) == QSEL_ADDR);
    uint32_t k = nsel;
    if (k < NSEL) {
        sel_rec_t *r = &sel_rec[k];
        r->t = timer_hw->timerawl; r->in = in0; r->exit_in = in; r->spins = spins;
        r->prev_play = prev_play; r->play = bm.play; r->n = (uint8_t)n;
        r->prev_n = (uint8_t)prev_n; r->prev_stalled = (uint8_t)prev_st;
        r->kind = b0 == bm.pin ? 0 : b0 == bm.stall ? 3 : 2;
        nsel = k + 1;
    }
    return cur;
}

#ifdef CVPLAY_HOST
static void serve_quiet(void) {
    const uint8_t *fixed = bm.fixed, *cur = bm.pin - Q_A12_IDX;
    for (;;) {
        uint32_t in = sio_hw->gpio_in;
        const uint8_t *b = in & A12_BIT ? cur : fixed;
        sio_hw->gpio_out = (uint32_t)b[MEGA_INDEX(in)] << PD_SHIFT | LED_BIT;
        if ((in & SEL_MASK) == QSEL_ADDR) {
            uint32_t s = sio_hw->gpio_in;
            if ((s & SEL_MASK) == QSEL_ADDR) cur = on_select_q(in, fixed, cur, s);
            else {
                b = s & A12_BIT ? cur : fixed;
                sio_hw->gpio_out = (uint32_t)b[MEGA_INDEX(s)] << PD_SHIFT | LED_BIT;
                false_selects++;
            }
        } else if (!(in & PINS) && on_header(in)) return;
    }
}
#else
_Static_assert(QSEL_ADDR == 0x7428u && A12_BIT == 0x800u && Q_A12_IDX == 0x400u,
               "serve_quiet's assembly has these as numbers");
static void __scratch_x("serve") __attribute__((naked, noinline, aligned(4))) serve_quiet(void) {
    __asm volatile(
        "       stmdb   sp!, {r4, r5, r6, r7, r8, lr}\n"
        "       mov.w   r6, #0xd0000000\n"     // SIO
        "       movw    r5, #0xfda8\n"         // SEL_MASK
        "       movw    r4, #0x7428\n"         // QSEL_ADDR
        "       ldr     r3, 8f\n"
        "       ldrd    r7, r8, [r3, #4]\n"    // fixed, cur = bm.fixed, bm.pin
        "       sub.w   r8, r8, #1024\n"       // ...less A12's index bit (window 0)
        "1:     ldr     r0, [r6, #4]\n"        // in = the pins
        "       tst.w   r0, #2048\n"           // A12
        "       ite     eq\n"
        "       moveq   r2, r7\n"
        "       movne   r2, r8\n"
        "       lsrs    r3, r0, #1\n"
        "       and.w   r3, r3, #16128\n"
        "       uxtb    r1, r0\n"
        "       orrs    r3, r1\n"
        "       ldrb    r3, [r2, r3]\n"
        "       and.w   r2, r0, r5\n"
        "       lsls    r3, r3, #16\n"
        "       orr.w   r3, r3, #33554432\n"
        "       cmp     r2, r4\n"
        "       str     r3, [r6, #16]\n"       // its byte out
        "       uxth    r3, r0\n"
        "       beq.n   3f\n"                  // a select, it seems
        "       cmp     r3, #0\n"
        "       bne.n   1b\n"
        "       bl      on_header\n"
        "       cmp     r0, #0\n"
        "       beq.n   1b\n"
        "       ldmia.w sp!, {r4, r5, r6, r7, r8, pc}\n"
        "3:     ldr     r3, [r6, #4]\n"        // s: a second look
        "       and.w   r2, r3, r5\n"
        "       cmp     r2, r4\n"
        "       bne.n   4f\n"
        "       mov     r2, r8\n"
        "       mov     r1, r7\n"
        "       bl      on_select_q\n"         // on_select_q(in, fixed, cur, s)
        "       mov     r8, r0\n"
        "       b.n     1b\n"
        "4:     tst.w   r3, #2048\n"           // no select: its byte, now
        "       ite     eq\n"
        "       moveq   r2, r7\n"
        "       movne   r2, r8\n"
        "       lsrs    r0, r3, #1\n"
        "       and.w   r0, r0, #16128\n"
        "       uxtb    r1, r3\n"
        "       orrs    r0, r1\n"
        "       ldrb    r0, [r2, r0]\n"
        "       lsls    r0, r0, #16\n"
        "       orr.w   r0, r0, #33554432\n"
        "       str     r0, [r6, #16]\n"
        "       ldr     r3, 9f\n"
        "       ldr     r2, [r3]\n"
        "       adds    r2, #1\n"
        "       str     r2, [r3]\n"            // false_selects++
        "       b.n     1b\n"
        "       .align  2\n"
        "8:     .word   bm\n"
        "9:     .word   false_selects\n");
}
#endif
