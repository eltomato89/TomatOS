/* TomatOS - windows for programs
*  Desc: Pixel buffers shared between a program and the desktop, and the
*        events that go from the desktop to the program.
*
*  ------------------------------------------------------------------------
*  What this is
*  ------------------------------------------------------------------------
*  Until v0.8 the only program that could draw on the screen was the one
*  that held all of it, and the only windows were the ones compiled into
*  that program. This file lets any program have a window of its own while
*  the desktop (user/gui, the framebuffer's owner) decides where it goes,
*  what is in front, and who gets the keys -- and it does so without any
*  program being able to take the desktop down with it.
*
*  A window is three things here:
*
*    kbuf    the PIXELS: frames from the pmm, zeroed, XRGB8888 with a pitch
*            of width * 4. Reference counted, because two address spaces map
*            them at once -- the program draws into them, the desktop copies
*            out of them -- and either may go first.
*    kwin    the WINDOW: who owns it, its title, what the desktop has not
*            heard about yet (the notice bits and the damage), and a ring of
*            events going the other way.
*    kfile   the DESCRIPTOR the program holds (KF_WINDOW). read() takes the
*            events out of the ring, poll() says whether there are any, and
*            closing the last descriptor closes the window.
*
*  The program draws into its buffer whenever it likes and then says which
*  rectangle changed (win_ctl(TOS_WIN_DAMAGE)). The desktop learns that from
*  wm_poll(), copies the rectangle out of its own read-only mapping of the
*  same frames, and posts TOS_EV_FRAME once it is on the screen -- which is
*  the program's cue to draw the next picture. Nothing is copied in the
*  kernel; the only bytes that cross are notices and events.
*
*  ------------------------------------------------------------------------
*  Who may map, who may unmap, who frees
*  ------------------------------------------------------------------------
*  THE ONE RULE: a task maps and unmaps pages only in its OWN address space.
*  A window's buffer is mapped into two spaces, the program's and the
*  desktop's, and either task can die at any moment -- by a page fault, by
*  "taskmgr -k", by Ctrl+C -- in which case whatever cleans up after it runs
*  in another task: the reaper, in the kernel's space. Editing a dead task's
*  page tables from there would be a write into a directory the reaper may
*  free a moment later, and editing a LIVE task's tables from outside is the
*  kind of thing syscall.c's argument about user pointers rests on never
*  happening (see syscall_install()).
*
*  So every mapping is recorded with the task and the space it lives in (a
*  kmap), and taking it down is decided by kmap_how():
*
*    - the calling task is that task, standing in that space: unmap the
*      pages, hand the granules back, drop the reference;
*    - that task has ended: drop the reference and leave the pages. They
*      are mapped PAGE_NOFREE, so vmm_destroy_space() takes the mapping down
*      without handing the frames to the pmm, and the task never runs again
*      to look through them;
*    - anything else: leave it alone. It is dropped later, by that task
*      itself or by whoever cleans up after it (syswin_task_gone()).
*
*  The FRAMES go back to the pmm when the last reference goes, whoever drops
*  it: the program closing its window, the desktop unmapping it, the reaper.
*  A frame can therefore be free while a dead task's page table still names
*  it, and that is fine for the reason just given.
*
*  ------------------------------------------------------------------------
*  Where the buffers go in an address space
*  ------------------------------------------------------------------------
*  PROC_WIN_BASE (0xB1000000) up, in granules of 4 MiB, 58 of them, tracked
*  in proc->winmap -- the space between the framebuffer window (SYS_FB_VIRT,
*  0xB0000000 plus at most 16 MiB) and the lowest user stack (0xBFBBF000; see
*  the map at SYS_FB_VIRT in syscall.c). A granule is one page directory
*  entry, so a buffer starts a page table of its own and shares it with
*  nothing; and both the program and the desktop take their mappings from
*  the same kind of region, each in its own space. The largest window,
*  1920x1080, is 7.9 MiB and two granules.
*
*  ------------------------------------------------------------------------
*  Concurrency
*  ------------------------------------------------------------------------
*  One processor; tasks are preempted, also inside system calls. So every
*  field another task can look at is changed with interrupts off, in short
*  steps, and the slow work -- zeroing frames, mapping two thousand pages,
*  freeing them -- happens afterwards on things that are either private to
*  the caller or held by a reference.
*
*  The kwin structures themselves are never freed. A slot's structure is
*  allocated the first time the slot is used and kept for good (sixteen of
*  them, some 2.4 KiB each, at most), and a window is named by its id,
*  generation << 8 | slot. Code that let interrupts on in the middle of
*  working on a window therefore never holds a dangling pointer; it holds a
*  pointer to a structure that may since have become a different window, and
*  it checks the id again (w->id != id) before it touches anything. That is
*  also what makes a stale id from the desktop harmless: it names nothing.
*
*  The poll() channel of a window, &w->ev, is stable for the same reason.
*
*  Interrupts off keep other tasks from seeing half a change. They do not
*  keep the CALLING task from being stopped, and a kill from outside --
*  kill(), Ctrl+C, "taskmgr -k" -- used to stop it wherever it was. Every
*  teardown here takes a buffer or a mapping out of its window first and
*  wipes and frees it afterwards, with interrupts on; a task stopped in
*  between left up to 8 MiB of frames that nothing named any more, charged
*  to syswin_bytes for good. So every stretch that holds a buffer, a
*  reference or a charge only in its locals is marked with
*  task_nokill_begin()/_end() (system.h), and a kill that comes meanwhile
*  is carried out at the end of it: kbuf_put(), kwin_client_gone() and
*  kwin_drop_maps_of() for their own length -- they also run from close()
*  and from the release of a program that has ended -- and the calls that
*  build, swap or drop buffers (win_create(), TOS_WIN_RESIZE, wm_map(),
*  wm_unmap()) for the whole call. None of them waits for anything, so a
*  kill is late by the time it takes to wipe or map one buffer. The order
*  the builders keep -- the slot first, the buffer hung in before it is
*  filled -- still counts for the one thing that stops a task at once: a
*  fault.
*
*  ------------------------------------------------------------------------
*  The desktop
*  ------------------------------------------------------------------------
*  "The desktop" is the program holding the framebuffer (sysfb_owner in
*  syscall.c) and only it may use wm_poll(), wm_map(), wm_unmap() and
*  wm_post(). It is ADOPTED on its first such call: every live window is
*  then announced to it afresh (TOS_WM_NEW), and every program that had
*  been told TOS_EV_DESKTOP_GONE hears TOS_EV_DESKTOP_BACK. When it gives
*  the screen back or ends, syswin_desktop_gone() drops its mappings and
*  tells every program TOS_EV_DESKTOP_GONE -- the windows live on, and the
*  next desktop shows them again. A window created while there is no
*  desktop starts with TOS_EV_DESKTOP_GONE in its ring, so a program always
*  knows whether anybody shows it.
*/
#include <system.h>
#include <stdio.h>
#include <string.h>
#include <mm.h>
#include <vmm.h>
#include <syscall.h>
#include <proc.h>
#include <sysimpl.h>
#include <uaccess.h>
#include <syswin.h>

/* Windows in the whole system. A window costs its buffer, its slot's
*  structure and a descriptor; sixteen is far more than a 64 MB machine
*  shows at once, and the id keeps eight bits for the slot. */
#define SYSWIN_MAX           16

