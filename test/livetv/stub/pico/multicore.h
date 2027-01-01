#pragma once
void multicore_launch_core1(void (*fn)(void));   // a thread
void multicore_reset_core1(void);         // (its loop ends at its next turn: console.c)
