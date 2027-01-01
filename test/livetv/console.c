// console.c -- Live TV on a computer, end to end: livetv.c as it is (core 0's
// loop in the main thread), cvnet.c talking to the Parrot Wi-Fi model's
// socket, and the console in another thread: the kit's Z80 (MAME's, with the
// ColecoVision's fetch and sound chip waits) running the real quiet player
// at the console's speed. Its reads of a select go through megaserve.h's own
// on_select_q; its other reads take the byte core 1 would serve. Core 1's
// timing on the bus isn't modelled (sdk/.../test/cvshort_sim.py has some of
// it). Of the BIOS there is only its start: after the player's jp 0, or RESET,
// it reads $8000, and the cart sees that (or misses it, MISS times over, as a
// console with short reads makes likely) and goes back to the menu.
//
//   console SOCKET PTV OUT SECONDS "TIME:up,TIME:down,TIME:snap,..."
//
// OUT.csv: a line every 100 ms (level, stalls...); OUT.wav: the sound chip's
// level at each sample; OUT-TIME.vram: 16K of video RAM at each snap;
// OUT.sync: when the picture's middle turned white or black, and when the
// sound got loud or quiet, in Z80 time. STATES=1: a line for each change.
//
// "reads elsewhere" in the last line counts the console's cartridge reads
// outside $8000-$9FFF: the quiet address rule (docs/testing.md) wants none.
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define main livetv_main
#include "../../src/livetv.c"
#undef main
#include "cvnet_pvt.h"

uint8_t host_block[0x400], host_trace[0x1000];
char __end__;
static host_sio_t sio = {.gpio_in = 1u << 15};
static _Thread_local int looks;            // the Z80's thread: a select's read ends after these
host_sio_t *host_sio_at(void) {
    if (looks && !--looks) sio.gpio_in = NCART_BIT;
    return &sio;
}
static uint64_t t0_ns;
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
uint32_t time_us_32(void) { return (uint32_t)((now_ns() - t0_ns) / 1000); }
host_timer_t *host_timer(void) { static _Thread_local host_timer_t t; t.timerawl = time_us_32(); return &t; }
void busy_wait_us(uint32_t us) { usleep(us); }
static void *timer_fn(void *p) { repeating_timer_t *t = p; while (t->on) { usleep(1000); t->cb(t); } return NULL; }
bool add_repeating_timer_us(int64_t us, bool (*cb)(repeating_timer_t *), void *u, repeating_timer_t *o) {
    (void)us; (void)u;
    o->cb = cb; o->on = true;
    pthread_t t;
    return !pthread_create(&t, NULL, timer_fn, o);
}
bool cancel_repeating_timer(repeating_timer_t *t) { t->on = false; return true; }

// ---- the card: one file ----
static uint8_t ptv[512];
static uint32_t ptv_n;
bool cvsd_card_in(void) { return true; }
bool cvsd_resume(void) { return true; }
bool cvsd_init(void) { return true; }
bool cvsd_read(uint32_t lba, uint8_t *b) { (void)lba; memcpy(b, ptv, 512); return true; }
int fs_mount(fs_t *f, bool (*rd)(uint32_t, uint8_t *)) { (void)f; (void)rd; return FS_OK; }
int fs_open(fs_t *f, const fs_file_t *e) { (void)f; ((fs_file_t *)(uintptr_t)e)->size = ptv_n; return FS_OK; }
uint32_t fs_lba(fs_t *f, uint32_t s) { (void)f; (void)s; return 1; }

// ---- USB: the adapter's model on a socket ----
void cvusb_start(void) {}
void cvusb_host_now(void) {}
void cvusb_task(void) { usleep(50); }
bool cvpad_get(int n, gamepad_t *g) { (void)n; (void)g; return false; }
static int sock = -1;
uint32_t cvnet_port_id(void) { return sock >= 0; }
int cvnet_port_read(uint8_t *buf, int max, bool waiting) {
    struct pollfd p = {sock, POLLIN, 0};
    if (sock < 0 || poll(&p, 1, waiting ? 1 : 0) <= 0) return 0;
    const ssize_t n = read(sock, buf, (size_t)max);
    return n < 0 ? 0 : (int)n;
}
uint32_t cvnet_port_room(void) { return sock >= 0 ? 4096u : 0; }
bool cvnet_port_write(const uint8_t *b, uint32_t n) {
    while (n) {
        ssize_t k = write(sock, b, n);
        if (k > 0) { b += k; n -= (uint32_t)k; }
        else usleep(100);
    }
    return true;
}

