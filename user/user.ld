/* TomatOS - Link script for user space programs
*  Desc: Turns a freestanding object file into an ET_EXEC the loader can map.
*
*  ------------------------------------------------------------------------
*  Why 0x00400000
*  ------------------------------------------------------------------------
*  The address has to satisfy four things at once:
*
*    1. Below KERNEL_VIRTUAL_BASE (0xC0000000, src/include/vmm.h). Everything
*       from there up belongs to the kernel and is mapped without PAGE_USER,
*       so a program placed there would fault on its first instruction.
*
*    2. Clear of the user stacks. taskmgr parks them directly under the
*       kernel: USER_STACK_REGION_TOP is 0xBFFFF000 and with 64 tasks at
*       68 KiB per slot the region reaches down to 0xBFBBF000 (src/kernel/tasks.c).
*       4 MiB is nowhere near it -- there are almost 3 GiB of untouched
*       address space between the two. The heap SYS_BRK grows starts on the
*       first page above the image and may reach up to the framebuffer
*       window at 0xB0000000 (src/kernel/syscall.c).
*
*    3. NOT at 0. The first page table entry stays unmapped on purpose, so a
*       null pointer dereference in ring 3 is a page fault instead of a
*       silent read of whatever happens to live at address 0. Linking at
*       0x00400000 leaves the entire first 4 MiB unmapped.
*
*    4. Aligned to 4 MiB, i.e. exactly on a page directory boundary. The
*       program therefore starts a page table of its own (PDE index 1) and
*       shares it with nothing -- one page table covers 4 MiB, which is more
*       than any program here will need for a long time. Had the program been
*       linked at, say, 0x08048000 (the traditional System V i386 address) it
*       would sit in the middle of a directory entry for no benefit.
*
*  ------------------------------------------------------------------------
*  Why exactly one PT_LOAD
*  ------------------------------------------------------------------------
*  The loader in src/kernel/exec.c walks the program headers and acts on PT_LOAD
*  only; it allocates a frame per page, copies p_filesz bytes in, zeroes the
*  rest up to p_memsz and maps the result with PAGE_USER. Every additional
*  segment is another allocate-copy-map round for no gain: 32-bit x86 without
*  PAE has no NX bit, so splitting text and data into a read-execute and a
*  read-write segment would not actually buy any protection here. The
*  explicit PHDRS block below therefore declares a single RWX segment, and
*  because the block is explicit, ld emits that one and nothing else -- no
*  PT_GNU_STACK, no PT_GNU_PROPERTY, no PT_PHDR to confuse anyone reading
*  "readelf -l".
*
*  .bss goes into the same segment and is the reason p_memsz comes out larger
*  than p_filesz, which is precisely the case the loader has to zero.
*
*  There is no PT_INTERP and no PT_DYNAMIC: the programs are linked -static,
*  and the loader rejects a PT_INTERP outright because there is no dynamic
*  linker to hand the file to.
*/

ENTRY(_start)

PHDRS
{
    /* FLAGS(7) = PF_R | PF_W | PF_X */
    load PT_LOAD FLAGS(7);
}

SECTIONS
{
    . = 0x00400000;

    /* The input sections of one kind are listed in the order GNU ld's own
    *  default script lists them, and that order is the only reason there
    *  is more than one line here. Code GCC knows to be cold, startup-only
    *  or hot goes into groups of its own, and .text.sorted.* -- sections a
    *  compiler or a profile asked to have placed in a fixed order -- is
    *  SORTed by name as they ask. The legacy programs are compiled without
    *  -ffunction-sections and have none of these, so for them all of this
    *  collapses into the single *(.text) it was before. */
    .text : {
        *(.text.unlikely .text.*_unlikely .text.unlikely.*)
        *(.text.exit .text.exit.*)
        *(.text.startup .text.startup.*)
        *(.text.hot .text.hot.*)
        *(SORT(.text.sorted.*))
        *(.text .text.*)
    } :load

    .rodata : {
        *(.rodata .rodata.*)
    } :load

    /* The constructor and destructor tables. newlib's __libc_init_array(),
    *  called by crt0 before main(), walks the first two from __*_start to
    *  __*_end and calls every pointer in them; __libc_fini_array() walks
    *  the third backwards at exit(). C code puts functions here with
    *  __attribute__((constructor)), and C++ static constructors live here
    *  too. KEEP, because nothing REFERS to an entry -- the table is read
    *  by address -- so --gc-sections would otherwise throw every one of
    *  them away as unused and the program would start without them, with
    *  nothing to say so. The numbered .init_array.NNNNN sections carry a
    *  priority and go first, in priority order.
    *
    *  PROVIDE_HIDDEN, because newlib declares these symbols weak and a
    *  legacy program, which has no crt0 and no newlib, does not refer to
    *  them at all; they are defined only for whoever asks. */
    .preinit_array : {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } :load

    .init_array : {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    } :load

    .fini_array : {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } :load

    .data : {
        *(.data .data.*)
    } :load

    /* Thread-local storage is collected only so that it can be refused.
    *  A __thread variable is addressed through %gs, the thread pointer,
    *  and a TomatOS program has no %gs segment and no TLS block for the
    *  loader to copy a template into -- the first access would fault, or
    *  worse, read somebody else's memory through a stale selector. newlib
    *  is built single threaded (tools/build-newlib.sh) and has none, so the
    *  only way here is a program's own __thread, and that should be an
    *  error at link time rather than a mystery at run time. */
    .tdata : {
        *(.tdata .tdata.*)
    } :load

    .tbss : {
        *(.tbss .tbss.*)
    } :load

    ASSERT(SIZEOF(.tdata) == 0 && SIZEOF(.tbss) == 0,
           "user.ld: thread-local (__thread) data is not supported -- there is no %gs for a program")

    /* COMMON is what an uninitialised global in a file compiled with
    *  -fcommon becomes (GCC 10 and later default to -fno-common, older
    *  code and some libraries still produce it); it is .bss by another
    *  name and belongs with it. */
    .bss : {
        *(.bss .bss.*)
        *(COMMON)
    } :load

    /* The end of the image, under the three names code has used for it.
    *  newlib's malloc does not need them -- its _sbrk() asks the kernel
    *  where the break is -- but ported code that does "extern char end[]"
    *  to find the heap expects one of them to exist. The kernel's break
    *  starts on the first page above this address. */
    _end = .;
    PROVIDE(end = .);
    PROVIDE(__end__ = .);

    /* Nothing here reads its own unwind tables or build notes, and a
    *  .note.* section would otherwise drag a segment along. */
    /DISCARD/ : {
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.note .note.*)
        *(.comment)
    }
}
