/* TomatOS - gui: the desktop itself
*  Desc: The wallpaper, scaled once into a cache that every repaint copies
*        from; the volume icon on it; and the two things the menu bar shows
*        on its right that are not menus -- the clock and the network.
*
*  ------------------------------------------------------------------------
*  The wallpaper cache
*  ------------------------------------------------------------------------
*  The picture comes out of tools/gen-assets.py at 240x135 and is shown at
*  the size of the screen, which at 1920x1080 is eight times larger in each
*  direction. Scaling it on every repaint would put a bilinear filter -- four
*  source pixels, three channels, a dozen multiplications -- under every
*  pixel of every damage rectangle, which is the one thing the damage design
*  exists to keep cheap. So it is scaled ONCE, into a second screen-sized
*  surface, and a repaint copies rows out of that: gfx_copy(), a dword loop.
*
*  That costs 8.3 MB of .bss at the ceiling, the same as the back buffer,
*  and the guest has the memory (see QEMU_MEM in the Makefile). It also buys
*  the menu bar for free: the bar is translucent, only wallpaper is ever
*  behind it -- windows stop at its lower edge -- so its tint is blended into
*  the cache once and the bar never has a background to paint.
*
*  The scale is "cover": the picture fills the screen and the excess is
*  cropped, never letterboxed, so a 4:3 or a 16:10 mode gets the middle of
*  it. The filter is bilinear in 8.8 fixed point, and the result is
*  DITHERED with a 4x4 ordered pattern before it is cut to eight bits: an
*  upscaled gradient has fewer distinct values than pixels, and without
*  dithering a smooth sky turns into visible bands of identical colour.
*/
#include "ui.h"

#define MENUBAR_TINT      0xFFFFFF
#define MENUBAR_TINT_A    150

#define VOL_W             96       /* the volume icon's cell               */
#define VOL_ICON          64

static unsigned int wall_px[GFX_MAX_WIDTH * GFX_MAX_HEIGHT];
static gfx_surface  wall;

/* The column mapping and two horizontally filtered source rows, in 1/256
*  of a channel step: 255 * 256 fits in sixteen bits. Static, all of it;
*  the stack is 4 KiB. */
static unsigned short map_x0[GFX_MAX_WIDTH];
static unsigned char  map_wx[GFX_MAX_WIDTH];
static unsigned short hrow[2][GFX_MAX_WIDTH * 3];
static int            hrow_src[2] = { -1, -1 };

/* Bayer's 4x4 ordered dither matrix. */
static const unsigned char bayer4[16] =
{
	 0,  8,  2, 10,
	12,  4, 14,  6,
	 3, 11,  1,  9,
	15,  7, 13,  5
};

static void filter_row(int sy, int w)
{
	const unsigned char *src = wallpaper_rgb + sy * WALLPAPER_W * 3;
	unsigned short *out = hrow[sy & 1];
	const unsigned char *p;
	unsigned int a;
	unsigned int b;
	int x;

	for(x = 0; x < w; x++)
	{
		p = src + map_x0[x] * 3;
		b = map_wx[x];
		a = 256 - b;
		out[x * 3 + 0] = (unsigned short)(p[0] * a + p[3] * b);
		out[x * 3 + 1] = (unsigned short)(p[1] * a + p[4] * b);
		out[x * 3 + 2] = (unsigned short)(p[2] * a + p[5] * b);
	}
	hrow_src[sy & 1] = sy;
}

/* Where destination pixel i lands in the source, in 16.16, sampled at its
*  centre: offset + (i + 1/2) * step - 1/2. Clamped so that the pair of
*  source pixels it reads is always inside the picture. */
static void map_pixel(int i, int off, int step, int limit, int *s0, int *w)
{
	int f = off + i * step + step / 2 - 32768;

	if(f < 0)
		f = 0;
	*s0 = f >> 16;
	*w = (f >> 8) & 255;
	if(*s0 >= limit - 1)
	{
		*s0 = limit - 2;
		*w = 255;
	}
}

