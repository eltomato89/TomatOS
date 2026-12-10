/* TomatOS - libtk, the helpers
*  Desc: The clock everything counts in, rectangles, text placed by its
*        centre or its right edge, word wrapping, pictures from
*        /SHARE/IMAGES, and the tomato drawn by hand.
*
*  Lifted out of the desktop (user/gui/gui.c) when its apps became programs
*  of their own: every one of them paints with these, and two copies of a
*  word-wrapping loop are two places for it to be wrong.
*/
#include <stdio.h>
#include <string.h>
#include <tomatos/tk.h>

/* The kernel's monotonic clock counts milliseconds since boot and never
*  steps. Truncated to 32 bits first, so that the wrap tk.h promises is the
*  same wrap on every call. */
int now_ms(void)
{
	struct timespec ts;

	if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (int)((uint32_t)ts.tv_sec * 1000u +
	             (uint32_t)ts.tv_nsec / 1000000u);
}

int clampi(int v, int lo, int hi)
{
	if(v < lo)
		return lo;
	if(v > hi)
		return hi;
	return v;
}

int rect_has(const gfx_rect *r, int x, int y)
{
	return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

int clip_hits(const gfx_surface *c, int x, int y, int w, int h)
{
	return x < c->clip.x + c->clip.w && x + w > c->clip.x &&
	       y < c->clip.y + c->clip.h && y + h > c->clip.y &&
	       w > 0 && h > 0;
}

void text_centre(gfx_surface *c, const gfx_font *f, int cx, int baseline,
                 const char *t, gfx_color col)
{
	gfx_font_text(c, f, cx - gfx_font_width(f, t) / 2, baseline, t, col);
}

void text_right(gfx_surface *c, const gfx_font *f, int right, int baseline,
                const char *t, gfx_color col)
{
	gfx_font_text(c, f, right - gfx_font_width(f, t), baseline, t, col);
}

/* As many whole words per line as fit in w, breaking inside a word only
*  when the word alone is wider than the line. Lines outside the clip
*  window are measured but not drawn. */
int text_wrap(gfx_surface *c, const gfx_font *f, int x, int y, int w,
              const char *t, gfx_color col, int line_h)
{
	const char *p = t;
	int n;
	int k;
	int top = y;

	while(*p)
	{
		while(*p == ' ')
			p++;
		if(*p == '\0')
			break;

		n = gfx_font_fit(f, p, -1, w);
		if(n == 0)
		{
			/* Not even one character fits: take one anyway, or the
			*  loop would never move. */
			const char *q = p;
			gfx_utf8_next(&q);
			n = (int)(q - p);
		}
		else if(p[n] != '\0' && p[n] != ' ')
		{
			for(k = n; k > 0 && p[k] != ' '; k--)
				;
			if(k > 0)
				n = k;
		}

		if(c && clip_hits(c, x, y, w, line_h))
			gfx_font_text_n(c, f, x, y + f->ascent, p, n, col);

		p += n;
		y += line_h;
	}

	return y - top;
}

gfx_image *tk_image(const char *name)
{
	char path[64];
	gfx_image *img;

	snprintf(path, sizeof path, "/SHARE/IMAGES/%s", name);
	img = gfx_image_load(path);
	if(img == 0)
		printf("tk: no picture %s, drawing one instead\n", path);
	return img;
}

/* A red disc with a highlight and a green calyx on top: enough to be
*  recognised as the logo at 32 and at 96 pixels. In proportions of the
*  size, so both come out of one drawing. */
void tk_draw_tomato(gfx_surface *c, int x, int y, int size)
{
	int body = size * 7 / 8;
	int bx = x + (size - body) / 2;
	int by = y + size - body;
	int leaf_w = size * 5 / 12;
	int leaf_h = size / 7 + 1;
	int stem_w = size / 14 + 1;

	gfx_fill_rrect(c, bx, by, body, body, body / 2, 0xE5392B, 255);
	gfx_fill_rrect(c, bx + body / 5, by + body / 6, body / 4, body / 6,
	               body / 12 + 1, COL_WHITE, 90);
	gfx_fill_rrect(c, x + (size - leaf_w) / 2, by - leaf_h / 3, leaf_w,
	               leaf_h, leaf_h / 2, 0x2E9E44, 255);
	gfx_fill_rrect(c, x + (size - stem_w) / 2, y, stem_w, by - y + 2,
	               stem_w / 2, 0x2E7D32, 255);
}
