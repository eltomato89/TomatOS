/* TomatOS - gui: Activity
*  Desc: What the machine and this program are doing: memory, the kernel
*        heap, tasks, uptime, system calls, and the desktop's own frames --
*        how many, how small the smallest was, what the whole screen costs.
*
*  Refreshed twice a second, not on every event. The pointer position in
*  particular is NOT updated as the pointer moves, although it is stale the
*  moment it does: repainting this window on every motion event would put a
*  window's worth of pixels into every frame the pointer moves through, and
*  the pointer moving is exactly the case the damage design exists to make
*  cheap. "The smallest frame" below is the proof, and it would be a fiction
*  about this program if this window refreshed itself with the pointer.
*/
#include "ui.h"

#define LABEL_X   22
#define VALUE_X  150
#define ROW       26
#define REFRESH_MS 500

static tos_sysinfo si;
static int         refreshed_at;

static void refresh(void)
{
	memset(&si, 0, sizeof si);
	tos_sysinfo_get(&si, sizeof si);
}

void activity_open(void)
{
	refresh();
	refreshed_at = now_ms();
}

void activity_tick(int now_ms)
{
	if(now_ms - refreshed_at < REFRESH_MS)
		return;
	refreshed_at = now_ms;
	refresh();
	wm_damage_body(APP_ACTIVITY);
}

static void ms_text(char *buf, int size, int us)
{
	fmt_tenths(buf, size, (unsigned long)((us + 50) / 100));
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

void activity_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	char buf[64];
	char a1[24];
	char a2[24];
	unsigned long used;
	int y = b->y + 30;
	int vx = b->x + VALUE_X;
	int vw = b->w - VALUE_X - 22;
	int i;
	int x;

	(void)active;

	/* Memory, with a bar. */
	used = si.mem_total_kib - si.mem_free_kib;
	fmt_mem(a1, sizeof a1, (unsigned long long)used * 1024);
	fmt_mem(a2, sizeof a2, (unsigned long long)si.mem_total_kib * 1024);
	snprintf(buf, sizeof buf, S(STR_A_MEM_FMT), a1, a2);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), b->x + LABEL_X, y, S(STR_A_MEMORY), COL_TEXT2);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), vx, y, buf, COL_TEXT);
	bar(c, vx, y + 7, vw, used, si.mem_total_kib, 0x34C759);
	y += ROW + 10;

	fmt_mem(a1, sizeof a1, si.heap_used);
	fmt_mem(a2, sizeof a2, si.heap_total);
	snprintf(buf, sizeof buf, S(STR_A_MEM_FMT), a1, a2);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), b->x + LABEL_X, y, S(STR_A_HEAP), COL_TEXT2);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), vx, y, buf, COL_TEXT);
	bar(c, vx, y + 7, vw, si.heap_used, si.heap_total, COL_ACCENT);
	y += ROW + 10;

	snprintf(buf, sizeof buf, S(STR_A_TASKS_FMT), (unsigned long)si.tasks,
	         (unsigned long)si.tasks_blocked);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), b->x + LABEL_X, y, S(STR_A_TASKS), COL_TEXT2);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), vx, y, buf, COL_TEXT);
	y += ROW;

	fmt_duration(buf, sizeof buf, si.uptime_ms / 1000);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), b->x + LABEL_X, y, S(STR_A_UPTIME), COL_TEXT2);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), vx, y, buf, COL_TEXT);
	y += ROW;

	snprintf(buf, sizeof buf, "%lu", (unsigned long)si.syscalls);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), b->x + LABEL_X, y, S(STR_A_SYSCALLS),
	              COL_TEXT2);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), vx, y, buf, COL_TEXT);
	y += ROW;

	gfx_fill_rect_a(c, b->x + LABEL_X, y - 8, b->w - 2 * LABEL_X, 1,
	                COL_BLACK, 26);
	y += 12;

	fmt_size(a1, sizeof a1, gui_min_bytes == ~0ul ? 0 : gui_min_bytes);
	snprintf(buf, sizeof buf, S(STR_A_FRAMES_FMT), gui_frames, a1);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), b->x + LABEL_X, y, S(STR_A_FRAMES), COL_TEXT2);
	gfx_font_text_fit(c, gfx_font_get(GFX_FONT_UI), vx, y, buf, vw, COL_TEXT);
	y += ROW;

	ms_text(a1, sizeof a1, gui_bench_blit_us);
	ms_text(a2, sizeof a2, gui_bench_paint_us);
	snprintf(buf, sizeof buf, S(STR_A_BENCH_FMT), a1, a2);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), b->x + LABEL_X, y, S(STR_A_BENCH), COL_TEXT2);
	gfx_font_text_fit(c, gfx_font_get(GFX_FONT_UI), vx, y, buf, vw, COL_TEXT);
	y += ROW;

	snprintf(buf, sizeof buf, "%d, %d", ptr_x, ptr_y);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), b->x + LABEL_X, y, S(STR_A_POINTER),
	              COL_TEXT2);
	x = vx + gfx_font_text(c, gfx_font_get(GFX_FONT_UI), vx, y, buf, COL_TEXT) + 14;
	for(i = 0; i < 3; i++)
	{
		static const char *const lrm[3] = { "L", "R", "M" };
		int on = (ptr_buttons >> i) & 1;

		gfx_fill_rrect(c, x + i * 26, y - 13, 22, 18, 5,
		               on ? COL_ACCENT : COL_BLACK, on ? 255 : 18);
		text_centre(c, gfx_font_get(GFX_FONT_SMALL), x + i * 26 + 11, y, lrm[i],
		            on ? COL_WHITE : COL_TEXT2);
	}
}
