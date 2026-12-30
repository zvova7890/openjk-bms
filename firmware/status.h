#ifndef STATUS_H
#define STATUS_H

/*
 * Console: status
 * Everything known so far on one screen: cells (min, max, delta, sum),
 * calibration, MOSFETs and protection comparators, temperatures from the
 * aux chip (latest frame, aux.h), balancer, button, uptime and heap.
 */
void status_command(int argc, char **argv);

#endif