/* Events a window holds that its program has not read yet. Thirty-two
*  bytes each, so 2 KiB a window. A program that does not read loses its
*  OLDEST events, not its newest: the newest say where things are now.
*  Mouse moves merge (kwin_post()), so a moving pointer costs one entry. */
#define SYSWIN_EVENTS        64

/* All pixel buffers together. 16 MiB is two full-screen windows or a dozen
*  ordinary ones, on a machine that runs in 64 MB with the desktop's own
*  17 MB of back buffer and wallpaper; the plan's test is the desktop, two
*  demo windows and a TLS fetch at once. */
#define SYSWIN_BYTES_MAX     0x01000000u

/* Frames left free for the kernel when a buffer is allocated: the network,
*  the disk cache, the next program's page tables. The same reserve brk()
*  keeps (SYS_BRK_RESERVE in syscall.c), for the same reason -- a window is
*  ring 3 asking for memory, just in a different shape. */
#define SYSWIN_RESERVE       512u

/* The bound on one wait in a blocking read(). Only a missed wake would
*  ever reach it. */
#define SYSWIN_WAIT_MS       1000

#define KWIN_FREE            0     /* the slot holds no window            */
#define KWIN_CREATING        1     /* win_create() is building it         */
#define KWIN_LIVE            2
#define KWIN_CLOSED          3     /* its program has let go of it; the
                                      desktop may still have to hear so and
                                      unmap it                            */

/* What kmap_how() decides. */
#define KMAP_KEEP            0
#define KMAP_UNMAP           1
#define KMAP_DROP            2

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

typedef struct kbuf
{
	int        refs;
	uint32_t   w;
	uint32_t   h;
	uint32_t   pitch;
	uint32_t   wanted;      /* pages the buffer has when it is complete */
	uint32_t   pages;       /* frames[] filled so far                   */
	uint32_t  *frames;      /* physical addresses                       */
} kbuf;

/* One buffer, mapped into one address space. buf holds a reference while
*  it is set. */
typedef struct
{
	kbuf        *buf;
	uint32_t     addr;
	uint32_t     first;     /* the first granule, and how many          */
	uint32_t     granules;
	addrspace_t  space;
	int          pid;
	uint32_t     gen;
} kmap;

typedef struct kwin
{
	int            slot;
	uint32_t       gen;
	uint32_t       id;
	int            state;     /* KWIN_*                                 */

	int            owner;     /* the program that made it               */
	uint32_t       owner_gen;
	int            kf_open;   /* a kfile names it                       */

	kbuf          *buf;       /* what the window shows: what wm_map()
	                             maps. One reference.                   */
	uint32_t       w;
	uint32_t       h;
	kmap           cmap;      /* buf, in the owner's space               */

	kbuf          *next_buf;  /* TOS_WIN_RESIZE, while it builds the new */
	kmap           next_map;  /* buffer and maps it                      */

	kmap           dmap;      /* a buffer in the desktop's space -- after
	                             a resize the old one, until the desktop
	                             maps the new                           */

	uint32_t       notice;    /* TOS_WM_* the desktop has not been told  */
	tos_rect       damage;    /* their union, with TOS_WM_DAMAGE         */
	int            announced; /* the desktop knows this window           */
	int            orphaned;  /* told TOS_EV_DESKTOP_GONE, not yet BACK  */

	char           title[TOS_WIN_TITLE_MAX];
	uint32_t       flags;     /* TOS_WIN_F_*, passed on to the desktop   */

	uint32_t       ev_head;   /* next to be read                         */
	uint32_t       ev_tail;   /* next to be written                      */
	tos_win_event  ev[SYSWIN_EVENTS];
} kwin;

static kwin     *syswin_tab[SYSWIN_MAX];
static uint32_t  syswin_bytes;            /* in all kbufs, page rounded   */

static int       syswin_desk_pid = -1;    /* the adopted desktop          */
static uint32_t  syswin_desk_gen;
static int       syswin_desk_chan;        /* its address is the channel   */

static unsigned long irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* The task in slot pid, generation gen, will never run again. */
static int task_ended(int pid, uint32_t gen)
{
	int state;

	if (pid < 0 || pid >= MAX_TASKS) return 1;
	if (taskmgr_task_gen(pid) != gen) return 1;

	state = taskmgr_task_state(pid);
	return state == TASK_STATE_EXITED || state == TASK_STATE_ABORTED ||
	       state == TASK_STATE_NULL;
}

/* ------------------------------------------------------------------ */
/* Pixel buffers                                                       */
/* ------------------------------------------------------------------ */

/* A buffer for w x h pixels, with no frames yet: charged against the cap,
*  one reference, 0 when the cap or the heap says no. The frames come from
*  kbuf_fill(), separately, so that a buffer can be hung into its window
*  BEFORE the slow part -- a program stopped while its frames are being
*  zeroed (a fault; a kill waits, see the header) then leaves a buffer its
*  cleanup can find, rather than a few megabytes nobody knows about. */
static kbuf *kbuf_new(uint32_t w, uint32_t h)
{
	unsigned long irq;
	uint32_t pages;
	uint32_t bytes;
	kbuf *b;

	/* w <= TOS_WIN_MAX_W and h <= TOS_WIN_MAX_H, checked by every caller,
	*  so this is at most 7.9 MiB and nothing here can wrap. */
	pages = (w * 4u * h + PAGE_SIZE - 1) / PAGE_SIZE;
	bytes = pages * PAGE_SIZE;

	irq = irq_save();
	if (syswin_bytes + bytes > SYSWIN_BYTES_MAX)
	{
		irq_restore(irq);
		return 0;
	}
	syswin_bytes += bytes;
	irq_restore(irq);

	b = (kbuf *)malloc(sizeof(kbuf));
	if (b != 0)
	{
		b->frames = (uint32_t *)malloc(pages * sizeof(uint32_t));
		if (b->frames == 0)
		{
			free(b);
			b = 0;
		}
	}

	if (b == 0)
	{
		irq = irq_save();
		syswin_bytes -= bytes;
		irq_restore(irq);
		return 0;
	}

	b->refs   = 1;
	b->w      = w;
	b->h      = h;
	b->pitch  = w * 4u;
	b->wanted = pages;
	b->pages  = 0;
	return b;
}

/* The frames: every one zeroed -- the program sees them, and they may have
*  been somebody else's -- and inside the direct mapping, because zeroing
*  them is a write through P2V(). 0 or -TOS_ENOMEM; on failure the frames
*  taken so far stay in the buffer and go back with it. */
static int kbuf_fill(kbuf *b)
{
	unsigned long irq;
	uint32_t frame;

	if (pmm_free_frames_count() < b->wanted - b->pages + SYSWIN_RESERVE)
		return -TOS_ENOMEM;

	while (b->pages < b->wanted)
	{
		frame = (uint32_t)pmm_alloc_frame();
		if (frame == 0) return -TOS_ENOMEM;
		if (frame > (uint32_t)DIRECT_MAP_LIMIT)
		{
			pmm_free_frame((void *)frame);
			return -TOS_ENOMEM;
		}

		memset(P2V(frame), 0, PAGE_SIZE);

		/* The frame and the count in one step, so a cleanup in another
		*  task never sees one without the other. */
		irq = irq_save();
		b->frames[b->pages] = frame;
		b->pages++;
		irq_restore(irq);
	}
	return 0;
}

static void kbuf_ref(kbuf *b)
{
	unsigned long irq;

	irq = irq_save();
	b->refs++;
	irq_restore(irq);
}

