/* TomatOS - cpu.h
*  What the processor can do, read once at boot, and the parts of it this
*  kernel switches on: the FPU and SSE for programs.
*
*  hardware.c has always asked the processor for its name, and printed it,
*  and kept nothing. The feature bits below are the ones something in this
*  kernel acts on; the rest of leaf 1 stays in the two raw words for whoever
*  needs one next.
*/
#ifndef __CPU_H
#define __CPU_H

#include <typedefs.h>

struct cpu_features
{
	uint32_t leaf1_edx;	/* CPUID.1:EDX as the processor reported it */
	uint32_t leaf1_ecx;	/* CPUID.1:ECX                               */

	int fpu;	/* x87 on the chip                             EDX  0 */
	int tsc;	/* RDTSC                                       EDX  4 */
	int msr;	/* RDMSR/WRMSR                                 EDX  5 */
	int pat;	/* page attribute table                        EDX 16 */
	int fxsr;	/* FXSAVE/FXRSTOR                              EDX 24 */
	int sse;	/*                                             EDX 25 */
	int sse2;	/*                                             EDX 26 */
	int rdrand;	/* hardware random numbers                     ECX 30 */
};

extern struct cpu_features cpu_features;

/* Reads the feature bits and sets up the FPU. Called once, early, after
*  checkCPUID() has established that there is a CPUID to ask. */
extern void cpu_init(void);

/* 1 when IA32_PAT entry 1 has been made write-combining, so that a page
*  table entry with PWT set and PCD clear maps WC memory. vmm_fb_flags() is
*  the only place that should need to ask. */
extern int cpu_pat_wc(void);

/* THE FPU STATE OF A TASK is the 512 bytes FXSAVE writes. It belongs to the
*  task, not to the processor: two programs that both use floating point
*  would otherwise compute with each other's registers. The scheduler keeps
*  one area per slot and swaps them at every switch (tasks.c). */
#define FPU_STATE_SIZE	512

/* 1 when FXSAVE/FXRSTOR are in use and programs may use x87 and SSE. 0 on a
*  processor without FXSAVE, where CR0.EM stays set and the first floating
*  point instruction ends the program that tried it. */
extern int cpu_fpu_enabled(void);

/* The state a program starts with: empty x87 stack, every exception masked,
*  round to nearest -- what FNINIT and the MXCSR default leave behind,
*  captured by the processor itself rather than written by hand. */
extern const void *cpu_fpu_clean_state(void);

/* Both want a 16 byte aligned area of FPU_STATE_SIZE bytes; the processor
*  raises #GP on anything else. Interrupts must be off. */
extern void cpu_fpu_save(void *area);
extern void cpu_fpu_restore(const void *area);

#endif
