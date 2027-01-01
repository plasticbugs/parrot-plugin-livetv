// bankmap.h -- which 16K file bank the console sees at $C000-$FFFF, and
// which bank core 0 should load next.  Shared by the firmware (core 1 calls
// bm_select from its bus loop) and the host test.
//
// File layout (MegaCart): banks 0..nbanks-2 are data, bank nbanks-1 is the
// fixed bank at $8000-$BFFF.  Reading $FFC0+n selects a bank.
//
// The video kernel (megademo.asm) counts banks in an 8-bit variable and
// selects $FFC0 + (count mod 64), so a stream file may hold any number of
// banks: a select of (last n + 1) mod 64 is taken as "the next bank in the
// file" rather than bank n (so is last n + 2 in a stream: a missed select).
// Any other n is absolute, n mod nbanks; the
// kernel's restart reads $FFC0, bank 0.  For files of up to 64 banks the two
// readings agree, so ordinary MegaCart games map as usual.
//
// Banks live in a ring of RING slots (bank f in slot f % RING), plus bank 0
// pinned in its own buffer (the kernel restarts there) and the fixed bank.
// A bank that is not loaded yet is served as the stall bank: silent IDLE
// packets, then BANK.  The kernel plays it, in sync, and selects again; that
// select also looks like "next", and is taken as a retry of the bank it was
// waiting for.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifndef BM_INLINE
#define BM_INLINE static inline __attribute__((always_inline))
#endif

#ifndef RING
#define RING      16                       // (Live TV: 8, ../livetv/livetv.c)
#endif
#define BANK_SIZE 0x4000u
#define BM_NONE   0xffffffffu
#define BM_REPAINTS 2                      // a seek's repaint banks at most
#define BM_REPS   8
#define BM_PAUSED 1u                       // bm.hold: the video paused (*)
#define BM_BUSY   2u                       // ...core 0 getting a seek ready

typedef struct {
    uint32_t nbanks;                       // file banks, fixed bank last
    const uint8_t *fixed, *pin, *stall;
    const uint8_t *slot[RING];
    volatile uint32_t slot_bank[RING];     // bank held, BM_NONE while empty or being filled
    // core 1's side, read by core 0
    volatile uint32_t play;                // bank at $C000, or the one the stall waits for
    volatile bool stalled;
    volatile uint32_t selects, stalls;
    uint32_t last_n;                       // last select, BM_NONE after a header read (reset)
    // Movies 1.1's controls (ctl_av2.asm, cvplay.c's controls.h): the
    // kernel reports controller 1 in its selects, n = 32 + code (BM_CTL below).
    // Set by core 0 before core 1 serves:
    uint32_t ctl;                          // the kernel reports (else the rules above)
    uint8_t wait_lut[64];                  // per n: 1 if core 0 must see it first (a direction pressed, * down)
    // core 0 -> core 1:
    volatile uint32_t hold;                // the stall bank at each select: BM_PAUSED | BM_BUSY
    volatile uint32_t done_rep;            // wait_rep as core 0 last saw it, once it had looked at that report
    volatile uint32_t seek;                // a seek's banks left to serve: seek_n repaints, then seek_bank
    uint32_t seek_n, seek_bank;            // (core 0 writes these, seek_buf and seek_to while seek is 0)
    const uint8_t *seek_buf[BM_REPAINTS];
    const uint8_t *seek_to;                // seek_bank's buffer, loaded (the pin, or its ring slot)
    // core 1 -> core 0:
    volatile uint32_t nrep;                // reports taken
    volatile uint8_t rep[BM_REPS];         // their n, report k at rep[k % BM_REPS]
    volatile uint32_t wait_rep;            // the last report core 0 must see first: the console waits till done_rep gets there
    volatile uint32_t holds;               // selects answered with the stall bank for hold or a wait
} bankmap_t;

// play order: the data banks, then back to 0 (the kernel's LOOP)
BM_INLINE uint32_t bm_next(const bankmap_t *m, uint32_t f) {
    return f + 2 < m->nbanks ? f + 1 : 0;
}

BM_INLINE const uint8_t *bm_goto(bankmap_t *m, uint32_t want) {
    m->play = want;
    m->stalled = false;
    if (want == 0) return m->pin;
    if (want + 1 >= m->nbanks) return m->fixed;
    uint32_t s = want % RING;
    if (m->slot_bank[s] == want) return m->slot[s];
    m->stalled = true;
    m->stalls++;
    return m->stall;
}

