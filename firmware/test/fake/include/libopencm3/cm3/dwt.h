#ifndef FAKE_DWT_H
#define FAKE_DWT_H
#include <stdint.h>
/* A cycle counter that moves 72 cycles (1 us) per read */
bool dwt_enable_cycle_counter();
uint32_t dwt_read_cycle_counter();
#endif
