// livetv.c -- Live TV: a movie stream with no end, from a computer on the
// home network (the PTV app, PROTOCOL.md) through Parrot Wi-Fi, with channel
// up and down. It is the cart's Movies player (player/: quiet_av2.asm,
// megaserve.h, bankmap.h, qconv.h, as they are) with the network where the
// card was:
//
//   the adapter -> cvnet_get()'s sink -> the PSRAM ring (NRING banks, as
//     they came) -> qconv -> bankmap's ring of RING banks in SRAM -> core 1 -> the console
//
// Banks count up for ever. A channel gets the next RING * k as its first, so
// "bank f" is one thing only, and tuning is Movies' seek: the console is
// held on the stall bank (silence, the picture as it is), is given two
// repaint banks with the tuning card, and then waits on the stall bank for
// the channel's first bank. The channel's first picture is a whole one.
//
//   PRE banks here (1 s): it plays. The rest is let in until FULL banks are
//   here (10 s): then the adapter isn't read, which holds the computer back,
//   so the console's clock sets the pace.
//   Dry for DRY_US, or the fetch ends: the card with what's wrong, and the
//   channel is asked for again every RETRY_US.
//
// Everything runs from SRAM (no XIP), so the QMI is the PSRAM's alone.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/watchdog.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/busctrl.h"
#include "perm.h"
#include "htrace.h"
#include "cvlaunch.h"
#include "cvsd.h"
#include "handoff.h"
#define RING 8                             // (bankmap.h's, 16 in Movies: the PSRAM is behind it here)
#include "bankmap.h"
#include "cvusb.h"
#include "cvpad.h"
#include "cvnet.h"
#include "cvhome.h"
#include "cvfont.h"

#define LED_BIT     (1u << PICO_DEFAULT_LED_PIN)
#ifndef OFF_US
#define OFF_US      50000
#define PARK_US     60000
#endif
#define WATCH_US    100
#define PARK_GIVE_UP_US  20000000
#define ENTRY_GIVE_UP_US 5000000
#define IDX_8001    (1u << GPIO_A0)

#define SLOT      0x2800u                  // a bank in the PSRAM: its length (4 bytes), then its packets (0.1 s at most)
#define NRING     800u                     // of them: 7.8 MB, about 80 s
#define PRE       12u                      // banks here before a channel plays: 1.2 s
#define FULL      100u                     // ...and enough: 10 s
#define MAX_CH    64
#define DRY_US    4000000u                 // nothing to play this long: the card
#define RETRY_US  3000000u
#define SETTLE_US 300000u                  // the stick left alone this long: ask for the channel
#define DIGIT_US  1200000u                 // ...the keypad, after a digit
#define NONE_US   1500000u                 // "No channel 5" stays this long

static uint8_t __uninitialized_ram(hand_img)[0x8000] __attribute__((aligned(4)));
static uint8_t __uninitialized_ram(fixed_buf)[BANK_SIZE] __attribute__((aligned(4)));
static uint8_t __uninitialized_ram(pin_buf)[BANK_SIZE] __attribute__((aligned(4)));
static uint8_t __uninitialized_ram(stall_buf)[BANK_SIZE] __attribute__((aligned(4)));
static uint8_t __uninitialized_ram(ring_buf)[RING][BANK_SIZE] __attribute__((aligned(4)));
static uint8_t __uninitialized_ram(paint_buf)[BM_REPAINTS][BANK_SIZE] __attribute__((aligned(4)));
static uint8_t __uninitialized_ram(raw_bank)[BANK_SIZE] __attribute__((aligned(4)));
static uint8_t card[0x3000];               // the tuning card: patterns, then colours

enum { MODE_FLAT, MODE_MEGA, MODE_GB };
static bankmap_t bm;
static volatile int rom_mode = MODE_MEGA;
static volatile bool c1_running, menu_event, parked;
static volatile uint32_t t_commit;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"   // (serve_mega: the loop of the older movies, not used here)
#include "megaserve.h"
#pragma GCC diagnostic pop
#include "qconv.h"

// ---- core 1 (as in the cart's Movies) ---------------------------------------------------------------
static ht_unperm_t ht_u;
static void __attribute__((noinline)) __not_in_flash_func(serve_traced)(const uint8_t *img, int p) {
    ht_phase_t *ph = &HTR->ph[p];
    uint32_t taken = p == HT_Y_RESET ? 0 : ~0u, park_n = 0;
    for (;;) {
        uint32_t in = sio_hw->gpio_in;
        sio_hw->gpio_out = (uint32_t)img[in & 0x7fffu] << PD_SHIFT | LED_BIT;
        uint32_t pins = in & (ADDR_MASK | NCART_BIT);
        if (pins & NCART_BIT) { taken = ~0u; continue; }
        if (pins == taken) continue;
        if ((sio_hw->gpio_in & (ADDR_MASK | NCART_BIT)) != pins) continue;
        if (p == HT_Y_BOOT) {
            if ((sio_hw->gpio_in & (ADDR_MASK | NCART_BIT)) != pins) continue;
        }
        taken = pins;
        uint32_t off = ht_off(&ht_u, pins), t = timer_hw->timerawl;
        if (off == 0) {
            ht_hdr(ph, t, img[0]);
            if (p == HT_Y_BOOT) return;
            continue;
        }
        ht_bus(ph, t, off, img[pins & 0x7fffu]);
        if (!ht_park_read(off)) park_n = park_n > 4 ? park_n - 4 : 0;
        else if (p == HT_Y_RESET && ++park_n == HT_PARKED) parked = true;
    }
}
static void __scratch_x("serve") __attribute__((noreturn)) core1_main(void) {
    save_and_disable_interrupts();
    serve_traced(hand_img, HT_Y_BOOT);
    t_commit = timer_hw->timerawl;
    c1_running = true;
    serve_quiet();
    menu_event = true;
    c1_running = false;
    serve_traced(hand_img, HT_Y_RESET);
    for (;;) tight_loop_contents();
}

