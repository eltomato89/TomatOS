/* TomatOS - v0.1 pre Alpha
*  By:   Jens Köhler (eltomato@googlemail.com)
*  Desc: Turns a program file on the mounted volume into a running ring 3 task.
*
*  exec_spawn_path() and exec_spawn_vec() load one program. They parse the
*  ELF32 headers, allocate a frame for every page the PT_LOAD segments cover,
*  copy the file contents in, leave the rest zero (that is .bss) and map the
*  pages into the address space of a task that was created suspended for
*  exactly this purpose. Only when the whole image is in place does the task
*  learn its entry point; the caller then starts it.
*
*  Until v0.9 a program could also come from a multiboot module the
*  bootloader put next to the kernel. Those are gone: every program is a file
*  in /BIN, and the machine that cannot read its own disk mounts the boot RAM
*  disk instead (src/fs/ramdisk.c), where the same files are.
*
*  Two details that decide whether a program runs or dies mysteriously:
*
*    - segments are not page aligned. The tail of one and the head of the next
*      routinely share a page, so a frame is allocated only for a page that is
*      not mapped yet, and the copy always lands at the byte offset the
*      segment actually asks for. Allocating per segment instead of per page
*      would either lose the tail or hand out two frames for one page.
*
*    - a fresh frame is zeroed before anything is copied into it. The pmm
*      hands out dirty memory, and everything mapped here is readable from
*      ring 3 - an unzeroed frame would show the previous owner's data to a
*      user program. Zeroing also makes .bss correct for free: the bytes
*      between p_filesz and p_memsz are simply the ones nothing is copied over.
*
*  What is deliberately NOT supported: anything dynamic. A PT_INTERP segment
*  means the program wants a dynamic linker, and there is none, so it is
*  rejected with a readable reason instead of being loaded into a program
*  counter that faults at the first PLT entry.
*
*  Since there is a filesystem, a program no longer has to be baked into the
*  boot media: exec_spawn_path() loads one from a file on the mounted volume.
*  The loader itself is not doubled for that. Everything above - the header
*  checks, the per page frame allocation, the .bss gap, PAGE_USER and the
*  PF_W dependent PAGE_WRITE - is one code path that asks an "image" for
*  bytes instead of dereferencing a pointer. The two sources answer the same
*  two questions and differ in nothing else:
*
*    - a module is already in RAM, inside the direct mapping, so a read is a
*      memcpy() from base + offset and costs nothing extra;
*    - a file is read through an open FAT node at that same offset, one
*      page at a time, straight into the frame that page will be mapped
*      from.
*
*  The alternative - read the whole file into a heap buffer and run the
*  existing module loader over it - would have been shorter still, but it
*  doubles the memory a program needs at the worst possible moment (the heap
*  copy is alive while the frames for the image are being allocated) and it
*  puts a hard ceiling on the program size that has nothing to do with how
*  much memory the program actually needs. A 300 KiB binary would then fail
*  on a heap that has 256 KiB left, although its segments would fit in RAM
*  perfectly well. Reading page by page has no such ceiling: only the ELF
*  header plus the program header table are held in the heap, a few hundred
*  bytes, and a file too large for the machine fails exactly where a module
*  of the same size would - in pmm_alloc_frame(), with "out of physical
*  memory while loading a segment".
*
*  The price is one read per page instead of one memcpy() per segment. For a
*  loader that runs once per program start this is the cheaper of the two
*  prices - as long as a read does not start from the front of the file. A
*  read by path would: it looks the name up again and walks the cluster
*  chain from its first cluster to the page, so a program of n pages cost
*  n * n / 2 FAT lookups to load. The node keeps its place in the chain
*  between two reads, and the next page is one lookup further on.
*
*  A program also has to be told what it was started with, and that argument
*  vector is built on the USER STACK, in the page the task manager already
*  gave the task. Nowhere else: a per task argument buffer in the kernel
*  would be MAX_TASKS times its size in .bss, permanently, for something a
*  program reads once - in a kernel that is deliberately moving things out,
*  not in. The stack page exists anyway, it is private to the task, it is
*  handed back with the address space, and the program is free to overwrite
*  the strings the moment it has read them.
*
*  The layout at the entry point is the one a plain
*
*      void _start(int argc, char **argv, char **envp)
*
*  compiled cdecl expects to find, i.e. exactly what a "call" would have left
*  behind:
*
*      higher addresses
*        "hello\0" ... "PATH=/BIN\0" ...  the strings, argv's first
*        0                              envp[envc], the terminator
*        &"PATH=/BIN"                   envp[0]
*        0                              argv[argc], the terminator
*        &"readme.txt"                  argv[1]
*        &"hello"                       argv[0]
*        envp                           a pointer to the envp[0] slot above
*        argv                           a pointer to the argv[0] slot above
*        argc
*        0                              a fake return address, never used
*      esp -> lower addresses
*
*  envp came with v0.8 and the C library: a program compiled as
*  _start(argc, argv) simply never reads the third word, so the old programs
*  run unchanged. A program the shell starts gets EXEC_DEFAULT_ENV; one
*  started by another program with spawnv() gets what that program passed.
*
*  The two things that make or break it:
*
*    - every pointer stored in that block is a USER address. The block is
*      written through the direct mapping, because the space being furnished
*      is not the active one, so the address the kernel writes at and the
*      address the program will read at are different views of the same
*      frame. Everything is therefore computed in user addresses and turned
*      into a kernel one only at the moment of the store.
*    - the block lives in the topmost page of the task's stack. The stack is
*      sixteen pages now, so the block no longer competes with the program
*      for its only page, but it still has to fit into that one: the frames
*      below it are separate and the block is written through the direct
*      mapping, one frame at a time. A fixed reserve below it is kept, a
*      kilobyte, small enough that every block the ABI's limits allow fits
*      above it (EXEC_STACK_MIN_FREE).
*
*  What is left is the esp the task starts with. taskmgr_add_user_task() points
*  it at the very top of the stack page, which is right for a program that gets
*  nothing and wrong for one that gets arguments: the block has to sit ABOVE
*  esp for the offsets to line up. taskmgr_task_set_stack() moves it down to
*  the base of the block, and is set BEFORE the entry point - a task whose
*  entry point is known is complete as far as taskmgr_task_start() is
*  concerned, so the other order would leave a window in which the program
*  could start on top of its own arguments.
*
*  Notes: No warranty expressed or implied. Use at own risk.
*/

