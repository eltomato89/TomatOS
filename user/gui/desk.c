/* TomatOS - gui: the desktop itself
*  Desc: The wallpaper, scaled once into a cache that every repaint copies
*        from; the volume icon on it; and the two things the menu bar shows
*        on its right that are not menus -- the clock and the network.
*
*  ------------------------------------------------------------------------
*  The wallpaper and the volume icon are files
*  ------------------------------------------------------------------------
*  Since v0.9 both are pictures in /SHARE/IMAGES (WALLPAPR.BMP, DISK64.BMP),
*  read once at start by gfx_image_load(), so a new wallpaper is a copied
*  file. Neither may cost the desktop its start: without the wallpaper the
*  cache below is a gradient in its colours, and without the icon the
*  volume is drawn as a shape of rounded rectangles. Either way the file's
*  one line says why. desk_init() also asks for all eight faces up front
*  and prints what came from files ("gui: 8 fonts, 7 pictures": the
*  wallpaper, the volume and the dock icons apps.c has loaded by then), so
*  one look at the log tells a complete install from a broken one.
*
*  ------------------------------------------------------------------------
*  The wallpaper cache
*  ------------------------------------------------------------------------
*  The picture tools/gen-assets.py makes is 240x135 and is shown at the size
*  of the screen, which at 1920x1080 is eight times larger in each
*  direction -- any other size is scaled the same way. Scaling it on every repaint would put a bilinear filter -- four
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

#define WALLPAPER_FILE    "/SHARE/IMAGES/WALLPAPR.BMP"
#define DISK_FILE         "/SHARE/IMAGES/DISK64.BMP"

/* The gradient without a wallpaper: the sky of the one that ships. */
#define WALL_TOP          0x253A8E
#define WALL_BOTTOM       0x8A63D6

static unsigned int wall_px[GFX_MAX_WIDTH * GFX_MAX_HEIGHT];
static gfx_surface  wall;

/* The picture while the cache is built from it, and the volume's icon for
*  as long as the desktop runs. 0 means the fallback. */
static gfx_image   *wall_src;
static gfx_image   *disk_icon;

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