/* Drops a reference; the last one gives the frames back. They are wiped on
*  the way, for the reason vmm_destroy_space() wipes a program's own frames:
*  what was in a window -- a password being typed, a page of mail -- should
*  not lie in free memory until somebody reuses it.
*
*  Once the count is 0 the frames are named by nothing but this call's
*  locals, and the wipe takes a while, so a kill waits for the end of it
*  (see the header). Callers that took b out of a window are in a stretch
*  of their own already, from before they took it; this one nests. */
static void kbuf_put(kbuf *b)
{
	unsigned long irq;
	uint32_t i;
	int last;

	if (b == 0) return;

	task_nokill_begin();

	irq = irq_save();
	b->refs--;
	last = (b->refs == 0);
	irq_restore(irq);

	if (last)
	{
		for (i = 0; i < b->pages; i++)
		{
			memset(P2V(b->frames[i]), 0, PAGE_SIZE);
			pmm_free_frame((void *)b->frames[i]);
		}

		irq = irq_save();
		syswin_bytes -= b->wanted * PAGE_SIZE;
		irq_restore(irq);

		free(b->frames);
		free(b);
	}

	task_nokill_end();
}

/* ------------------------------------------------------------------ */
/* Mappings                                                            */
/* ------------------------------------------------------------------ */

/* first..first+n-1 of p's window region, or -1 when there is no such run
*  free. Only ever p's own task calls this (proc.h, rule 1). */
static int winmap_take(proc *p, uint32_t n)
{
	uint64_t mask;
	uint32_t first;

	if (p == 0 || n == 0 || n > PROC_WIN_GRANULES) return -1;

	for (first = 0; first + n <= PROC_WIN_GRANULES; first++)
	{
		mask = (((uint64_t)1 << n) - 1) << first;
		if ((p->winmap & mask) == 0)
		{
			p->winmap |= mask;
			return (int)first;
		}
	}
	return -1;
}

static void winmap_give(proc *p, uint32_t first, uint32_t n)
{
	uint64_t mask;

	if (p == 0 || n == 0) return;
	mask = (((uint64_t)1 << n) - 1) << first;
	p->winmap &= ~mask;
}

/* A place for b in the CALLING task's window region, described in *m but
*  not mapped yet and holding no reference yet. 0, or -TOS_ENOMEM when the
*  region is full, -TOS_EINVAL for a caller without a proc. */
static int kmap_prepare(kmap *m, kbuf *b)
{
	proc *p;
	uint32_t n;
	int first;

	p = proc_self();
	if (p == 0) return -TOS_EINVAL;

	n = (b->wanted * PAGE_SIZE + PROC_WIN_GRANULE - 1) / PROC_WIN_GRANULE;
	first = winmap_take(p, n);
	if (first < 0) return -TOS_ENOMEM;

	m->buf      = b;
	m->addr     = PROC_WIN_BASE + (uint32_t)first * PROC_WIN_GRANULE;
	m->first    = (uint32_t)first;
	m->granules = n;
	m->space    = vmm_current_space();
	m->pid      = taskmgr_get_currpid();
	m->gen      = taskmgr_task_gen(m->pid);
	return 0;
}

/* Maps every frame of m->buf at m->addr in the CURRENT space, which
*  kmap_prepare() recorded as m->space. PAGE_NOFREE because the frames are
*  the buffer's, not the space's: see the header. */
static int kmap_fill(const kmap *m, int writable)
{
	uint32_t flags;
	uint32_t i;

	flags = PAGE_PRESENT | PAGE_USER | PAGE_NOFREE;
	if (writable) flags |= PAGE_WRITE;

	for (i = 0; i < m->buf->pages; i++)
	{
		if (vmm_map(m->addr + i * PAGE_SIZE, m->buf->frames[i], flags) != 0)
			return -TOS_ENOMEM;
	}
	return 0;
}

/* Whether m can be taken down from here and now, and how -- the three cases
*  in the header. Interrupts are off: the answer is about the task in
*  m->pid, which must not end between the question and the caller acting
*  on it by taking m out of its window. */
static int kmap_how(const kmap *m)
{
	int pid;

	if (m->buf == 0) return KMAP_KEEP;

	pid = taskmgr_get_currpid();
	if (pid == m->pid && taskmgr_task_gen(pid) == m->gen &&
	    vmm_current_space() == m->space)
		return KMAP_UNMAP;

	if (task_ended(m->pid, m->gen)) return KMAP_DROP;
	return KMAP_KEEP;
}

/* Takes down a mapping that kmap_how() allowed and the caller has already
*  taken out of its window, with interrupts on. The caller is inside a
*  task_nokill_begin() stretch that began before it took m out: from then
*  until here m's reference is in nothing but the caller's locals. */
static void kmap_undo(kmap *m, int how)
{
	unsigned long irq;
	uint32_t bytes;
	uint32_t off;

	if (m->buf == 0 || how == KMAP_KEEP) return;

	if (how == KMAP_UNMAP)
	{
		/* Every page of the range, mapped or not: a mapping that failed
		*  half way is taken down by the same walk, and vmm_unmap() of a
		*  page that is not there changes nothing. */
		bytes = m->buf->wanted * PAGE_SIZE;
		for (off = 0; off < bytes; off += PAGE_SIZE)
			vmm_unmap(m->addr + off);

		/* The granules go back into the caller's own proc -- or nowhere,
		*  when the caller is in the middle of its exit and its proc is
		*  already claimed (proc_of() answers 0 then, and the proc goes
		*  with everything in it). */
		irq = irq_save();
		winmap_give(proc_of(m->pid), m->first, m->granules);
		irq_restore(irq);
	}

	kbuf_put(m->buf);
	m->buf = 0;
}

/* ------------------------------------------------------------------ */
/* Windows                                                             */
/* ------------------------------------------------------------------ */

/* The window id names, or 0. Interrupts are off. */
static kwin *kwin_by_id(uint32_t id)
{
	uint32_t slot;
	kwin *w;

	slot = id & 0xFF;
	if (slot >= SYSWIN_MAX) return 0;

	w = syswin_tab[slot];
	if (w == 0 || w->state == KWIN_FREE || w->id != id) return 0;
	return w;
}

/* A free slot, made into a window in KWIN_CREATING owned by the caller, or
*  0 when all SYSWIN_MAX are taken or the heap is out. A slot's structure is
*  allocated the first time the slot is used and never freed (see the
*  header), so this tries the slots that have one first. */
static kwin *kwin_claim(int owner, uint32_t owner_gen)
{
	unsigned long irq;
	kwin *fresh;
	kwin *w;
	uint32_t gen;
	int slot;
	int i;

	fresh = 0;
	for (;;)
	{
		irq = irq_save();

		slot = -1;
		for (i = 0; i < SYSWIN_MAX && slot < 0; i++)
			if (syswin_tab[i] != 0 && syswin_tab[i]->state == KWIN_FREE)
				slot = i;

		for (i = 0; i < SYSWIN_MAX && slot < 0 && fresh != 0; i++)
		{
			if (syswin_tab[i] == 0)
			{
				syswin_tab[i] = fresh;
				fresh = 0;
				slot = i;
			}
		}

		if (slot >= 0) break;

		for (i = 0; i < SYSWIN_MAX && syswin_tab[i] != 0; i++)
			;
		irq_restore(irq);

		if (i == SYSWIN_MAX)
		{
			if (fresh != 0) free(fresh);
			return 0;
		}

		/* With interrupts on: the heap is not for interrupt context. The
		*  next turn of the loop installs it, unless a slot freed up in
		*  between, and then it goes back below. */
		fresh = (kwin *)malloc(sizeof(kwin));
		if (fresh == 0) return 0;
		memset(fresh, 0, sizeof(kwin));
	}

	w = syswin_tab[slot];

	gen = (w->gen + 1) & 0x00FFFFFFu;
	if (gen == 0) gen = 1;

	memset(w, 0, sizeof(kwin));
	w->slot      = slot;
	w->gen       = gen;
	w->id        = (gen << 8) | (uint32_t)slot;
	w->state     = KWIN_CREATING;
	w->owner     = owner;
	w->owner_gen = owner_gen;

	irq_restore(irq);

	if (fresh != 0) free(fresh);
	return w;
}

