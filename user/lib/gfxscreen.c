/* TomatOS - the screen, from ring 3
*  Desc: The back buffer the desktop draws into, the framebuffer it maps, and
*        the blit and the damage list that put the one onto the other.
*
*  The other half of the library, gfxdraw.c, draws into any surface. This
*  half is for the one program that owns the screen, and it is a file of its
*  own because of the first section below: a program that never calls
*  gfx_open() does not link it, and so does not carry the back buffer --
*  libgfx.a's members are taken only when referred to (mk/gfx.mk).
*
*  ------------------------------------------------------------------------
*  Where 8.3 MB of back buffer comes from
*  ------------------------------------------------------------------------
*  There are three places a TomatOS program can put a byte:
*
*    - the stack, 64 KiB (USER_STACK_PAGES in src/kernel/tasks.c; it was one
*      4 KiB page when this was written). A frame of 1920x1080x32 is a
*      hundred and thirty times that, so this is not a candidate for even a
*      fraction of it;
*    - the heap, newlib's malloc() on top of brk(). It did not exist when
*      this was written, and it does not change the answer: a buffer whose
*      size is known before the program starts gains nothing from being
*      allocated -- and malloc() would have to find 8.3 MB of contiguous
*      break at a moment the program chose, where .bss is there before
*      main() or the program does not start at all;
*    - file scope, which is .bss.
*
*  So it is .bss, and .bss turns out to be the right answer rather than the
*  only one left. user/user.ld puts .bss in the single PT_LOAD segment, where
*  it is the whole reason p_memsz comes out larger than p_filesz, and
*  src/kernel/exec.c's loader allocates a frame per page of that segment and zeroes
*  everything past p_filesz. The 8.3 MB therefore costs nothing on the FAT
*  volume -- the ELF on disk stays around 20 KiB -- and arrives already
*  cleared, which is one memset of 8.3 MB that never has to run.
*
*  WHAT IT DOES COST is a physical frame per page, eagerly, at every start:
*  2025 frames for the buffer alone, whatever mode the machine came up in.
*  That is 8.3 MB of a guest the Makefile now gives 64 MB, and it is the
*  reason the Makefile gives it 64 rather than the 32 it ran on before.
*
*  IT NO LONGER FITS IN ONE PAGE TABLE, and that is the one claim raising the
*  ceiling actually invalidated. user.ld links at 0x00400000, which is 4 MiB
*  aligned and therefore starts a page directory entry of its own; one page
*  table covers 4 MiB, and 8.3 MB of buffer plus a few pages of code reaches
*  to roughly 0x00BF0000, which is two page tables and within a few hundred
*  kilobytes of needing a third. Nothing has to be done about that: src/kernel/exec.c
*  maps a segment page by page through vmm_map_in(), which allocates a page
*  table whenever the directory entry is empty and reports "no memory for a
*  page table" if it cannot. The cost is one more 4 KiB frame, not a rewrite.
*
*  The size is fixed at the largest mode that can turn up rather than fitted
*  to the mode that did, because there is no way to fit it afterwards -- the
*  mode is not known until fb_map() answers, and by then every byte the
*  program will ever have is already mapped. A mode larger than GFX_MAX_WIDTH
*  x GFX_MAX_HEIGHT is refused by gfx_open(); a smaller one leaves the tail of
*  the array unused, which is the ORDINARY case and not a failure: 640x480x32
*  uses 1.2 MB of the 8.3 and never touches the rest.
*
*  Which makes one rule load-bearing. THE UNUSED TAIL IS ONLY UNUSED IF EVERY
*  OFFSET IS COMPUTED FROM THE NEGOTIATED WIDTH AND PITCH, never from
*  GFX_MAX_WIDTH. gfx_open() gives the canvas a pitch of width * bytes for the
*  width the card reported, and gfx_row() in gfxdraw.c is the only place in
*  the library that turns a row number into an address -- so there is
*  exactly one line to be right about. Getting it wrong is the bug that draws a correct picture on
*  the machine that was tested and a sheared one on the next.
*
*  ------------------------------------------------------------------------
*  What a frame costs, and why the damage list exists
*  ------------------------------------------------------------------------
*  A full screen is width * height * bytes: 3145728 bytes at 1024x768x32 and
*  8294400 at 1920x1080x32. Moving that many has to be done a dword at a
*  time -- gfxdraw.c says why, above gfx_copy_row() -- and it must not be
*  done for all of it. Even at dword width, a full flush is megabytes across
*  the bus, and the pointer moving one pixel changes a couple of thousand of
*  them. gfx_damage() collects the rectangles that actually changed and
*  gfx_flush() copies only those. gui.c measures both and puts the numbers on
*  screen, so the claim is checkable rather than asserted -- and the ratio
*  between them grows with the mode.
*/
#include <tomatos/sys.h>
#include <tomatos/gfxlib.h>
#include "gfxpriv.h"


