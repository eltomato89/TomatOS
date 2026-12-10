/* TomatOS - random.c
*  Desc: a random number generator meant to be unpredictable.
*
*  WHY NOW. Until this file the kernel's "random" numbers -- TCP initial
*  sequence numbers, DNS ids and source ports -- were a hash of the MAC
*  address, the wall clock and the uptime. tcp.c and dns.c said so plainly
*  and named themselves as the places to change "when this kernel grows a
*  real random source". TLS is what makes it grow one: a TLS client's keys
*  are only as secret as the numbers they are made from, and a hash of the
*  uptime is something an attacker can enumerate.
*
*  THE DESIGN is the usual one, small:
*    - A POOL of sixteen words collects unpredictable input. The main input
*      is timing: every hardware interrupt mixes in the low word of the time
*      stamp counter. The timer, the keyboard, the mouse and the network
*      card are driven by clocks and people the processor's cycle counter
*      knows nothing about, so the low bits of the count at which each one
*      arrives are noise. Where the processor has RDRAND, its output goes
*      in as well, at boot and at every reseed. At boot the CMOS clock and
*      the time stamp counter go in too. That is all: random_mix() is there
*      for per-machine constants such as the MAC address, but nothing calls
*      it yet, so today the MAC address is NOT part of the pool.
*    - A KEY of 32 bytes drives ChaCha20, whose output is what callers get.
*      The pool is folded into the key whenever enough new events have
*      arrived, through ChaCha20 itself so that the key never contains pool
*      words in the clear.
*    - FAST KEY ERASURE: after every request the next block of output
*      becomes the new key. Whoever reads the kernel's memory afterwards
*      learns nothing about what was handed out before.
*
*  HOW GOOD IS IT. With RDRAND (the ThinkPad; any Intel since Ivy Bridge)
*  it is as good as the processor's generator. Without it -- QEMU's default
*  processor -- it rests on interrupt timing, which under emulation is the
*  host's scheduling noise. The generator counts as ready after 256
*  interrupts, a quarter of a second after the timer starts. That is enough
*  for TLS session keys in a hobby system and it is not a certified random
*  source, and this comment is the place that says so.
*
*  ChaCha20 is integer arithmetic only -- additions, xors and rotations --
*  which is why it can live in a kernel built with -mgeneral-regs-only.
*/

#include <system.h>
#include <stdio.h>
#include <cpu.h>
#include <random.h>

#define POOL_WORDS	16

/* Interrupts' worth of timing before the generator counts as seeded when
*  there is no RDRAND. */
#define READY_EVENTS	256

/* New events after which the next request folds the pool into the key. */
#define RESEED_EVENTS	64

/* ChaCha20's third input word separates the jobs one key is used for, so a
*  reseed block can never be an output block. */
#define DOMAIN_OUTPUT	0
#define DOMAIN_RESEED	1

#define ROTL(v, n)	(((v) << (n)) | ((v) >> (32 - (n))))

/* Zeroes key material in a buffer that is about to go out of scope.
*
*  A plain loop of "= 0" does not do that. The buffer is never read again,
*  so to the compiler those are dead stores, and -O1 already drops them:
*  objdump of chacha_block() and reseed() showed no zeroing at all. What was
*  left on the stack for whoever reads kernel memory later was the final
*  ChaCha state -- subtract it from the output and the key falls out -- and
*  the reseed block, which IS the new key. A store through a volatile
*  pointer is one the compiler must perform whatever it can prove about the
*  object behind it, so the wipe happens because it is written, not because
*  today's optimiser happens to keep it. */
static void wipe(uint32_t *p, int words)
{
	volatile uint32_t *v;
	int i;

	v = p;
	for(i = 0; i < words; i++) v[i] = 0;
}

#define QR(a, b, c, d)	do {					\
		a += b; d ^= a; d = ROTL(d, 16);		\
		c += d; b ^= c; b = ROTL(b, 12);		\
		a += b; d ^= a; d = ROTL(d, 8);			\
		c += d; b ^= c; b = ROTL(b, 7);			\
	} while(0)

static uint32_t key[8];
static uint32_t counter_lo;
static uint32_t counter_hi;
static uint32_t reseeds;

static uint32_t pool[POOL_WORDS];
static uint32_t pool_pos;
static uint32_t pool_events;	/* since the last reseed            */
static uint32_t credited;	/* since boot, saturates at READY   */
static int      hw_seeded;	/* RDRAND delivered at boot         */
static uint32_t fallback;	/* stands in for the TSC without one */

/* One ChaCha20 block: key, a 64 bit block counter, and the domain in the
*  nonce. RFC 8439's layout, 20 rounds. */
static void chacha_block(uint32_t lo, uint32_t hi, uint32_t domain,
                         uint32_t out[16])
{
	uint32_t x[16];
	int i;

	x[0] = 0x61707865UL; x[1] = 0x3320646eUL;	/* "expand 32-byte k" */
	x[2] = 0x79622d32UL; x[3] = 0x6b206574UL;
	for(i = 0; i < 8; i++) x[4 + i] = key[i];
	x[12] = lo;
	x[13] = hi;
	x[14] = domain;
	x[15] = 0;

	for(i = 0; i < 16; i++) out[i] = x[i];

	for(i = 0; i < 10; i++)
	{
		QR(x[0], x[4], x[8],  x[12]);
		QR(x[1], x[5], x[9],  x[13]);
		QR(x[2], x[6], x[10], x[14]);
		QR(x[3], x[7], x[11], x[15]);
		QR(x[0], x[5], x[10], x[15]);
		QR(x[1], x[6], x[11], x[12]);
		QR(x[2], x[7], x[8],  x[13]);
		QR(x[3], x[4], x[9],  x[14]);
	}

	for(i = 0; i < 16; i++) out[i] += x[i];
	wipe(x, 16);
}