/* The source pixels are gfx_image's 0xAARRGGBB; a wallpaper is opaque, so
*  premultiplying changed nothing and the channels are the colours. */
static void filter_row(int sy, int w)
{
	const unsigned int *src = wall_src->px + sy * wall_src->w;
	unsigned short *out = hrow[sy & 1];
	unsigned int p0;
	unsigned int p1;
	unsigned int a;
	unsigned int b;
	int x;

	for(x = 0; x < w; x++)
	{
		p0 = src[map_x0[x]];
		p1 = src[map_x0[x] + 1];
		b = map_wx[x];
		a = 256 - b;
		out[x * 3 + 0] = (unsigned short)(((p0 >> 16) & 255) * a +
		                                  ((p1 >> 16) & 255) * b);
		out[x * 3 + 1] = (unsigned short)(((p0 >> 8) & 255) * a +
		                                  ((p1 >> 8) & 255) * b);
		out[x * 3 + 2] = (unsigned short)((p0 & 255) * a + (p1 & 255) * b);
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
	int sw = wall_src->w;
	int sh = wall_src->h;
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
	if((long)w * sh >= (long)h * sw)
	{
		step = (sw << 16) / w;
		ox = 0;
		oy = ((sh << 16) - step * h) / 2;
	}
	else
	{
		step = (sh << 16) / h;
		oy = 0;
		ox = ((sw << 16) - step * w) / 2;
	}

	for(x = 0; x < w; x++)
	{
		map_pixel(x, ox, step, sw, &sx, &wx);
		map_x0[x] = (unsigned short)sx;
		map_wx[x] = (unsigned char)wx;
	}

	for(y = 0; y < h; y++)
	{
		map_pixel(y, oy, step, sh, &sy, &wy);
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
}

/* Without a wallpaper: the sky's two colours top to bottom, dithered like
*  the picture so that the gradient does not band either. */
static void build_gradient(int w, int h)
{
	unsigned int *row;
	unsigned int v[3];
	unsigned int t;
	unsigned int dith;
	int x;
	int y;
	int k;

	for(y = 0; y < h; y++)
	{
		row = (unsigned int *)gfx_row(&wall, y);
		t = (unsigned int)((y * 65535L) / (h > 1 ? h - 1 : 1));
		for(x = 0; x < w; x++)
		{
			dith = bayer4[((y & 3) << 2) | (x & 3)] * 4096u + 2048u;
			for(k = 0; k < 3; k++)
			{
				v[k] = ((WALL_TOP >> (16 - 8 * k)) & 255) * (65536u - t) +
				       ((WALL_BOTTOM >> (16 - 8 * k)) & 255) * t;
				v[k] = (v[k] + dith) >> 16;
				if(v[k] > 255)
					v[k] = 255;
			}
			row[x] = (v[0] << 16) | (v[1] << 8) | v[2];
		}
	}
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

/* The label comes from the kernel's own description of the volume:
*  statvfs() has sizes but no name and no type, and the icon needs both --
*  an empty type means nothing is mounted. */
static void find_volume(void)
{
	tos_fsinfo fs;
	int n;

	memset(&fs, 0, sizeof fs);
	vol_shown = 0;
	if(tos_fsinfo_get(&fs) < 0 || fs.type[0] == '\0')
		return;

	strlcpy(vol_label, fs.label, sizeof vol_label);
	n = strlen(vol_label);
	while(n > 0 && vol_label[n - 1] == ' ')
		vol_label[--n] = '\0';
	if(n == 0)
		strlcpy(vol_label, "TomatOS", sizeof vol_label);
	vol_shown = 1;
}

/* The volume without DISK64.BMP: the same slab of metal with its status
*  light, in rounded rectangles on the icon's 64 pixel grid. */
static void draw_disk(gfx_surface *c, int x, int y)
{
	gfx_shadow(c, x + 6, y + 20, 52, 28, 6, 3, 2, 90);
	gfx_fill_rrect(c, x + 6, y + 20, 52, 28, 6, 0xDCDCE0, 255);
	gfx_fill_rrect(c, x + 6, y + 20, 52, 14, 6, 0xF0F0F2, 255);
	gfx_fill_rect(c, x + 6, y + 30, 52, 4, 0xF0F0F2);
	gfx_stroke_rrect(c, x + 6, y + 20, 52, 28, 6, 0x8E8E93, 160);
	gfx_fill_rect_a(c, x + 8, y + 38, 48, 1, 0xA0A0A6, 255);
	gfx_fill_rrect(c, x + 49, y + 41, 4, 4, 2, 0x34C759, 255);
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

	lw = gfx_font_width(gfx_font_get(GFX_FONT_UI_BOLD), vol_label);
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

	if(disk_icon)
		gfx_draw_image(c, r.x + (r.w - VOL_ICON) / 2, r.y, disk_icon, 255, 0);
	else
		draw_disk(c, r.x + (r.w - VOL_ICON) / 2, r.y);

	/* White on whatever the wallpaper is, with a soft dark copy beneath
	*  it, the way desktop labels have always stayed readable. */
	if(!vol_selected)
		gfx_font_text_a(c, gfx_font_get(GFX_FONT_UI_BOLD), lx, base + 1, vol_label,
		                COL_BLACK, 110);
	gfx_font_text_fit(c, gfx_font_get(GFX_FONT_UI_BOLD), lx, base, vol_label, r.w, COL_WHITE);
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
	/* Through the action rather than straight to the Files window: the
	   desktop does not know which program shows a volume, the action does
	   -- and since v0.9 that is a program of its own. */
	if(hit && clicks == 2)
		gui_action(ACT_OPEN_DISK, 0);

	wm_focus_desktop();
	return 1;
}


/* ------------------------------------------------------------------ */
/* Clock and network                                                   */
/* ------------------------------------------------------------------ */

#define TIME_EVERY_MS   500
#define NET_EVERY_MS   2000

/* 2000-01-01 00:00 UTC. The RTC keeps two digits of the year and the
*  kernel puts 2000 in front of them, so a clock that holds a date never
*  reads earlier than this; one that holds none leaves CLOCK_REALTIME at
*  1970 plus the uptime (clock_realtime_ms() in src/kernel/timer.c), which
*  always does. The legacy time call said the same with a flag. */
#define TIME_EARLIEST  946684800

static struct tm    now_time;
static int          now_known;
static char         clock_text[48];
static int          time_read_at;
static tos_sysinfo  info;
static int          info_read_at;
static int          net_state = -1;

const char *desk_clock_text(void)
{
	return clock_text;
}

const struct tm *desk_time(void)
{
	return &now_time;
}

int desk_time_known(void)
{
	return now_known;
}

const tos_sysinfo *desk_sysinfo(void)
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
*  skips one.
*
*  The kernel's clock is UTC, seconds since 1970, and localtime_r() makes
*  the local time out of it with the rule in TZ. Every program's
*  environment carries that rule (config_default_env() in
*  src/kernel/config.c, from "timezone" in /ETC/SYSTEM.CFG, and crt0 for
*  an empty environment), and it is the rule the kernel's own local time
*  follows (src/kernel/tz.c), so the menu bar and the
*  console's status line agree. Without TZ the C library would take the
*  time for UTC and the menu bar would be an hour or two behind. tm_isdst
*  says which half of the year it is. */
static void read_time(void)
{
	char text[48];
	time_t t;

	t = time(0);
	now_known = (t >= TIME_EARLIEST);
	if(localtime_r(&t, &now_time) == 0)
	{
		memset(&now_time, 0, sizeof now_time);
		now_known = 0;
	}

	if(now_known)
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
	tos_sysinfo_get(&info, sizeof info);

	if(!(info.net_flags & TOS_NET_CARD))
		state = NET_NO_CARD;
	else if(!(info.net_flags & TOS_NET_ADDRESS))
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
	int now = now_ms();
	int fonts;
	int pictures;
	int i;

	/* All eight faces now rather than when first drawn: the desktop draws
	*  with most of them anyway, and the count below is only worth printing
	*  if it is the whole set. */
	for(i = 0; i < GFX_FONT_COUNT; i++)
		gfx_font_get(i);

	gfx_surface_init(&wall, wall_px, c->w, c->h, (unsigned long)c->w * 4,
	                 32, 16, 8, 8, 8, 0, 8);
	wall_src = gfx_image_load(WALLPAPER_FILE);
	if(wall_src && (wall_src->w < 2 || wall_src->h < 2))
	{
		gfx_image_free(wall_src);       /* nothing to filter between */
		wall_src = 0;
	}
	if(wall_src)
		build_wallpaper(c->w, c->h);
	else
		build_gradient(c->w, c->h);
	gfx_image_free(wall_src);           /* the cache is all that is needed */
	wall_src = 0;

	/* The menu bar's tint, once and for all. */
	gfx_fill_rect_a(&wall, 0, 0, c->w, MENUBAR_H, MENUBAR_TINT,
	                MENUBAR_TINT_A);

	disk_icon = gfx_image_load(DISK_FILE);
	/* The volume's damage rectangle is cut for a 64 px picture; another
	*  size would draw outside it and leave smears, so it is the drawn
	*  shape then, as for no file at all. */
	if(disk_icon != 0 &&
	   (disk_icon->w != VOL_ICON || disk_icon->h != VOL_ICON))
	{
		printf("gui: %s is %dx%d, not %dx%d -- drawing the volume\n",
		       DISK_FILE, disk_icon->w, disk_icon->h, VOL_ICON, VOL_ICON);
		gfx_image_free(disk_icon);
		disk_icon = 0;
	}

	gfx_load_stats(&fonts, &pictures);
	printf("gui: %d fonts, %d pictures\n", fonts, pictures);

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
