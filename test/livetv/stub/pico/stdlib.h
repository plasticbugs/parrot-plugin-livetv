// stand-ins for what livetv.c takes from the Pico SDK, on a computer. The
// console's bus is two words another thread works (sio_hw), the timer the
// computer's clock, core 1 a thread, the launch block and the handoff trace
// ordinary memory.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
typedef unsigned int uint;
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#define CVPLAY_HOST 1
#define PICO_DEFAULT_LED_PIN 25
#define PICO_ERROR_TIMEOUT (-1)
#define __uninitialized_ram(x) x
#define __scratch_x(name)
#define __not_in_flash_func(f) f
#define __dmb() __sync_synchronize()
static inline void tight_loop_contents(void) {}

extern uint8_t host_block[0x400], host_trace[0x1000];
#define CVL_BLOCK ((cvl_t *)host_block)
#define HT_ADDR ((uintptr_t)host_trace)
extern char __end__;

uint32_t time_us_32(void);
void busy_wait_us(uint32_t us);
static inline void gpio_init(uint p) { (void)p; }
static inline void gpio_disable_pulls(uint p) { (void)p; }
static inline void gpio_pull_down(uint p) { (void)p; }
static inline void stdio_init_all(void) {}
int getchar_timeout_us(uint32_t us);

typedef struct repeating_timer repeating_timer_t;
struct repeating_timer { bool (*cb)(repeating_timer_t *); volatile bool on; };
bool add_repeating_timer_us(int64_t us, bool (*cb)(repeating_timer_t *), void *user, repeating_timer_t *out);
bool cancel_repeating_timer(repeating_timer_t *t);