/* ------------------------------------------------------------------ */
/* The back buffer                                                     */
/* ------------------------------------------------------------------ */

/* Declared as 32-bit words rather than bytes for one reason: alignment.
*  gfx_copy_row() and the 32 bpp span writer both move dwords, and while an
*  unaligned dword access is merely slower on x86 and not an error, a buffer
*  that is aligned by construction costs nothing and removes the question. An array of
*  unsigned long is 4-byte aligned by the ABI; an array of unsigned char is
*  aligned however the compiler felt.
*
*  An array of unsigned int is also exactly (W * H * BYTES) / 4 entries long
*  on every target, which an array of unsigned long would not be.
*
*  Nothing else in this file ever refers to it by this type -- gfx_open()
*  hands its address to gfx_surface_init() and everything afterwards goes
*  through the surface. */
static unsigned int gfx_back[
	(GFX_MAX_WIDTH * GFX_MAX_HEIGHT * GFX_MAX_BYTES) / 4];

/* The division by four above is only lossless while the product is a multiple
*  of four, and a future GFX_MAX_BYTES of 3 with an odd width would silently
*  make the array short by a pixel -- which is a write past the end of .bss on
*  the last row of the last frame and nowhere else. Checked here rather than
*  hoped for, the same way the font table is. */
typedef char gfx_back_size_check[
	(sizeof(gfx_back) >= GFX_BACK_BYTES) ? 1 : -1];


/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

static tos_fbinfo  gfx_info;      /* what fb_map() reported                   */
static gfx_surface gfx_scr;       /* the framebuffer itself                   */
static gfx_surface gfx_buf;       /* gfx_back, described                      */
static int         gfx_have_fb;   /* non-zero between open and close          */
static int         gfx_same_format; /* screen is XRGB8888: the blit copies    */

static gfx_rect    gfx_dmg[GFX_DAMAGE_MAX];
static int         gfx_dmg_n;


/* ------------------------------------------------------------------ */
/* Opening and closing the screen                                      */
/* ------------------------------------------------------------------ */