// ---- the console's power (as in the cart's Movies) --------------------------------------------------
static volatile bool driving, off_event, serving;
static repeating_timer_t watch_timer;
static uint32_t last_high, led_bit = LED_BIT;
static void watch(uint32_t t) {
    uint32_t in = sio_hw->gpio_in | sio_hw->gpio_in | sio_hw->gpio_in | sio_hw->gpio_in;
    if (!serving) last_high = t;
    else if (in & NCART_BIT) {
        last_high = t;
        if (!driving) { sio_hw->gpio_oe_set = PD_MASK | led_bit; driving = true; }
    } else if (t - last_high > OFF_US) {
        sio_hw->gpio_oe_clr = PD_MASK;
        driving = false;
        off_event = true;
    }
}
static bool watch_cb(repeating_timer_t *rt) { (void)rt; watch(timer_hw->timerawl); return true; }

static void __attribute__((noreturn)) to_menu(const char *note) {
    multicore_reset_core1();
    cancel_repeating_timer(&watch_timer);
    sio_hw->gpio_oe_clr = PD_MASK;
    cvl_t *b = CVL_BLOCK;
    if (cvl_ok(b)) cvl_return(b, note);
    watchdog_reboot(0, 0, 1);
    for (;;) tight_loop_contents();
}

// ---- the PSRAM ring ----------------------------------------------------------------------
#ifdef CVPLAY_HOST
static uint32_t host_psram[NRING * SLOT / 4];
#define PSR ((volatile uint32_t *)host_psram)
static bool psr_init(void) { return true; }
#else
#include "cvpsram.h"
#define PSR CVPSRAM_UNCACHED
static bool psr_init(void) { return cvpsram_init(); }
#endif

// The channel being fetched. Its stream is a header, then blocks: a type
// ('B' a bank), 0, a length (2), and that many bytes (PROTOCOL.md).
// Core 0 does it all: the sink runs in cvnet_poll().
#define HEAD_LEN 512u
static struct {
    uint32_t base;                         // its first bank's number
    uint32_t banks;                        // whole banks here
    uint32_t next;                         // the next bank to lay out, from base
    uint32_t got;                          // stream bytes
    uint8_t blk[4];                        // the block's header
    uint32_t at, len;                      // ...how far into the block, header included; its bytes
    uint32_t word;                         // the bytes of a word not whole yet
    uint8_t head[HEAD_LEN];
    uint32_t nhead;
    bool full, bad;
} in;

static bool take(const uint8_t *d, uint32_t n) {   // stream bytes into the ring, a word at a time
    in.got += n;
    while (n) {
        if (in.at < 4) {
            in.blk[in.at++] = *d++;
            n--;
            if (in.at < 4) continue;
            in.len = in.blk[2] | (uint32_t)in.blk[3] << 8;
            in.word = 0;
            if (in.blk[0] == 'B' && in.len > SLOT - 4) { in.bad = true; return false; }
            if (in.blk[0] == 'B' && in.banks + 1 >= in.next + NRING) { in.full = true; return false; }   // (tuned again)
        }
        volatile uint32_t *slot = PSR + in.banks % NRING * (SLOT / 4);
        const bool bank = in.blk[0] == 'B';
        const uint32_t left = in.len + 4 - in.at;
        if (bank && !(in.at & 3) && n >= 4 && left >= 4) {
            uint32_t w, k = (n < left ? n : left) / 4;
            for (uint32_t i = 0; i < k; i++, d += 4) { memcpy(&w, d, 4); slot[in.at / 4 + i] = w; }
            in.at += k * 4;
            n -= k * 4;
        } else if (left && n) {
            const uint32_t sh = 8 * (in.at & 3);
            in.word = (sh ? in.word : 0) | (uint32_t)*d++ << sh;
            n--;
            in.at++;
            if (bank && (!(in.at & 3) || left == 1)) slot[(in.at - 1) / 4] = in.word;
        }
        if (in.at == in.len + 4) {         // (any other block is passed over)
            if (bank) { slot[0] = in.len; in.banks++; }
            in.at = 0;
        }
    }
    return true;
}
static bool play_sink(void *ctx, const uint8_t *d, uint32_t n) {
    (void)ctx;
    if (in.nhead < HEAD_LEN) {
        uint32_t k = HEAD_LEN - in.nhead < n ? HEAD_LEN - in.nhead : n;
        memcpy(in.head + in.nhead, d, k);
        in.nhead += k;
        d += k;
        n -= k;
        if (in.nhead == HEAD_LEN && (memcmp(in.head, "PCTS", 4) || in.head[4] != 2)) { in.bad = true; return false; }
    }
    return !n || take(d, n);
}
static inline uint32_t have(void) { return in.banks; }