#include <system.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <mm.h>
#include <vmm.h>
#include <multiboot.h>
#include <elf.h>
#include <exec.h>
#include <fat.h>
#include <proc.h>

/* Indices into e_ident that the loader checks. The remaining bytes (version,
*  OS ABI, padding) say nothing a static i386 executable would depend on. */
#define EI_CLASS  4
#define EI_DATA   5

/* Address part of a page aligned address; the low 12 bits are the offset. */
#define PAGE_ADDR_MASK  0xFFFFF000UL

/* Longest task name kept, including the terminator: the last component of
*  the program's path, which is only ever compared and printed. */
#define EXEC_NAME_MAX   32

/* Same size as task_settings.error, so an error can be handed to
*  taskmgr_task_abort() without being truncated there. */
#define EXEC_ERROR_MAX  128

/* error_no a task aborted by the loader carries. The text says the rest. */
#define EXEC_ABORT_ERRNO 1

/* Everything in front of the last program header, i.e. e_phoff plus the
*  table, is what a file image keeps in the heap. Real linkers put the table
*  right behind the file header, so this bound is never anywhere near - it
*  only stops a corrupt e_phoff from asking for a megabyte of heap. */
#define EXEC_HEADER_MAX 16384

/* Most arguments a program can be started with, argv[0] included. The array
*  of words below it lives on the KERNEL stack, which is 4 KiB per task and
*  shared with everything a system call does, so the bound is what keeps a
*  caller's argument string from deciding how much of it is used. Sixteen is
*  well past anything this shell can produce. */
#define EXEC_ARGV_MAX   16

/* Bytes of the stack page that stay free for the program itself. The
*  argument block is refused rather than squeezed in below this: a program
*  whose arguments leave it 200 bytes of stack would fault in its first
*  function call, and a page fault at some address inside the guard page says
*  a great deal less than "the arguments do not fit".
*
*  A kilobyte, because the rest of the page is what the block may use, and
*  that has to be at least what the ABI lets a caller ask for: TOS_ARG_MAX
*  bytes of strings and TOS_ARGV_MAX entries in argv and again in envp,
*  which spawnv() checks and sysconf(_SC_ARG_MAX) reports. A block within
*  those limits must load, or the limits are a lie told to every program
*  that sizes a command line by them. The page is the topmost of sixteen, so
*  the program is not short of stack either way: it has the fifteen below. */
#define EXEC_STACK_MIN_FREE  1024

/* The largest argument block the ABI allows: the fake return address,
*  argc, argv and envp, both pointer arrays full with their terminators,
*  TOS_ARG_MAX bytes of strings, and the alignment slack stack_build()
*  allows for -- 2600 bytes. What the kernel adds by itself, an argv[0] for
*  a caller that passes none or the default environment for one that passes
*  no envp, takes the place of array entries the caller did not fill, and
*  EXEC_ARGS_SPARE would cover it even on top of a full block. The build
*  refuses a page in which that does not fit beside the reserve above. */
#define EXEC_ARGS_MAX    (16 + 2 * 4 * (TOS_ARGV_MAX + 1) + TOS_ARG_MAX + 16)
#define EXEC_ARGS_SPARE  256

typedef char exec_args_fit_the_page[
	(EXEC_ARGS_MAX + EXEC_ARGS_SPARE + EXEC_STACK_MIN_FREE <= PAGE_SIZE) ? 1 : -1];

/* The environment of a program nobody gave one: the shell is a kernel task
*  and keeps no environment of its own, so this is what its programs start
*  with. TZ is the rule timer.c applies to the RTC, written the POSIX way so
*  the C library's localtime() agrees with the clock in the menu bar. */
static const char *const exec_default_env[] =
{
	"PATH=/BIN",
	"HOME=/",
	"TZ=CET-1CEST,M3.5.0,M10.5.0/3",
	"TERM=tomatos"
};
#define EXEC_DEFAULT_ENVC  ((int)(sizeof(exec_default_env) / sizeof(exec_default_env[0])))

/* Where the bytes of a program image come from. The loader below never
*  touches a module or a file directly, it asks this:
*
*    base  is byte 0 of the image as a virtual address - the module itself
*          for a module, the heap copy of the ELF and program headers for a
*          file. Only the first "hdr" bytes of the image may be reached
*          through it, which for a module happens to be all of them.
*    path  is the file the rest is read from, or 0 when base covers
*          everything; node is that file, open while the image is.
*    noun  is what an error message calls the thing, "module" or "file". */
typedef struct
{
	uint32_t    size;		/* total size of the image in bytes  */
	uint32_t    base;		/* virtual address of image byte 0   */
	uint32_t    hdr;		/* bytes base really covers          */
	const char *path;		/* file path, 0 for a module         */
	fat_node   *node;		/* the open file, 0 for a module     */
	const char *noun;
} exec_image;

/* One argument, still where it was found: a slice of the caller's string
*  rather than a copy of it. The words are only needed between the split and
*  the single pass that writes them onto the user stack, and both happen
*  before this function returns, so there is nothing to own and nothing to
*  free. */
typedef struct
{
	const char *text;
	uint32_t    len;		/* without a terminator, there is none yet */
} exec_word;

static char last_error[EXEC_ERROR_MAX] = "";

/* The same failure as a TOS_E* number, for spawnv() (sysproc.c), which has to
*  answer with an errno rather than a sentence. Set only where the words
*  alone would leave the caller guessing -- no memory, no task slot, too many
*  arguments, a descriptor that is not open -- and 0 everywhere else. 0 is
*  left for the caller to split, because it can do so without help: a file
*  that is not there is ENOENT, and one that is there but did not load is
*  ENOEXEC. Cleared with the words, by exec_set_error(""). */
static int last_errno = 0;

/* --- Small helpers -------------------------------------------------------- */

/* Bounded copy, always terminated. There is no strncpy() in the kernel, and
*  every string here comes either from the bootloader or from a literal. */
static void copy_bounded(char *dest, const char *src, int max)
{
	int i;

	if (max <= 0) return;

	for (i = 0; i < max - 1 && src[i] != '\0'; i++)
		dest[i] = src[i];

	dest[i] = '\0';
}

static void exec_set_error(const char *msg)
{
	copy_bounded(last_error, msg, EXEC_ERROR_MAX);
	if (msg[0] == '\0') last_errno = 0;
}