int gfx_open(void)
{
	int rc;
	int bytes;

	if(gfx_have_fb)
		return 0;               /* already ours */

	rc = tos_fb_map(&gfx_info);
	if(rc < 0)
		return rc;              /* -TOS_ENODEV, -TOS_EBUSY, ... */

	gfx_have_fb = 1;

	bytes = (int)((gfx_info.bpp + 7) / 8);

	/* The back buffer is a fixed array and cannot grow, so a mode larger
	*  than it is refused here rather than drawn into a corner of. The
	*  screen goes straight back: a refusal must not leave the console
	*  suspended behind a program that has given up.
	*
	*  Each of the three dimensions is tested on its own rather than as one
	*  product, because the product is what has to be prevented from
	*  overflowing before it can be compared -- and because "wider than
	*  1920" is something a caller can put in a message, whereas "more than
	*  8294400 bytes" is not. The byte budget is then asserted below as
	*  well, on numbers now known to be small enough to multiply. */
	if(gfx_info.width  > (unsigned long)GFX_MAX_WIDTH ||
	   gfx_info.height > (unsigned long)GFX_MAX_HEIGHT ||
	   bytes > GFX_MAX_BYTES)
	{
		gfx_close();
		return -TOS_ENOMEM;
	}

	/* The invariant the whole arrangement rests on, stated in the one form
	*  that cannot drift: the rows the canvas will actually use, at the
	*  pitch it will actually use -- four bytes a pixel, whatever the
	*  screen's depth, see below -- fit in the array. Width and height are
	*  each within their limit by now, so the product is at most
	*  GFX_BACK_BYTES and cannot overflow. */
	if(gfx_info.width * 4ul * gfx_info.height > GFX_BACK_BYTES)
	{
		gfx_close();
		return -TOS_ENOMEM;
	}

	/* The mapping has to actually contain what the geometry claims. The
	*  test is written as a division so that pitch * height cannot overflow
	*  on the way to being compared -- and it is deliberately strict about
	*  the padding after the last row, because the alternative is a blit
	*  that walks off the end of the mapping on the very last row of the
	*  very last frame, which is the hardest kind of fault to find. */
	if(gfx_info.addr == 0 || gfx_info.pitch == 0 ||
	   gfx_info.height > gfx_info.size / gfx_info.pitch)
	{
		gfx_close();
		return -TOS_EINVAL;
	}

	if(!gfx_surface_init(&gfx_scr, (void *)gfx_info.addr,
	                     (int)gfx_info.width, (int)gfx_info.height,
	                     gfx_info.pitch, gfx_info.bpp,
	                     gfx_info.red_pos, gfx_info.red_size,
	                     gfx_info.green_pos, gfx_info.green_size,
	                     gfx_info.blue_pos, gfx_info.blue_size))
	{
		gfx_close();
		return -TOS_EINVAL;
	}

	/* The canvas is XRGB8888 whatever the screen is, with a pitch of its own.
	*
	*  XRGB8888 because the desktop BLENDS: anti-aliased text, rounded
	*  corners, shadows and translucent panels all read the pixel underneath
	*  and mix a colour into it. In one known layout that is a few
	*  instructions per pixel (see gfxaa.c); in whatever layout the card
	*  reported it would be a channel extraction and a repack per pixel per
	*  primitive. So every primitive works in the one layout and the
	*  conversion, if any, happens once per pixel on the way out, in
	*  gfx_blit(). This used to be the other way round -- the canvas took
	*  the screen's format so that the flush was a plain copy -- and that is
	*  still what happens on every screen that is XRGB8888 itself, which is
	*  QEMU's, VBE's on every machine this has been tried on, and GRUB's.
	*  A 15, 16 or 24 bpp screen now pays a conversion in the blit, which is
	*  the cheapest place to pay it: once per changed pixel, not once per
	*  layer drawn over it.
	*
	*  Its own pitch, packed to width * 4, because nothing pads it: the
	*  padding in a framebuffer's pitch is the card's business, and copying
	*  it here would only make the buffer bigger. The two pitches therefore
	*  differ in general, which is exactly why gfx_blit() copies row by row
	*  and never treats either surface as one flat block.
	*
	*  THE NEGOTIATED WIDTH AND NOT GFX_MAX_WIDTH. The array is sized for
	*  the ceiling and the surface is sized for the mode, and those are two
	*  different numbers on every machine that did not get the top mode.
	*  Padding the canvas out to the maximum pitch instead would still draw
	*  a correct picture here -- and would make every row of the blit start
	*  in the wrong place the moment gfx_blit() reads a row address from it,
	*  which is the diagonal shear. */
	if(!gfx_surface_init(&gfx_buf, gfx_back,
	                     (int)gfx_info.width, (int)gfx_info.height,
	                     gfx_info.width * 4ul, 32,
	                     16, 8, 8, 8, 0, 8))
	{
		gfx_close();
		return -TOS_EINVAL;
	}

	/* Whether the blit can copy, or has to convert. Only an exact match
	*  copies: 32 bpp with red, green and blue at 16, 8 and 0, eight bits
	*  each. A 32 bpp BGR card fails this on purpose. */
	gfx_same_format = gfx_scr.bytes == 4 &&
	                  gfx_scr.red_pos == 16 && gfx_scr.red_size == 8 &&
	                  gfx_scr.green_pos == 8 && gfx_scr.green_size == 8 &&
	                  gfx_scr.blue_pos == 0 && gfx_scr.blue_size == 8;

	gfx_dmg_n = 0;
	return 0;
}

void gfx_close(void)
{
	if(!gfx_have_fb)
		return;

	gfx_have_fb = 0;
	gfx_scr.mem = 0;
	gfx_buf.mem = 0;
	gfx_dmg_n = 0;

	tos_fb_unmap();
}

gfx_surface *gfx_canvas(void)
{
	return &gfx_buf;
}

gfx_surface *gfx_screen(void)
{
	return &gfx_scr;
}


