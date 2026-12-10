/* TomatOS - gui: About TomatOS
*  Desc: The logo, the version, and what this machine is: processor,
*        memory, screen, startup disk, network. Everything is asked for when
*        the window opens; none of it changes while it is open except the
*        network, which is read from the desktop's own copy.
*/
#include "ui.h"

#define LABEL_R   128      /* right edge of the labels, from the body's left */
#define VALUE_X   138
#define ROW       19

static char cpu[52];
static char mem[24];
static char gfx[48];
static char disk[20];
static char version[64];

/* CPUID is an ordinary instruction in ring 3. The brand string (leaves
*  0x80000002..4) is what a person recognises; a CPU too old to have one
*  gets the vendor ID instead. */
static void cpuid(unsigned int leaf, unsigned int *r)
{
	__asm__ __volatile__("cpuid"
	                     : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3])
	                     : "a"(leaf), "c"(0));
}

void cpu_brand(char *buf, int size)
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

void about_open(void)
{
	const tos_sysinfo *si = desk_sysinfo();
	gfx_surface *scr = gfx_screen();
	int n;

	cpu_brand(cpu, sizeof cpu);
	fmt_mem(mem, sizeof mem, (unsigned long long)si->mem_total_kib * 1024);
	snprintf(gfx, sizeof gfx, S(STR_AB_GRAPHICS_FMT),
	         (unsigned long)scr->w, (unsigned long)scr->h, scr->bpp);
	desk_volume_label(disk, sizeof disk);
	if(disk[0] == '\0')
		strlcpy(disk, S(STR_AB_NONE), sizeof disk);
	snprintf(version, sizeof version, S(STR_AB_VERSION),
	         si->kernel_version[0] ? si->kernel_version : "?");

	/* The build is the commit the kernel was built from. A tree without
	*  git history builds as "unknown", which is not worth a line. */
	if(si->kernel_build[0] && strcmp(si->kernel_build, "unknown") != 0)
	{
		n = strlen(version);
		snprintf(version + n, sizeof version - n, " (%s)", si->kernel_build);
	}
}

static void row(gfx_surface *c, const gfx_rect *b, int y, int label,
                const char *value)
{
	text_right(c, gfx_font_get(GFX_FONT_SMALL), b->x + LABEL_R, y, S(label), COL_TEXT);
	gfx_font_text_fit(c, gfx_font_get(GFX_FONT_SMALL), b->x + VALUE_X, y, value,
	                  b->w - VALUE_X - 16, COL_TEXT2);
}

void about_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	const tos_sysinfo *si = desk_sysinfo();
	char net[48];
	char ip[20];
	int cx = b->x + b->w / 2;
	int y;

	(void)active;

	gfx_draw_image(c, cx - img_tomato96.w / 2, b->y + 22, &img_tomato96,
	               255, 0);
	y = b->y + 22 + 96 + 30;
	text_centre(c, gfx_font_get(GFX_FONT_LARGE), cx, y, "TomatOS", COL_TEXT);
	y += 22;
	text_centre(c, gfx_font_get(GFX_FONT_UI), cx, y, version, COL_TEXT2);
	y += 22;
	y += text_wrap(c, gfx_font_get(GFX_FONT_SMALL), b->x + 30, y - 11, b->w - 60,
	               S(STR_AB_TAGLINE), COL_TEXT2, 15) + 18;

	if(desk_net_state() == NET_UP)
	{
		fmt_ip(ip, sizeof ip, si->net_ip);
		snprintf(net, sizeof net, "%s, %s", si->net_card, ip);
	}
	else if(desk_net_state() == NET_NO_ADDRESS)
		snprintf(net, sizeof net, "%s", si->net_card);
	else
		strlcpy(net, S(STR_AB_NONE), sizeof net);

	row(c, b, y, STR_AB_CPU, cpu);
	y += ROW;
	row(c, b, y, STR_AB_MEMORY, mem);
	y += ROW;
	row(c, b, y, STR_AB_GRAPHICS, gfx);
	y += ROW;
	row(c, b, y, STR_AB_DISK, disk);
	y += ROW;
	row(c, b, y, STR_AB_NETWORK, net);
}
