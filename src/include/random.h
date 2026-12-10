/* TomatOS - random.h
*  Random numbers that are meant to be unpredictable: TCP sequence numbers,
*  DNS ids and ports, and whatever a program asks SYS_GETRANDOM for -- TLS
*  keys first of all.
*/
#ifndef __RANDOM_H
#define __RANDOM_H

#include <typedefs.h>

/* Seeds the pool from what is known at boot: RDRAND if the processor has it,
*  the time stamp counter, the clock. Call after cpu_init(). */
extern void random_init(void);

/* One interrupt's worth of timing jitter. Called from irq_handler() for every
*  hardware interrupt, with interrupts off; costs a RDTSC and a few word
*  operations. */
extern void random_irq(uint32_t irq);

/* Anything else worth mixing in -- a MAC address, a disk serial. Credits no
*  entropy; it only makes two machines that booted identically differ.
*  Nothing calls it yet: the network driver, which knows the MAC address, is
*  the obvious first caller. Until then the pool holds only what
*  random_init() and random_irq() put there. */
extern void random_mix(const void *data, uint32_t len);

/* 1 once the generator has seen enough to be trusted: RDRAND at boot, or 256
*  interrupts' worth of timing. A few hundred milliseconds after boot on any
*  machine with a running timer. */
extern int random_ready(void);

/* len bytes from the generator, whether or not it is ready yet. The caller
*  that must not use an unseeded generator asks random_ready() first. Safe in
*  any context; it runs with interrupts off for the duration. */
extern void random_bytes(void *out, uint32_t len);

/* A random 32 bit value, the same way. */
extern uint32_t random_u32(void);

#endif