/* Two part message. Exists for the handful of errors that have to name the
*  source - "module is too small ...", "... outside the file" - so that one
*  loader can produce both wordings without a printf() into a buffer. */
static void exec_set_error_2(const char *first, const char *second)
{
	int n;
	int i;

	copy_bounded(last_error, first, EXEC_ERROR_MAX);

	n = (int)strlen(last_error);
	for (i = 0; n + i < EXEC_ERROR_MAX - 1 && second[i] != '\0'; i++)
		last_error[n + i] = second[i];

	last_error[n + i] = '\0';
}

/* Last component of a path, which is what a task started from a file is
*  called. A path that ends in a separator has no name of its own and keeps
*  the whole string - better a strange task name than an empty one. */
static void name_from_path(const char *path, char *dest, int max)
{
	int last;
	int i;

	last = -1;

	for (i = 0; path[i] != '\0'; i++)
	{
		if (path[i] == '/' || path[i] == '\\') last = i;
	}

	if (last < 0 || path[last + 1] == '\0')
		copy_bounded(dest, path, max);
	else
		copy_bounded(dest, path + last + 1, max);
}

const char *exec_last_error(void)
{
	return last_error;
}

int exec_last_errno(void)
{
	return last_errno;
}

/* --- The image, the one thing both sources have to answer ----------------- */

/* len bytes at offset off of the image, into dest. Returns 0 on success.
*
*  The range is checked against the size of the image first, for both kinds
*  alike: a module read past its end would walk into the next one, and a file
*  read past its end would come back short and leave dest half filled with
*  whatever was in the frame. */
static int image_read(const exec_image *img, uint32_t off, uint32_t len,
                      void *dest)
{
	int got;

	if (len == 0) return 0;
	if (off > img->size || len > img->size - off) return -1;

	if (img->path == 0)
	{
		memcpy(dest, (const char *)(img->base + off), (size_t)len);
		return 0;
	}

	got = fat_node_read(img->node, off, len, dest);
	if (got < 0 || (uint32_t)got != len) return -1;

	return 0;
}

/* --- ELF32 loading -------------------------------------------------------- */

/* Program header number i. The caller has already established that the whole
*  table lies inside the image - and, for a file, that the heap copy reaches
*  that far. */
static elf32_phdr *phdr_at(const exec_image *img, elf32_ehdr *eh, int i)
{
	return (elf32_phdr *)(img->base + eh->e_phoff +
	                      (uint32_t)i * (uint32_t)eh->e_phentsize);
}

/* Everything about the file header that has to hold before any field of it is
*  believed. Returns 0 when the image is a static 32-bit i386 executable
*  whose program header table lies completely inside it.
*
*  Reads nothing but the ELF header itself, which is why a file can be run
*  through this the moment its first 52 bytes are in the heap - long before
*  it is known how far the program header table reaches. */
static int check_header(const exec_image *img)
{
	elf32_ehdr *eh;
	uint32_t    size;
	uint32_t    table;

	size = img->size;

	if (size < (uint32_t)sizeof(elf32_ehdr))
	{
		exec_set_error_2(img->noun, " is too small to hold an ELF header");
		return -1;
	}

	eh = (elf32_ehdr *)img->base;

	if (eh->e_ident[0] != ELFMAG0 || eh->e_ident[1] != ELFMAG1 ||
	    eh->e_ident[2] != ELFMAG2 || eh->e_ident[3] != ELFMAG3)
	{
		exec_set_error("not an ELF file (bad magic)");
		return -1;
	}

	if (eh->e_ident[EI_CLASS] != ELFCLASS32)
	{
		exec_set_error("not a 32 bit ELF file");
		return -1;
	}

	if (eh->e_ident[EI_DATA] != ELFDATA2LSB)
	{
		exec_set_error("not a little endian ELF file");
		return -1;
	}

	if (eh->e_type != ET_EXEC)
	{
		exec_set_error("not a static executable, ET_EXEC expected");
		return -1;
	}

	if (eh->e_machine != EM_386)
	{
		exec_set_error("not built for i386");
		return -1;
	}

	/* The table is walked with a stride of e_phentsize, so a size that does
	*  not match the structure would read every entry at the wrong offset. */
	if (eh->e_phentsize != (uint16_t)sizeof(elf32_phdr))
	{
		exec_set_error("unexpected program header size");
		return -1;
	}

	if (eh->e_phnum == 0)
	{
		exec_set_error("no program headers, nothing to load");
		return -1;
	}

	/* e_phnum is 16 bit and e_phentsize is fixed by the test above, so the
	*  product is far below 4 GiB and the comparison needs no wrap check. */
	table = (uint32_t)eh->e_phnum * (uint32_t)eh->e_phentsize;
	if (eh->e_phoff >= size || table > size - eh->e_phoff)
	{
		exec_set_error_2("program header table lies outside the ",
		                 img->noun);
		return -1;
	}

	return 0;
}

/* Non-zero if the page belongs to the memory image of a PT_LOAD segment that
*  was loaded before segment number "upto".
*
*  This is what tells the two reasons for an already mapped page apart. A page
*  shared with an earlier segment of the same program is expected and is
*  filled in, whereas a page that is mapped although no earlier segment claims
*  it belongs to something else in this address space - the task's user stack,
*  for instance - and the program does not get to overwrite it. */
static int page_of_earlier_segment(const exec_image *img, elf32_ehdr *eh,
                                   int upto, uint32_t page)
{
	elf32_phdr *ph;
	uint32_t    first;
	uint32_t    last;
	int         i;

	for (i = 0; i < upto; i++)
	{
		ph = phdr_at(img, eh, i);

		if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;

		/* Earlier segments are already validated, so p_vaddr + p_memsz
		*  is known not to wrap here. */
		first = ph->p_vaddr & PAGE_ADDR_MASK;
		last  = (ph->p_vaddr + ph->p_memsz - 1) & PAGE_ADDR_MASK;

		if (page >= first && page <= last) return 1;
	}

	return 0;
}