// ---- the console ----
static uint8_t zrd(uint16_t a);
static uint8_t zin(uint16_t p);
static void zout(uint16_t p, uint8_t d);
#include "z80/z80.h"
#define Z80_CPUS 1
#define Z80_RD(cpu, a)        zrd(a)
#define Z80_WR(cpu, a, d)     ((void)(d), nwr++)
#define Z80_IN(cpu, port)     zin(port)
#define Z80_OUT(cpu, port, d) zout(port, d)
#define Z80_M1_CYCLES 5
#define Z80_OUT_WAIT(cpu, port) (((port) & 0xE0) == 0xE0 ? psg_wait() : 0)
static uint32_t nwr, nfar;
static int psg_wait(void) { static int k; return ++k % 3 ? 29 : 30; }   // (614 T a packet, as on the console: 438 and 6 waits)
#include "z80/z80.c"
#define ZHZ 3579545.0

static uint8_t bios[0x2000], ram[0x400], vram[0x4000], vreg[8], inv[256];
static const uint8_t *cur;
static uint32_t va;
static bool second, keymode;
static uint8_t latch, joy = 0x7F, pad = 0x7F;
static const char *out, *script;
static double secs;
static FILE *csv, *wav, *sync_f;
static uint32_t nsamp;
static double lad[3][16];
static uint8_t att[3] = {15, 15, 15};
static bool white, loud;
static double quiet_since;