/* The slot becomes free once nobody has any business with the window any
*  more: its program has let go, no descriptor names it, no address space
*  maps any buffer of it, and the desktop is not waiting to hear that it
*  closed. Whoever makes the last of those true calls this; it is a no-op
*  for every earlier caller. */
static void kwin_try_free(kwin *w, uint32_t id)
{
	unsigned long irq;

	irq = irq_save();
	if (w->id == id && w->state == KWIN_CLOSED && !w->kf_open &&
	    w->buf == 0 && w->next_buf == 0 && w->cmap.buf == 0 &&
	    w->next_map.buf == 0 && w->dmap.buf == 0 && !w->announced)
		w->state = KWIN_FREE;
	irq_restore(irq);
}

/* Into the ring. Interrupts are off; the caller wakes &w->ev. */
static void kwin_post(kwin *w, const tos_win_event *ev)
{
	tos_win_event *last;

	/* A pointer moving across a window makes a packet every few
	*  milliseconds, and a program that draws for a while would find dozens
	*  of them waiting, each one stale but the last. The last is all it
	*  wants, so a move replaces a move that has not been read -- as long
	*  as the buttons are the same, or a drag would lose where it began. */
	if (ev->type == TOS_EV_MOUSE_MOVE && w->ev_tail != w->ev_head)
	{
		last = &w->ev[(w->ev_tail - 1) % SYSWIN_EVENTS];
		if (last->type == TOS_EV_MOUSE_MOVE && last->buttons == ev->buttons)
		{
			*last = *ev;
			return;
		}
	}

	if (w->ev_tail - w->ev_head >= SYSWIN_EVENTS)
		w->ev_head++;

	w->ev[w->ev_tail % SYSWIN_EVENTS] = *ev;
	w->ev_tail++;
}

/* An event from the kernel itself: DESKTOP_GONE and DESKTOP_BACK. */
static void kwin_post_type(kwin *w, uint16_t type)
{
	tos_win_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.type    = type;
	ev.time_ms = (uint32_t)timer_get_ticks();
	kwin_post(w, &ev);
}

/* What the desktop gets told about a window it is (about to be) shown:
*  that it exists, its title, and that all of it is new. */
static void kwin_announce(kwin *w)
{
	w->notice |= TOS_WM_NEW | TOS_WM_TITLE | TOS_WM_DAMAGE;
	w->damage.x = 0;
	w->damage.y = 0;
	w->damage.w = (int32_t)w->w;
	w->damage.h = (int32_t)w->h;
}

/* Is there a desktop to show windows on? The adopted one, unless it has
*  ended and nobody has cleaned up after it yet. Interrupts are off. */
static int desk_present(void)
{
	return syswin_desk_pid >= 0 &&
	       !task_ended(syswin_desk_pid, syswin_desk_gen);
}

/* The program has let go of the window: closed its last descriptor, or
*  ended. The window closes -- the desktop hears TOS_WM_CLOSED if it knew
*  of it -- and the program's buffer and mapping go, as far as kmap_how()
*  allows from here. A window still being created goes the same way.
*
*  One stretch a kill waits for, from before the buffers leave the window
*  to after the slot may be free: in between they are in b, nb, c and n
*  and nowhere else. */
static void kwin_client_gone(kwin *w, uint32_t id)
{
	unsigned long irq;
	kbuf *b;
	kbuf *nb;
	kmap c;
	kmap n;
	int ch;
	int nh;
	int wake;

	c.buf = 0;
	n.buf = 0;
	wake = 0;

	task_nokill_begin();

	irq = irq_save();

	if (w->id != id || w->state == KWIN_FREE)
	{
		irq_restore(irq);
		task_nokill_end();
		return;
	}

	if (w->state != KWIN_CLOSED)
	{
		w->state = KWIN_CLOSED;
		if (w->announced)
		{
			w->notice = TOS_WM_CLOSED;
			wake = 1;
		}
		else
		{
			w->notice = 0;
		}
	}

	b = w->buf;
	w->buf = 0;
	nb = w->next_buf;
	w->next_buf = 0;

	ch = kmap_how(&w->cmap);
	if (ch != KMAP_KEEP)
	{
		c = w->cmap;
		w->cmap.buf = 0;
	}

	nh = kmap_how(&w->next_map);
	if (nh != KMAP_KEEP)
	{
		n = w->next_map;
		w->next_map.buf = 0;
	}

	irq_restore(irq);

	if (wake) task_wake(&syswin_desk_chan);

	/* A read() waiting for the next event ends now, with the end of the
	*  stream -- only a descriptor that outlived the program can be in
	*  one (a child that inherited it), but that one must not hang. */
	task_wake(&w->ev);

	kbuf_put(b);
	kbuf_put(nb);
	kmap_undo(&c, ch);
	kmap_undo(&n, nh);

	kwin_try_free(w, id);

	task_nokill_end();
}

/* Every mapping of the window that lives in pid's space, taken down as far
*  as kmap_how() allows: for a task that is ending, or -- desk_only -- just
*  the desktop's mapping, for a desktop that is stepping down. That one may
*  be a program with windows of its own, which it is still drawing into.
*  A kill waits from before the mappings leave the window to the end, as
*  in kwin_client_gone(). */
static void kwin_drop_maps_of(kwin *w, uint32_t id, int pid, int desk_only)
{
	unsigned long irq;
	kmap m[3];
	int how[3];
	kmap *src[3];
	int i;

	src[0] = &w->dmap;
	src[1] = &w->cmap;
	src[2] = &w->next_map;

	task_nokill_begin();

	irq = irq_save();
	for (i = 0; i < 3; i++)
	{
		m[i].buf = 0;
		how[i] = KMAP_KEEP;

		if (w->id != id || src[i]->buf == 0 || src[i]->pid != pid ||
		    (desk_only && i > 0))
			continue;

		how[i] = kmap_how(src[i]);
		if (how[i] == KMAP_KEEP) continue;

		m[i] = *src[i];
		src[i]->buf = 0;
	}
	irq_restore(irq);

	for (i = 0; i < 3; i++)
		kmap_undo(&m[i], how[i]);

	kwin_try_free(w, id);

	task_nokill_end();
}

/* The calling program's window, if fd is one. */
static int win_of_fd(int fd, kwin **out)
{
	kfile *f;

	f = proc_file(proc_self(), fd);
	if (f == 0) return -TOS_EBADF;
	if (f->kind != KF_WINDOW) return -TOS_EINVAL;

	*out = (kwin *)f->obj;
	return 0;
}

