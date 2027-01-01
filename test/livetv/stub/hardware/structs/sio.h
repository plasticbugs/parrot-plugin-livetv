#pragma once
#include <stdint.h>
typedef const volatile uint32_t io_ro_32;
typedef struct { volatile uint32_t gpio_in, gpio_out, gpio_oe_set, gpio_oe_clr; } host_sio_t;
host_sio_t *host_sio_at(void);             // (console.c: a select's read ends after a few looks at the pins)
#define sio_hw host_sio_at()