static qconv_stat_t q_stat;
static uint32_t lay_us, lay_us_max;
// one bank from the PSRAM into the console's ring, if there's room and one is here
static bool feed(void) {
    uint32_t s, f = bm_wanted(&bm, &s);
    if (f == BM_NONE || f < in.base || f - in.base >= have()) return false;
    const uint32_t t0 = time_us_32(), k = f - in.base;
    bm.slot_bank[s] = BM_NONE;
    __dmb();
    const volatile uint32_t *p = PSR + k % NRING * (SLOT / 4);
    uint32_t *w = (uint32_t *)raw_bank;
    const uint32_t len = p[0] < SLOT - 4 ? p[0] : SLOT - 4;
    for (uint32_t i = 0; i < (len + 3) / 4; i++) w[i] = p[i + 1];
    static const uint8_t end[7] = {QSILENT, QSILENT, QSILENT, 3, QSILENT, QSILENT, QSILENT};
    memcpy(raw_bank + len, end, sizeof end);   // (a bank with no BANK of its own ends here)
    qconv(raw_bank, ring_buf[s], true, &q_stat);
    __dmb();
    bm.slot_bank[s] = f;
    in.next = k + 1;
    lay_us = time_us_32() - t0;
    if (lay_us > lay_us_max) lay_us_max = lay_us;
    return true;
}
// banks here the console hasn't had yet
static uint32_t level(void) {
    const uint32_t p = bm.play, at = p < in.base ? 0 : p - in.base;
    return have() > at ? have() - at : 0;
}

// ---- the lineup ----------------------------------------------------------------------------
typedef struct {
    uint16_t dial;
    uint8_t colour, flags;                 // (the first one's flags: CH_ANY)
    char name[24], desc[60];
    uint8_t logo[512];                     // 32x32, a colour a nibble
} chan_t;
_Static_assert(sizeof(chan_t) == 600, "PROTOCOL.md's channel record");
#define CH_ANY 1u                          // any number may be asked for, a channel here or not
#define CH_NONUM 2u                        // the lineup's numbers mean nothing to anybody: not shown
static chan_t chans[MAX_CH];
static uint32_t nchan, lineup_n;
static uint8_t lineup_head[6];
static int cur_ch;
static bool lineup_sink(void *ctx, const uint8_t *d, uint32_t n) {
    (void)ctx;
    for (uint32_t i = 0; i < n; i++, lineup_n++) {
        if (lineup_n < 6) lineup_head[lineup_n] = d[i];
        else if (lineup_n - 6 < sizeof chans) ((uint8_t *)chans)[lineup_n - 6] = d[i];
    }
    return true;
}
static bool lineup_ok(void) {
    if (lineup_n < 6 || memcmp(lineup_head, "PCTV", 4) || lineup_head[4] != 1 || !lineup_head[5]) return false;
    nchan = lineup_head[5] < MAX_CH ? lineup_head[5] : MAX_CH;
    if (lineup_n < 6 + nchan * sizeof(chan_t)) { nchan = 0; return false; }
    for (uint32_t i = 0; i < nchan; i++) chans[i].name[23] = chans[i].desc[59] = 0;
    return true;
}

// the guide: what the channels are, asked for each time it's opened (PROTOCOL.md)
typedef struct {
    uint16_t dial;
    uint8_t colour, flags;
    char name[24], now[40], info[160];
} guide_t;
_Static_assert(sizeof(guide_t) == 228, "PROTOCOL.md's guide record");
#define G_ROWS 10
static guide_t guide[MAX_CH];
static uint32_t nguide, guide_n;
static uint8_t guide_head[8];
static int g_cur;
static bool guide_sink(void *ctx, const uint8_t *d, uint32_t n) {
    (void)ctx;
    for (uint32_t i = 0; i < n; i++, guide_n++) {
        if (guide_n < 8) guide_head[guide_n] = d[i];
        else if (guide_n - 8 < sizeof guide) ((uint8_t *)guide)[guide_n - 8] = d[i];
    }
    return true;
}
static bool guide_ok(void) {
    nguide = 0;
    if (guide_n < 8 || memcmp(guide_head, "PCTG", 4) || guide_head[4] != 1 || !guide_head[5]) return false;
    const uint32_t k = guide_head[5] < MAX_CH ? guide_head[5] : MAX_CH;
    if (guide_n < 8 + k * sizeof(guide_t)) return false;
    for (uint32_t i = 0; i < k; i++) guide[i].name[23] = guide[i].now[39] = guide[i].info[159] = 0;
    g_cur = guide_head[6] < k ? guide_head[6] : 0;
    nguide = k;
    return true;
}