/* Loads one PT_LOAD segment into the given address space, one page at a time.
*  Returns 0 on success, -1 with last_error set otherwise. */
static int load_segment(addrspace_t space, const exec_image *img,
                        elf32_ehdr *eh, int index)
{
	elf32_phdr *ph;
	uint32_t    flags;
	uint32_t    file_end;	/* first byte of the segment that is .bss  */
	uint32_t    page;
	uint32_t    last;
	uint32_t    phys;
	uint32_t    from;	/* first byte of this page taken from file */
	uint32_t    to;		/* one past the last such byte             */
	void       *frame;

	ph = phdr_at(img, eh, index);

	if (ph->p_memsz == 0) return 0;		/* nothing to place */

	if (ph->p_filesz > ph->p_memsz)
	{
		exec_set_error("segment claims more file bytes than memory bytes");
		return -1;
	}

	/* What the segment reads out of the image has to be inside it. */
	if (ph->p_offset > img->size || ph->p_filesz > img->size - ph->p_offset)
	{
		exec_set_error_2("segment contents lie outside the ", img->noun);
		return -1;
	}

	/* Page zero stays unmapped in every address space, so that a null
	*  pointer faults instead of reading something. A program does not get
	*  to undo that by asking to be loaded there. */
	if (ph->p_vaddr < PAGE_SIZE)
	{
		exec_set_error("segment would map the null page");
		return -1;
	}

	/* And the far end: no program may ask to be loaded over the kernel.
	*  Written as a subtraction so that a p_memsz which would wrap the
	*  address space is caught by the same test. */
	if (ph->p_vaddr >= KERNEL_VIRTUAL_BASE ||
	    ph->p_memsz > KERNEL_VIRTUAL_BASE - ph->p_vaddr)
	{
		exec_set_error("segment reaches into the kernel half");
		return -1;
	}

	flags = PAGE_PRESENT | PAGE_USER;
	if (ph->p_flags & PF_W) flags |= PAGE_WRITE;

	file_end = ph->p_vaddr + ph->p_filesz;

	page = ph->p_vaddr & PAGE_ADDR_MASK;
	last = (ph->p_vaddr + ph->p_memsz - 1) & PAGE_ADDR_MASK;

	for (;;)
	{
		phys = vmm_get_phys_in(space, page);

		if (phys == 0)
		{
			frame = pmm_alloc_frame();
			if (frame == 0)
			{
				exec_set_error("out of physical memory while loading a segment");
				last_errno = TOS_ENOMEM;
				return -1;
			}

			/* The frame is filled in through the direct mapping,
			*  because the space being built is not the active one
			*  and the user address does not resolve here. */
			if ((uint32_t)frame > DIRECT_MAP_LIMIT)
			{
				pmm_free_frame(frame);
				exec_set_error("frame outside the direct mapping");
				return -1;
			}

			/* Before the mapping, not after: from the moment the
			*  page is in the table it is ring 3 readable, and what
			*  the previous owner left in the frame is none of the
			*  program's business. This also is what makes .bss
			*  zero - nothing is copied over those bytes below. */
			memset(P2V(frame), (char)0, (size_t)PAGE_SIZE);

			if (vmm_map_in(space, page, (uint32_t)frame, flags) != 0)
			{
				pmm_free_frame(frame);
				exec_set_error("no memory for a page table");
				last_errno = TOS_ENOMEM;
				return -1;
			}

			phys = (uint32_t)frame;
		}
		else
		{
			phys &= PAGE_ADDR_MASK;

			if (!page_of_earlier_segment(img, eh, index, page))
			{
				exec_set_error("segment overlaps something already mapped");
				return -1;
			}

			/* A page shared with an earlier segment carries that
			*  segment's rights. If this one needs to write, the
			*  page has to allow it, so the entry is rewritten with
			*  the same frame and the wider flags. The alternative
			*  would be a data segment that faults on its first
			*  store because its first bytes live in the last page
			*  of .text. */
			if ((flags & PAGE_WRITE) &&
			    vmm_map_in(space, page, phys, flags) != 0)
			{
				exec_set_error("could not widen the rights of a shared page");
				return -1;
			}
		}

		/* The part of this page the file has something to say about.
		*  Both ends are clamped, so the first and the last page of a
		*  segment are handled by the same two lines - and a page that
		*  is entirely .bss simply ends up with to <= from. */
		from = page;
		if (from < ph->p_vaddr) from = ph->p_vaddr;

		to = page + PAGE_SIZE;
		if (to > file_end) to = file_end;

		/* The one place the two sources part company, and it is a
		*  single call: a module is copied out of the direct mapping,
		*  a file is read from the volume - in both cases straight
		*  into the frame that is about to carry this page. */
		if (to > from)
		{
			if (image_read(img,
			               ph->p_offset + (from - ph->p_vaddr),
			               to - from,
			               (char *)P2V(phys) + (from - page)) != 0)
			{
				exec_set_error_2("could not read the segment out of the ",
				                 img->noun);
				return -1;
			}
		}

		if (page == last) break;
		page += PAGE_SIZE;
	}

	return 0;
}

/* Parses the image and places every PT_LOAD segment into the space. On
*  success *entry_out holds the address the task is to start at, and *end_out
*  the first page above every segment -- where the program's heap begins. */
static int load_image(addrspace_t space, const exec_image *img,
                      uint32_t *entry_out, uint32_t *end_out)
{
	elf32_ehdr *eh;
	elf32_phdr *ph;
	uint32_t    entry;
	uint32_t    end;
	int         loaded;
	int         found;
	int         i;

	if (check_header(img) != 0) return -1;

	eh = (elf32_ehdr *)img->base;

	/* A dynamic executable is rejected before a single page is mapped.
	*  There is no dynamic linker to hand the program to, and loading it
	*  anyway would only move the failure to the first call through a
	*  relocation, where nothing points back to this cause. */
	for (i = 0; i < (int)eh->e_phnum; i++)
	{
		ph = phdr_at(img, eh, i);

		if (ph->p_type == PT_INTERP)
		{
			exec_set_error("needs a dynamic linker, link it statically");
			return -1;
		}
	}

	loaded = 0;
	end = 0;

	for (i = 0; i < (int)eh->e_phnum; i++)
	{
		ph = phdr_at(img, eh, i);

		if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;

		if (load_segment(space, img, eh, i) != 0) return -1;

		/* load_segment() has checked that the segment ends below the
		*  kernel half, so neither the sum nor the rounding can wrap. */
		if (ph->p_vaddr + ph->p_memsz > end)
			end = ph->p_vaddr + ph->p_memsz;

		loaded++;
	}

	if (loaded == 0)
	{
		exec_set_error_2("no loadable segment in the ", img->noun);
		return -1;
	}

	/* The entry point has to be a place the program actually has: inside
	*  one of the segments just mapped. Anywhere else is either a corrupt
	*  header or an attempt to start execution somewhere unmapped, and both
	*  are better reported here than as a page fault in ring 3. */
	entry = eh->e_entry;
	found = 0;

	for (i = 0; i < (int)eh->e_phnum && found == 0; i++)
	{
		ph = phdr_at(img, eh, i);

		if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;

		if (entry >= ph->p_vaddr && entry - ph->p_vaddr < ph->p_memsz)
			found = 1;
	}

	if (found == 0)
	{
		exec_set_error("entry point lies outside every loaded segment");
		return -1;
	}

	*entry_out = entry;
	*end_out = (end + (PAGE_SIZE - 1)) & ~(uint32_t)(PAGE_SIZE - 1);
	return 0;
}