/* A title as the desktop gets it: at most TOS_WIN_TITLE_MAX - 1 bytes,
*  terminated, and no control characters -- the desktop draws it into its
*  title bar and its Window menu, and a newline or an escape in there is
*  nothing anybody meant. UTF-8 is passed through; the desktop's text
*  drawing turns a broken sequence into U+FFFD by itself.
*
*  All TOS_WIN_TITLE_MAX bytes of dst are written, the terminator and
*  everything after it zero. The title travels as a whole array -- into
*  the window, then out to the desktop in every TOS_WM_TITLE notice -- so
*  whatever lay in dst past the end of the text would go with it, and for
*  win_title()'s buffer on the kernel stack that is the stack. */
static void title_clean(char *dst, const char *src)
{
	unsigned char c;
	int i;

	for (i = 0; i < TOS_WIN_TITLE_MAX - 1 && src[i] != '\0'; i++)
	{
		c = (unsigned char)src[i];
		dst[i] = (c < 0x20 || c == 0x7F) ? '?' : (char)c;
	}
	for (; i < TOS_WIN_TITLE_MAX; i++)
		dst[i] = '\0';
}

/* ------------------------------------------------------------------ */
/* The descriptor                                                      */
/* ------------------------------------------------------------------ */

/* Whole events only, as many as fit and are there. Waits for the first
*  unless the descriptor is O_NONBLOCK; never waits for a second. 0 -- the
*  end of the stream -- once the window has closed and the ring is empty,
*  which only a descriptor that outlived its program can see. */
static int win_read(kfile *f, void *ubuf, uint32_t len)
{
	tos_win_event ev;
	unsigned long irq;
	kwin *w;
	uint32_t want;
	uint32_t done;
	int got;

	w = (kwin *)f->obj;

	want = len / (uint32_t)sizeof(tos_win_event);
	if (want == 0) return -TOS_EINVAL;
	if (want > SYSWIN_EVENTS) want = SYSWIN_EVENTS;

	done = 0;
	while (done < want)
	{
		got = 0;

		/* system.h's idiom: the ring is tested with interrupts off, and
		*  again after every wake. wm_post() fills it from the desktop's
		*  task with interrupts off as well, and wakes &w->ev after. */
		irq = irq_save();
		for (;;)
		{
			if (w->ev_head != w->ev_tail)
			{
				ev = w->ev[w->ev_head % SYSWIN_EVENTS];
				w->ev_head++;
				got = 1;
				break;
			}
			if (done > 0 || (f->flags & TOS_O_NONBLOCK) ||
			    w->state != KWIN_LIVE)
				break;
			task_wait(&w->ev, SYSWIN_WAIT_MS);
		}
		irq_restore(irq);

		if (!got) break;

		/* With interrupts on, one event at a time: uaccess.h asks for
		*  short copies only while they are off. The ring is this
		*  program's alone to read, so nobody takes the next one from
		*  under it in between. */
		copy_to_user((uint32_t)ubuf + done * (uint32_t)sizeof(ev), &ev,
		             (uint32_t)sizeof(ev));
		done++;
	}

	if (done > 0) return (int)(done * sizeof(tos_win_event));
	if (w->state != KWIN_LIVE) return 0;
	return -TOS_EAGAIN;
}

static int win_poll(kfile *f, int events, const void **chan)
{
	kwin *w;
	int ready;

	(void)events;

	w = (kwin *)f->obj;
	*chan = &w->ev;

	ready = 0;
	if (w->ev_head != w->ev_tail) ready |= TOS_POLLIN;
	if (w->state != KWIN_LIVE) ready |= TOS_POLLHUP;
	return ready;
}

/* A stream of records: a character device as far as stat() can say, with
*  the record as its block size. */
static int win_stat(kfile *f, tos_stat *st)
{
	(void)f;
	st->mode    = TOS_S_IFCHR | 0600;
	st->blksize = (uint32_t)sizeof(tos_win_event);
	return 0;
}

/* The last descriptor is gone. May run in the reaper (proc.h, rule 3),
*  which kwin_client_gone() is written for. */
static void win_release(kfile *f)
{
	unsigned long irq;
	kwin *w;
	uint32_t id;

	w = (kwin *)f->obj;

	irq = irq_save();
	id = w->id;
	w->kf_open = 0;
	irq_restore(irq);

	kwin_client_gone(w, id);
}

static const kfile_ops win_ops =
{
	win_read,       /* read     */
	0,              /* write    */
	0,              /* lseek    */
	win_stat,       /* stat     */
	0,              /* getdents */
	0,              /* truncate */
	0,              /* fsync    */
	0,              /* ioctl    */
	win_poll,       /* poll     */
	win_release     /* release  */
};

/* ------------------------------------------------------------------ */
/* The program's calls                                                 */
/* ------------------------------------------------------------------ */

static int size_ok(uint32_t w, uint32_t h)
{
	return w >= TOS_WIN_MIN && h >= TOS_WIN_MIN &&
	       w <= TOS_WIN_MAX_W && h <= TOS_WIN_MAX_H;
}

static void info_fill(tos_win_info *info, const kmap *m, uint32_t id)
{
	memset(info, 0, sizeof(*info));
	info->addr   = m->addr;
	info->size   = m->buf->wanted * PAGE_SIZE;
	info->w      = m->buf->w;
	info->h      = m->buf->h;
	info->pitch  = m->buf->pitch;
	info->format = TOS_PIXEL_XRGB8888;
	info->id     = id;
}

/* win_create(const tos_win_create *, tos_win_info *) -> fd
*
*  Builds the window in the order that keeps it findable at every step: the
*  slot first (KWIN_CREATING, owned by the caller), then the buffer hung
*  into it, then its frames, then the mapping recorded and filled, and the
*  descriptor last. A program stopped anywhere in between -- by a fault;
*  a kill waits for the end of the call, see sys_win_create() -- leaves a
*  window syswin_task_gone() finds and takes apart, rather than megabytes
*  of frames nobody can name.
*
*  The descriptor is close-on-exec: the buffer is mapped into THIS
*  program's space, and a child that inherited the descriptor would get the
*  events of a window it cannot draw into. */
static int win_create(struct regs *r)
{
	tos_win_create req;
	tos_win_info info;
	unsigned long irq;
	uint32_t uinfo;
	uint32_t id;
	kwin *w;
	kbuf *b;
	kmap m;
	kfile *f;
	proc *p;
	int pid;
	int fd;
	int rc;

	uinfo = (uint32_t)r->ecx;

	if (copy_from_user(&req, (uint32_t)r->ebx, sizeof(req)) != 0)
		return -TOS_EFAULT;
	if (!user_range_ok(uinfo, sizeof(info), 1)) return -TOS_EFAULT;
	if ((req.flags & ~(uint32_t)TOS_WIN_F_ALL) != 0 || !size_ok(req.w, req.h))
		return -TOS_EINVAL;

	p = proc_self();
	if (p == 0) return -TOS_EINVAL;
	pid = taskmgr_get_currpid();

	w = kwin_claim(pid, taskmgr_task_gen(pid));
	if (w == 0) return -TOS_ENFILE;
	id = w->id;

	/* Nobody else looks at a window in KWIN_CREATING but syswin_task_gone()
	*  for its owner -- us -- so the title needs no protection. */
	req.title[TOS_WIN_TITLE_MAX - 1] = '\0';
	title_clean(w->title, req.title);
	w->flags = req.flags;

	b = kbuf_new(req.w, req.h);
	if (b == 0)
	{
		rc = -TOS_ENOMEM;
		goto fail;
	}

	irq = irq_save();
	w->buf = b;
	w->w   = req.w;
	w->h   = req.h;
	irq_restore(irq);

	rc = kbuf_fill(b);
	if (rc < 0) goto fail;

	rc = kmap_prepare(&m, b);
	if (rc < 0) goto fail;

	kbuf_ref(b);
	irq = irq_save();
	w->cmap = m;
	irq_restore(irq);

	rc = kmap_fill(&m, 1);
	if (rc < 0) goto fail;

	f = kfile_new(KF_WINDOW, &win_ops, w, TOS_O_RDWR);
	if (f == 0)
	{
		rc = -TOS_ENOMEM;
		goto fail;
	}

	/* The descriptor and the state in one step. Before it the window is
	*  KWIN_CREATING and its cleanup is syswin_task_gone()'s; after it, it
	*  is the descriptor's. Never both and never neither. */
	irq = irq_save();
	fd = proc_fd_install(p, f, 0, PROC_FD_CLOEXEC);
	if (fd >= 0)
	{
		w->kf_open = 1;
		w->state   = KWIN_LIVE;

		if (desk_present())
		{
			kwin_announce(w);
		}
		else
		{
			kwin_post_type(w, TOS_EV_DESKTOP_GONE);
			w->orphaned = 1;
		}
	}
	irq_restore(irq);

	if (fd < 0)
	{
		/* Its release closes the window: kwin_client_gone() takes a
		*  KWIN_CREATING window apart the same way as a live one. */
		kfile_put(f);
		return fd;
	}

	task_wake(&syswin_desk_chan);

	info_fill(&info, &m, id);

	/* Asked again after the mapping, as sys_mapfb() does and for its
	*  reason: this call edited the caller's half. */
	if (!user_range_ok(uinfo, sizeof(info), 1))
	{
		p->fd[fd] = 0;
		p->fdflags[fd] = 0;
		kfile_put(f);
		return -TOS_EFAULT;
	}

	copy_to_user(uinfo, &info, sizeof(info));
	return fd;

fail:
	kwin_client_gone(w, id);
	return rc;
}

