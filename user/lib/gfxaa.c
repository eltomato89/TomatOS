/* TomatOS - drawing from ring 3, with soft edges
*  Desc: Blending, anti-aliased rounded rectangles, soft shadows, tinted
*        masks, premultiplied pictures and proportional text, for the
*        desktop. The hard-edged shapes stay in gfxdraw.c.
*
*  ------------------------------------------------------------------------
*  Why a desktop needs this file
*  ------------------------------------------------------------------------
*  What makes a desktop look like one made this decade is almost entirely
*  partial coverage: a pixel on the curve of a rounded corner that is 40 %
*  window and 60 % wallpaper, a shadow that fades out over twenty pixels, the
*  grey fringe on every stroke of every letter. gfxdraw.c's shapes cover a
*  pixel or they do not. Everything here instead MIXES a colour into the
*  pixel that is already there, by an amount from 0 to 255, and that one
*  operation -- blend() below -- is what all of it is built from.
*
*  ------------------------------------------------------------------------
*  The arithmetic, and the one trick in it
*  ------------------------------------------------------------------------
*  Mixing c into d by a/255 is, per channel, (c * a + d * (255 - a)) / 255.
*  Done naively that is six multiplications and three divisions per pixel,
*  and this was written when there was no floating point to lean on (user
*  code was built -mgeneral-regs-only). Integers are still the faster way
*  per pixel, and two things make it cheap:
*
*    - red and blue are blended TOGETHER. In 0x00RRGGBB, masking with
*      0x00FF00FF leaves red in bits 16..23 and blue in 0..7, sixteen bits
*      apart; multiplied by a byte, each product still fits in its own 16
*      bit lane (255 * 255 = 0xFE01), so one 32-bit multiply does both
*      channels. Green gets the other one. Two multiplies per side instead of
*      three.
*    - the division by 255 is (x + 1 + (x >> 8)) >> 8, which is exact for
*      every product two bytes can make, and which works lane-wise on the
*      packed red/blue pair as long as the carries are masked -- see
*      div255_rb(). No division instruction anywhere.
*
*  These are always_inline: the user programs are built -O1, which does not
*  inline on its own judgement, and a call per pixel would cost more than
*  the blend.
*
*  ------------------------------------------------------------------------
*  What is cached, and why nothing is on the stack
*  ------------------------------------------------------------------------
*  The stack was one 4 KiB page when this was written, and every table here
*  is a file scope static:
*  the corner coverage of the last few radii, the profile of the last
*  shadow, one row of shadow coverage. They are small (about 40 KiB
*  together) and they are .bss, so they cost RAM at start and nothing on
*  the disk.
*
*  Everything clips to the surface's clip window like gfxdraw.c does, by the
*  same contract: partly outside is drawn in place as far as it reaches,
*  never shifted, never refused.
*/
#include "lib.h"
#include <tomatos/gfxlib.h>

#define AA_INLINE static __inline__ __attribute__((always_inline))

#define AA_COORD_OK(v)  ((v) >= -GFX_COORD_MAX && (v) <= GFX_COORD_MAX)


/* ------------------------------------------------------------------ */
/* Blending                                                            */
/* ------------------------------------------------------------------ */

/* x / 255 in each 16-bit lane of a packed red/blue product. The red lane's
*  x >> 8 is taken from bits 24..31 and lands in 16..23; its low byte would
*  land in the blue lane's 8..15 and is masked off, which is the whole
*  reason for the mask in the middle. Neither lane can carry into the
*  other: x <= 0xFE01, so x + 1 + (x >> 8) <= 0xFF00. */
AA_INLINE unsigned int div255_rb(unsigned int rb)
{
	return ((rb + 0x00010001u + ((rb >> 8) & 0x00FF00FFu)) >> 8) &
	       0x00FF00FFu;
}

/* The same for green, which sits at bits 8..15: the product is x << 8. */
AA_INLINE unsigned int div255_g(unsigned int g)
{
	return ((g + 0x00000100u + ((g >> 8) & 0x0000FF00u)) >> 8) &
	       0x0000FF00u;
}

/* d with c mixed in by a / 255. */
AA_INLINE unsigned int blend(unsigned int d, unsigned int c, unsigned int a)
{
	unsigned int ia = 255 - a;

	return div255_rb((c & 0x00FF00FFu) * a + (d & 0x00FF00FFu) * ia) |
	       div255_g((c & 0x0000FF00u) * a + (d & 0x0000FF00u) * ia);
}

