/* TomatOS - activity, Activity
*  Desc: What the machine is doing: memory, the kernel heap, tasks, uptime,
*        system calls, the pointer, and the programs that take the most
*        memory. Refreshed twice a second.
*
*  A program of its own since v0.9 (it was user/gui/app_activity.c), with a
*  window from the kernel run by libtk's loop (tomatos/tk.h).
*
*  WHERE THE NUMBERS COME FROM. The first block is tos_sysinfo, the kernel's
*  counters, as before. The pointer and the program list used to be the
*  desktop's own state and are now the kernel's answers to kinfo()
*  (TOS_KI_MOUSE, TOS_KI_TASK; abi.h) -- a program has no other way to know
*  where the pointer is or what else runs. A kernel that does not answer
*  them yet says -TOS_ENOSYS, and the rows show a dash rather than a guess.
*
*  WHAT IS GONE: the frame counts and the whole-screen benchmark. They were
*  the desktop measuring itself from inside, which a program beside it
*  cannot do.
*/
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>
#include <tomatos/tk.h>
#include "strings_ACTIVITY.h"

#define ACT_W        470
#define LABEL_X       22
#define VALUE_X      150
#define ROW           26
#define PROG_ROW      21
#define PROGS          6
#define PID_R        250       /* right edges of the program columns      */
#define CPU_R        340
#define REFRESH_MS   500
#define TASKS_MAX    64        /* walked per refresh, at most             */

static tos_strtab   act_str = TOS_STRTAB_INIT(ACTIVITY);
static tos_sysinfo  si;
static tos_ki_mouse mouse;
static int          mouse_ok;

/* The programs taking the most memory, largest first. tasks_ok is 0 while
*  the kernel does not answer kinfo(TOS_KI_TASK). */
static tos_ki_task  progs[PROGS];
static int          n_progs;
static int          tasks_ok;

#define T(id) tos_str(&act_str, STR_ACTIVITY_##id)

static void read_tasks(void)
{
	tos_ki_task t;
	int i;
	int j;
	int rc;

	n_progs = 0;
	tasks_ok = 0;
	for(i = 0; i < TASKS_MAX; i++)
	{
		memset(&t, 0, sizeof t);
		rc = tos_kinfo(TOS_KI_TASK, (uint32_t)i, &t, sizeof t);
		if(rc < 0)
			break;
		tasks_ok = 1;
		if(!(t.flags & TOS_KI_TASK_USER) || t.state == TOS_KI_TASK_ZOMBIE)
			continue;
		t.name[sizeof t.name - 1] = '\0';

		/* Insertion into the short list, largest first. */
		for(j = n_progs; j > 0 && progs[j - 1].mem_kib < t.mem_kib; j--)
			if(j < PROGS)
				progs[j] = progs[j - 1];
		if(j < PROGS)
		{
			progs[j] = t;
			if(n_progs < PROGS)
				n_progs++;
		}
	}
}

static void refresh(void)
{
	memset(&si, 0, sizeof si);
	tos_sysinfo_get(&si, sizeof si);

	memset(&mouse, 0, sizeof mouse);
	mouse_ok = tos_kinfo(TOS_KI_MOUSE, 0, &mouse, sizeof mouse) >= 0;

	read_tasks();
}

static void act_tick(int now)
{
	(void)now;
	refresh();
	tk_redraw();
}

static void bar(gfx_surface *c, int x, int y, int w, unsigned long part,
                unsigned long whole, gfx_color colour)
{
	int fill = 0;

	if(whole > 0)
		fill = (int)((unsigned long long)part * (unsigned long)w / whole);
	gfx_fill_rrect(c, x, y, w, 6, 3, COL_BLACK, 22);
	if(fill > 0)
		gfx_fill_rrect(c, x, y, clampi(fill, 6, w), 6, 3, colour, 255);
}

static void row(gfx_surface *c, const gfx_rect *b, int y, const char *label,
                const char *value)
{
	const gfx_font *f = gfx_font_get(GFX_FONT_UI);

	gfx_font_text(c, f, b->x + LABEL_X, y, label, COL_TEXT2);
	gfx_font_text_fit(c, f, b->x + VALUE_X, y, value,
	                  b->w - VALUE_X - LABEL_X, COL_TEXT);
}

static void rule(gfx_surface *c, const gfx_rect *b, int y)
{
	gfx_fill_rect_a(c, b->x + LABEL_X, y, b->w - 2 * LABEL_X, 1, COL_BLACK,
	                26);
}

static int paint_pointer(gfx_surface *c, const gfx_rect *b, int y)
{
	static const char *const lrm[3] = { "L", "R", "M" };
	const gfx_font *f = gfx_font_get(GFX_FONT_UI);
	char buf[32];
	int x;
	int i;
	int on;

	gfx_font_text(c, f, b->x + LABEL_X, y, T(POINTER), COL_TEXT2);
	if(!mouse_ok)
	{
		gfx_font_text(c, f, b->x + VALUE_X, y, TK_DASH, COL_TEXT3);
		return y + ROW;
	}

	snprintf(buf, sizeof buf, "%ld, %ld", (long)mouse.x, (long)mouse.y);
	x = b->x + VALUE_X + gfx_font_text(c, f, b->x + VALUE_X, y, buf,
	                                   COL_TEXT) + 14;
	for(i = 0; i < 3; i++)
	{
		on = (int)((mouse.buttons >> i) & 1);
		gfx_fill_rrect(c, x + i * 26, y - 13, 22, 18, 5,
		               on ? COL_ACCENT : COL_BLACK, on ? 255 : 18);
		text_centre(c, gfx_font_get(GFX_FONT_SMALL), x + i * 26 + 11, y,
		            lrm[i], on ? COL_WHITE : COL_TEXT2);
	}
	return y + ROW;
}