static uint32_t tsc_low(void)
{
	uint32_t lo, hi;

	if(!cpu_features.tsc)
		return (uint32_t)timer_get_ticks() * 2654435761UL + (++fallback);

	__asm__ __volatile__ ("rdtsc" : "=a" (lo), "=d" (hi));
	return lo ^ ROTL(hi, 16);
}

/* RDRAND can come back empty when the hardware's buffer is drained; Intel
*  recommends ten tries before giving up. */
static int rdrand32(uint32_t *v)
{
	unsigned char ok;
	int i;

	if(!cpu_features.rdrand) return 0;

	for(i = 0; i < 10; i++)
	{
		__asm__ __volatile__ ("rdrand %0; setc %1" : "=r" (*v), "=qm" (ok));
		if(ok) return 1;
	}
	return 0;
}

/* One word into the pool. Rotated by a different amount at every position,
*  so that inputs which vary only in their low bits -- all of them -- do not
*  pile into the same bits of every word. */
static void pool_add(uint32_t v)
{
	uint32_t w;

	w = pool[pool_pos] ^ v;
	pool[pool_pos] = ROTL(w, (pool_pos * 7 + 3) & 31) + 0x9E3779B9UL;
	pool_pos = (pool_pos + 1) & (POOL_WORDS - 1);
}

/* The pool into the key, through one ChaCha20 block so that no pool word
*  ever stands in the key as it is. */
static void reseed(void)
{
	uint32_t blk[16];
	uint32_t r;
	int i;

	for(i = 0; i < 8; i++)
		key[i] ^= pool[i] ^ ROTL(pool[8 + i], 13);

	for(i = 0; i < 8; i++)
		if(rdrand32(&r)) key[i] ^= r;

	chacha_block(reseeds++, tsc_low(), DOMAIN_RESEED, blk);
	for(i = 0; i < 8; i++) key[i] = blk[i];
	wipe(blk, 16);

	pool_events = 0;
}

static uint32_t lock(void)
{
	uint32_t flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void unlock(uint32_t flags)
{
	if(flags & 0x200) __asm__ __volatile__ ("sti" : : : "memory");
}

void random_init(void)
{
	datetime now;
	uint32_t r;
	int i;
	int got;

	pool_add(tsc_low());
	now = cmos_readtime();
	pool_add(((uint32_t)now.years << 26) ^ ((uint32_t)now.months << 22) ^
	         ((uint32_t)now.days << 17) ^ ((uint32_t)now.hours << 12) ^
	         ((uint32_t)now.minutes << 6) ^ (uint32_t)now.seconds);

	got = 0;
	for(i = 0; i < POOL_WORDS; i++)
		if(rdrand32(&r)) { pool_add(r); got++; }
	hw_seeded = (got == POOL_WORDS);

	pool_add(tsc_low());
	reseed();

	if(hw_seeded)
		printf("Random: ChaCha20, seeded from RDRAND and interrupt timing\n");
	else
		printf("Random: ChaCha20, seeded from interrupt timing (no RDRAND)\n");
}

void random_irq(uint32_t irq)
{
	pool_add(tsc_low() ^ (irq << 24));
	pool_events++;
	if(credited < READY_EVENTS) credited++;
}

void random_mix(const void *data, uint32_t len)
{
	const uint8_t *p;
	uint32_t w;
	uint32_t flags;
	uint32_t i;

	p = (const uint8_t *)data;
	flags = lock();
	w = 0;
	for(i = 0; i < len; i++)
	{
		w = (w << 8) | p[i];
		if((i & 3) == 3) { pool_add(w); w = 0; }
	}
	if(len & 3) pool_add(w);
	unlock(flags);
}

int random_ready(void)
{
	return hw_seeded || credited >= READY_EVENTS;
}

void random_bytes(void *out, uint32_t len)
{
	uint32_t blk[16];
	uint8_t *dst;
	uint8_t *src;
	uint32_t flags;
	uint32_t n;
	uint32_t i;

	dst = (uint8_t *)out;
	flags = lock();

	if(pool_events >= RESEED_EVENTS || cpu_features.rdrand)
		reseed();

	while(len > 0)
	{
		chacha_block(counter_lo, counter_hi, DOMAIN_OUTPUT, blk);
		if(++counter_lo == 0) counter_hi++;

		n = len < 64 ? len : 64;
		src = (uint8_t *)blk;
		for(i = 0; i < n; i++) dst[i] = src[i];
		dst += n;
		len -= n;
	}

	/* Fast key erasure: the key that made this output is gone before the
	*  caller sees it. */
	chacha_block(counter_lo, counter_hi, DOMAIN_OUTPUT, blk);
	if(++counter_lo == 0) counter_hi++;
	for(i = 0; i < 8; i++) key[i] = blk[i];
	wipe(blk, 16);

	unlock(flags);
}

uint32_t random_u32(void)
{
	uint32_t v;

	random_bytes(&v, sizeof(v));
	return v;
}