/* d pulled towards black by a / 255: a shadow. */
AA_INLINE unsigned int darken(unsigned int d, unsigned int a)
{
	unsigned int ia = 255 - a;

	return div255_rb((d & 0x00FF00FFu) * ia) |
	       div255_g((d & 0x0000FF00u) * ia);
}

/* A premultiplied pixel over d: s + d * (1 - alpha). Premultiplied is what
*  makes this one multiply per side, and it cannot overflow -- each of s's
*  channels is at most its alpha, and d's share is at most 255 - alpha. */
AA_INLINE unsigned int over(unsigned int d, unsigned int s)
{
	unsigned int ia = 255 - (s >> 24);

	return (div255_rb((d & 0x00FF00FFu) * ia) |
	        div255_g((d & 0x0000FF00u) * ia)) + (s & 0x00FFFFFFu);
}

/* All four channels of a premultiplied pixel times k / 255 -- fading a
*  picture as a whole, which in premultiplied form is just scaling it. */
AA_INLINE unsigned int scale_argb(unsigned int s, unsigned int k)
{
	return div255_rb((s & 0x00FF00FFu) * k) |
	       (div255_rb(((s >> 8) & 0x00FF00FFu) * k) << 8);
}

/* The colour channels alone times k / 255, alpha kept: darker, same
*  shape. Stays premultiplied, since the channels only get smaller. */
AA_INLINE unsigned int shade_argb(unsigned int s, unsigned int k)
{
	return (s & 0xFF000000u) |
	       div255_rb((s & 0x00FF00FFu) * k) |
	       div255_g((s & 0x0000FF00u) * k);
}

/* coverage times alpha, both 0..255, near enough /255 for an edge. */
AA_INLINE unsigned int mul_a(unsigned int k, unsigned int alpha)
{
	return (k * alpha + 255) >> 8;
}

AA_INLINE unsigned int *row32(const gfx_surface *s, int y)
{
	return (unsigned int *)gfx_row(s, y);
}

/* Only an XRGB8888 surface can be blended into; see gfxlib.h. */
static int aa_ok(const gfx_surface *s)
{
	return s != 0 && s->mem != 0 && s->bytes == 4 &&
	       s->red_pos == 16 && s->green_pos == 8 && s->blue_pos == 0;
}

/* [*x0, *x1) x [*y0, *y1) cut down to the clip window; 0 when nothing is
*  left. The clip window is inside the surface already. */
static int clip_box(const gfx_surface *s, int *x0, int *y0, int *x1, int *y1)
{
	if(*x0 < s->clip.x)                   *x0 = s->clip.x;
	if(*y0 < s->clip.y)                   *y0 = s->clip.y;
	if(*x1 > s->clip.x + s->clip.w)       *x1 = s->clip.x + s->clip.w;
	if(*y1 > s->clip.y + s->clip.h)       *y1 = s->clip.y + s->clip.h;
	return *x0 < *x1 && *y0 < *y1;
}

/* The checks every entry point makes before arithmetic on a rectangle. */
static int box_sane(int x, int y, int w, int h)
{
	return w > 0 && h > 0 && AA_COORD_OK(x) && AA_COORD_OK(y) &&
	       w <= GFX_COORD_MAX && h <= GFX_COORD_MAX;
}

static int clamp_alpha(int alpha)
{
	if(alpha < 0)
		return 0;
	if(alpha > 255)
		return 255;
	return alpha;
}

void gfx_fill_rect_a(gfx_surface *s, int x, int y, int w, int h,
                     gfx_color colour, int alpha)
{
	int x0;
	int y0;
	int x1;
	int y1;
	int i;
	unsigned int *row;

	alpha = clamp_alpha(alpha);
	if(!aa_ok(s) || !box_sane(x, y, w, h) || alpha == 0)
		return;

	x0 = x;
	y0 = y;
	x1 = x + w;
	y1 = y + h;
	if(!clip_box(s, &x0, &y0, &x1, &y1))
		return;

	for(; y0 < y1; y0++)
	{
		row = row32(s, y0);
		if(alpha == 255)
			for(i = x0; i < x1; i++)
				row[i] = colour;
		else
			for(i = x0; i < x1; i++)
				row[i] = blend(row[i], colour, alpha);
	}
}