/* The programs, one line each: name, pid, time on the CPU, memory. */
static int paint_programs(gfx_surface *c, const gfx_rect *b, int y)
{
	const gfx_font *f = gfx_font_get(GFX_FONT_UI);
	const gfx_font *s = gfx_font_get(GFX_FONT_SMALL);
	int right = b->x + b->w - LABEL_X;
	char buf[32];
	int i;

	gfx_font_text(c, f, b->x + LABEL_X, y, T(PROGRAMS), COL_TEXT2);
	text_right(c, s, b->x + PID_R, y, T(COL_PID), COL_TEXT3);
	text_right(c, s, b->x + CPU_R, y, T(COL_CPU), COL_TEXT3);
	text_right(c, s, right, y, T(COL_MEM), COL_TEXT3);
	y += PROG_ROW + 2;

	if(!tasks_ok)
	{
		gfx_font_text(c, f, b->x + LABEL_X, y, TK_DASH, COL_TEXT3);
		return y + PROG_ROW;
	}

	for(i = 0; i < n_progs; i++)
	{
		gfx_font_text_fit(c, f, b->x + LABEL_X, y, progs[i].name, 180,
		                  COL_TEXT);
		snprintf(buf, sizeof buf, "%ld", (long)progs[i].pid);
		text_right(c, f, b->x + PID_R, y, buf, COL_TEXT2);
		fmt_tenths(buf, sizeof buf, progs[i].cpu_ms / 100);
		strlcat(buf, " s", sizeof buf);
		text_right(c, f, b->x + CPU_R, y, buf, COL_TEXT2);
		fmt_mem(buf, sizeof buf, (unsigned long long)progs[i].mem_kib * 1024);
		text_right(c, f, right, y, buf, COL_TEXT);
		y += PROG_ROW;
	}
	return y;
}

/* Lays the window out from the top, drawing when c is not 0, and returns
*  the height: the same walk measures and paints, so the window's size
*  and its contents cannot disagree. */
static int layout(gfx_surface *c, const gfx_rect *b)
{
	char buf[64];
	char a1[24];
	char a2[24];
	unsigned long used;
	int vx = b->x + VALUE_X;
	int vw = b->w - VALUE_X - LABEL_X;
	int y = b->y + 30;

	if(c == 0)
		return 30 + 2 * (ROW + 10) + 3 * ROW + 12 + ROW + 12 +
		       PROG_ROW + 2 + PROGS * PROG_ROW + 8;

	used = si.mem_total_kib - si.mem_free_kib;
	fmt_mem(a1, sizeof a1, (unsigned long long)used * 1024);
	fmt_mem(a2, sizeof a2, (unsigned long long)si.mem_total_kib * 1024);
	snprintf(buf, sizeof buf, T(MEM_FMT), a1, a2);
	row(c, b, y, T(MEMORY), buf);
	bar(c, vx, y + 7, vw, used, si.mem_total_kib, 0x34C759);
	y += ROW + 10;

	fmt_mem(a1, sizeof a1, si.heap_used);
	fmt_mem(a2, sizeof a2, si.heap_total);
	snprintf(buf, sizeof buf, T(MEM_FMT), a1, a2);
	row(c, b, y, T(HEAP), buf);
	bar(c, vx, y + 7, vw, si.heap_used, si.heap_total, COL_ACCENT);
	y += ROW + 10;

	snprintf(buf, sizeof buf, T(TASKS_FMT), (unsigned long)si.tasks,
	         (unsigned long)si.tasks_blocked);
	row(c, b, y, T(TASKS), buf);
	y += ROW;

	fmt_duration(buf, sizeof buf, si.uptime_ms / 1000);
	row(c, b, y, T(UPTIME), buf);
	y += ROW;

	snprintf(buf, sizeof buf, "%lu", (unsigned long)si.syscalls);
	row(c, b, y, T(SYSCALLS), buf);
	y += ROW;

	rule(c, b, y - 8);
	y += 12;
	y = paint_pointer(c, b, y);

	rule(c, b, y - 8);
	y += 12;
	y = paint_programs(c, b, y);
	return y - b->y;
}

static void act_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	(void)active;
	layout(c, b);
}

int main(int argc, char **argv)
{
	tk_app app;

	(void)argc;
	(void)argv;

	tos_strtab_load(&act_str, 0);
	refresh();

	memset(&app, 0, sizeof app);
	app.name    = "activity";
	app.w       = ACT_W;
	app.h       = layout(0, 0);
	app.tick_ms = REFRESH_MS;
	app.paint   = act_paint;
	app.tick    = act_tick;
	return tk_run(&app, T(TITLE));
}