/* win_create() as one stretch a kill waits for (see the header): it holds
*  a charge on syswin_bytes before the buffer is hung in, a reference
*  before the mapping is, and a kfile before the descriptor is installed --
*  each in a local for a moment, which is a moment too many. */
int sys_win_create(struct regs *r)
{
	int rc;

	task_nokill_begin();
	rc = win_create(r);
	task_nokill_end();
	return rc;
}

/* TOS_WIN_DAMAGE: the rectangle, clipped to the buffer, joins what the
*  desktop has not yet been told. */
static int win_damage(kwin *w, uint32_t uarg)
{
	unsigned long irq;
	tos_rect r;
	int64_t x0;
	int64_t y0;
	int64_t x1;
	int64_t y1;
	int wake;

	if (copy_from_user(&r, uarg, sizeof(r)) != 0) return -TOS_EFAULT;
	if (r.w <= 0 || r.h <= 0) return 0;

	/* In 64 bits: x + w of two arbitrary 32-bit numbers may not fit in 32. */
	x0 = r.x;
	y0 = r.y;
	x1 = x0 + r.w;
	y1 = y0 + r.h;

	irq = irq_save();

	if (w->state != KWIN_LIVE)
	{
		irq_restore(irq);
		return -TOS_EPIPE;
	}

	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > (int64_t)w->w) x1 = w->w;
	if (y1 > (int64_t)w->h) y1 = w->h;

	wake = 0;
	if (x1 > x0 && y1 > y0)
	{
		if (w->notice & TOS_WM_DAMAGE)
		{
			if (x0 > w->damage.x) x0 = w->damage.x;
			if (y0 > w->damage.y) y0 = w->damage.y;
			if (x1 < (int64_t)w->damage.x + w->damage.w)
				x1 = (int64_t)w->damage.x + w->damage.w;
			if (y1 < (int64_t)w->damage.y + w->damage.h)
				y1 = (int64_t)w->damage.y + w->damage.h;
		}
		w->damage.x = (int32_t)x0;
		w->damage.y = (int32_t)y0;
		w->damage.w = (int32_t)(x1 - x0);
		w->damage.h = (int32_t)(y1 - y0);
		w->notice |= TOS_WM_DAMAGE;
		wake = 1;
	}

	irq_restore(irq);

	if (wake) task_wake(&syswin_desk_chan);
	return 0;
}

static int win_title(kwin *w, uint32_t uarg)
{
	char raw[TOS_WIN_TITLE_MAX];
	char clean[TOS_WIN_TITLE_MAX];
	unsigned long irq;

	if (copy_string_from_user(uarg, raw, TOS_WIN_TITLE_MAX) < 0)
	{
		if (!user_range_ok(uarg, 1, 0)) return -TOS_EFAULT;
		return -TOS_ENAMETOOLONG;
	}
	title_clean(clean, raw);

	irq = irq_save();
	if (w->state != KWIN_LIVE)
	{
		irq_restore(irq);
		return -TOS_EPIPE;
	}
	memcpy(w->title, clean, TOS_WIN_TITLE_MAX);
	w->notice |= TOS_WM_TITLE;
	irq_restore(irq);

	task_wake(&syswin_desk_chan);
	return 0;
}

/* TOS_WIN_RESIZE: a new buffer of the size asked for, mapped at a new
*  address; the old one leaves the program's space at once and stays in
*  the desktop's until the desktop has mapped the new one (TOS_WM_RESIZED).
*  The new buffer starts out zeroed, so the program draws all of it again
*  -- which it has to anyway, at a new size.
*
*  Only the program that made the window may: the buffer is mapped into
*  the caller's space, and that has to be the space the old one leaves.
*
*  sys_win_ctl() runs it as one stretch a kill waits for: the new buffer
*  is charged before it is hung in, and the old one is out of the window
*  and in om and ob until the last line. */
static int win_resize(kwin *w, uint32_t uarg)
{
	tos_win_info info;
	unsigned long irq;
	uint32_t id;
	kbuf *nb;
	kbuf *ob;
	kmap m;
	kmap om;
	int how;
	int rc;
	int pid;

	if (copy_from_user(&info, uarg, sizeof(info)) != 0) return -TOS_EFAULT;
	if (!user_range_ok(uarg, sizeof(info), 1)) return -TOS_EFAULT;
	if (!size_ok(info.w, info.h)) return -TOS_EINVAL;

	pid = taskmgr_get_currpid();

	irq = irq_save();
	id = w->id;
	rc = 0;
	if (w->state != KWIN_LIVE)
		rc = -TOS_EPIPE;
	else if (w->owner != pid || w->cmap.buf == 0 ||
	         kmap_how(&w->cmap) != KMAP_UNMAP)
		rc = -TOS_EPERM;
	else if (w->next_buf != 0 || w->next_map.buf != 0)
		rc = -TOS_EBUSY;
	irq_restore(irq);
	if (rc < 0) return rc;

	nb = kbuf_new(info.w, info.h);
	if (nb == 0) return -TOS_ENOMEM;

	irq = irq_save();
	w->next_buf = nb;
	irq_restore(irq);

	rc = kbuf_fill(nb);
	if (rc == 0) rc = kmap_prepare(&m, nb);
	if (rc == 0)
	{
		kbuf_ref(nb);
		irq = irq_save();
		w->next_map = m;
		irq_restore(irq);
		rc = kmap_fill(&m, 1);
	}

	irq = irq_save();
	if (rc < 0)
	{
		/* Back out: neither the half-built buffer nor its mapping
		*  joins the window. */
		ob = w->next_buf;
		om = w->next_map;
		w->next_buf = 0;
		w->next_map.buf = 0;
		irq_restore(irq);

		kmap_undo(&om, KMAP_UNMAP);
		kbuf_put(ob);
		return rc;
	}

	/* The swap. The references move with the pointers: buf takes
	*  next_buf's, cmap takes next_map's, and the old ones are put below. */
	ob = w->buf;
	om = w->cmap;
	how = kmap_how(&om);

	w->buf = w->next_buf;
	w->next_buf = 0;
	w->cmap = w->next_map;
	w->next_map.buf = 0;
	w->w = info.w;
	w->h = info.h;

	w->notice &= ~(uint32_t)TOS_WM_DAMAGE;
	w->notice |= TOS_WM_RESIZED;
	irq_restore(irq);

	task_wake(&syswin_desk_chan);

	kmap_undo(&om, how);
	kbuf_put(ob);

	/* Asked again, as sys_win_create() does after its mapping: this call
	*  just took the old buffer out of the caller's space, and a program
	*  that kept its tos_win_info inside that buffer would have the copy
	*  below write through a page that is no longer there -- a page fault
	*  in ring 0. The resize stands; only the answer cannot be given. */
	if (!user_range_ok(uarg, sizeof(info), 1)) return -TOS_EFAULT;

	info_fill(&info, &m, id);
	copy_to_user(uarg, &info, sizeof(info));
	return 0;
}

