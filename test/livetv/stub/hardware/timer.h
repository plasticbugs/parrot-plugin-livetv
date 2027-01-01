#pragma once
#include <stdint.h>
typedef struct { volatile uint32_t timerawl; } host_timer_t;
host_timer_t *host_timer(void);            // timerawl: the computer's clock, in us
#define timer_hw (host_timer())