static void build_wallpaper(int w, int h)
{
	unsigned int *row;
	const unsigned short *ra;
	const unsigned short *rb;
	unsigned int v[3];
	unsigned int ia;
	unsigned int dith;
	int step;
	int ox;
	int oy;
	int x;
	int y;
	int sy;
	int wy;
	int sx;
	int wx;
	int k;

	/* Cover: fit the side that needs the larger scale, crop the other. */
	if((long)w * WALLPAPER_H >= (long)h * WALLPAPER_W)
	{
		step = (WALLPAPER_W << 16) / w;
		ox = 0;
		oy = ((WALLPAPER_H << 16) - step * h) / 2;
	}
	else
	{
		step = (WALLPAPER_H << 16) / h;
		oy = 0;
		ox = ((WALLPAPER_W << 16) - step * w) / 2;
	}

	for(x = 0; x < w; x++)
	{
		map_pixel(x, ox, step, WALLPAPER_W, &sx, &wx);
		map_x0[x] = (unsigned short)sx;
		map_wx[x] = (unsigned char)wx;
	}

	for(y = 0; y < h; y++)
	{
		map_pixel(y, oy, step, WALLPAPER_H, &sy, &wy);
		if(hrow_src[sy & 1] != sy)
			filter_row(sy, w);
		if(hrow_src[(sy + 1) & 1] != sy + 1)
			filter_row(sy + 1, w);

		ra = hrow[sy & 1];
		rb = hrow[(sy + 1) & 1];
		ia = 256 - (unsigned int)wy;
		row = (unsigned int *)gfx_row(&wall, y);

		for(x = 0; x < w; x++)
		{
			dith = bayer4[((y & 3) << 2) | (x & 3)] * 4096u + 2048u;
			for(k = 0; k < 3; k++)
			{
				v[k] = (ra[x * 3 + k] * ia + rb[x * 3 + k] * (unsigned int)wy +
				        dith) >> 16;
				if(v[k] > 255)
					v[k] = 255;
			}
			row[x] = (v[0] << 16) | (v[1] << 8) | v[2];
		}
	}

	/* The menu bar's tint, once and for all. */
	gfx_fill_rect_a(&wall, 0, 0, w, MENUBAR_H, MENUBAR_TINT, MENUBAR_TINT_A);
}


/* ------------------------------------------------------------------ */
/* The volume on the desktop                                           */
/* ------------------------------------------------------------------ */

static int  vol_shown;
static int  vol_selected;
static char vol_label[16];

static void vol_rect(gfx_rect *r)
{
	r->x = scr_w - VOL_W - 14;
	r->y = MENUBAR_H + 14;
	r->w = VOL_W;
	r->h = VOL_ICON + 30;
}

void desk_volume_label(char *buf, int size)
{
	strlcpy(buf, vol_label, size);
}

static void find_volume(void)
{
	sys_fsinfo fs;
	int n;

	memset(&fs, 0, sizeof fs);
	vol_shown = 0;
	if(sys_statfs(&fs) < 0 || fs.type[0] == '\0')
		return;

	strlcpy(vol_label, fs.label, sizeof vol_label);
	n = strlen(vol_label);
	while(n > 0 && vol_label[n - 1] == ' ')
		vol_label[--n] = '\0';
	if(n == 0)
		strlcpy(vol_label, "TomatOS", sizeof vol_label);
	vol_shown = 1;
}

static void paint_volume(gfx_surface *c)
{
	gfx_rect r;
	int lw;
	int lx;
	int base;

	if(!vol_shown)
		return;
	vol_rect(&r);
	if(!clip_hits(c, r.x, r.y - 4, r.w, r.h + 8))
		return;

	lw = gfx_font_width(&font_ui_bold, vol_label);
	if(lw > r.w)
		lw = r.w;
	lx = r.x + (r.w - lw) / 2;
	base = r.y + VOL_ICON + 18;

	if(vol_selected)
	{
		gfx_fill_rrect(c, r.x + (r.w - VOL_ICON) / 2 - 4, r.y - 4,
		               VOL_ICON + 8, VOL_ICON + 8, 6, COL_BLACK, 50);
		gfx_fill_rrect(c, lx - 5, base - 13, lw + 10, 18, 4, COL_ACCENT, 255);
	}

	gfx_draw_image(c, r.x + (r.w - VOL_ICON) / 2, r.y, &img_disk64, 255, 0);

	/* White on whatever the wallpaper is, with a soft dark copy beneath
	*  it, the way desktop labels have always stayed readable. */
	if(!vol_selected)
		gfx_font_text_a(c, &font_ui_bold, lx, base + 1, vol_label,
		                COL_BLACK, 110);
	gfx_font_text_fit(c, &font_ui_bold, lx, base, vol_label, r.w, COL_WHITE);
}