// ---- the tuning card -------------------------------------------------------------------------
static inline uint32_t at_xy(int x, int y) { return (uint32_t)(y / 8 * 256 + (x / 8) * 8 + y % 8); }
static uint8_t card_bg = 1;
static void card_text(int x, int y, const char *s, int scale, uint8_t fg) {   // 6x8 letters, 1 or 2 times
    for (; *s && x + CVFONT_W * scale <= 256; s++, x += CVFONT_W * scale) {
        const uint8_t *g = cvfont[(uint8_t)*s >= 32 && (uint8_t)*s < 127 ? *s - 32 : '?' - 32];
        for (int r = 0; r < 8 * scale; r++)
            for (int c = 0; c < CVFONT_W * scale; c++) {
                const uint32_t a = at_xy(x + c, y + r);
                if (g[r / scale] >> (7 - c / scale) & 1) card[a] |= (uint8_t)(0x80 >> ((x + c) & 7));
                card[0x1800 + a] = (uint8_t)(fg << 4 | card_bg);
            }
    }
}
static void card_logo(int x, int y, const uint8_t *logo) {   // doubled: 64x64, two colours to 4 of its pixels
    for (int ly = 0; ly < 32; ly++)
        for (int cx = 0; cx < 8; cx++) {
            uint8_t p[4], n0 = 0, a = 1, b = 1;
            for (int i = 0; i < 4; i++) p[i] = logo[ly * 16 + cx * 2 + i / 2] >> (i & 1 ? 0 : 4) & 15;
            for (int i = 0; i < 4; i++) {  // the two seen most
                uint8_t n = 0;
                for (int j = 0; j < 4; j++) n += p[j] == p[i];
                if (n > n0) { n0 = n; a = p[i]; }
            }
            n0 = 0;
            for (int i = 0; i < 4; i++) {
                uint8_t n = 0;
                for (int j = 0; j < 4; j++) n += p[j] == p[i];
                if (p[i] != a && n > n0) { n0 = n; b = p[i]; }
            }
            uint8_t bits = 0;
            for (int i = 0; i < 4; i++) if (p[i] != a) bits |= (uint8_t)(0xC0 >> (2 * i));
            for (int r = 0; r < 2; r++) {
                const uint32_t v = at_xy(x + cx * 8, y + ly * 2 + r);
                card[v] = bits;
                card[0x1800 + v] = (uint8_t)(b << 4 | a);
            }
        }
}
static char card_line[2][64];              // what it says under the channel
static char typed[4];                      // the digits typed so far
static int other = -1;                     // CH_ANY: a number typed that is no channel in the lineup
static bool guide_on;
static void card_words(int x, int y, int y1, const char *s, int wide, uint8_t fg) {   // in lines of `wide`, broken at spaces
    for (; *s && y < y1; y += 10) {
        char l[48];
        int n = (int)strlen(s), k = n < wide ? n : wide;
        if (n > wide) { while (k && s[k] != ' ') k--; if (!k) k = wide; }
        memcpy(l, s, (size_t)k);
        l[k] = 0;
        card_text(x, y, l, 1, fg);
        s += k;
        while (*s == ' ') s++;
    }
}
static void guide_draw(void) {             // ten channels, and below them more about the one picked
    char l[48];
    const int page = g_cur / G_ROWS, pages = ((int)nguide + G_ROWS - 1) / G_ROWS;
    card_text(8, 4, "GUIDE", 1, 11);
    snprintf(l, sizeof l, "%d of %d", page + 1, pages);
    card_text(248 - 6 * (int)strlen(l), 4, l, 1, 14);
    for (int r = 0; r < G_ROWS && page * G_ROWS + r < (int)nguide; r++) {
        const guide_t *g = &guide[page * G_ROWS + r];
        const int y = 16 + r * 11;
        const bool cur = page * G_ROWS + r == g_cur;
        if (cur) {
            card_bg = 4;
            for (int i = -1; i < 10; i++) for (int x = 0; x < 256; x += 8) card[0x1800 + at_xy(x, y + i)] = 0xF4;
        }
        snprintf(l, sizeof l, "%3u", g->dial);
        card_text(8, y, l, 1, cur ? 15 : 14);
        snprintf(l, sizeof l, "%.36s", g->now[0] ? g->now : g->name);   // (the show, if the computer knows it)
        card_text(32, y, l, 1, cur ? 15 : g->colour > 1 && g->colour < 16 ? g->colour : 15);
        card_bg = 1;
    }
    const guide_t *g = &guide[g_cur];
    int y = 130;
    if (g->now[0]) { card_text(8, y, g->name, 1, 7); y += 11; }
    card_words(8, y, y > 130 ? 171 : 170, g->info, 40, 14);
    card_text(8, 182, "Fire: watch  Left, right: page  #: back", 1, 5);
}
static void card_draw(void) {
    memset(card, 0, 0x1800);
    memset(card + 0x1800, 0x11, 0x1800);
    if (guide_on) { guide_draw(); return; }
    if (*typed || other >= 0) {
        char num[16];
        if (*typed) snprintf(num, sizeof num, "%s_", typed);
        else snprintf(num, sizeof num, "%d", other);
        card_text(96, 32, num, 2, 15);
    } else if (nchan) {
        const chan_t *c = &chans[cur_ch];
        char num[8];
        snprintf(num, sizeof num, "%u", c->dial);
        card_logo(16, 32, c->logo);
        if (!(chans[0].flags & CH_NONUM)) card_text(96, 32, num, 2, 15);
        card_text(96, 56, c->name, 1, c->colour > 1 ? c->colour : 15);
        // its description, in lines of 24
        const char *s = c->desc;
        for (int y = 72; *s && y < 96; y += 10) {
            char l[25];
            int n = (int)strlen(s), k = n < 24 ? n : 24;
            if (n > 24) { while (k && s[k] != ' ') k--; if (!k) k = 24; }
            memcpy(l, s, (size_t)k);
            l[k] = 0;
            card_text(96, y, l, 1, 14);
            s += k;
            while (*s == ' ') s++;
        }
    } else card_text(16, 40, "LIVE TV", 2, 15);
    card_text(16, 120, card_line[0], 1, 15);
    card_text(16, 134, card_line[1], 1, 14);
}

// the card as BM_REPAINTS banks (as Movies paints its time bar)
static uint8_t *pb;
static uint32_t pa;
static void put(uint8_t v) { pb[pa++] = v; }
static void put_addr(uint32_t va, const uint8_t *v) {
    put(QSILENT); put(QSILENT); put(QSILENT);
    put(0x00);
    put((uint8_t)va);
    put((uint8_t)((va >> 8 & 0x3F) | 0x40));
    for (int k = 0; k < 3; k++) put(v[k]);
    put(QSILENT); put(QSILENT); put(QSILENT);
    for (int k = 3; k < 8; k++) put(v[k]);
}
static void put_bank_end(void) {
    put(QSILENT); put(QSILENT); put(QSILENT);
    put(0x03);
    put(QSILENT); put(QSILENT); put(QSILENT);
    while (pa < BANK_SIZE) put(0);
}
static void card_paint(void) {
    card_draw();
    for (uint32_t p = 0; p < BM_REPAINTS; p++) {
        pb = raw_bank;
        pa = 0;
        for (uint32_t c = p * 768 / BM_REPAINTS; c < (p + 1) * 768 / BM_REPAINTS; c++) {
            put_addr(c * 8, card + c * 8);
            put_addr(0x2000 + c * 8, card + 0x1800 + c * 8);
        }
        put_bank_end();
        qconv_stat_t st = {0};
        qconv(raw_bank, paint_buf[p], true, &st);
    }
}