/* ------------------------------------------------------------------ */
/* Getting the picture onto the screen                                 */
/* ------------------------------------------------------------------ */

/* One row of the blit onto a screen that is not XRGB8888: each canvas pixel
*  taken apart and packed for the screen, then stored at the screen's width.
*
*  The packing is gfx_rgb()'s -- top bits of each channel, at the reported
*  position -- written out inline, and the depth is decided once per row
*  rather than per pixel, gfxdraw.c's store_pixel() unrolled into loops:
*  this runs once per pixel of every blit on such a screen, and a call per
*  pixel is the difference between a slow fallback and an unusable one. The
*  three-byte case is three byte stores for the reason store_pixel() gives. */
#define CONVERT_PIXEL(p) \
	(((((p) >> 16) & 0xFF) >> rs) << rp | \
	 ((((p) >>  8) & 0xFF) >> gs) << gp | \
	 ((( p)        & 0xFF) >> bs) << bp)

static void convert_row(unsigned char *dst, const unsigned int *src, int n)
{
	int i;
	unsigned int v;
	int rs = 8 - gfx_scr.red_size;
	int gs = 8 - gfx_scr.green_size;
	int bs = 8 - gfx_scr.blue_size;
	int rp = gfx_scr.red_pos;
	int gp = gfx_scr.green_pos;
	int bp = gfx_scr.blue_pos;

	switch(gfx_scr.bytes)
	{
		case 4:
			for(i = 0; i < n; i++)
				((unsigned int *)dst)[i] = CONVERT_PIXEL(src[i]);
			break;
		case 3:
			for(i = 0; i < n; i++)
			{
				v = CONVERT_PIXEL(src[i]);
				dst[0] = (unsigned char)v;
				dst[1] = (unsigned char)(v >> 8);
				dst[2] = (unsigned char)(v >> 16);
				dst += 3;
			}
			break;
		case 2:
			for(i = 0; i < n; i++)
				((unsigned short *)dst)[i] =
					(unsigned short)CONVERT_PIXEL(src[i]);
			break;
		default:
			for(i = 0; i < n; i++)
				dst[i] = (unsigned char)CONVERT_PIXEL(src[i]);
			break;
	}
}

#undef CONVERT_PIXEL

unsigned long gfx_blit(int x, int y, int w, int h)
{
	unsigned char *dst;
	const unsigned char *src;
	unsigned long bytes_per_row;
	unsigned long total;
	int i;
	int limit_w;
	int limit_h;

	if(gfx_scr.mem == 0 || gfx_buf.mem == 0)
		return 0;
	if(w <= 0 || h <= 0)
		return 0;
	if(!gfx_coord_sane(x) || !gfx_coord_sane(y) || !gfx_coord_sane(w) || !gfx_coord_sane(h))
		return 0;

	/* Clipped against BOTH surfaces. They have the same geometry here, but
	*  saying so and relying on it are different things, and the cost is two
	*  comparisons against a blit of a hundred thousand pixels. */
	limit_w = (gfx_scr.w < gfx_buf.w) ? gfx_scr.w : gfx_buf.w;
	limit_h = (gfx_scr.h < gfx_buf.h) ? gfx_scr.h : gfx_buf.h;

	if(x < 0)
	{
		w += x;
		x = 0;
		if(w <= 0)
			return 0;
	}
	if(y < 0)
	{
		h += y;
		y = 0;
		if(h <= 0)
			return 0;
	}
	if(x >= limit_w || y >= limit_h)
		return 0;
	if(w > limit_w - x)
		w = limit_w - x;
	if(h > limit_h - y)
		h = limit_h - y;

	bytes_per_row = (unsigned long)w * (unsigned long)gfx_scr.bytes;

	dst = gfx_row(&gfx_scr, y) + (unsigned long)x * gfx_scr.bytes;
	src = gfx_row(&gfx_buf, y) + (unsigned long)x * gfx_buf.bytes;

	total = 0;
	for(i = 0; i < h; i++)
	{
		if(gfx_same_format)
			gfx_copy_row(dst, src, bytes_per_row);
		else
			convert_row(dst, (const unsigned int *)src, w);
		dst += gfx_scr.pitch;
		src += gfx_buf.pitch;
		total += bytes_per_row;
	}

	return total;
}

