/* TomatOS - cpu.c
*  Desc: the processor's feature bits, and the FPU for programs.
*
*  WHY PROGRAMS GET AN FPU NOW. For most of this kernel's life nothing in it
*  touched the x87 or SSE: CR0 and CR4 kept whatever the loader left, the
*  kernel and every program were compiled with -mgeneral-regs-only, and a
*  program that wanted a fraction did it in fixed point (the calculator's
*  decimal float, the desktop's alpha tables). That was a fine rule for
*  forty kilobyte programs and it is the first wall anything bigger runs
*  into -- a web page's layout is fractions, and every library worth
*  porting assumes doubles. So programs get the FPU, and the kernel keeps
*  not using it.
*
*  WHAT IT TAKES. Three settings, and one thing that is not a setting:
*    - CR0.EM clear, so x87 instructions execute instead of raising #NM.
*      CR0.MP set, so WAIT honours TS -- the combination the SDM asks for on
*      anything newer than a 386. CR0.NE set, so an unmasked x87 error is a
*      #MF exception like every other fault, rather than the 1985 route via
*      the FERR# pin and IRQ 13 that nothing here listens to.
*    - CR0.TS clear and left clear. Lazy switching -- set TS on every switch
*      and save the state on the first #NM -- saves the 512 byte copy for
*      tasks that never touch the FPU, which is most of them, but it is a
*      fault path in the scheduler and the copy is two instructions on a
*      machine that switches at most a thousand times a second.
*    - CR4.OSFXSR, which is the kernel's promise to the processor that it
*      saves the SSE registers with FXSAVE. Without it every SSE
*      instruction is #UD. CR4.OSXMMEXCPT routes an unmasked SIMD error to
*      #XM rather than #UD.
*    - And the thing that is not a setting: the registers belong to the
*      TASK. tasks.c keeps 512 bytes per slot and swaps them at every
*      switch. Without that the setting would be a way for one program to
*      compute with another one's numbers.
*
*  WHAT IT MEANS FOR THE KERNEL. It still must not touch the FPU: there is
*  no kernel FPU state, so a kernel float would silently overwrite the
*  registers of whichever program the interrupt or system call came from.
*  Before this file that mistake was a loud #UD. Now it would be quiet, which
*  is why the Makefile checks kernel.elf for floating point instructions
*  after every link.
*/

#include <system.h>
#include <stdio.h>
#include <cpu.h>

#define CR0_MP		(1UL << 1)
#define CR0_EM		(1UL << 2)
#define CR0_TS		(1UL << 3)
#define CR0_NE		(1UL << 5)

#define CR0_NW		(1UL << 29)
#define CR0_CD		(1UL << 30)

#define CR4_OSFXSR	(1UL << 9)
#define CR4_OSXMMEXCPT	(1UL << 10)

/* MXCSR after reset: every SIMD exception masked, round to nearest, no
*  flush-to-zero. FNINIT does not touch MXCSR, so it is loaded by hand. */
#define MXCSR_DEFAULT	0x1F80UL

/* IA32_PAT and the layout written into it: entries 0..3 are WB, WC, UC-, UC
*  and 4..7 repeat the power-on default WB, WT, UC-, UC. The only change from
*  the power-on value 0x0007040600070406 is entry 1, WT -> WC; the low half
*  is spelled out rather than patched so the table is known whatever the
*  firmware left. This is also the layout Linux uses. */
#define MSR_PAT		0x277
#define PAT_LOW		0x00070106UL
#define PAT_HIGH	0x00070406UL

struct cpu_features cpu_features;

static int fpu_on = 0;
static int pat_wc = 0;

/* The clean state, made by the processor: FNINIT plus the MXCSR default,
*  then FXSAVE. Writing it by hand is the classic mistake -- in the FXSAVE
*  layout the tag word is ABRIDGED, one bit per register with 1 meaning
*  "in use", so the 0xFFFF that means "all empty" in the old FSAVE layout
*  means "all eight full" here, and the first FLD of a fresh program then
*  overflows the stack and produces a NaN. */
static uint8_t fpu_clean[FPU_STATE_SIZE] __attribute__((aligned(16)));

static void cpuid_leaf(uint32_t leaf, uint32_t *a, uint32_t *b,
                       uint32_t *c, uint32_t *d)
{
	/* ECX is an input for some leaves; zero it so the answer for leaf 1 is
	*  the same on every processor. volatile because the answer is not a
	*  function of the inputs as far as the compiler can tell. */
	__asm__ __volatile__ ("cpuid"
		: "=a" (*a), "=b" (*b), "=c" (*c), "=d" (*d)
		: "a" (leaf), "c" (0));
}

static uint32_t read_cr0(void)
{
	uint32_t v;
	__asm__ __volatile__ ("movl %%cr0, %0" : "=r" (v));
	return v;
}

static void write_cr0(uint32_t v)
{
	__asm__ __volatile__ ("movl %0, %%cr0" : : "r" (v) : "memory");
}

static uint32_t read_cr4(void)
{
	uint32_t v;
	__asm__ __volatile__ ("movl %%cr4, %0" : "=r" (v));
	return v;
}

static void write_cr4(uint32_t v)
{
	__asm__ __volatile__ ("movl %0, %%cr4" : : "r" (v) : "memory");
}