/* ------------------------------------------------------------------ */
/* Rounded rectangles                                                  */
/* ------------------------------------------------------------------ */

/* The coverage of one corner of radius r, for the top left corner: entry
*  [j * r + i] is the pixel i columns in from the left edge and j rows down
*  from the top. The other three corners read the same table mirrored.
*
*  fill is the share of the pixel inside the quarter circle; ring is the
*  share inside it but outside the circle one pixel smaller -- the one
*  pixel outline. Worked out by sampling each pixel at 8 x 8 points, which
*  is 64 levels of grey and more than the eye separates on an edge.
*
*  RR_MAX is the largest radius drawn as a curve; a larger one is drawn at
*  RR_MAX. 48 is a 96 pixel circle -- the largest round thing on the
*  desktop is a 64 pixel calculator key. RR_SLOTS radii are remembered at
*  once, replaced round-robin; the desktop uses about six. */
#define RR_MAX    48
#define RR_SLOTS   8

typedef struct
{
	int           r;                     /* 0: slot unused                 */
	unsigned char fill[RR_MAX * RR_MAX];
	unsigned char ring[RR_MAX * RR_MAX];
} rr_corner;

static rr_corner rr_cache[RR_SLOTS];
static int       rr_next;

/* Coordinates in 1/16 pixel, so every sample point is an integer: pixel i
*  spans 16 * i .. 16 * i + 16 and its eight samples sit at odd sixteenths,
*  2 * s + 1. The circle's centre is the corner block's inner corner, at
*  (16 r, 16 r). With r <= 48 every square stays below 2^21. */
static const rr_corner *rr_get(int r)
{
	rr_corner *c;
	int i;
	int j;
	int sx;
	int sy;
	int dx;
	int dy;
	int d2;
	int out;
	int in;
	int R2;
	int Ri2;

	for(i = 0; i < RR_SLOTS; i++)
		if(rr_cache[i].r == r)
			return &rr_cache[i];

	c = &rr_cache[rr_next];
	rr_next = (rr_next + 1) % RR_SLOTS;

	R2 = (16 * r) * (16 * r);
	Ri2 = (16 * (r - 1)) * (16 * (r - 1));

	for(j = 0; j < r; j++)
	{
		for(i = 0; i < r; i++)
		{
			out = 0;
			in = 0;
			for(sy = 0; sy < 8; sy++)
			{
				dy = 16 * r - (16 * j + 2 * sy + 1);
				for(sx = 0; sx < 8; sx++)
				{
					dx = 16 * r - (16 * i + 2 * sx + 1);
					d2 = dx * dx + dy * dy;
					if(d2 <= R2)
					{
						out++;
						if(d2 <= Ri2)
							in++;
					}
				}
			}
			c->fill[j * r + i] = (unsigned char)((out * 255 + 32) >> 6);
			c->ring[j * r + i] = (unsigned char)(((out - in) * 255 + 32) >> 6);
		}
	}

	c->r = r;
	return c;
}

/* Pixels [a, b) of a row at full coverage, cut to [cx0, cx1). */
static void seg_full(unsigned int *row, int a, int b, int cx0, int cx1,
                     gfx_color c, int alpha)
{
	if(a < cx0)
		a = cx0;
	if(b > cx1)
		b = cx1;

	if(alpha == 255)
		for(; a < b; a++)
			row[a] = c;
	else
		for(; a < b; a++)
			row[a] = blend(row[a], c, alpha);
}

/* Pixels [a, b) of a row with coverage from cov: cov[0] at a when
*  mirrored is 0 (a left corner), cov[0] at b - 1 when it is 1 (a right
*  corner, whose outermost pixel is its last). */
static void seg_cov(unsigned int *row, int a, int b, int mirrored,
                    const unsigned char *cov, int cx0, int cx1,
                    gfx_color c, int alpha)
{
	int p;
	int lo = (a < cx0) ? cx0 : a;
	int hi = (b > cx1) ? cx1 : b;
	unsigned int k;

	for(p = lo; p < hi; p++)
	{
		k = cov[mirrored ? (b - 1 - p) : (p - a)];
		if(k == 0)
			continue;
		if(alpha != 255)
			k = mul_a(k, alpha);
		row[p] = (k >= 255) ? c : blend(row[p], c, k);
	}
}