/* True when two rectangles share at least one pixel. Touching edges do not
*  count: two rectangles that merely abut are cheaper blitted separately than
*  merged, because the merge of an L-shaped pair covers the empty corner too. */
static int rect_overlap(const gfx_rect *a, const gfx_rect *b)
{
	if(a->x + a->w <= b->x || b->x + b->w <= a->x)
		return 0;
	if(a->y + a->h <= b->y || b->y + b->h <= a->y)
		return 0;
	return 1;
}

/* a becomes the smallest rectangle containing both. */
static void rect_union(gfx_rect *a, const gfx_rect *b)
{
	int x1 = a->x + a->w;
	int y1 = a->y + a->h;

	if(b->x < a->x)              a->x = b->x;
	if(b->y < a->y)              a->y = b->y;
	if(b->x + b->w > x1)         x1 = b->x + b->w;
	if(b->y + b->h > y1)         y1 = b->y + b->h;

	a->w = x1 - a->x;
	a->h = y1 - a->y;
}

void gfx_damage(int x, int y, int w, int h)
{
	gfx_rect r;
	int i;
	int merged;

	if(gfx_scr.mem == 0)
		return;
	if(w <= 0 || h <= 0)
		return;
	if(!gfx_coord_sane(x) || !gfx_coord_sane(y) || !gfx_coord_sane(w) || !gfx_coord_sane(h))
		return;

	/* Clipped to the screen on the way in, once, so that everything after
	*  this point -- the overlap tests, the unions, the bounding box -- runs
	*  on rectangles that are already known to be inside it. A damage list
	*  of on-screen rectangles cannot merge into an off-screen one. */
	r.x = x;
	r.y = y;
	r.w = w;
	r.h = h;

	if(r.x < 0)
	{
		r.w += r.x;
		r.x = 0;
	}
	if(r.y < 0)
	{
		r.h += r.y;
		r.y = 0;
	}
	if(r.w <= 0 || r.h <= 0)
		return;
	if(r.x >= gfx_scr.w || r.y >= gfx_scr.h)
		return;
	if(r.w > gfx_scr.w - r.x)
		r.w = gfx_scr.w - r.x;
	if(r.h > gfx_scr.h - r.y)
		r.h = gfx_scr.h - r.y;

	/* Absorb every pending rectangle this one touches, and repeat: a merge
	*  makes the rectangle bigger, which can bring it into contact with one
	*  that was previously clear of it. The outer loop runs at most
	*  GFX_DAMAGE_MAX times because each pass removes at least one entry. */
	for(;;)
	{
		merged = 0;

		for(i = 0; i < gfx_dmg_n; i++)
		{
			if(!rect_overlap(&r, &gfx_dmg[i]))
				continue;

			rect_union(&r, &gfx_dmg[i]);
			gfx_dmg[i] = gfx_dmg[gfx_dmg_n - 1];
			gfx_dmg_n--;
			merged = 1;
			break;
		}

		if(!merged)
			break;
	}

	if(gfx_dmg_n >= GFX_DAMAGE_MAX)
	{
		/* The array is full and this rectangle touches none of them.
		*  Everything collapses into one bounding box: a bigger blit,
		*  never a wrong picture, and the only outcome that does not
		*  need memory this program does not have. */
		for(i = 0; i < gfx_dmg_n; i++)
			rect_union(&r, &gfx_dmg[i]);

		gfx_dmg[0] = r;
		gfx_dmg_n = 1;
		return;
	}

	gfx_dmg[gfx_dmg_n] = r;
	gfx_dmg_n++;
}

int gfx_damage_count(void)
{
	return gfx_dmg_n;
}

int gfx_damage_at(int index, gfx_rect *out)
{
	if(out == 0 || index < 0 || index >= gfx_dmg_n)
		return 0;

	*out = gfx_dmg[index];
	return 1;
}

void gfx_damage_clear(void)
{
	gfx_dmg_n = 0;
}

unsigned long gfx_flush(void)
{
	unsigned long total;
	int i;

	total = 0;
	for(i = 0; i < gfx_dmg_n; i++)
		total += gfx_blit(gfx_dmg[i].x, gfx_dmg[i].y,
		                  gfx_dmg[i].w, gfx_dmg[i].h);

	gfx_dmg_n = 0;
	return total;
}