/* --- Opening a file as an image ------------------------------------------- */

/* Prepares img so that the loader can work on the file at path: the file is
*  opened, its size comes from the open node, and the ELF header with the
*  program header table is copied into the heap, because those are the only
*  bytes the loader dereferences instead of reading.
*
*  Two steps rather than one, and the header check sits between them: how far
*  the table reaches is stated by the very header whose plausibility has not
*  been established yet, so nothing is allocated on the strength of e_phoff
*  before check_header() has passed over it.
*
*  The file is OPEN from here to image_close(), which is what lets the pages
*  be read in one pass along the chain (see the top of this file), and it
*  means a program cannot be deleted or replaced while it is being loaded:
*  the FAT driver refuses with EBUSY. Not while it RUNS - the loader is done
*  with the file before the program's first instruction.
*
*  On success the caller owns img->base and img->node and releases both with
*  image_close(); on failure nothing is left open or allocated and
*  last_error says why. This half has the node already, and image_open_file()
*  below opens it and gives it back when this half fails. */
static int image_open_file_node(exec_image *img)
{
	elf32_ehdr *eh;
	uint32_t    hdr;
	char       *buf;

	if (fat_node_is_dir(img->node))
	{
		exec_set_error("is a directory, not a program");
		last_errno = TOS_EACCES;    /* what execve() says on Linux */
		return -1;
	}
	img->size = fat_node_size(img->node);

	buf = (char *)malloc(sizeof(elf32_ehdr));
	if (buf == 0)
	{
		exec_set_error("no heap memory for the ELF header");
		last_errno = TOS_ENOMEM;
		return -1;
	}

	img->base = (uint32_t)buf;
	img->hdr  = (uint32_t)sizeof(elf32_ehdr);

	/* A file shorter than a header would make this read fail with a
	*  message about the disk, which is not what is wrong with it. */
	if (img->size < (uint32_t)sizeof(elf32_ehdr))
	{
		free(buf);
		img->base = 0;
		exec_set_error("file is too small to hold an ELF header");
		return -1;
	}

	if (image_read(img, 0, (uint32_t)sizeof(elf32_ehdr), buf) != 0)
	{
		free(buf);
		img->base = 0;
		exec_set_error_2("could not read the ELF header: ",
		                 fat_last_error());
		last_errno = TOS_EIO;
		return -1;
	}

	if (check_header(img) != 0)
	{
		free(buf);
		img->base = 0;
		return -1;
	}

	eh = (elf32_ehdr *)img->base;

	/* check_header() has established that this lies inside the file, so
	*  the sum cannot wrap and the only question left is the heap. */
	hdr = eh->e_phoff + (uint32_t)eh->e_phnum * (uint32_t)eh->e_phentsize;

	if (hdr > EXEC_HEADER_MAX)
	{
		free(buf);
		img->base = 0;
		exec_set_error("program header table lies too far into the file");
		return -1;
	}

	if (hdr > img->hdr)
	{
		free(buf);
		img->base = 0;

		buf = (char *)malloc(hdr);
		if (buf == 0)
		{
			exec_set_error("no heap memory for the program headers");
			last_errno = TOS_ENOMEM;
			return -1;
		}

		img->base = (uint32_t)buf;
		img->hdr  = hdr;

		if (image_read(img, 0, hdr, buf) != 0)
		{
			free(buf);
			img->base = 0;
			exec_set_error_2("could not read the program headers: ",
			                 fat_last_error());
			last_errno = TOS_EIO;
			return -1;
		}
	}

	return 0;
}

/* The errno for spawnv() is set where the file says more than "there" or
*  "not there" (see last_errno): an open that failed for another reason
*  than ENOENT - a directory on the way, a full node table, the disk - a
*  directory where a program was asked for, no heap, a read that failed.
*  ENOENT itself and a file that is not an ELF program are left at 0, which
*  spawn_errno() in sysproc.c already turns into ENOENT and ENOEXEC. */
static int image_open_file(exec_image *img, const char *path)
{
	int rc;

	img->size = 0;
	img->base = 0;
	img->hdr  = 0;
	img->path = path;
	img->node = 0;
	img->noun = "file";

	if (!fat_mounted())
	{
		exec_set_error("no filesystem mounted");
		return -1;
	}

	rc = fat_open_node(path, 0, &img->node);
	if (rc != 0)
	{
		img->node = 0;
		exec_set_error_2(rc == -TOS_ENOENT ? "no such file: "
		                                   : "cannot open the file: ",
		                 fat_last_error());
		if (rc != -TOS_ENOENT) last_errno = -rc;
		return -1;
	}

	if (image_open_file_node(img) != 0)
	{
		fat_node_put(img->node);
		img->node = 0;
		return -1;
	}

	return 0;
}

static void image_close(exec_image *img)
{
	if (img->path != 0 && img->base != 0) free((void *)img->base);
	if (img->node != 0) fat_node_put(img->node);

	img->base = 0;
	img->hdr  = 0;
	img->node = 0;
}

/* --- The initial user stack ----------------------------------------------- */

/* Four bytes, little endian, byte by byte. Every store below lands on an
*  aligned address, so this could be a uint32_t write. It is not, because the
*  destination is a char* into a foreign task's page and writing it a byte at
*  a time makes the layout independent of what the compiler assumes about
*  alignment - the cost is four stores per word, in a function that runs once
*  per program start. */
static void put32(char *at, uint32_t value)
{
	at[0] = (char)(value & 0xFF);
	at[1] = (char)((value >> 8) & 0xFF);
	at[2] = (char)((value >> 16) & 0xFF);
	at[3] = (char)((value >> 24) & 0xFF);
}

