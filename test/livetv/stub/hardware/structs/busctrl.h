#pragma once
#include <stdint.h>
// the bus fabric's priority: livetv.c gives core 1 the first claim before it
// starts it. Here it's a register nobody reads, and the ack is always set.
typedef struct { volatile uint32_t priority, priority_ack; } host_busctrl_t;
static host_busctrl_t host_busctrl = { .priority_ack = 1 };
#define busctrl_hw (&host_busctrl)
#define BUSCTRL_BUS_PRIORITY_PROC1_BITS 0x00000010u
#define BUSCTRL_BUS_PRIORITY_ACK_BITS 0x00000001u