// ---- what's on ---------------------------------------------------------------------------------
static char base_url[128], url[176];
static uint32_t step_color, step_size;     // the picture's settings, asked to go this many on with the next channel
enum { TV_NET, TV_LINEUP, TV_DIGITS, TV_NONE, TV_TUNE, TV_FILL, TV_PLAY, TV_WAIT, TV_GASK, TV_GGET, TV_GUIDE };
static struct {
    int state;
    bool want_card;                        // the card is to be shown (again)
    uint32_t holds0;                       // ...once the console is on the stall bank: bm.holds then
    bool holding, titled;
    uint32_t t_press, t_ask, t_dry, t_retry;
    uint32_t t_change;                     // the stick's press, for the log
    uint32_t tunes, retunes, dry, ms_tune, level_min, level_max;
} tv;

// (now is the loop's: a time noted since is a little ahead of it)
static inline bool past(uint32_t now, uint32_t t, uint32_t us) { return (int32_t)(now - t) > (int32_t)us; }
static void hold(bool on) {
    if (on && !(bm.hold & BM_BUSY)) tv.holds0 = bm.holds;
    bm.hold = on ? bm.hold | BM_BUSY : bm.hold & ~BM_BUSY;
}
static void say(const char *a, const char *b) {
    snprintf(card_line[0], sizeof card_line[0], "%.40s", a);
    snprintf(card_line[1], sizeof card_line[1], "%.40s", b);
    tv.want_card = true;
    hold(true);
}
// the card to the console, once it is on the stall bank and no card is on its way
static void card_task(void) {
    if (!tv.want_card || bm.seek || bm.holds == tv.holds0) return;
    card_paint();
    for (uint32_t i = 0; i < BM_REPAINTS; i++) bm.seek_buf[i] = paint_buf[i];
    bm.seek_n = BM_REPAINTS;
    bm.seek_bank = in.base;
    bm.seek_to = stall_buf;                // (never served: the hold is on till the card is through)
    __dmb();
    tv.holds0 = bm.holds;                  // (the next card, or the channel, waits for a stall after this one)
    bm.seek = BM_REPAINTS + 1;
    tv.want_card = false;
}

// a new channel's banks: none of the old ones' numbers
static void fresh(void) {
    const uint32_t top = bm.play > in.base + have() ? bm.play : in.base + have();
    in.base = (top / RING + 2) * RING;
    in.banks = in.got = in.next = in.nhead = in.at = 0;
    in.full = in.bad = false;
    for (uint32_t s = 0; s < RING; s++) bm.slot_bank[s] = BM_NONE;   // (the console is held: it reads none of them)
    tv.titled = false;
}

static void tune(int step) {               // the stick, or a retry (0)
    const uint32_t now = time_us_32();
    *typed = 0;
    if (step) other = -1;
    if (step && nchan) {
        cur_ch = (int)((cur_ch + step + (int)nchan) % (int)nchan);
        tv.t_change = now;
    }
    tv.t_press = now;
    tv.state = TV_TUNE;
    cvnet_cancel();
    say("Tuning in...", "");
}

static void picture(uint32_t *step) {      // the stick's left and right: the computer keeps the settings (PROTOCOL.md)
    ++*step;
    tune(0);
    tv.t_change = tv.t_press;
    say("Changing the picture...", "");
}

static void digits_done(void);
static void digit(int d) {                  // the keypad: up to 3 digits, then a pause
    const size_t n = strlen(typed);
    if (n < 3) { typed[n] = (char)('0' + d); typed[n + 1] = 0; }
    tv.t_press = time_us_32();
    tv.state = TV_DIGITS;
    cvnet_cancel();
    if (n >= 2) digits_done();             // (three: there are no more to wait for)
    else say("", "");
}
static void digits_done(void) {
    const int want = atoi(typed), was = cur_ch;
    const uint32_t pressed = tv.t_press;
    cur_ch = -1;
    for (uint32_t i = 0; i < nchan; i++) if (chans[i].dial == want) cur_ch = (int)i;
    other = -1;
    if (cur_ch < 0) {
        cur_ch = was;
        if (!(chans[0].flags & CH_ANY)) {  // no such channel: say so, then the one that was on
            *typed = 0;
            char no[24];
            snprintf(no, sizeof no, "No channel %d.", want);
            tv.t_press = time_us_32();
            tv.state = TV_NONE;
            say(no, "");
            return;
        }
        other = want;
    }
    tune(0);
    tv.t_change = pressed;
}

static void guide_open(void) {
    *typed = 0;
    cvnet_cancel();
    tv.state = TV_GASK;
    say("Opening the guide...", "");
}
static void guide_close(int dial) {        // to the channel picked, or -1: the one that was on
    guide_on = false;
    if (dial < 0) { tune(0); tv.t_change = tv.t_press; return; }
    snprintf(typed, sizeof typed, "%u", (unsigned)dial % 1000u);
    tv.t_press = time_us_32();
    cvnet_cancel();
    digits_done();
}
static void guide_move(int by) {           // (the last page can be a short one)
    const int n = (int)nguide;
    if (by == 1 || by == -1) g_cur = (g_cur + by + n) % n;
    else g_cur = g_cur + by < 0 ? 0 : g_cur + by >= n ? n - 1 : g_cur + by;
    say("", "");
}