/* Splits an argument string into words and puts them behind argv[0], which is
*  always the program's own name. Returns argc, -1 if there are more words
*  than out can hold and -2 if they are longer than a stack page could ever
*  take. *bytes_out is what the strings will occupy once every one of them
*  has its terminator.
*
*  Separators are spaces and tabs, any run of them counts once, and leading
*  and trailing ones produce no empty argument. There is no quoting and no
*  escaping: the shell offers no way to produce an argument with a blank in
*  it, and spawnv() takes its arguments already split, so a rule for one
*  would be a rule about nothing. Adding it later changes this function and
*  nothing else.
*
*  args may be 0 or empty, and then argc is 1 - a program always has a name,
*  even when it was given nothing else. */
static int args_split(const char *name, const char *args, exec_word *out,
                      int max, uint32_t *bytes_out)
{
	uint32_t bytes;
	int      argc;
	int      i;

	out[0].text = name;
	out[0].len  = (uint32_t)strlen(name);

	argc  = 1;
	bytes = out[0].len + 1;

	if (args != 0)
	{
		i = 0;

		for (;;)
		{
			while (args[i] == ' ' || args[i] == '\t') i++;

			if (args[i] == '\0') break;

			if (argc >= max) return -1;

			out[argc].text = args + i;

			while (args[i] != '\0' && args[i] != ' ' && args[i] != '\t')
				i++;

			out[argc].len = (uint32_t)(args + i - out[argc].text);

			/* Counted before the total can grow past anything the page
			*  could hold, so that a pathological string cannot make the
			*  sum wrap and come out small. */
			bytes += out[argc].len + 1;
			if (bytes > (uint32_t)PAGE_SIZE) return -2;

			argc++;
		}
	}

	*bytes_out = bytes;
	return argc;
}

/* The topmost page of the task's user stack -- the one the argument block
*  goes into -- or 0 if there is none.
*
*  Asked of the task manager, whose business it is where the stacks are. This
*  used to be found instead, as the highest mapped page below the kernel half,
*  which saved a call and silently depended on the stacks living within the
*  four megabytes the search covered. Sixteen-page stacks moved the high slots
*  out of that range. The mapping is still checked, because writing argv
*  through the direct mapping into a frame that is not there would be a write
*  to physical page zero. */
static uint32_t stack_page_of(int pid, addrspace_t space)
{
	uint32_t top;

	top = taskmgr_task_stack_top(pid);
	if (top == 0) return 0;

	if (vmm_get_phys_in(space, top - PAGE_SIZE) == 0) return 0;

	return top - PAGE_SIZE;
}

/* Writes argc, argv and the strings into the task's stack page and hands back
*  the esp the program has to start with. Returns 0 on success.
*
*  Everything is laid out in USER addresses first - base, array, str - and
*  only the store itself is translated, by subtracting the page and adding it
*  to the kernel view of the frame. That is what makes the pointers in the
*  argv array right: they are the addresses the program will use, not the
*  ones this function is writing through.
*
*  The block is placed against the top of the page and the stack grows down
*  from it, so the program has everything between the page's first byte and
*  base to itself. */
static int stack_build(addrspace_t space, uint32_t page,
                       const exec_word *words, int argc,
                       const exec_word *env, int envc, uint32_t *esp_out)
{
	uint32_t  phys;
	char     *kpage;		/* the same frame, seen from the kernel */
	uint32_t  top;			/* first address above the block        */
	uint32_t  strbytes;
	uint32_t  need;
	uint32_t  room;
	uint32_t  base;			/* the esp the program starts with      */
	uint32_t  array;		/* user address of the argv[0] slot     */
	uint32_t  envarr;		/* user address of the envp[0] slot     */
	uint32_t  str;			/* user address of the next string      */
	int       i;

	phys = vmm_get_phys_in(space, page);
	if (phys == 0)
	{
		exec_set_error("the task has no user stack for its arguments");
		return -1;
	}

	phys &= PAGE_ADDR_MASK;

	/* The stack frame comes from the pmm and therefore lies inside the
	*  direct mapping - but the block is written through P2V(), so this is
	*  established rather than assumed. */
	if (phys > DIRECT_MAP_LIMIT)
	{
		exec_set_error("the user stack is outside the direct mapping");
		return -1;
	}

	kpage = (char *)P2V(phys);

	/* Every string with its terminator. Each is bounded by the page before
	*  it is added, so that no sum of lengths can wrap and come out small. */
	strbytes = 0;
	for (i = 0; i < argc; i++)
	{
		if (words[i].len >= (uint32_t)PAGE_SIZE) goto too_big;
		strbytes += words[i].len + 1;
		if (strbytes > (uint32_t)PAGE_SIZE) goto too_big;
	}
	for (i = 0; i < envc; i++)
	{
		if (env[i].len >= (uint32_t)PAGE_SIZE) goto too_big;
		strbytes += env[i].len + 1;
		if (strbytes > (uint32_t)PAGE_SIZE) goto too_big;
	}

	/* The block ends at the top of the page: esp is moved to its base with
	*  taskmgr_task_set_stack(), so nothing has to be kept free above it. */
	top = page + PAGE_SIZE;

	/* Four words - fake return address, argc, argv, envp - then the two
	*  arrays with their null terminators, then the strings. */
	need = 16 + 4 * ((uint32_t)argc + 1) + 4 * ((uint32_t)envc + 1) + strbytes;

	/* What is there to spend, checked before base is computed so that the
	*  subtraction below cannot run off the bottom of the page. The 16 is
	*  the alignment slack the rounding may still take. */
	room = top - (page + EXEC_STACK_MIN_FREE);
	if (need + 16 > room) goto too_big;

	/* base is the esp the program sees, and the ABI wants esp + 4 - the
	*  first argument of a cdecl function - 16 byte aligned, which is the
	*  state a real "call" leaves behind. Rounded down, never up: upwards
	*  would run past the end of the page. */
	base  = top - need;
	base  = ((base - 12) & ~15u) + 12;

	array  = base + 16;
	envarr = array + 4 * ((uint32_t)argc + 1);
	str    = envarr + 4 * ((uint32_t)envc + 1);

	put32(kpage + (base - page),      0);			/* return address */
	put32(kpage + (base - page) + 4,  (uint32_t)argc);
	put32(kpage + (base - page) + 8,  array);
	put32(kpage + (base - page) + 12, envarr);

	for (i = 0; i < argc; i++)
	{
		put32(kpage + (array - page) + 4 * (uint32_t)i, str);

		memcpy(kpage + (str - page), words[i].text,
		       (size_t)words[i].len);
		kpage[(str - page) + words[i].len] = '\0';

		str += words[i].len + 1;
	}

	/* argv[argc]. A program is free to walk the array until it hits this
	*  instead of counting down from argc, and both have to work. */
	put32(kpage + (array - page) + 4 * (uint32_t)argc, 0);

	for (i = 0; i < envc; i++)
	{
		put32(kpage + (envarr - page) + 4 * (uint32_t)i, str);

		memcpy(kpage + (str - page), env[i].text, (size_t)env[i].len);
		kpage[(str - page) + env[i].len] = '\0';

		str += env[i].len + 1;
	}
	put32(kpage + (envarr - page) + 4 * (uint32_t)envc, 0);

	*esp_out = base;
	return 0;

too_big:
	exec_set_error("the arguments do not fit on the user stack");
	last_errno = TOS_E2BIG;
	return -1;
}