// BM_CTL, a kernel that reports (ctl_av2.asm): n 32..61 is the next bank,
// with code n - 32 = direction + 5 * (* down) + 10 * fire buttons down, and
// so is any other n but 0 (a misread: core 0 skips its report); 0 is
// restart (bank 0). There is no counting: "next" is in every select. Each
// report goes into rep for core 0; if it needs core 0 first (wait_lut),
// the console waits for it on the stall bank. Core 0 is a millisecond or
// so behind a report, 15 at the most (a bank being read).
//
// The rest only when core 0 asks for it (bm_select_held): a seek, first
// its repaint banks (the picture at seek_bank, drawn: ~0.26 s, silent),
// then seek_bank; then, while paused or core 0 gets a seek ready (hold),
// or a report waits for core 0, the stall bank, the console waiting in
// silence on the bank it would play next.
//
// (The common path is short: the next byte after a select is the kernel's
// next opcode fetch, ~0.5 us on. test/megaserve_sim.py --ctl times it.)
BM_INLINE const uint8_t *bm_select_held(bankmap_t *m) {
    uint32_t s = m->seek;
    if (s) {
        m->play = m->seek_bank;            // (before seek: core 0 sees the new play once seek drops)
        m->seek = s - 1;
        if (s > 1) {
            m->stalled = true;             // (play is the bank it waits for)
            return m->seek_buf[m->seek_n + 1 - s];
        }
        if (!(m->hold | (m->wait_rep ^ m->done_rep))) {   // seek_bank itself, at once (core 0 loaded it)
            m->stalled = false;
            return m->seek_to;
        }
        m->stalled = true;                 // (paused: the picture's drawn, the stall bank till *)
        m->holds++;
        return m->stall;
    }
    uint32_t f = m->stalled ? m->play : m->play + 1;
    if (f + 1 >= m->nbanks) f = 0;
    if (m->hold | (m->wait_rep ^ m->done_rep)) {
        m->play = f;
        m->stalled = true;
        m->holds++;
        return m->stall;
    }
    return bm_goto(m, f);
}

BM_INLINE const uint8_t *bm_select_ctl(bankmap_t *m, uint32_t n) {
    m->last_n = n;
    m->selects++;
    if (n == 0) return bm_goto(m, 0);
    uint32_t k = m->nrep + 1;              // (report k, counting from 1)
    m->rep[k % BM_REPS] = (uint8_t)n;
    m->nrep = k;
    if (m->wait_lut[n]) m->wait_rep = k;
    if (m->hold | m->seek | (m->wait_rep ^ m->done_rep)) return bm_select_held(m);
    uint32_t f = m->stalled ? m->play : m->play + 1;
    if (f + 1 >= m->nbanks) f = 0;
    return bm_goto(m, f);
}

// a read of $FFC0+n, called once per read (core 1 waits for the read to end)
BM_INLINE const uint8_t *bm_select(bankmap_t *m, uint32_t n) {
    if (m->ctl) return bm_select_ctl(m, n);
    // n two ahead: the select before it was missed, and the console played
    // the bank it was on again; carry on with the next one.  Only for streams
    // (more than 64 banks); a smaller ROM maps every n directly.
    uint32_t d = (n - m->last_n) & 63;
    bool next = m->last_n < 64 && (d == 1 || (d == 2 && m->nbanks > 65));
    m->last_n = n;
    m->selects++;
    uint32_t want = n % m->nbanks;
    if (next) {
        uint32_t f = m->stalled ? m->play : m->play + 1;
        if (f + 1 < m->nbanks) want = f;   // past the data banks: n itself (LOOP's $FFC0 = 0)
    }
    return bm_goto(m, want);
}

// core 0: the bank to load next and its slot, nearest first in play order
// from the bank being played; BM_NONE when the ring is as full as it gets.
// A slot is only refilled when its bank is behind the player, never one the
// player is on or will reach before the bank being loaded.
static inline uint32_t bm_wanted(const bankmap_t *m, uint32_t *slot) {
    uint32_t p = m->play, claimed = 0;
    if (p != 0 && p + 1 < m->nbanks) {
        uint32_t s = p % RING;
        if (m->slot_bank[s] != p) { *slot = s; return p; }    // stalled on it
        claimed = 1u << s;
    }
    uint32_t f = p;
    for (int i = 0; i < 2 * RING; i++) {
        f = bm_next(m, f);
        if (f == p) break;                 // every bank visited
        if (f == 0) continue;              // pinned
        uint32_t s = f % RING;
        if (claimed >> s & 1) break;       // window full
        claimed |= 1u << s;
        if (m->slot_bank[s] != f) { *slot = s; return f; }
    }
    return BM_NONE;
}