static const char *net_words(void) {       // what the adapter lacks, NULL when it's online
    cvnet_wifi_t w;
    if (!cvnet_adapter()) return "Plug Parrot Wi-Fi into the USB hub.";
    if (!cvnet_wifi(&w) || w.state == CVNET_WIFI_JOINING) return "Joining your Wi-Fi...";
    if (w.state == CVNET_WIFI_NONE) return "Set up Wi-Fi in Online Updater first.";
    if (w.state != CVNET_WIFI_ONLINE) return "Parrot Wi-Fi can't join your network.";
    return NULL;
}
static void trouble(const char *what) {
    cvnet_job_t j;
    if (cvnet_job(&j) == CVNET_E_ADAPTER && (j.http == 403 || j.http == 404)) what = "The computer refused: a new LIVETV.PTV?";
    tv.state = TV_WAIT;
    tv.t_retry = time_us_32();
    tv.retunes++;
    say(what, "Is the computer sending? Trying again.");
}

static void tv_task(uint32_t now) {
    static const char *said;
    const char *net = net_words();
    if (net) {                             // no network: say so, once
        if (net != said) { cvnet_cancel(); say(net, ""); }
        said = net;
        guide_on = false;
        tv.state = TV_NET;
        return;
    }
    said = NULL;
    cvnet_job_t j;
    const int r = cvnet_job(&j);
    switch (tv.state) {
    case TV_NET:
        if (r == CVNET_BUSY) return;
        if (nchan) { tune(0); return; }
        lineup_n = 0;
        snprintf(url, sizeof url, "%s/tv/lineup", base_url);
        if (cvnet_get(url, lineup_sink, NULL, 6 + MAX_CH * sizeof(chan_t)) == CVNET_BUSY) {
            tv.state = TV_LINEUP;
            tv.t_ask = now;
            say("Asking the computer for its channels...", base_url);
        }
        return;
    case TV_LINEUP:
        if (r == CVNET_BUSY) return;
        if (r == CVNET_OK && lineup_ok()) { tv.t_change = now; tune(0); }
        else trouble("The computer isn't answering.");
        return;
    case TV_GASK:
        if (r == CVNET_BUSY) return;
        guide_n = 0;
        snprintf(url, sizeof url, "%s/tv/guide", base_url);
        if (cvnet_get(url, guide_sink, NULL, 8 + sizeof guide) == CVNET_BUSY) tv.state = TV_GGET;
        return;
    case TV_GGET:
        if (r == CVNET_BUSY) return;
        if (r == CVNET_OK && guide_ok()) { guide_on = true; tv.state = TV_GUIDE; say("", ""); return; }
        tv.t_press = now;
        tv.state = TV_NONE;
        say("There's no guide for this.", "");
        return;
    case TV_GUIDE:
        return;
    case TV_DIGITS:
        if (past(now, tv.t_press, DIGIT_US)) digits_done();
        return;
    case TV_NONE:
        if (past(now, tv.t_press, NONE_US)) { tv.t_change = now; tune(0); }
        return;
    case TV_WAIT:
        if (past(now, tv.t_retry, RETRY_US)) tv.state = TV_NET;
        return;
    case TV_TUNE:                          // the stick still, the old fetch gone, the console held: ask
        if (tv.tunes && !past(now, tv.t_press, SETTLE_US)) return;
        if (r == CVNET_BUSY || tv.want_card || bm.seek) return;
        fresh();
        snprintf(url, sizeof url, "%s/tv/play/%u", base_url, other >= 0 ? (unsigned)other : chans[cur_ch].dial);
        if (step_color || step_size) {
            const size_t k = strlen(url);
            snprintf(url + k, sizeof url - k, "?color=%lu&size=%lu", (unsigned long)step_color, (unsigned long)step_size);
        }
        if (cvnet_get(url, play_sink, NULL, 0xFFFFFFFFu) != CVNET_BUSY) return;
        step_color = step_size = 0;
        tv.tunes++;
        tv.t_ask = now;
        tv.state = TV_FILL;
        return;
    case TV_FILL:
        if (in.nhead == HEAD_LEN && !tv.titled) {
            tv.titled = true;
            in.head[12 + 53] = 0;
            in.head[118 + 25] = 0;
            char mins[40];
            const uint32_t left = (in.head[8] | (uint32_t)in.head[9] << 8);
            if (!left) snprintf(mins, sizeof mins, "%s", (const char *)in.head + 118);   // (a web page has no end)
            else snprintf(mins, sizeof mins, "%lu min left%s%s", (unsigned long)((left + 59) / 60), in.head[118] ? "  " : "", (const char *)in.head + 118);
            say((const char *)in.head + 10, mins);
            tv.state = TV_FILL;
        }
        if (r != CVNET_BUSY) { trouble("The computer isn't answering."); return; }
        if (past(now, tv.t_ask, 25000000)) { cvnet_cancel(); trouble("The channel isn't coming."); return; }
        if (have() < PRE || tv.want_card || bm.seek) return;
        if (bm.play != in.base) {          // (the card named another base, or none was shown: the console is told this one)
            tv.want_card = true;
            return;
        }
        while (feed()) ;
        tv.ms_tune = (now - tv.t_change) / 1000;
        tv.level_min = ~0u;
        tv.level_max = 0;
        tv.t_dry = 0;
        hold(false);
        tv.state = TV_PLAY;
        printf("channel %u: %lu ms from the stick to its first bank\n", chans[cur_ch].dial, (unsigned long)tv.ms_tune);
        return;
    case TV_PLAY: {
        const uint32_t l = level();
        if (l < tv.level_min) tv.level_min = l;
        if (l > tv.level_max) tv.level_max = l;
        if (in.full) { tv.t_change = now; tune(0); return; }   // (the console fell 80 s behind: join again)
        if (l || !bm.stalled) { tv.t_dry = 0; return; }
        if (!tv.t_dry) { tv.t_dry = now | 1; tv.dry++; }
        if (past(now, tv.t_dry, DRY_US) || r != CVNET_BUSY) {
            cvnet_cancel();
            tv.t_change = now;
            trouble("The computer stopped sending.");
        }
        return;
    }
    }
}