/* win_ctl(fd, op, arg) */
int sys_win_ctl(struct regs *r)
{
	kwin *w;
	uint32_t arg;
	int rc;

	rc = win_of_fd((int)r->ebx, &w);
	if (rc < 0) return rc;

	arg = (uint32_t)r->edx;

	switch ((int)r->ecx)
	{
	case TOS_WIN_DAMAGE: return win_damage(w, arg);
	case TOS_WIN_TITLE:  return win_title(w, arg);
	case TOS_WIN_RESIZE:
		task_nokill_begin();
		rc = win_resize(w, arg);
		task_nokill_end();
		return rc;
	}
	return -TOS_EINVAL;
}

/* ------------------------------------------------------------------ */
/* The desktop's calls                                                 */
/* ------------------------------------------------------------------ */

/* The caller's pid if it holds the screen, -TOS_EPERM if not. A desktop
*  this file has not seen yet is adopted here: whatever a previous one left
*  behind is dropped, every live window is announced to the new one, and
*  every program that was told its desktop had gone hears that one is back. */
static int wm_caller(void)
{
	unsigned long irq;
	uint32_t gen;
	kwin *w;
	int old;
	int pid;
	int i;

	pid = taskmgr_get_currpid();
	if (pid < 0 || syscall_fb_owner() != pid) return -TOS_EPERM;

	gen = taskmgr_task_gen(pid);

	irq = irq_save();
	if (syswin_desk_pid == pid && syswin_desk_gen == gen)
	{
		irq_restore(irq);
		return pid;
	}
	old = syswin_desk_pid;
	irq_restore(irq);

	/* A desktop that ended or resigned without this file hearing of it --
	*  which sysfb_drop() is there to prevent -- is let go of now. */
	if (old >= 0) syswin_desktop_gone(old);

	irq = irq_save();
	syswin_desk_pid = pid;
	syswin_desk_gen = gen;

	for (i = 0; i < SYSWIN_MAX; i++)
	{
		w = syswin_tab[i];
		if (w == 0 || w->state != KWIN_LIVE) continue;

		kwin_announce(w);
		if (w->orphaned)
		{
			kwin_post_type(w, TOS_EV_DESKTOP_BACK);
			w->orphaned = 0;
			task_wake(&w->ev);
		}
	}
	irq_restore(irq);

	return pid;
}

/* wm_poll(tos_wm_notice *out, max) -> how many
*
*  Never waits: the desktop waits in sys_input(), on the mouse and on the
*  channel this file wakes for every notice. A notice is cleared as it is
*  reported, so what is not reported for want of room comes the next time. */
int sys_wm_poll(struct regs *r)
{
	tos_wm_notice n;
	unsigned long irq;
	uint32_t out;
	uint32_t max;
	uint32_t count;
	uint32_t id;
	kwin *w;
	int rc;
	int i;

	out = (uint32_t)r->ebx;
	max = (uint32_t)r->ecx;

	rc = wm_caller();
	if (rc < 0) return rc;

	if (max == 0) return 0;
	if (max > SYSWIN_MAX) max = SYSWIN_MAX;
	if (!user_range_ok(out, max * (uint32_t)sizeof(n), 1)) return -TOS_EFAULT;

	count = 0;
	for (i = 0; i < SYSWIN_MAX && count < max; i++)
	{
		irq = irq_save();
		w = syswin_tab[i];
		if (w == 0 || w->notice == 0 ||
		    (w->state != KWIN_LIVE && w->state != KWIN_CLOSED))
		{
			irq_restore(irq);
			continue;
		}

		memset(&n, 0, sizeof(n));
		id       = w->id;
		n.id     = id;
		n.what   = w->notice;
		n.pid    = w->owner;
		n.w      = w->w;
		n.h      = w->h;
		if (n.what & TOS_WM_DAMAGE) n.damage = w->damage;
		n.flags  = w->flags;
		memcpy(n.title, w->title, TOS_WIN_TITLE_MAX);

		if (n.what & TOS_WM_NEW)    w->announced = 1;
		if (n.what & TOS_WM_CLOSED) w->announced = 0;
		w->notice = 0;
		irq_restore(irq);

		copy_to_user(out + count * (uint32_t)sizeof(n), &n, sizeof(n));
		count++;

		if (n.what & TOS_WM_CLOSED) kwin_try_free(w, id);
	}

	return (int)count;
}

/* wm_map(id, tos_wm_map *out): the window's buffer, read-only, into the
*  desktop's own window region. One mapping per window: a second is
*  -TOS_EBUSY until wm_unmap() -- which is also how a resize is followed,
*  unmap and map again. */
static int wm_map(struct regs *r)
{
	tos_wm_map out;
	unsigned long irq;
	uint32_t uout;
	uint32_t id;
	kwin *w;
	kbuf *b;
	kmap m;
	int rc;

	id   = (uint32_t)r->ebx;
	uout = (uint32_t)r->ecx;

	rc = wm_caller();
	if (rc < 0) return rc;
	if (!user_range_ok(uout, sizeof(out), 1)) return -TOS_EFAULT;

	irq = irq_save();
	w = kwin_by_id(id);
	rc = 0;
	if (w == 0)                     rc = -TOS_ENOENT;
	else if (w->state != KWIN_LIVE) rc = -TOS_EPIPE;
	else if (w->dmap.buf != 0)      rc = -TOS_EBUSY;
	if (rc < 0)
	{
		irq_restore(irq);
		return rc;
	}
	b = w->buf;
	b->refs++;
	irq_restore(irq);

	rc = kmap_prepare(&m, b);
	if (rc < 0)
	{
		kbuf_put(b);
		return rc;
	}

	/* Hung in before it is filled, so a desktop stopped half way leaves a
	*  mapping its cleanup knows of. The window may have closed meanwhile;
	*  the mapping is still taken, and the desktop hears TOS_WM_CLOSED and
	*  unmaps it like any other. */
	irq = irq_save();
	if (w->id != id || w->dmap.buf != 0)
	{
		irq_restore(irq);
		winmap_give(proc_self(), m.first, m.granules);
		kbuf_put(b);
		return -TOS_EBUSY;
	}
	w->dmap = m;
	irq_restore(irq);

	rc = kmap_fill(&m, 0);
	if (rc < 0)
	{
		irq = irq_save();
		if (w->id == id && w->dmap.buf == b && w->dmap.addr == m.addr)
			w->dmap.buf = 0;
		else
			m.buf = 0;
		irq_restore(irq);

		kmap_undo(&m, KMAP_UNMAP);
		kwin_try_free(w, id);
		return rc;
	}

	memset(&out, 0, sizeof(out));
	out.addr   = m.addr;
	out.size   = b->wanted * PAGE_SIZE;
	out.w      = b->w;
	out.h      = b->h;
	out.pitch  = b->pitch;
	out.format = TOS_PIXEL_XRGB8888;
	copy_to_user(uout, &out, sizeof(out));
	return 0;
}

