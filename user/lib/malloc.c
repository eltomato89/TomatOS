/* TomatOS - User space heap
*  Desc: malloc(), free(), calloc() and realloc() on top of SYS_BRK.
*
*  The kernel gives a program one thing: a break it can move. Everything from
*  the end of the image up to the break is mapped and zeroed, and moving it
*  up maps more (src/kernel/syscall.c, sys_brk). This file turns that into
*  blocks of any size that can be given back in any order.
*
*  ------------------------------------------------------------------------
*  The shape: boundary tags and one free list
*  ------------------------------------------------------------------------
*  Every block, used or free, carries its size in a word in front of it (the
*  header) and the same word at its very end (the footer). The low bit of
*  the word says whether the block is in use; sizes are multiples of 16, so
*  the low four bits are free for that. With a size at both ends a block can
*  find both its neighbours in constant time -- the next one starts where
*  this one ends, and the word in front of this header is the previous
*  one's footer -- and that is what lets free() merge a block with free
*  neighbours on either side at once, so the heap never fills up with
*  fragments that would fit together.
*
*  Free blocks are also on a doubly linked list, threaded through their own
*  payload (they have no other use for it), so allocating does not have to
*  walk the used ones. The search is first fit: the first free block that is
*  large enough is split, and the rest goes back on the list.
*
*      | prologue | hdr | payload ...        | ftr | hdr | ... | epilogue |
*        footer,    ^ 16-byte aligned                              header,
*        "used"                                                    size 0
*
*  The prologue and the epilogue are fake neighbours that say "in use", so
*  the first and the last block need no special case when they look left and
*  right.
*
*  ------------------------------------------------------------------------
*  Alignment
*  ------------------------------------------------------------------------
*  Every pointer handed out is a multiple of 16, because SSE instructions that
*  load 16 bytes at once (movaps, movdqa) fault on anything less, and a
*  compiler is entitled to use them on memory malloc() returned. Headers sit
*  at 12 mod 16, so the payload behind each is at 0 mod 16, and since sizes
*  are multiples of 16 the next header lands at 12 mod 16 again.
*
*  ------------------------------------------------------------------------
*  Growing, and not shrinking
*  ------------------------------------------------------------------------
*  When no free block fits, the break moves up by at least 64 KiB: a system
*  call per allocation would be slow, and the kernel maps the pages at once
*  anyway, so small steps buy nothing. The heap never gives memory back to
*  the kernel while the program runs -- the kernel takes all of it back when
*  the program ends, which for the programs here is soon enough.
*
*  When the kernel says no (SYS_ENOMEM: the machine is short, or the break
*  would reach the framebuffer window), malloc() returns 0. There is no
*  overcommit behind this; 0 is the whole truth.
*/
#include "lib.h"

#define M_ALIGN      16u          /* every payload and every block size      */
#define M_WORD       4u           /* a header or a footer                    */
#define M_MIN_BLOCK  16u          /* header, two list pointers, footer       */
#define M_GROW       0x10000u     /* the smallest step the break moves by    */
#define M_USED       1u

/* Larger requests are refused before any arithmetic on them can wrap. Far
*  more than the machine has, so nothing real is refused for it. */
#define M_MAX_REQUEST 0x7FFF0000u

/* The links of a free block, kept in its payload. */
typedef struct m_free
{
	struct m_free *next;
	struct m_free *prev;
} m_free;

/* A payload pointer's header and footer, and its neighbours. p is always a
*  payload address (what malloc() returns), never a header address. */
#define M_HDR(p)      ((size_t *)((unsigned char *)(p) - M_WORD))
#define M_SIZE(w)     ((size_t)(w) & ~(size_t)(M_ALIGN - 1))
#define M_FTR(p)      ((size_t *)((unsigned char *)(p) + M_SIZE(*M_HDR(p)) - 2 * M_WORD))
#define M_NEXT(p)     ((unsigned char *)(p) + M_SIZE(*M_HDR(p)))
#define M_PREV_FTR(p) ((size_t *)((unsigned char *)(p) - 2 * M_WORD))
#define M_PREV(p)     ((unsigned char *)(p) - M_SIZE(*M_PREV_FTR(p)))

static unsigned char *m_first = 0;   /* payload of the first block          */
static unsigned char *m_end   = 0;   /* the epilogue header                 */
static unsigned long  m_brk   = 0;   /* the break, as the kernel last said  */
static m_free        *m_list  = 0;   /* free blocks, most recently freed first */

static void m_set(unsigned char *p, size_t size, size_t used)
{
	*M_HDR(p) = size | used;
	*M_FTR(p) = size | used;
}

static void m_list_insert(unsigned char *p)
{
	m_free *f = (m_free *)p;

	f->prev = 0;
	f->next = m_list;
	if(m_list != 0)
		m_list->prev = f;
	m_list = f;
}

static void m_list_remove(unsigned char *p)
{
	m_free *f = (m_free *)p;

	if(f->prev != 0)
		f->prev->next = f->next;
	else
		m_list = f->next;

	if(f->next != 0)
		f->next->prev = f->prev;
}

/* A free block, not on the list yet, merged with whichever neighbours are
*  free, and put on the list. Returns the merged block. */
static unsigned char *m_coalesce(unsigned char *p)
{
	unsigned char *n;
	unsigned char *q;
	size_t size;

	size = M_SIZE(*M_HDR(p));

	n = M_NEXT(p);
	if(!(*M_HDR(n) & M_USED))
	{
		m_list_remove(n);
		size += M_SIZE(*M_HDR(n));
	}

	if(!(*M_PREV_FTR(p) & M_USED))
	{
		q = M_PREV(p);
		m_list_remove(q);
		size += M_SIZE(*M_HDR(q));
		p = q;
	}

	m_set(p, size, 0);
	m_list_insert(p);

	return p;
}