// ---- the console's reports and the pads. The player's report is n = $E0 +
// T13[the stick] + T2[the keypad]; Movies' tables have no digits, so these
// are Live TV's own: T13 the direction pressed (left 1, right 2, up 3, down
// 4), else 5 for left fire; T2 5 for right fire, 6 for * with it, 12 to 21 the
// digits, 26 #. So 1 to 4 is the stick alone, 5 a fire button, 10 both, 11
// both with *. (A digit with the stick moved can pass for another digit, and
// 9 with left fire for #.) --------------------------------
static bool exit_taken;
static void take_exit(void) {              // the kernel's own way out, at its next bank switch
    if (exit_taken || !c1_running || timer_hw->timerawl - t_commit <= BOOT_US) return;
    fixed_buf[bindex(QAV2_EXIT)] = perm_lut[0xC3];
    __dmb();
    exit_taken = true;
}
static void press(int step) {
    if (tv.state == TV_GUIDE) guide_move(-step);   // (up is the row above)
    else if (nchan > 1 && tv.state >= TV_DIGITS && tv.state < TV_GASK) tune(step);
}
static void set_picture(uint32_t *step) {
    if (tv.state == TV_GUIDE) guide_move(step == &step_color ? -G_ROWS : G_ROWS);
    else if (nchan && tv.state >= TV_TUNE && tv.state < TV_GASK) picture(step);
}
static void hash(void) {                   // the guide, and out of it
    if (tv.state >= TV_GASK) guide_close(-1);
    else if (nchan && tv.state >= TV_DIGITS) guide_open();
}
static void fire(void) { if (tv.state == TV_GUIDE) guide_close(guide[g_cur].dial); }
static void controls(uint32_t now) {
    static uint32_t done, pad_prev;
    static int last_d = -1;
    static bool first = true, pad_seen, fire_was, hash_was;
    static cvhome_t home_c, home_p;
    const uint32_t w = bm.wait_rep;
    __dmb();
    const uint32_t n = bm.nrep;
    if (n - done > BM_REPS) done = n - BM_REPS;
    while (done != n) {
        const uint32_t c = (uint32_t)bm.rep[++done % BM_REPS] - 32;
        if (c >= 30) continue;             // (a misread select)
        const int d = c >= 12 && c < 22 ? (int)c - 12 : -1;
        const bool f = c == 5 || c == 10, h = c == 26;
        if (first) { first = false; last_d = d; fire_was = f; hash_was = h; continue; }
        if (c == 3) press(1);
        if (c == 4) press(-1);
        if (c == 1) set_picture(&step_color);
        if (c == 2) set_picture(&step_size);
        if (f && !fire_was) fire();
        if (h && !hash_was) hash();
        fire_was = f;
        hash_was = h;
        if (d >= 0 && d != last_d && nchan && tv.state >= TV_DIGITS) { guide_on = false; digit(d); }
        last_d = d;
        if (cvhome_step(&home_c, now, c == 11)) take_exit();
    }
    __dmb();
    bm.done_rep = w;
    uint32_t b = 0;
    bool any = false;
    for (int i = 0; i < CVPAD_MAX; i++) {
        gamepad_t p;
        if (cvpad_get(i, &p)) { b |= p.buttons; any = true; }
    }
    const uint32_t down = pad_seen ? b & ~pad_prev : 0;
    pad_prev = b;
    pad_seen = any;
    if (down & GP_UP) press(1);
    if (down & GP_DOWN) press(-1);
    if (down & GP_LEFT) set_picture(&step_color);
    if (down & GP_RIGHT) set_picture(&step_size);
    if (down & (GP_SOUTH | GP_EAST)) fire();
    if (down & (GP_WEST | GP_NORTH)) hash();
    if (cvhome_step(&home_p, now, (b & CVHOME_PAD) == CVHOME_PAD)) take_exit();
}

// ---- the start -----------------------------------------------------------------------------------
static bool open_ptv(void) {               // LIVETV.PTV: the computer's address, http://...
    static fs_t fs;
    static fs_file_t f;
    static uint8_t sec[512];
    const cvl_t *b = CVL_BLOCK;
    if (!cvl_ok(b) || b->magic != CVL_LAUNCH || !b->path[0]) return false;
    cvsd_launched_file(b, &f);
    if (!cvsd_card_in() || (!cvsd_resume() && !cvsd_init())) return false;
    if (fs_mount(&fs, cvsd_read) != FS_OK || fs_open(&fs, &f) != FS_OK) return false;
    const uint32_t lba = fs_lba(&fs, 0);
    if (!lba || !cvsd_read(lba, sec)) return false;
    uint32_t n = 0;
    while (n < f.size && n < sizeof base_url - 1 && sec[n] > ' ' && sec[n] < 127) { base_url[n] = (char)sec[n]; n++; }
    while (n && base_url[n - 1] == '/') n--;
    base_url[n] = 0;
    return !strncmp(base_url, "http://", 7) && n > 7;
}

