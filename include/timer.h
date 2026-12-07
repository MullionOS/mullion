#ifndef TIMER_H
#define TIMER_H

#include "types.h"

void     timer_init(void);
uint32_t timer_ticks(void);

/* Milliseconds since boot, which is what the MSG time field carries. */
DWORD    timer_ms(void);

#endif
