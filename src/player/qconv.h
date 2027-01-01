// qconv.h -- Movies 1.1.3: an AV2 bank, as the movie converter wrote it,
// laid out for the quiet player (quiet_av2.asm): four 4K windows that the
// console reads at $9000-$9FFF one after another. Core 0 does it as each
// bank comes off the card (cvplay.c), and for the banks the plugin makes
// (the stall bank, a seek's repaints); test/qconv.py is the same in Python,
// and test/run.sh checks the two agree on whole movies.
//
// The packets go in in order, their opcodes rewritten to the player's
// (QOP_*: its handlers' addresses). Where a window runs out, the packet
// that would cross it becomes its W form: its bytes up to the player's
// window step at the end of this window, the rest from the start of the
// next one:
//   ADDR    A 0 lo hi d0 d1 d2 B d3 | d4 d5 d6 d7        (13 | 4)
//   CONT    A 2 | d0 d1 d2 B d3 d4 d5 d6 d7              (4 | 11)
//       or  A 2 d0 d1 d2 B d3 d4 | d5 d6 d7              (12 | 3)
//   IDLE    A 1 | B                                       (4 | 3)
// A packet goes in whole only if what's left of the window still holds the
// start of the next one (its shortest head: 13 for ADDR, 4 for CONT and
// IDLE, BANK whole), so a W form always fits. What's left over at a
// window's end (16 bytes at most: the W forms' heads are close together)
// is QFILL, which as an opcode is RST 38, the player's way back to BANK.
// The converter leaves 64 bytes of a bank's 16K unused (its selects), and
// the four movies measured (1,384 banks) fit with room to spare. One that
// didn't would be cut short with a BANK (cuts, in the stats); so would one
// with no BANK or LOOP by $FFC0.
//
// The file's opcodes: 0 ADDR, 1 IDLE, 2 CONT, 3 BANK, 4 LOOP; any other is
// BANK, as the 1.0.8 player has it (a bad opcode: the next bank).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "qkernel_av2.h"

#define QWIN      0x1000u                  // a window: $9000-$9FFF
#define QNWIN     4u
#define QDATA_END 0x3FC0u                  // a file bank's packets end before its selects
#define QFILL     0xFFu                    // unused window bytes (RST 38 as an opcode)
#define QSILENT   0xE4u                    // a PSG byte that sounds nothing (the muted noise's control)

typedef struct {
    uint32_t banks, packets, steps, waste, cuts, bad_ops;
    uint32_t waste_max, used_max;          // the most left over at a step; the most of a bank used
} qconv_stat_t;

// where a W form splits each packet type (0 ADDR, 1 IDLE, 2 CONT); 0: no W form
static inline uint32_t qconv_len(uint32_t op) { return op == 0 ? 17 : op == 2 ? 15 : op == 4 ? 4 : 7; }
static inline uint32_t qconv_need(uint32_t op) { return op == 0 ? 13 : op == 1 || op == 2 || op == 4 ? 4 : 7; }

// out: the slot as core 1 serves it (permuted, perm != 0) or a plain 16K
// with window k at k * QWIN (perm == 0, the tests)
typedef struct {
    uint8_t *dst;
    bool perm;
} qconv_out_t;

static inline void qconv_put(const qconv_out_t *o, uint32_t a, uint8_t v) {
#ifdef QCONV_NO_PERM
    o->dst[a] = v;
#else
    if (o->perm) o->dst[bindex(a)] = perm_lut[v];
    else o->dst[a] = v;
#endif
}

// bytes [from, to) of the packet at raw + i into window k at pos; its opcode (at 3) as op
static inline void qconv_copy(const qconv_out_t *o, const uint8_t *raw, uint32_t i, uint32_t from, uint32_t to,
                              uint32_t k, uint32_t pos, uint8_t op) {
    for (uint32_t j = from; j < to; j++) qconv_put(o, k * QWIN + pos + (j - from), j == 3 ? op : raw[i + j]);
}

// one bank: raw is the file's 16K (as read, not permuted)
static void qconv(const uint8_t *raw, uint8_t *dst, bool perm, qconv_stat_t *st) {
    const qconv_out_t o = {dst, perm};
    uint32_t i = 0, k = 0, pos = 0;
    st->banks++;
    for (;;) {
        uint32_t op = i + 4 <= QDATA_END ? raw[i + 3] : 3u;
        if (op > 4) { op = 3; st->bad_ops++; }
        const uint32_t L = qconv_len(op);
        if (i + L > QDATA_END) {           // no end by $FFC0: a BANK of silence
            const uint8_t bank[7] = {QSILENT, QSILENT, QSILENT, 3, QSILENT, QSILENT, QSILENT};
            qconv_copy(&o, bank, 0, 0, 7, k, pos, QOP_BANK);
            pos += 7;
            st->cuts++;
            break;
        }
        st->packets++;
        if (op >= 3) {                     // BANK, LOOP: the bank's last packet (it fits: see need)
            qconv_copy(&o, raw, i, 0, L, k, pos, op == 3 ? QOP_BANK : QOP_LOOP);
            pos += L;
            break;
        }
        uint32_t nx = i + L + 4 <= QDATA_END ? raw[i + L + 3] : 3u;
        if (nx > 4) nx = 3;
        uint32_t need = qconv_need(nx);
        if ((k == QNWIN - 1 || i + L + qconv_len(nx) > QDATA_END) && need < 7)
            need = 7;                      // room for a BANK: in the last window, or one the bank's end makes
        const uint32_t r = QWIN - pos;
        const uint8_t whole = op == 0 ? QOP_ADDR : op == 1 ? QOP_IDLE : QOP_CONT;
        if (r >= L + need) {
            qconv_copy(&o, raw, i, 0, L, k, pos, whole);
            pos += L;
        } else if (k < QNWIN - 1) {        // its W form: the head here, the tail in the next window
            uint32_t h;
            uint8_t w;
            if (op == 0) { h = 13; w = QOP_ADDRW; }
            else if (op == 1) { h = 4; w = QOP_IDLEW; }
            else if (r >= 12) { h = 12; w = QOP_CONTW4; }
            else { h = 4; w = QOP_CONTW0; }
            qconv_copy(&o, raw, i, 0, h, k, pos, w);
            for (uint32_t a = pos + h; a < QWIN; a++) qconv_put(&o, k * QWIN + a, QFILL);
            const uint32_t waste = r - h;
            st->waste += waste;
            if (waste > st->waste_max) st->waste_max = waste;
            st->steps++;
            k++;
            qconv_copy(&o, raw, i, h, L, k, 0, 0);
            pos = L - h;
        } else {                           // past the fourth window: cut short with a BANK here
            const uint8_t bank[7] = {raw[i], raw[i + 1], raw[i + 2], 3, QSILENT, QSILENT, QSILENT};
            qconv_copy(&o, bank, 0, 0, 7, k, pos, QOP_BANK);
            pos += 7;
            st->cuts++;
            break;
        }
        i += L;
    }
    const uint32_t used = k * QWIN + pos;
    if (used > st->used_max) st->used_max = used;
    for (uint32_t a = used; a < QNWIN * QWIN; a++) qconv_put(&o, a, QFILL);
}
