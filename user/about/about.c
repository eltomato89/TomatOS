/* TomatOS - about, About TomatOS
*  Desc: The logo, the version, and what this machine is: processor,
*        memory, screen, startup disk, network. Everything is asked for once,
*        when the program starts; the network again every two seconds, the
*        one thing here that changes while the window is open.
*
*  A program of its own since v0.9 (it was user/gui/app_about.c), with a
*  window from the kernel run by libtk's loop (tomatos/tk.h). The desktop
*  knew the screen because it held it; a program asks the kernel
*  (kinfo(TOS_KI_FB)), and shows a dash while the kernel cannot say. The
*  logo is /SHARE/IMAGES/TOMATO96.BMP, or a tomato drawn by hand without it.
*/
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>
#include <tomatos/tk.h>
#include "strings_ABOUT.h"

#define ABOUT_W   340
#define ABOUT_H   326
#define LABEL_R   128      /* right edge of the labels, from the body's left */
#define VALUE_X   138
#define ROW       19
#define LOGO      96
#define NET_MS  2000

static tos_strtab  about_str = TOS_STRTAB_INIT(ABOUT);
static tos_sysinfo si;
static gfx_image  *logo;

static char cpu[52];
static char mem[24];
static char screen[48];
static char disk[20];
static char version[64];
static char net[48];

#define T(id) tos_str(&about_str, STR_ABOUT_##id)

/* CPUID is an ordinary instruction in ring 3. The brand string (leaves
*  0x80000002..4) is what a person recognises; a CPU too old to have one
*  gets the vendor ID instead. */
static void cpuid(unsigned int leaf, unsigned int *r)
{
	__asm__ __volatile__("cpuid"
	                     : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3])
	                     : "a"(leaf), "c"(0));
}

static void cpu_brand(char *buf, int size)
{
	unsigned int r[4];
	char s[49];
	char *p;
	int i;

	cpuid(0x80000000u, r);
	if(r[0] >= 0x80000004u)
	{
		for(i = 0; i < 3; i++)
		{
			cpuid(0x80000002u + i, r);
			memcpy(s + 16 * i, r, 16);
		}
		s[48] = '\0';
	}
	else
	{
		cpuid(0, r);
		memcpy(s, &r[1], 4);
		memcpy(s + 4, &r[3], 4);
		memcpy(s + 8, &r[2], 4);
		s[12] = '\0';
	}

	/* Brand strings are padded with leading spaces on some parts. */
	for(p = s; *p == ' '; p++)
		;
	strlcpy(buf, p, size);
}

static void fmt_ip(char *buf, int size, unsigned long ip)
{
	snprintf(buf, size, "%lu.%lu.%lu.%lu", (ip >> 24) & 255,
	         (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}

/* The volume's label, as the desktop's icon shows it: statvfs() has sizes
*  but no name, so it comes from the kernel's description of the volume. */
static void volume_label(char *buf, int size)
{
	tos_fsinfo fs;
	int n;

	memset(&fs, 0, sizeof fs);
	buf[0] = '\0';
	if(tos_fsinfo_get(&fs) < 0 || fs.type[0] == '\0')
		return;
	strlcpy(buf, fs.label, size);
	n = strlen(buf);
	while(n > 0 && buf[n - 1] == ' ')
		buf[--n] = '\0';
	if(n == 0)
		strlcpy(buf, "TomatOS", size);
}

static void read_net(void)
{
	char ip[20];

	memset(&si, 0, sizeof si);
	tos_sysinfo_get(&si, sizeof si);

	if(!(si.net_flags & TOS_NET_CARD))
		strlcpy(net, T(NONE), sizeof net);
	else if(!(si.net_flags & TOS_NET_ADDRESS))
		snprintf(net, sizeof net, "%s", si.net_card);
	else
	{
		fmt_ip(ip, sizeof ip, si.net_ip);
		snprintf(net, sizeof net, "%s, %s", si.net_card, ip);
	}
}

static void read_all(void)
{
	tos_ki_fb fb;
	int n;

	read_net();
	cpu_brand(cpu, sizeof cpu);
	fmt_mem(mem, sizeof mem, (unsigned long long)si.mem_total_kib * 1024);

	memset(&fb, 0, sizeof fb);
	if(tos_kinfo(TOS_KI_FB, 0, &fb, sizeof fb) >= 0 && fb.w != 0)
		snprintf(screen, sizeof screen, T(GRAPHICS_FMT),
		         (unsigned long)fb.w, (unsigned long)fb.h,
		         (unsigned long)fb.bpp);
	else
		strlcpy(screen, TK_DASH, sizeof screen);

	volume_label(disk, sizeof disk);
	if(disk[0] == '\0')
		strlcpy(disk, T(NONE), sizeof disk);

	snprintf(version, sizeof version, T(VERSION),
	         si.kernel_version[0] ? si.kernel_version : "?");

	/* The build is the commit the kernel was built from. A tree without
	*  git history builds as "unknown", which is not worth a line. */
	if(si.kernel_build[0] && strcmp(si.kernel_build, "unknown") != 0)
	{
		n = strlen(version);
		snprintf(version + n, sizeof version - n, " (%s)", si.kernel_build);
	}
}

static void about_tick(int now)
{
	char was[sizeof net];

	(void)now;
	strlcpy(was, net, sizeof was);
	read_net();
	if(strcmp(was, net) != 0)
		tk_redraw();
}

static void row(gfx_surface *c, const gfx_rect *b, int y, const char *label,
                const char *value)
{
	text_right(c, gfx_font_get(GFX_FONT_SMALL), b->x + LABEL_R, y, label,
	           COL_TEXT);
	gfx_font_text_fit(c, gfx_font_get(GFX_FONT_SMALL), b->x + VALUE_X, y,
	                  value, b->w - VALUE_X - 16, COL_TEXT2);
}

static void about_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	int cx = b->x + b->w / 2;
	int y;

	(void)active;

	if(logo)
		gfx_draw_image(c, cx - logo->w / 2, b->y + 22, logo, 255, 0);
	else
		tk_draw_tomato(c, cx - LOGO / 2, b->y + 22, LOGO);

	y = b->y + 22 + LOGO + 30;
	text_centre(c, gfx_font_get(GFX_FONT_LARGE), cx, y, "TomatOS", COL_TEXT);
	y += 22;
	text_centre(c, gfx_font_get(GFX_FONT_UI), cx, y, version, COL_TEXT2);
	y += 22;
	y += text_wrap(c, gfx_font_get(GFX_FONT_SMALL), b->x + 30, y - 11,
	               b->w - 60, T(TAGLINE), COL_TEXT2, 15) + 18;

	row(c, b, y, T(CPU), cpu);
	y += ROW;
	row(c, b, y, T(MEMORY), mem);
	y += ROW;
	row(c, b, y, T(GRAPHICS), screen);
	y += ROW;
	row(c, b, y, T(DISK), disk);
	y += ROW;
	row(c, b, y, T(NETWORK), net);
}

int main(int argc, char **argv)
{
	tk_app app;

	(void)argc;
	(void)argv;

	tos_strtab_load(&about_str, 0);
	read_all();
	logo = tk_image("TOMATO96.BMP");

	memset(&app, 0, sizeof app);
	app.name    = "about";
	app.w       = ABOUT_W;
	app.h       = ABOUT_H;
	app.tick_ms = NET_MS;
	app.paint   = about_paint;
	app.tick    = about_tick;
	return tk_run(&app, T(TITLE));
}