static void detect_features(void)
{
	uint32_t max, a, b, c, d;

	cpuid_leaf(0, &max, &b, &c, &d);
	if(max < 1)
		return;

	cpuid_leaf(1, &a, &b, &c, &d);
	cpu_features.leaf1_edx = d;
	cpu_features.leaf1_ecx = c;

	cpu_features.fpu    = (d >> 0) & 1;
	cpu_features.tsc    = (d >> 4) & 1;
	cpu_features.msr    = (d >> 5) & 1;
	cpu_features.pat    = (d >> 16) & 1;
	cpu_features.fxsr   = (d >> 24) & 1;
	cpu_features.sse    = (d >> 25) & 1;
	cpu_features.sse2   = (d >> 26) & 1;
	cpu_features.rdrand = (c >> 30) & 1;
}

static void fpu_setup(void)
{
	uint32_t cr0;
	uint32_t mxcsr;

	cr0 = read_cr0();

	/* No FXSAVE, no FPU for programs. The x87 could be switched with the
	*  older FSAVE, but every machine this kernel boots on -- QEMU's default
	*  processor, the ThinkPad -- has FXSAVE, and the programs are built for
	*  SSE2 now anyway. EM set makes the attempt a clean "No Coprocessor"
	*  abort of the program that tried, instead of state shared between
	*  programs. */
	if(!cpu_features.fpu || !cpu_features.fxsr)
	{
		write_cr0((cr0 | CR0_EM) & ~CR0_TS);
		printf("FPU: not available to programs (no FXSAVE)\n");
		return;
	}

	cr0 &= ~(CR0_EM | CR0_TS);
	cr0 |= CR0_MP | CR0_NE;
	write_cr0(cr0);

	__asm__ __volatile__ ("fninit");

	if(cpu_features.sse)
	{
		write_cr4(read_cr4() | CR4_OSFXSR | CR4_OSXMMEXCPT);
		mxcsr = MXCSR_DEFAULT;
		__asm__ __volatile__ ("ldmxcsr %0" : : "m" (mxcsr));
	}

	cpu_fpu_save(fpu_clean);
	fpu_on = 1;

	printf("FPU: x87%s for programs, saved per task\n",
	       cpu_features.sse2 ? " and SSE2" :
	       cpu_features.sse  ? " and SSE (no SSE2: programs will fault)" :
	                           " (no SSE: programs will fault)");
}

/* WRITE-COMBINING FOR THE FRAMEBUFFER.
*
*  A page table entry picks its memory type with three bits, PAT, PCD and
*  PWT, which index the eight entries of IA32_PAT. The framebuffer has always
*  been mapped PCD|PWT, entry 3, uncached: correct, because nothing cached
*  can sit between the processor and the card, and slow, because every store
*  is its own bus transaction. Write-combining is the type made for exactly
*  this memory -- stores still bypass the cache, but neighbouring ones are
*  merged in a buffer and leave as one burst. Copying a frame to the screen
*  is nothing but neighbouring stores.
*
*  Entry 1 (PWT alone) becomes WC. Nothing in this kernel maps with PWT alone
*  -- the direct map and the boot tables carry no cache bits, the device
*  windows carry both -- so the change moves no existing mapping, and bit 7,
*  which means PAT in a page table entry and "4 MiB page" in a directory
*  entry, stays unused. vmm_fb_flags() hands PWT to both framebuffer
*  mappings, the console's and a program's, so the two always agree.
*
*  THE SEQUENCE is the one the SDM prescribes for changing memory types:
*  caches off (CD=1, NW=0), flush, flush the TLB, write the MSR, flush both
*  again, caches back on. Interrupts off throughout, which this early is the
*  state anyway. QEMU without hardware virtualisation ignores memory types
*  entirely, so this changes nothing there and everything on real hardware.
*/
static void pat_setup(void)
{
	uint32_t flags;
	uint32_t cr0;
	uint32_t cr3;

	if(!cpu_features.pat || !cpu_features.msr)
	{
		printf("PAT: not available, the framebuffer stays uncached\n");
		return;
	}

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");

	cr0 = read_cr0();
	write_cr0((cr0 | CR0_CD) & ~CR0_NW);
	__asm__ __volatile__ ("wbinvd" : : : "memory");
	__asm__ __volatile__ ("movl %%cr3, %0; movl %0, %%cr3" : "=r" (cr3) : : "memory");

	__asm__ __volatile__ ("wrmsr" : : "c" (MSR_PAT), "a" (PAT_LOW), "d" (PAT_HIGH));

	__asm__ __volatile__ ("wbinvd" : : : "memory");
	__asm__ __volatile__ ("movl %%cr3, %0; movl %0, %%cr3" : "=r" (cr3) : : "memory");
	write_cr0(cr0 & ~(CR0_CD | CR0_NW));

	if(flags & 0x200) __asm__ __volatile__ ("sti" : : : "memory");

	pat_wc = 1;
	printf("PAT: the framebuffer is write-combining\n");
}

void cpu_init(void)
{
	detect_features();
	fpu_setup();
	pat_setup();
}

int cpu_pat_wc(void)
{
	return pat_wc;
}

int cpu_fpu_enabled(void)
{
	return fpu_on;
}

const void *cpu_fpu_clean_state(void)
{
	return fpu_clean;
}

void cpu_fpu_save(void *area)
{
	__asm__ __volatile__ ("fxsave (%0)" : : "r" (area) : "memory");
}

void cpu_fpu_restore(const void *area)
{
	__asm__ __volatile__ ("fxrstor (%0)" : : "r" (area) : "memory");
}