/* wm_map() as one stretch a kill waits for (see the header): the
*  reference it takes is in b alone until the mapping is hung in, and a
*  mapping that fails comes back out of the window into m. */
int sys_wm_map(struct regs *r)
{
	int rc;

	task_nokill_begin();
	rc = wm_map(r);
	task_nokill_end();
	return rc;
}

/* wm_unmap(id). sys_wm_unmap() runs it as one stretch a kill waits for:
*  the mapping is out of the window and in m until it is taken down. */
static int wm_unmap(struct regs *r)
{
	unsigned long irq;
	uint32_t id;
	kwin *w;
	kmap m;
	int how;
	int rc;

	id = (uint32_t)r->ebx;

	rc = wm_caller();
	if (rc < 0) return rc;

	irq = irq_save();
	w = kwin_by_id(id);
	if (w == 0 || w->dmap.buf == 0)
	{
		irq_restore(irq);
		return w == 0 ? -TOS_ENOENT : -TOS_EINVAL;
	}
	how = kmap_how(&w->dmap);
	if (how != KMAP_UNMAP)
	{
		/* Mapped by an earlier desktop that is still about: not ours to
		*  take down (the header's third case). */
		irq_restore(irq);
		return -TOS_EPERM;
	}
	m = w->dmap;
	w->dmap.buf = 0;
	irq_restore(irq);

	kmap_undo(&m, how);
	kwin_try_free(w, id);
	return 0;
}

int sys_wm_unmap(struct regs *r)
{
	int rc;

	task_nokill_begin();
	rc = wm_unmap(r);
	task_nokill_end();
	return rc;
}

/* wm_post(id, const tos_win_event *): an event for the window's program.
*  Any type the desktop has a reason to send; DESKTOP_GONE and DESKTOP_BACK
*  are this file's own, and a desktop cannot claim to have gone. */
int sys_wm_post(struct regs *r)
{
	tos_win_event ev;
	unsigned long irq;
	uint32_t id;
	kwin *w;
	int rc;

	id = (uint32_t)r->ebx;

	rc = wm_caller();
	if (rc < 0) return rc;

	if (copy_from_user(&ev, (uint32_t)r->ecx, sizeof(ev)) != 0)
		return -TOS_EFAULT;
	if (ev.type < TOS_EV_KEY || ev.type > TOS_EV_HIDDEN) return -TOS_EINVAL;
	if (ev.time_ms == 0) ev.time_ms = (uint32_t)timer_get_ticks();

	irq = irq_save();
	w = kwin_by_id(id);
	if (w == 0 || w->state != KWIN_LIVE)
	{
		irq_restore(irq);
		return w == 0 ? -TOS_ENOENT : -TOS_EPIPE;
	}
	kwin_post(w, &ev);
	irq_restore(irq);

	task_wake(&w->ev);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Hooks                                                               */
/* ------------------------------------------------------------------ */

void syswin_desktop_gone(int pid)
{
	unsigned long irq;
	uint32_t id;
	kwin *w;
	int was;
	int i;

	if (pid < 0) return;

	irq = irq_save();
	was = (syswin_desk_pid == pid);
	if (was) syswin_desk_pid = -1;
	irq_restore(irq);

	for (i = 0; i < SYSWIN_MAX; i++)
	{
		irq = irq_save();
		w = syswin_tab[i];
		if (w == 0 || w->state == KWIN_FREE)
		{
			irq_restore(irq);
			continue;
		}
		id = w->id;

		/* Nobody is left to hear about it: the window's news goes, and
		*  the next desktop is told everything afresh on adoption. */
		if (was)
		{
			w->announced = 0;
			w->notice = 0;
			if (w->state == KWIN_LIVE && !w->orphaned)
			{
				kwin_post_type(w, TOS_EV_DESKTOP_GONE);
				w->orphaned = 1;
				task_wake(&w->ev);
			}
		}
		irq_restore(irq);

		kwin_drop_maps_of(w, id, pid, 1);
	}
}

void syswin_task_gone(int pid)
{
	unsigned long irq;
	uint32_t id;
	kwin *w;
	int owns;
	int maps;
	int i;

	if (pid < 0) return;

	syswin_desktop_gone(pid);

	for (i = 0; i < SYSWIN_MAX; i++)
	{
		irq = irq_save();
		w = syswin_tab[i];
		if (w == 0 || w->state == KWIN_FREE)
		{
			irq_restore(irq);
			continue;
		}
		id = w->id;

		/* Its own windows -- unless the owner is somebody else by the same
		*  number, which the generation tells apart. A task that is ending
		*  is either the one running this (its sys_exit()) or one that
		*  will never run again. */
		owns = (w->owner == pid &&
		        ((pid == taskmgr_get_currpid() &&
		          taskmgr_task_gen(pid) == w->owner_gen) ||
		         task_ended(pid, w->owner_gen)));
		maps = (w->cmap.pid == pid && w->cmap.buf != 0) ||
		       (w->next_map.pid == pid && w->next_map.buf != 0) ||
		       (w->dmap.pid == pid && w->dmap.buf != 0);
		irq_restore(irq);

		if (owns) kwin_client_gone(w, id);
		if (maps) kwin_drop_maps_of(w, id, pid, 0);
	}
}

const void *syswin_desktop_channel(void)
{
	return &syswin_desk_chan;
}

int syswin_desktop_pending(int pid)
{
	kwin *w;
	int i;

	if (pid < 0 || pid != syswin_desk_pid) return 0;
	if (taskmgr_task_gen(pid) != syswin_desk_gen) return 0;

	for (i = 0; i < SYSWIN_MAX; i++)
	{
		w = syswin_tab[i];
		if (w != 0 && w->notice != 0 &&
		    (w->state == KWIN_LIVE || w->state == KWIN_CLOSED))
			return 1;
	}
	return 0;
}

int syswin_has_window(int pid)
{
	unsigned long irq;
	uint32_t gen;
	kwin *w;
	int found;
	int i;

	if (pid < 0 || pid >= MAX_TASKS) return 0;
	gen = taskmgr_task_gen(pid);

	found = 0;
	irq = irq_save();
	for (i = 0; i < SYSWIN_MAX && !found; i++)
	{
		w = syswin_tab[i];
		if (w != 0 && w->state == KWIN_LIVE && w->owner == pid &&
		    w->owner_gen == gen)
			found = 1;
	}
	irq_restore(irq);
	return found;
}
