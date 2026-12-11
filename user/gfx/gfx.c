/* TomatOS - gfx: the framebuffer demo
*  Desc: Takes the screen with fb_map(), draws a picture with libgfx, and
*        gives the screen back at the first key.
*
*  The kernel shell's "gfx" drew the same kind of picture from inside the
*  kernel, through two drawing layers of its own: one for VGA mode 13h on a
*  machine that booted in text mode, one for the framebuffer the boot loader
*  set up. Both are gone. A program draws into the framebuffer the way the
*  desktop does -- the kernel maps it into the program's space and nobody
*  else draws while it is mapped -- and there is no mode 13h any more: a
*  text-mode boot has no screen to draw on, and says so.
*
*  The screen has one holder at a time. While the desktop runs it is the
*  desktop's, and fb_map() answers EBUSY: typed into the Terminal, gfx
*  says so and leaves the desktop alone. The smoke test types exactly that
*  and waits for the words "the desktop has the screen".
*/
#include <stdio.h>
#include <string.h>
#include <tomatos/gfxlib.h>
#include <tomatos/sys.h>

static gfx_surface scr;

/* Sizes as a share of the screen, so the picture keeps its shape from
*  800x600 to 1920x1080. */
static int sx(int per_mille) { return scr.w * per_mille / 1000; }
static int sy(int per_mille) { return scr.h * per_mille / 1000; }

/* A filled disc, one row at a time: gfx_fill_rrect() caps its corner
*  radius well below what a tomato this size needs. */
static int isqrt(int v)
{
	int r = 0;

	while ((r + 1) * (r + 1) <= v) r++;
	return r;
}

static void disc(int cx, int cy, int r, gfx_color colour)
{
	int dy;
	int half;

	for (dy = -r; dy <= r; dy++)
	{
		half = isqrt(r * r - dy * dy);
		gfx_hline(&scr, cx - half, cy + dy, 2 * half + 1, colour);
	}
}

static void picture(void)
{
	int unit;
	int band;
	int r;
	int cx;
	int cy;
	int i;
	const char *title = "TomatOS";
	const char *foot = "Press any key";

	unit = scr.h / 200;
	if (unit < 1) unit = 1;

	/* A sky, darker at the top. */
	band = scr.h / 64 + 1;
	for (i = 0; i < scr.h; i += band)
	{
		int t = i * 255 / scr.h;
		gfx_fill_rect(&scr, 0, i, scr.w, band,
		              gfx_rgb(&scr, (unsigned char)(20 + t / 4),
		                      (unsigned char)(40 + t / 3),
		                      (unsigned char)(90 + t / 2)));
	}

	/* The tomato, with a highlight, and a leaf on top. */
	r = sy(220);
	cx = scr.w / 2;
	cy = sy(470);
	disc(cx, cy, r, gfx_rgb(&scr, 200, 30, 25));
	disc(cx - r / 3, cy - r / 3, r / 5, gfx_rgb(&scr, 235, 110, 95));
	gfx_fill_rrect(&scr, cx - r / 3, cy - r - r / 8, r * 2 / 3, r / 4, r / 8,
	               gfx_rgb(&scr, 40, 150, 50), 255);
	gfx_fill_rect(&scr, cx - unit * 2, cy - r - r / 4, unit * 4, r / 6,
	              gfx_rgb(&scr, 30, 100, 30));

	/* A band of colours along the bottom: every hue the screen can show. */
	for (i = 0; i < sx(800); i++)
	{
		int h = i * 6 * 255 / sx(800);
		int seg = h / 255;
		int f = h % 255;
		unsigned char cr, cg, cb;

		switch (seg)
		{
		case 0:  cr = 255;     cg = f;       cb = 0;       break;
		case 1:  cr = 255 - f; cg = 255;     cb = 0;       break;
		case 2:  cr = 0;       cg = 255;     cb = f;       break;
		case 3:  cr = 0;       cg = 255 - f; cb = 255;     break;
		case 4:  cr = f;       cg = 0;       cb = 255;     break;
		default: cr = 255;     cg = 0;       cb = 255 - f; break;
		}
		gfx_vline(&scr, sx(100) + i, sy(800), sy(40), gfx_rgb(&scr, cr, cg, cb));
	}

	gfx_text(&scr, (scr.w - gfx_text_width(title, unit * 4)) / 2, sy(60),
	         title, unit * 4, gfx_rgb(&scr, 255, 220, 120));
	gfx_text(&scr, (scr.w - gfx_text_width(foot, unit * 2)) / 2, sy(900),
	         foot, unit * 2, gfx_rgb(&scr, 240, 240, 240));
}

int main(int argc, char **argv)
{
	tos_input_event ev;
	tos_fbinfo fb;
	int rc;

	(void)argv;
	if (argc > 1)
	{
		iprintf("Syntax: gfx\n");
		iprintf("          draw the framebuffer demo; any key ends it\n");
		return 2;
	}

	memset(&fb, 0, sizeof(fb));
	rc = tos_fb_map(&fb);
	if (rc == -TOS_EBUSY)
	{
		iprintf("gfx: the desktop has the screen. Ctrl+Shift+Backspace, or\n");
		iprintf("     \"Return to Console\" in its tomato menu, gives it back;\n");
		iprintf("     run it there.\n");
		return 1;
	}
	if (rc < 0)
	{
		iprintf("gfx: there is no framebuffer to draw on (%d) -- the machine\n", rc);
		iprintf("     booted in text mode.\n");
		return 1;
	}

	if (!gfx_surface_init(&scr, (void *)fb.addr, (int)fb.width,
	                      (int)fb.height, fb.pitch, fb.bpp, fb.red_pos,
	                      fb.red_size, fb.green_pos, fb.green_size,
	                      fb.blue_pos, fb.blue_size))
	{
		tos_fb_unmap();
		iprintf("gfx: a framebuffer of %lu bpp is not one libgfx can draw on.\n",
		        (unsigned long)fb.bpp);
		return 1;
	}

	picture();

	/* Said once the picture is up: on the serial port, which mirrors the
	*  console, it is how the smoke test knows when to take its picture. */
	iprintf("gfx: %lux%lu, %lu bpp -- any key gives the screen back.\n",
	        (unsigned long)fb.width, (unsigned long)fb.height,
	        (unsigned long)fb.bpp);

	/* Until a key; the mouse may move as it likes. */
	for (;;)
	{
		rc = tos_input(&ev, 1000);
		if (rc < 0) break;
		if (rc == 1 && ev.type == TOS_INPUT_KEY) break;
	}

	tos_fb_unmap();
	iprintf("gfx: the screen is the console's again.\n");
	return 0;
}