static uint64_t zbase;                     // (a reset takes the Z80's own count back to 0)
static double zt(void) { return (double)(zbase + z80_total(0)) / ZHZ; }
static void zstart(uint16_t pc) {          // the Z80 from a reset, at pc
    zbase += z80_total(0);
    z80_reset(0);
    z80_regs_t r;
    z80_regs(0, &r);
    r.pc = pc;
    r.sp = 0x73B9;
    z80_set_regs(0, &r);
}
static uint8_t zrd(uint16_t a) {
    if (a < 0x8000) return 0xFF;
    nfar += a >= 0xA000;
    const uint32_t p = findex(a & 0x7FFF);
    if ((a & 0x7FC0) == 0x0FC0) {
        sio.gpio_in = p;
        looks = 14;
        cur = on_select_q(p, bm.fixed, cur, p);
        looks = 0;
        sio.gpio_in = NCART_BIT;
        return inv[bm.fixed[MEGA_INDEX(p)]];
    }
    return inv[(p & A12_BIT ? cur : bm.fixed)[MEGA_INDEX(p)]];
}
static uint8_t zin(uint16_t p) {
    if ((p & 0xE0) == 0xE0) return keymode ? pad : joy;
    if ((p & 0xE1) == 0xA1) { second = false; return 0; }
    return 0xFF;
}
static void put16(uint32_t v, FILE *f) { fputc((int)(v & 255), f); fputc((int)(v >> 8 & 255), f); }
static void sample(void) {
    const double v = lad[0][att[0]] + lad[1][att[1]] + lad[2][att[2]];
    static double mean = 1.275, env;
    if (wav) put16((uint32_t)(int)((v - 1.275) * 20000), wav);
    nsamp++;
    mean += (v - mean) * 0.0005;
    env += (fabs(v - 1.275) - env) * 0.05; // (~2 ms)
    const double t = zt();
    if (!loud && env > 0.12) { loud = true; if (t - quiet_since > 0.2) fprintf(sync_f, "%.4f loud\n", t); }
    if (loud && env < 0.04) { loud = false; quiet_since = t; }
}
static void zout(uint16_t p, uint8_t d) {
    p &= 0xE1;
    if ((p & 0xE0) == 0xE0) {
        if ((d & 0x90) == 0x90 && (d >> 5 & 3) < 3) {
            const int ch = d >> 5 & 3;
            att[ch] = d & 15;
            if (ch == 0) sample();
        } else if (d == QSILENT) { static int k; if (++k % 3 == 0) sample(); }
    } else if ((p & 0xE0) == 0x80) keymode = true;
    else if ((p & 0xE0) == 0xC0) keymode = false;
    else if (p == 0xA1) {
        if (!second) { latch = d; second = true; return; }
        second = false;
        if (d & 0x80) vreg[d & 7] = latch;
        else va = (uint32_t)(d & 0x3F) << 8 | latch;
    } else if (p == 0xA0) {
        second = false;
        vram[va] = d;
        if (va == 3 * 0x100 + 0x800 + 128 || va == 0x2000 + 3 * 0x100 + 0x800 + 128) {   // (a run in the middle of the picture)
            const uint8_t pa_ = vram[0xB80], co = vram[0x2B80];
            const bool w = (pa_ == 0xFF && co >> 4 == 15) || (pa_ == 0 && (co & 15) == 15);
            if (w != white) { white = w; fprintf(sync_f, "%.4f %s\n", zt(), w ? "white" : "black"); }
        }
        va = (va + 1) & 0x3FFF;
    }
}
static void events(double t) {
    static double off_at = -1;
    if (off_at >= 0 && t >= off_at) { joy = pad = 0x7F; off_at = -1; }
    char *e;
    if (!*script) return;
    const double at = strtod(script, &e);
    if (t < at) return;
    char w[16] = "";
    sscanf(e, ":%15[^,]", w);
    if (!strcmp(w, "up")) joy = 0x7E, off_at = t + 0.12;
    if (!strcmp(w, "down")) joy = 0x7B, off_at = t + 0.12;
    if (!strcmp(w, "left")) joy = 0x77, off_at = t + 0.12;
    if (!strcmp(w, "right")) joy = 0x7D, off_at = t + 0.12;
    if (*w == 'k') pad = (uint8_t)(0x70 | "\xA\xD\x7\xC\x2\x3\xE\x5\x1\xB"[w[1] - '0']), off_at = t + 0.12;   // (a digit)
    if (!strcmp(w, "fire")) joy = 0x3F, off_at = t + 0.12;
    if (!strcmp(w, "rfire")) pad = 0x3F, off_at = t + 0.12;
    if (!strcmp(w, "hash")) pad = 0x76, off_at = t + 0.12;
    if (!strcmp(w, "menu")) joy = 0x3F, pad = 0x39, off_at = t + 3;
    if (!strcmp(w, "reset")) zstart(0);
    if (!strcmp(w, "snap")) {
        char n[600];
        snprintf(n, sizeof n, "%s-%g.vram", out, at);
        FILE *f = fopen(n, "wb");
        fwrite(vram, 1, sizeof vram, f);
        fclose(f);
    }
    if (*w != 's') printf("%7.2f %s\n", t, w);
    while (*script && *script != ',') script++;
    if (*script) script++;
}
static void report(void) {
    const uint32_t n = nsamp * 2;
    fseek(wav, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, wav); put16(n + 36, wav); put16((n + 36) >> 16, wav);
    fwrite("WAVEfmt \x10\0\0\0\1\0\1\0", 1, 16, wav);
    const uint32_t rate = 11660;
    put16(rate, wav); put16(0, wav); put16(rate * 2, wav); put16(0, wav); put16(2, wav); put16(16, wav);
    fwrite("data", 1, 4, wav); put16(n, wav); put16(n >> 16, wav);
    fclose(wav); fclose(csv); fclose(sync_f);
    printf("console: %.1f s, %u samples (%.1f a second), selects %u, stalls %u, holds %u, late windows %u, writes to the cart %u, reads elsewhere %u, bad opcodes %u, cut banks %u, "
           "tunes %u, dry %u, lay-out %u us at most here, state %d, VDP R1 %02X\n", zt(), nsamp, nsamp / zt(), bm.selects, bm.stalls, bm.holds, q_over, nwr, nfar,
           q_stat.bad_ops, q_stat.cuts, tv.tunes, tv.dry, lay_us_max, tv.state, vreg[1]);
    fflush(stdout);
}
static void done(void) { report(); _exit(0); }
// the BIOS starts over: the header's read, seen (core 1 leaves its loop for
// the handoff, and the console parks there) or not (the player starts again)
static bool bios_start(double t) {
    static int misses = -1, tries;
    static double t0;
    if (misses < 0) { const char *m = getenv("MISS"); misses = m ? atoi(m) : 0; }
    if (!tries++) t0 = t;
    if (misses) { misses--; return false; }
    printf("%7.2f the cart saw the console start over, at try %d, %.2f s after the first\n", t, tries, t - t0);
    report();
    c1_running = false;
    menu_event = true;
    usleep(20000);
    parked = true;
    return true;
}
static void *console_fn(void *x) {
    (void)x;
    memset(bios, 0xFF, sizeof bios);
    bios[0] = 0x18; bios[1] = 0xFE;        // (the player's way out: jp 0)
    bios[0x38] = 0xC3; bios[0x39] = 0x1E; bios[0x3A] = 0x80;
    for (int p = 0; p < 0x20; p++) z80_rd_page[0][p] = bios + (p << 8);
    for (int p = 0x60; p < 0x80; p++) z80_rd_page[0][p] = z80_wr_page[0][p] = ram + ((p & 3) << 8);
    for (int v = 0; v < 256; v++) inv[perm_lut[v]] = (uint8_t)v;
    cur = bm.pin - Q_A12_IDX;
    z80_start(0);
    z80_regs_t r;
    zstart((uint16_t)(zrd(0x800A) | zrd(0x800B) << 8));
    t_commit = time_us_32();
    c1_running = true;
    const uint64_t w0 = now_ns();
    double next = 0;
    uint32_t dry_t = 0;
    while (zt() < secs) {
        z80_run(0, 3580);
        z80_regs(0, &r);
        if (r.pc < 0x20) {
            if (bios_start(zt())) return NULL;
            zstart((uint16_t)(zrd(0x800A) | zrd(0x800B) << 8));
        }
        const double t = zt();
        if (tv.state == TV_PLAY && bm.stalled) dry_t++;
        events(t);
        static int was = -1;
        static char typed_was[4];
        if (getenv("STATES") && (tv.state != was || strcmp(typed_was, typed))) {
            printf("%7.2f state %d typed '%s' ch %d card '%s' '%s'\n", t, was = tv.state, typed, cur_ch, card_line[0], card_line[1]);
            strcpy(typed_was, typed);
        }
        if (t >= next) {
            next += 0.1;
            fprintf(csv, "%.2f,%d,%d,%u,%u,%u,%u,%u,%u,%u\n", t, tv.state, cur_ch, level(), in.got, bm.play, bm.stalls, bm.holds, dry_t, tv.ms_tune);
        }
        const double ahead = t - (double)(now_ns() - w0) / 1e9;
        if (ahead > 0.0005) usleep((useconds_t)(ahead * 1e6));
    }
    done();
    return NULL;
}
void multicore_launch_core1(void (*fn)(void)) { (void)fn; pthread_t t; pthread_create(&t, NULL, console_fn, NULL); }
void multicore_reset_core1(void) {}         // (the console's thread is done by then)
void watchdog_reboot(uint32_t a, uint32_t b, uint32_t c) {
    (void)a; (void)b; (void)c;
    printf("back to the menu: %s\n", CVL_BLOCK->note);
    fflush(stdout);
    _exit(c1_running ? 1 : 0);
}