static void images(void) {
    build_luts();
    for (uint32_t a = 0; a < BANK_SIZE; a++) fixed_buf[bindex(a)] = perm_lut[a < QAV2_LEN ? qav2_image[a] : QFILL];
    static const int8_t keys[16] = {-1, 8, 4, 5, -1, 7, -1, 2, -1, -1, 0, 9, 3, 1, 6, -1};   // (the keypad's lines)
    static const uint8_t dirs[16] = {[8] = 1, [2] = 2, [1] = 3, [4] = 4};
    for (uint32_t i = 0; i < 256; i++) {
        const uint32_t k = i & 15;
        fixed_buf[bindex(0xD00 + i)] = perm_lut[keys[k] >= 0 ? 12 + keys[k] : k == 6 ? 26 : i & 0x40 ? 0 : k == 9 ? 6 : k == 15 ? 5 : 0];
        fixed_buf[bindex(0xE00 + i)] = perm_lut[0xE0 + (dirs[k] ? dirs[k] : i & 0x40 ? 0 : 5)];
    }
    for (uint32_t a = 0; a < BANK_SIZE; a++) {   // the stall bank: 32 silent IDLEs, BANK
        const uint32_t k = a % 7, p = a / 7;
        raw_bank[a] = k != 3 ? QSILENT : p < 32 ? 0x01 : 0x03;
    }
    qconv_stat_t st = {0};
    qconv(raw_bank, stall_buf, true, &st);
    qconv(raw_bank, pin_buf, true, &st);   // bank 0: nothing on yet
    for (uint32_t w = 0; w < Q_NWIN; w++) q_off[w] = bindex(w * QWIN);
    memset(&bm, 0, sizeof bm);
    bm.nbanks = 0x7FFFFFFFu;               // (no end)
    bm.fixed = fixed_buf;
    bm.pin = pin_buf;
    bm.stall = stall_buf;
    bm.last_n = BM_NONE;
    bm.ctl = 1;
    for (uint32_t s = 0; s < RING; s++) { bm.slot[s] = ring_buf[s]; bm.slot_bank[s] = BM_NONE; }
    q_bank = bm.pin;
    q_win = 0;
    gb_empty = pin_buf;
    in.base = RING;
    memset(hand_img, perm_lut[0xC7], sizeof hand_img);
    hand_img[0] = perm_lut[qav2_image[0]];
    hand_img[IDX_8001] = perm_lut[qav2_image[1]];
    for (uint32_t i = 0; i < 4; i++) hand_img[findex(0x24 + i)] = perm_lut[(uint8_t)"PLAY"[i]];
}

int main(void) {
#ifndef CVPLAY_HOST
    __asm volatile ("cpsie i" ::: "memory");
#endif
    for (uint p = 0; p < 15; p++) { gpio_init(p); gpio_disable_pulls(p); }
    gpio_init(NCART_PIN);
    gpio_disable_pulls(NCART_PIN);
    gpio_pull_down(NCART_PIN);
    for (uint p = PD_SHIFT; p < PD_SHIFT + 8; p++) gpio_init(p);
    gpio_init(PICO_DEFAULT_LED_PIN);
    images();
    ht_init(false);
    ht_clear(HT_Y_BOOT);
    ht_clear(HT_Y_RESET);
    ht_unperm_init(&ht_u, addr_line);
    if (cvl_light_off(CVL_BLOCK)) led_bit = 0;
    if (!psr_init()) to_menu("The cart's PSRAM isn't answering");
    if (!open_ptv()) to_menu("Open LIVETV.PTV from the card");
    cvusb_start();
    cvusb_host_now();
    add_repeating_timer_us(-WATCH_US, watch_cb, NULL, &watch_timer);
    __dmb();
    busctrl_hw->priority = BUSCTRL_BUS_PRIORITY_PROC1_BITS;
    while (!(busctrl_hw->priority_ack & BUSCTRL_BUS_PRIORITY_ACK_BITS)) tight_loop_contents();
    hold(true);
    multicore_launch_core1(core1_main);
    const uint32_t irq = save_and_disable_interrupts();
    serving = true;
    watch(timer_hw->timerawl);
    restore_interrupts(irq);

    const uint32_t t_serve = time_us_32();
    uint32_t t_menu = 0;
    bool handoff_in = false, titled = false;
    for (;;) {
        const uint32_t now = time_us_32();
        if (c1_running && !handoff_in) {   // the handoff, for RESET
            handoff_in = true;
            for (uint32_t a = 2; a < HANDOFF_BIN_LEN; a++) hand_img[findex(a)] = perm_lut[handoff_bin[a]];
        }
        if (off_event) to_menu(NULL);
        if (!handoff_in && !menu_event && now - t_serve > ENTRY_GIVE_UP_US) to_menu("The console didn't start it");
        cvusb_task();
        if (menu_event) {                  // RESET, or the way out: the menu once the console is parked
            if (!t_menu) { t_menu = now | 1; cvnet_cancel(); }
            cvnet_poll();
            if (parked) to_menu(NULL);
            const int32_t since = (int32_t)(now - t_menu);
            if (!titled && since > PARK_US) {
                titled = true;
                hand_img[0] = perm_lut[0xAA];
                hand_img[IDX_8001] = perm_lut[0x55];
            }
            if (since > PARK_GIVE_UP_US) to_menu(NULL);
            continue;
        }
        if (tv.state != TV_PLAY || level() < FULL) cvnet_poll();   // (else the adapter's kept waiting, and the computer with it)
        if (!c1_running) continue;
        controls(now);
        card_task();
        tv_task(now);
        if (tv.state == TV_PLAY) feed();
    }
}