int desk_press(int x, int y, int clicks)
{
	gfx_rect r;
	int hit = 0;

	if(vol_shown)
	{
		vol_rect(&r);
		hit = rect_has(&r, x, y);
	}

	if(hit != vol_selected)
	{
		vol_selected = hit;
		vol_rect(&r);
		damage(r.x - 8, r.y - 8, r.w + 16, r.h + 16);
	}
	if(hit && clicks == 2)
		files_show("/");

	wm_focus_desktop();
	return 1;
}


/* ------------------------------------------------------------------ */
/* Clock and network                                                   */
/* ------------------------------------------------------------------ */

#define TIME_EVERY_MS   500
#define NET_EVERY_MS   2000

static sys_datetime now_time;
static char         clock_text[48];
static int          time_read_at;
static sys_sysinfo  info;
static int          info_read_at;
static int          net_state = -1;

const char *desk_clock_text(void)
{
	return clock_text;
}

const sys_datetime *desk_time(void)
{
	return &now_time;
}

const sys_sysinfo *desk_sysinfo(void)
{
	return &info;
}

int desk_net_state(void)
{
	return net_state;
}

void fmt_ip(char *buf, int size, unsigned long ip)
{
	snprintf(buf, size, "%lu.%lu.%lu.%lu", (ip >> 24) & 255,
	         (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}

/* Read twice a second, not once: at one read a second, each landing a
*  little later than the last, a second would now and then be skipped on
*  the Clock's face. Twice a second can be late by half a second but never
*  skips one. */
static void read_time(void)
{
	char text[48];

	memset(&now_time, 0, sizeof now_time);
	sys_time(&now_time);

	if(now_time.flags & SYS_TIME_PLAUSIBLE)
		fmt_clock(text, sizeof text, &now_time);
	else
		strlcpy(text, "--:--", sizeof text);

	if(strcmp(text, clock_text) != 0)
	{
		strlcpy(clock_text, text, sizeof clock_text);
		menu_layout();
		damage(0, 0, scr_w, MENUBAR_H);
	}
}

static void read_info(void)
{
	int state;

	memset(&info, 0, sizeof info);
	sys_info(&info);

	if(!(info.net_flags & SYS_NET_CARD))
		state = NET_NO_CARD;
	else if(!(info.net_flags & SYS_NET_ADDRESS))
		state = NET_NO_ADDRESS;
	else
		state = NET_UP;

	if(state != net_state)
	{
		net_state = state;
		damage(0, 0, scr_w, MENUBAR_H);
	}
}

void desk_tick(int now_ms)
{
	if(now_ms - time_read_at >= TIME_EVERY_MS)
	{
		time_read_at = now_ms;
		read_time();
	}
	if(now_ms - info_read_at >= NET_EVERY_MS)
	{
		info_read_at = now_ms;
		read_info();
	}
}


/* ------------------------------------------------------------------ */
/* Setup and painting                                                  */
/* ------------------------------------------------------------------ */

void desk_init(gfx_surface *c)
{
	int now = sys_uptime();

	gfx_surface_init(&wall, wall_px, c->w, c->h, (unsigned long)c->w * 4,
	                 32, 16, 8, 8, 8, 0, 8);
	build_wallpaper(c->w, c->h);

	find_volume();
	read_time();
	read_info();
	time_read_at = now;
	info_read_at = now;
}

void desk_paint(gfx_surface *c)
{
	gfx_copy(c, &wall, c->clip.x, c->clip.y, c->clip.w, c->clip.h);
	paint_volume(c);
}