int main(int argc, char **argv) {
    if (argc < 6) return 2;
    t0_ns = now_ns();
    setvbuf(stdout, NULL, _IOLBF, 0);
    FILE *f = fopen(argv[2], "rb");
    if (!f) { perror(argv[2]); return 2; }
    ptv_n = (uint32_t)fread(ptv, 1, 512, f);
    out = argv[3];
    secs = atof(argv[4]);
    script = argv[5];
    f = fopen(LADDER, "rb");               // the console's measured levels: [[16], [16], [16]] after "amp"
    static char js[8192];
    if (!f || !fread(js, 1, sizeof js - 1, f)) { perror(LADDER); return 2; }
    char *p = strstr(js, "\"amp\"");
    for (int c = 0; c < 3; c++) for (int i = 0; i < 16; i++) { while (*p != '-' && (*p < '0' || *p > '9')) p++; lad[c][i] = strtod(p, &p); }
    char n[600];
    snprintf(n, sizeof n, "%s.csv", out); csv = fopen(n, "w");
    fprintf(csv, "t,state,ch,level,got,play,stalls,holds,dry_ms,ms_tune\n");
    snprintf(n, sizeof n, "%s.sync", out); sync_f = fopen(n, "w");
    snprintf(n, sizeof n, "%s.wav", out); wav = fopen(n, "wb");
    for (int i = 0; i < 44; i++) fputc(0, wav);
    sock = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa = {.sun_family = AF_UNIX};
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", argv[1]);
    if (connect(sock, (struct sockaddr *)&sa, sizeof sa)) { perror(argv[1]); return 2; }
    fcntl(sock, F_SETFL, O_NONBLOCK);
    cvl_t *b = CVL_BLOCK;
    b->magic = CVL_LAUNCH; b->api = CVL_API; b->seq = 1;
    strcpy(b->plugin, "parrotcart.livetv");
    strcpy(b->path, "/Live TV/PARROTTV.PTV");
    cvl_seal(b);
    return livetv_main();
}