/* The shared walk of fill and stroke: which rows exist, where their
*  corners are, and which table they read. */
static void rrect(gfx_surface *s, int x, int y, int w, int h, int r,
                  gfx_color colour, int alpha, int stroke)
{
	const rr_corner *rc;
	const unsigned char *t;
	const unsigned char *cov;
	unsigned int *row;
	int x0;
	int y0;
	int x1;
	int y1;
	int k;

	alpha = clamp_alpha(alpha);
	if(!aa_ok(s) || !box_sane(x, y, w, h) || alpha == 0)
		return;

	if(r > w / 2)
		r = w / 2;
	if(r > h / 2)
		r = h / 2;
	if(r > RR_MAX)
		r = RR_MAX;
	if(r < 0)
		r = 0;

	x0 = x;
	y0 = y;
	x1 = x + w;
	y1 = y + h;
	if(!clip_box(s, &x0, &y0, &x1, &y1))
		return;

	t = 0;
	if(r > 0)
	{
		rc = rr_get(r);
		t = stroke ? rc->ring : rc->fill;
	}

	for(; y0 < y1; y0++)
	{
		row = row32(s, y0);
		k = y0 - y;

		cov = 0;
		if(k < r)
			cov = t + k * r;
		else if(k >= h - r)
			cov = t + (h - 1 - k) * r;

		if(cov)
		{
			seg_cov(row, x, x + r, 0, cov, x0, x1, colour, alpha);
			if(!stroke || k == 0 || k == h - 1)
				seg_full(row, x + r, x + w - r, x0, x1, colour, alpha);
			seg_cov(row, x + w - r, x + w, 1, cov, x0, x1, colour, alpha);
		}
		else if(!stroke || k == 0 || k == h - 1)
		{
			seg_full(row, x, x + w, x0, x1, colour, alpha);
		}
		else
		{
			seg_full(row, x, x + 1, x0, x1, colour, alpha);
			seg_full(row, x + w - 1, x + w, x0, x1, colour, alpha);
		}
	}
}

void gfx_fill_rrect(gfx_surface *s, int x, int y, int w, int h, int r,
                    gfx_color colour, int alpha)
{
	rrect(s, x, y, w, h, r, colour, alpha, 0);
}

void gfx_stroke_rrect(gfx_surface *s, int x, int y, int w, int h, int r,
                      gfx_color colour, int alpha)
{
	rrect(s, x, y, w, h, r, colour, alpha, 1);
}


/* ------------------------------------------------------------------ */
/* Shadows                                                             */
/* ------------------------------------------------------------------ */

/* A blurred edge seen from one side: how dark a pixel is that lies t pixels
*  inside the shadow's edge (negative t: outside it). The real thing -- a
*  box convolved with a Gaussian -- has an error function for a profile;
*  smoothstep over [-blur, +blur] is within a few percent of it, has the
*  same flat ends, and needs no table of its own.
*
*  sh_ramp holds it for the last blur used: index t + blur. */
#define SHADOW_MAX_BLUR  64

static unsigned char sh_ramp[2 * SHADOW_MAX_BLUR];
static int           sh_ramp_blur;

/* One row of horizontal coverage, for the columns being drawn. Sized for
*  the canvas: a shadow on a wider surface is drawn over its first
*  GFX_MAX_WIDTH columns of clip window and no further. */
static unsigned char sh_fx[GFX_MAX_WIDTH];

static void sh_build(int blur)
{
	int k;
	int u;
	int v;

	if(sh_ramp_blur == blur)
		return;

	/* u is the position across the ramp in 1/256, sampled at the pixel's
	*  middle; v = u^2 (3 - 2u), all in 8.8 fixed point, which stays below
	*  2^26 and needs no wider type. */
	for(k = 0; k < 2 * blur; k++)
	{
		u = ((2 * k + 1) * 256) / (4 * blur);
		v = (u * u * (768 - 2 * u)) >> 16;
		sh_ramp[k] = (unsigned char)(v > 255 ? 255 : v);
	}
	sh_ramp_blur = blur;
}