/* The default environment as words, for the two spawn paths that have
*  none of their own. env must hold EXEC_DEFAULT_ENVC entries. */
static int default_env_words(exec_word *env)
{
	int i;

	for (i = 0; i < EXEC_DEFAULT_ENVC; i++)
	{
		env[i].text = exec_default_env[i];
		env[i].len  = (uint32_t)strlen(exec_default_env[i]);
	}
	return EXEC_DEFAULT_ENVC;
}

/* --- Spawning ------------------------------------------------------------- */

/* Everything both sources share once the image is ready: a suspended task
*  with an address space of its own, the segments in it, argc and argv on its
*  stack, the entry point set. Returns the pid, or -1 with last_error set.
*
*  args is the command line behind the program name and may be 0, which is
*  what "exec NAME" passes - its syntax has no room for arguments. A module
*  started by typing its name gets the rest of the line exactly as a file
*  does; where the bytes came from is not something a program should be able
*  to tell from its own argv. The argument block is built
*  either way - a program compiled as void _start(int argc, char **argv)
*  reads [esp+4] and [esp+8] whether it was given anything or not, so a path
*  that skipped this would hand it two words of whatever the stack page ends
*  in. There is no "no arguments" case, only argc == 1. */
static int spawn_image(const exec_image *img, const char *name,
                       const exec_word *words, int argc,
                       const exec_word *env, int envc,
                       const tos_spawn_opts *opts, int prio)
{
	addrspace_t space;
	uint32_t    stack;
	uint32_t    entry;
	uint32_t    end;
	uint32_t    esp;
	int         pid;
	int         rc;

	/* The task comes first and comes suspended: it owns the address space
	*  the segments are mapped into, and it must not be scheduled while its
	*  image is still half in place. The entry point is still unknown here,
	*  which is exactly why it is passed as 0 and set further down. */
	pid = taskmgr_add_user_task(0, name, prio);
	if (pid < 0)
	{
		exec_set_error("no free task slot or no memory for the address space");
		last_errno = TOS_EAGAIN;
		return -1;
	}

	space = taskmgr_task_space(pid);
	if (space == 0)
	{
		exec_set_error("the new task has no address space of its own");
		taskmgr_task_abort(pid, EXEC_ABORT_ERRNO, last_error);
		return -1;
	}

	stack = stack_page_of(pid, space);
	if (stack == 0)
	{
		exec_set_error("the new task has no user stack");
		taskmgr_task_abort(pid, EXEC_ABORT_ERRNO, last_error);
		return -1;
	}

	entry = 0;
	esp   = 0;
	end   = 0;

	/* Every failure from here on leaves a half built task behind, so it is
	*  aborted with the reason attached. The frames and page tables already
	*  mapped belong to its address space and go back to the pmm with it -
	*  there is deliberately no second list of them here that could free
	*  them a second time. */
	if (load_image(space, img, &entry, &end) != 0)
	{
		taskmgr_task_abort(pid, EXEC_ABORT_ERRNO, last_error);
		return -1;
	}

	/* The heap starts on the first page above the image. brk() grows it
	*  from there; until the program asks, nothing is mapped. */
	if (taskmgr_task_set_brk_base(pid, end) != 0)
	{
		exec_set_error("the image end was not accepted by the task manager");
		taskmgr_task_abort(pid, EXEC_ABORT_ERRNO, last_error);
		return -1;
	}

	/* After the segments, because a segment that reached into the stack
	*  page would have been refused by load_segment() as "overlaps something
	*  already mapped" - and if it had not been, the arguments would now be
	*  sitting in the program's own data. */
	if (stack_build(space, stack, words, argc, env, envc, &esp) != 0)
	{
		taskmgr_task_abort(pid, EXEC_ABORT_ERRNO, last_error);
		return -1;
	}

	/* The process around the task: descriptors, working directory, parent
	*  (proc.c). Last of the things that can fail for want of memory, and
	*  before the task can run -- a program must find 0, 1 and 2 open on its
	*  first instruction. Aborting afterwards is safe: the reaper releases a
	*  proc whose task ended, whatever state it got to. */
	rc = proc_create(pid, opts);
	if (rc != 0)
	{
		exec_set_error(rc == -TOS_EBADF
		               ? "a descriptor handed to the program is not open"
		               : "no memory for the program's descriptor table");
		last_errno = -rc;
		taskmgr_task_abort(pid, EXEC_ABORT_ERRNO, last_error);
		return -1;
	}

	/* The last two steps, and the ones that turn the loaded image into
	*  something that can run. Both refuse a task that is not suspended any
	*  more, which would mean somebody started this one behind our back.
	*
	*  The stack pointer first: a task whose entry point is set is complete
	*  as far as taskmgr_task_start() is concerned, so setting it before esp
	*  would leave a window in which the program could be started with its
	*  esp still at the top of the page, on top of its own argument block. */
	if (taskmgr_task_set_stack(pid, esp) != 0)
	{
		exec_set_error("the stack pointer was not accepted by the task manager");
		taskmgr_task_abort(pid, EXEC_ABORT_ERRNO, last_error);
		return -1;
	}

	if (taskmgr_task_set_entry(pid, entry) != 0)
	{
		exec_set_error("the entry point was not accepted by the task manager");
		taskmgr_task_abort(pid, EXEC_ABORT_ERRNO, last_error);
		return -1;
	}

	/* Suspended on purpose. The caller starts it with taskmgr_task_start()
	*  once it is done looking at it. */
	return pid;
}