/* Sets the heap up on the first call: a prologue footer and an epilogue
*  header, 16 bytes past the break rounded up to 16. */
static int m_init(void)
{
	unsigned long b;
	unsigned long start;

	b = sys_brk(0);
	if(SYS_BRK_FAILED(b))
		return -1;

	start = (b + (M_ALIGN - 1)) & ~(unsigned long)(M_ALIGN - 1);

	b = sys_brk(start + 2 * M_ALIGN);
	if(SYS_BRK_FAILED(b))
		return -1;

	m_brk   = start + 2 * M_ALIGN;
	m_first = (unsigned char *)(start + M_ALIGN);
	m_end   = m_first - M_WORD;

	*M_PREV_FTR(m_first) = M_USED;           /* the prologue footer */
	*(size_t *)m_end     = M_USED;           /* the epilogue header */

	return 0;
}

/* Moves the break up by at least need bytes and returns the new free block,
*  merged with a free block before it. 0 when the kernel says no. */
static unsigned char *m_grow(size_t need)
{
	unsigned char *p;
	unsigned long step;
	unsigned long b;

	step = ((unsigned long)need + (M_GROW - 1)) & ~(unsigned long)(M_GROW - 1);
	if(m_brk + step < m_brk)
		return 0;

	b = sys_brk(m_brk + step);
	if(SYS_BRK_FAILED(b))
		return 0;

	/* The old epilogue header becomes the new block's header. */
	p = m_end + M_WORD;
	m_set(p, (size_t)step, 0);

	m_end += step;
	*(size_t *)m_end = M_USED;
	m_brk += step;

	return m_coalesce(p);
}

/* What a request of n bytes occupies, header and footer included. */
static size_t m_block_size(size_t n)
{
	size_t size;

	size = (n + 2 * M_WORD + (M_ALIGN - 1)) & ~(size_t)(M_ALIGN - 1);
	if(size < M_MIN_BLOCK)
		size = M_MIN_BLOCK;

	return size;
}

/* Makes the used block p exactly size bytes if the rest is big enough to be a
*  block of its own, and frees the rest. */
static void m_trim(unsigned char *p, size_t size)
{
	size_t have;
	unsigned char *r;

	have = M_SIZE(*M_HDR(p));

	if(have - size < M_MIN_BLOCK)
	{
		m_set(p, have, M_USED);
		return;
	}

	m_set(p, size, M_USED);

	r = p + size;
	m_set(r, have - size, 0);
	m_coalesce(r);
}

void *malloc(size_t n)
{
	unsigned char *p;
	m_free *f;
	size_t size;

	if(n > M_MAX_REQUEST)
		return 0;
	if(m_end == 0 && m_init() != 0)
		return 0;

	size = m_block_size(n);

	for(f = m_list; f != 0; f = f->next)
		if(M_SIZE(*M_HDR(f)) >= size)
			break;

	p = (unsigned char *)f;
	if(p == 0)
	{
		p = m_grow(size > M_GROW ? size : M_GROW);
		if(p == 0)
			return 0;
	}

	m_list_remove(p);
	m_set(p, M_SIZE(*M_HDR(p)), M_USED);
	m_trim(p, size);

	return p;
}

/* A pointer this heap did not hand out, or one already freed, is ignored
*  rather than written through. The checks cannot catch every mistake -- a
*  pointer into the middle of a live block passes the alignment test half
*  the time -- but they turn the common ones (a stack address, a double
*  free) into nothing instead of a heap that corrupts itself later. */
static int m_owned(const unsigned char *p)
{
	if(p == 0 || m_end == 0)
		return 0;
	if(((unsigned long)p & (M_ALIGN - 1)) != 0)
		return 0;
	if(p < m_first || p >= m_end)
		return 0;

	return (*M_HDR(p) & M_USED) != 0;
}

void free(void *ptr)
{
	unsigned char *p = (unsigned char *)ptr;

	if(!m_owned(p))
		return;

	m_set(p, M_SIZE(*M_HDR(p)), 0);
	m_coalesce(p);
}

void *calloc(size_t count, size_t size)
{
	void *p;

	if(size != 0 && count > M_MAX_REQUEST / size)
		return 0;

	p = malloc(count * size);
	if(p != 0)
		memset(p, 0, count * size);

	return p;
}

/* In place when it can be: a smaller size gives the tail back, a larger one
*  takes a free block right behind it. Otherwise a new block, a copy, and the
*  old one freed -- and if that fails the old block is untouched, as the
*  standard asks. */
void *realloc(void *ptr, size_t n)
{
	unsigned char *p = (unsigned char *)ptr;
	unsigned char *next;
	unsigned char *q;
	size_t size;
	size_t have;

	if(p == 0)
		return malloc(n);

	if(n == 0)
	{
		free(p);
		return 0;
	}

	if(!m_owned(p) || n > M_MAX_REQUEST)
		return 0;

	size = m_block_size(n);
	have = M_SIZE(*M_HDR(p));

	if(size <= have)
	{
		m_trim(p, size);
		return p;
	}

	next = M_NEXT(p);
	if(!(*M_HDR(next) & M_USED) && have + M_SIZE(*M_HDR(next)) >= size)
	{
		m_list_remove(next);
		m_set(p, have + M_SIZE(*M_HDR(next)), M_USED);
		m_trim(p, size);
		return p;
	}

	q = (unsigned char *)malloc(n);
	if(q == 0)
		return 0;

	memcpy(q, p, have - 2 * M_WORD);
	free(p);

	return q;
}