AA_INLINE unsigned int sh_edge(int t, int blur)
{
	t += blur;
	if(t < 0)
		return 0;
	if(t >= 2 * blur)
		return 255;
	return sh_ramp[t];
}

void gfx_shadow(gfx_surface *s, int x, int y, int w, int h, int r,
                int blur, int dy, int alpha)
{
	int sy0;
	int sy1;
	int x0;
	int y0;
	int x1;
	int y1;
	int p;
	int skip0;
	int skip1;
	unsigned int fy;
	unsigned int ay;
	unsigned int a;
	unsigned int *row;

	alpha = clamp_alpha(alpha);
	if(!aa_ok(s) || !box_sane(x, y, w, h) || alpha == 0)
		return;
	if(!AA_COORD_OK(dy) || dy < -GFX_COORD_MAX / 2 || dy > GFX_COORD_MAX / 2)
		return;

	if(blur < 1)
		blur = 1;
	if(blur > SHADOW_MAX_BLUR)
		blur = SHADOW_MAX_BLUR;
	if(r < 0)
		r = 0;
	if(r > w / 2)
		r = w / 2;
	if(r > h / 2)
		r = h / 2;

	sh_build(blur);

	sy0 = y + dy;
	sy1 = sy0 + h;

	x0 = x - blur;
	x1 = x + w + blur;
	y0 = sy0 - blur;
	y1 = sy1 + blur;
	if(!clip_box(s, &x0, &y0, &x1, &y1))
		return;
	if(x1 - x0 > GFX_MAX_WIDTH)
		x1 = x0 + GFX_MAX_WIDTH;

	for(p = x0; p < x1; p++)
		sh_fx[p - x0] = (unsigned char)
			((sh_edge(p - x, blur) * sh_edge(x + w - 1 - p, blur) + 255) >> 8);

	for(; y0 < y1; y0++)
	{
		fy = (sh_edge(y0 - sy0, blur) * sh_edge(sy1 - 1 - y0, blur) + 255) >> 8;
		ay = mul_a(fy, alpha);
		if(ay == 0)
			continue;

		/* What the caster is about to cover: all of its width on the rows
		*  between its corners, and the part between the corners on the
		*  rows that have them. Nothing at all on rows outside it. */
		skip0 = skip1 = x1;
		if(y0 >= y + r && y0 < y + h - r)
		{
			skip0 = x;
			skip1 = x + w;
		}
		else if(y0 >= y && y0 < y + h)
		{
			skip0 = x + r;
			skip1 = x + w - r;
		}
		/* Brought inside the columns being drawn; an empty skip becomes
		*  none at all, since the loop below jumps from skip0 to skip1 and
		*  an empty jump would land it back where it started, forever. */
		if(skip0 < x0)
			skip0 = x0;
		if(skip1 <= skip0)
			skip0 = skip1 = x1;

		row = row32(s, y0);
		for(p = x0; p < x1; p++)
		{
			if(p == skip0)
			{
				p = skip1 - 1;
				continue;
			}
			a = mul_a(sh_fx[p - x0], ay);
			if(a)
				row[p] = darken(row[p], a);
		}
	}
}


/* ------------------------------------------------------------------ */
/* Masks and pictures                                                  */
/* ------------------------------------------------------------------ */

void gfx_draw_mask(gfx_surface *s, int x, int y, const gfx_alphamap *m,
                   gfx_color colour, int alpha)
{
	int x0;
	int y0;
	int x1;
	int y1;
	int p;
	unsigned int k;
	unsigned int *row;
	const unsigned char *src;

	alpha = clamp_alpha(alpha);
	if(!aa_ok(s) || m == 0 || m->a == 0 || alpha == 0)
		return;
	if(!box_sane(x, y, m->w, m->h))
		return;

	x0 = x;
	y0 = y;
	x1 = x + m->w;
	y1 = y + m->h;
	if(!clip_box(s, &x0, &y0, &x1, &y1))
		return;

	for(; y0 < y1; y0++)
	{
		row = row32(s, y0);
		src = m->a + (y0 - y) * m->w - x;
		for(p = x0; p < x1; p++)
		{
			k = src[p];
			if(k == 0)
				continue;
			if(alpha != 255)
				k = mul_a(k, alpha);
			row[p] = (k >= 255) ? colour : blend(row[p], colour, k);
		}
	}
}