/* Loads the ELF file at path as a new ring 3 task and returns its pid, or a
*  negative value with exec_last_error() set. Like exec_spawn(), the task
*  comes back suspended.
*
*  args is everything behind the program name on the command line, one
*  string, or 0 when there is nothing. It is split into words here, not by
*  the caller: what a word is belongs to the argument vector, and a caller
*  that had to split it first would need somewhere to put the pieces.
*
*  argv[0] is the last component of path, so a program called as
*  "/BIN/CAT.ELF" sees "CAT.ELF" and not the whole path. The path is where
*  the file was found, the name is what the program is called, and the two
*  are only the same by accident. */
/* args, the rest of a command line, as words behind argv[0] = name. 0 or
*  -1 with last_error set. */
static int words_from_args(const char *name, const char *args,
                           exec_word *words, int *argc)
{
	uint32_t bytes;
	int      n;

	n = args_split(name, args, words, EXEC_ARGV_MAX, &bytes);
	if (n == -1)
	{
		exec_set_error("too many arguments");
		last_errno = TOS_E2BIG;
		return -1;
	}
	if (n < 0)
	{
		exec_set_error("the arguments do not fit on the user stack");
		last_errno = TOS_E2BIG;
		return -1;
	}
	*argc = n;
	return 0;
}

static int spawn_path(const char *path, const char *args, int prio)
{
	exec_image img;
	exec_word  words[EXEC_ARGV_MAX];
	exec_word  env[EXEC_DEFAULT_ENVC];
	char       name[EXEC_NAME_MAX];
	int        argc;
	int        envc;
	int        pid;

	exec_set_error("");

	if (path == 0 || path[0] == '\0')
	{
		exec_set_error("no file name given");
		return -1;
	}

	if (image_open_file(&img, path) != 0) return -1;

	name_from_path(path, name, EXEC_NAME_MAX);

	if (words_from_args(name, args, words, &argc) != 0)
	{
		image_close(&img);
		return -1;
	}
	envc = default_env_words(env);

	pid = spawn_image(&img, name, words, argc, env, envc, 0, prio);

	/* The header copy has done its job either way: the segments are in the
	*  task's frames, and nothing below this line reads from the file again.
	*  Released before the pid is returned, so that a caller which starts
	*  the task immediately does not run it against a heap this loader is
	*  still holding on to. */
	image_close(&img);

	return pid;
}

/* What spawnv() calls: a program by path, with an argument vector and an
*  environment the caller has already copied into kernel memory, and with
*  0, 1 and 2 remapped as opts says (opts may be 0). argc 0 makes argv[0]
*  the file's own name; envp 0 gives EXEC_DEFAULT_ENV. The task comes back
*  suspended, like every other spawn.
*
*  Files only. Until v0.9 a path whose file could not be opened fell back to
*  the boot module of the same name, for the machine whose disk the kernel
*  cannot read; that machine now mounts the boot RAM disk, where the file is
*  the same as on the disk, and the fallback went with the modules. */
static int spawn_vec(const char *path, const char *const *argv, int argc,
                     const char *const *envp, int envc,
                     const tos_spawn_opts *opts, int prio)
{
	exec_image  img;
	exec_word  *words;
	exec_word  *env;
	char        name[EXEC_NAME_MAX];
	int         pid;
	int         i;

	exec_set_error("");

	if (path == 0 || path[0] == '\0')
	{
		exec_set_error("no file name given");
		return -1;
	}
	if (argc < 0 || envc < 0 || argc > TOS_ARGV_MAX || envc > TOS_ARGV_MAX)
	{
		exec_set_error("too many arguments");
		last_errno = TOS_E2BIG;
		return -1;
	}

	/* Up to 2 * TOS_ARGV_MAX + 1 words: half a kilobyte and more, which
	*  is not something to put on a 4 KiB kernel stack. */
	words = (exec_word *)malloc(sizeof(exec_word) *
	                            (size_t)(argc + 1 + (envp ? envc : EXEC_DEFAULT_ENVC)));
	if (words == 0)
	{
		exec_set_error("no memory for the argument vector");
		last_errno = TOS_ENOMEM;
		return -1;
	}

	name_from_path(path, name, EXEC_NAME_MAX);

	if (argc == 0)
	{
		words[0].text = name;
		words[0].len  = (uint32_t)strlen(name);
		argc = 1;
	}
	else
	{
		for (i = 0; i < argc; i++)
		{
			words[i].text = argv[i];
			words[i].len  = (uint32_t)strlen(argv[i]);
		}
	}

	env = words + argc;
	if (envp == 0)
	{
		envc = default_env_words(env);
	}
	else
	{
		for (i = 0; i < envc; i++)
		{
			env[i].text = envp[i];
			env[i].len  = (uint32_t)strlen(envp[i]);
		}
	}

	if (image_open_file(&img, path) != 0)
	{
		free(words);
		return -1;                      /* image_open_file's reason stands */
	}
	pid = spawn_image(&img, name, words, argc, env, envc, opts, prio);
	image_close(&img);

	free(words);
	return pid;
}

/* --- The entry points ----------------------------------------------------- */

/* Each load runs as one task_nokill_begin()/_end() stretch (system.h) in the
*  caller's context. The loader holds things only its own locals know of:
*  the FAT node of the file from image_open_file() to image_close(), the
*  heap copy of the headers and the argument words, and from
*  taskmgr_add_user_task() on a task that is built and not started, whose
*  proc holds a reference on every descriptor it inherits. A kill from
*  outside -- Ctrl+C on the program that called spawnv() -- would leave all
*  of it taken for good: an open node makes the file EBUSY for every later
*  rename and delete. With the stretch the kill waits for the end of the
*  load, which disk reads with their timeouts bound.
*
*  The task still comes back suspended. A caller that must not leave it
*  that way if it is killed right after holds a stretch of its own around
*  the load and taskmgr_task_start() (sys_spawnv()); the stretches nest. */
int exec_spawn_path(const char *path, const char *args, int prio)
{
	int pid;

	task_nokill_begin();
	pid = spawn_path(path, args, prio);
	task_nokill_end();
	return pid;
}

int exec_spawn_vec(const char *path, const char *const *argv, int argc,
                   const char *const *envp, int envc,
                   const tos_spawn_opts *opts, int prio)
{
	int pid;

	task_nokill_begin();
	pid = spawn_vec(path, argv, argc, envp, envc, opts, prio);
	task_nokill_end();
	return pid;
}