void gfx_draw_image(gfx_surface *s, int x, int y, const gfx_image *img,
                    int alpha, int dark)
{
	int x0;
	int y0;
	int x1;
	int y1;
	int p;
	unsigned int v;
	unsigned int *row;
	const unsigned int *src;

	alpha = clamp_alpha(alpha);
	dark = clamp_alpha(dark);
	if(!aa_ok(s) || img == 0 || img->px == 0 || alpha == 0)
		return;
	if(!box_sane(x, y, img->w, img->h))
		return;

	x0 = x;
	y0 = y;
	x1 = x + img->w;
	y1 = y + img->h;
	if(!clip_box(s, &x0, &y0, &x1, &y1))
		return;

	for(; y0 < y1; y0++)
	{
		row = row32(s, y0);
		src = img->px + (y0 - y) * img->w - x;
		for(p = x0; p < x1; p++)
		{
			v = src[p];
			if(v == 0)
				continue;
			if(alpha != 255)
				v = scale_argb(v, alpha);
			if(dark)
				v = shade_argb(v, 255 - dark);
			if((v >> 24) == 255)
				row[p] = v & 0x00FFFFFFu;
			else
				row[p] = over(row[p], v);
		}
	}
}


/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

unsigned int gfx_utf8_next(const char **pp)
{
	const unsigned char *p = (const unsigned char *)*pp;
	unsigned int c = p[0];
	unsigned int cp;

	if(c < 0x80)
	{
		*pp += 1;
		return c;
	}

	/* Each test reads a continuation byte only after the one before it
	*  turned out to be one, so a string that ends in the middle of a
	*  sequence stops at its NUL and does not read past it. */
	if((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80)
	{
		cp = ((c & 0x1F) << 6) | (p[1] & 0x3F);
		if(cp >= 0x80)
		{
			*pp += 2;
			return cp;
		}
	}
	else if((c & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 &&
	        (p[2] & 0xC0) == 0x80)
	{
		cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
		if(cp >= 0x800)
		{
			*pp += 3;
			return cp;
		}
	}
	else if((c & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 &&
	        (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80)
	{
		cp = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) |
		     ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
		if(cp >= 0x10000 && cp <= 0x10FFFF)
		{
			*pp += 4;
			return cp;
		}
	}

	*pp += 1;
	return 0xFFFD;
}

/* The glyph for a code point, the face's '?' when it has none, or 0 when
*  it has no '?' either. */
static const gfx_glyph *glyph_for(const gfx_font *f, unsigned int code)
{
	int lo;
	int hi;
	int mid;

	if(code < 256)
	{
		if(f->latin1[code] >= 0)
			return &f->glyphs[f->latin1[code]];
	}
	else
	{
		lo = 0;
		hi = f->nglyphs - 1;
		while(lo <= hi)
		{
			mid = (lo + hi) / 2;
			if(f->glyphs[mid].code == code)
				return &f->glyphs[mid];
			if(f->glyphs[mid].code < code)
				lo = mid + 1;
			else
				hi = mid - 1;
		}
	}

	return (f->missing >= 0) ? &f->glyphs[f->missing] : 0;
}

static void draw_glyph(gfx_surface *s, const gfx_font *f, const gfx_glyph *g,
                       int gx, int gy, gfx_color colour, int alpha)
{
	int x0 = gx;
	int y0 = gy;
	int x1 = gx + g->w;
	int y1 = gy + g->h;
	int p;
	unsigned int k;
	unsigned int *row;
	const unsigned char *src;

	if(!clip_box(s, &x0, &y0, &x1, &y1))
		return;

	for(; y0 < y1; y0++)
	{
		row = row32(s, y0);
		src = f->coverage + g->offset + (y0 - gy) * g->w - gx;
		for(p = x0; p < x1; p++)
		{
			k = src[p];
			if(k == 0)
				continue;
			if(alpha != 255)
				k = mul_a(k, alpha);
			row[p] = (k >= 255) ? colour : blend(row[p], colour, k);
		}
	}
}

/* Walks n bytes of text (n < 0: to the NUL; it stops at a NUL either way),
*  drawing when s is not 0, and returns the pen's travel in 1/64 pixel.
*  Each glyph lands on the whole pixel nearest the exact pen position, so
*  the spacing errors stay below half a pixel and never add up. */
static long text_walk(gfx_surface *s, const gfx_font *f, int x, int baseline,
                      const char *t, int n, gfx_color colour, int alpha)
{
	const char *p = t;
	const gfx_glyph *g;
	long pen = 0;
	unsigned int code;

	while(*p && (n < 0 || p < t + n))
	{
		code = gfx_utf8_next(&p);
		g = glyph_for(f, code);
		if(g == 0)
			continue;
		if(s && g->w)
			draw_glyph(s, f, g, x + (int)((pen + 32) >> 6) + g->left,
			           baseline + g->top, colour, alpha);
		pen += g->advance;
	}

	return pen;
}

static int text_ok(const gfx_font *f, const char *t)
{
	return f != 0 && t != 0 && f->glyphs != 0 && f->latin1 != 0;
}

static int text_n_a(gfx_surface *s, const gfx_font *f, int x, int baseline,
                    const char *utf8, int n, gfx_color colour, int alpha)
{
	if(!text_ok(f, utf8))
		return 0;
	alpha = clamp_alpha(alpha);
	if(!aa_ok(s) || !AA_COORD_OK(x) || !AA_COORD_OK(baseline) || alpha == 0)
		return (int)((text_walk(0, f, 0, 0, utf8, n, 0, 0) + 32) >> 6);
	return (int)((text_walk(s, f, x, baseline, utf8, n, colour, alpha) + 32)
	             >> 6);
}

int gfx_font_text_n(gfx_surface *s, const gfx_font *f, int x, int baseline,
                    const char *utf8, int n, gfx_color colour)
{
	return text_n_a(s, f, x, baseline, utf8, n, colour, 255);
}

int gfx_font_text(gfx_surface *s, const gfx_font *f, int x, int baseline,
                  const char *utf8, gfx_color colour)
{
	return text_n_a(s, f, x, baseline, utf8, -1, colour, 255);
}

int gfx_font_text_a(gfx_surface *s, const gfx_font *f, int x, int baseline,
                    const char *utf8, gfx_color colour, int alpha)
{
	return text_n_a(s, f, x, baseline, utf8, -1, colour, alpha);
}

int gfx_font_width_n(const gfx_font *f, const char *utf8, int n)
{
	if(!text_ok(f, utf8))
		return 0;
	return (int)((text_walk(0, f, 0, 0, utf8, n, 0, 0) + 32) >> 6);
}

int gfx_font_width(const gfx_font *f, const char *utf8)
{
	return gfx_font_width_n(f, utf8, -1);
}

int gfx_font_fit(const gfx_font *f, const char *utf8, int n, int max_w)
{
	const char *p;
	const char *before;
	const gfx_glyph *g;
	long pen = 0;
	long limit;

	if(!text_ok(f, utf8) || max_w <= 0)
		return 0;

	limit = (long)max_w * 64;
	p = utf8;
	while(*p && (n < 0 || p < utf8 + n))
	{
		before = p;
		g = glyph_for(f, gfx_utf8_next(&p));
		if(g == 0)
			continue;
		if(pen + g->advance > limit)
			return (int)(before - utf8);
		pen += g->advance;
	}

	return (int)(p - utf8);
}

int gfx_font_text_fit(gfx_surface *s, const gfx_font *f, int x, int baseline,
                      const char *utf8, int max_w, gfx_color colour)
{
	/* U+2026, and three full stops for a face that does not have it. */
	static const char ellipsis[] = "\xE2\x80\xA6";
	const char *ell;
	int ell_w;
	int n;
	int w;

	if(!text_ok(f, utf8))
		return 0;

	if(gfx_font_width(f, utf8) <= max_w)
		return gfx_font_text(s, f, x, baseline, utf8, colour);

	ell = (glyph_for(f, 0x2026) != glyph_for(f, 0xFFFF)) ? ellipsis : "...";
	ell_w = gfx_font_width(f, ell);

	/* A trailing space before the ellipsis reads as a gap in the name. */
	n = gfx_font_fit(f, utf8, -1, max_w - ell_w);
	while(n > 0 && utf8[n - 1] == ' ')
		n--;

	w = gfx_font_text_n(s, f, x, baseline, utf8, n, colour);
	return w + gfx_font_text(s, f, x + w, baseline, ell, colour);
}
