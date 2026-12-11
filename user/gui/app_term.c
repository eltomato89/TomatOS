/* TomatOS - gui: Console
*  Desc: The kernel's console in a window. The console goes on running
*        while the desktop has the screen; this window shows what it prints
*        and types into it.
*
*  Until v0.10 this was the Terminal, and the kernel shell on the console
*  was the shell the desktop offered. The Terminal is now a program of its
*  own with a shell of its own on a pseudo-terminal (user/term, user/sh,
*  docs/terminal.md); this window stays, as "Console Messages" in the
*  tomato menu, for what the kernel and the programs started at the console
*  print -- and for the kernel shell, which still reads what is typed here.
*
*  WHERE THE TEXT COMES FROM. Not from the console's screen: that is as wide
*  as the monitor and keeps only what fits on it. The kernel also keeps what
*  the console was told as a stream of bytes (con_read(), see "The console
*  as a stream" in src/video/scrn.c), and this reads the stream and lays it
*  out in a grid of its own -- 80 columns, the width every command of the
*  shell is written for -- with a scrollback of TERM_LINES lines. The stream
*  is text in CP437 and the few controls a console has: \n for the start of
*  the next line, \r, \b and \t, a colour as ESC [ fg ; bg m and a cleared
*  screen as ESC [ 2 J ESC [ H. Nothing else is ever sent, so nothing else is
*  understood; an unknown sequence is read to its end and dropped.
*
*  The position in the stream is this window's own, and it starts at 0 when
*  the window opens, which the kernel answers with the oldest bytes it still
*  keeps: a Terminal opened for the first time shows how the machine booted
*  and the prompt the shell printed when the desktop came up, rather than an
*  empty window that has to be typed into blind.
*
*  WHERE THE KEYS GO. Every key the focused window gets goes to the console
*  with con_write(), and nothing is echoed here: the shell echoes what it
*  reads, and the echo comes back through the stream like everything else,
*  so what the window shows is exactly what the console printed. Ctrl+C is
*  key 3 and stops what the shell is running. The desktop keeps Escape (back
*  to the console) and Tab (next window) for itself, and the keyboard has no
*  arrows yet, so there is no history to scroll through and the scrollback
*  is moved with the scroll bar.
*
*  THE GRID. A line is TERM_COLS cells of character and VGA attribute, the
*  same pair the console keeps, in a ring of TERM_LINES lines numbered from
*  the first line ever written; the ring forgets the oldest. A character in
*  the last column wraps only when the next one comes, so that a line of
*  exactly eighty characters followed by \n does not leave an empty line
*  behind it, and \b goes back across a wrap (back()). The window follows the newest line until the scroll bar is
*  used, and goes back to following on the next key.
*/
#include "ui.h"

#define TERM_COLS        80
#define TERM_ROWS        25         /* when the window opens                */
#define TERM_LINES     1000         /* kept, the screen included            */
#define CELL_W            8
#define CELL_H           16
#define PAD               6
#define SB_W             10         /* the scroll bar                       */
#define SB_MIN_THUMB     24

#define TERM_BG    0x1C1C1E          /* black in the console's palette       */
#define SB_TRACK   0x2C2C2E
#define SB_THUMB   0x636366

#define READ_CHUNK     4096
#define READ_ROUNDS       8         /* per turn of the desktop's loop       */

#define DEFAULT_ATTR   0x07         /* light grey on black, until told      */


/* The console's sixteen colours (src/video/fbcon.c), as the canvas wants
*  them. Index 0 as a background is TERM_BG instead, so that the window is
*  the dark grey of the other dark windows and not a hole in the screen. */
static const gfx_color palette[16] =
{
	0x000000, 0x0000AA, 0x00AA00, 0x00AAAA,
	0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
	0x555555, 0x5555FF, 0x55FF55, 0x55FFFF,
	0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF
};

/* ANSI's colour numbers back in VGA's order; scrn.c maps the other way. */
static const unsigned char ansi_to_vga[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

static unsigned short grid[TERM_LINES][TERM_COLS];  /* ch | attr << 8      */
static unsigned char  soft[TERM_LINES];  /* the line goes on in the next one */
static unsigned long  first;        /* oldest line still kept               */
static unsigned long  last;         /* newest line                          */
static unsigned long  cur;          /* the line the cursor is on            */
static int            col;
static int            wrap_next;    /* the last column was just written     */
static unsigned char  attr = DEFAULT_ATTR;

static int            follow = 1;   /* show the newest lines                */
static unsigned long  view;         /* top line shown when not following    */
static int            thumb_drag = -1;

static uint32_t       conpos;       /* where in the console's stream       */
static unsigned char  rd[READ_CHUNK];

/* The lines written to since the window was last told what changed, so
*  that an echoed key repaints one row and not the whole window: a full
*  Terminal is a megabyte of screen at 32 bits, and a frame per keystroke
*  of that is what the first version cost. */
static unsigned long  dirty_lo;
static unsigned long  dirty_hi;
static int            dirty;

static int            esc;          /* 0 text, 1 after ESC, 2 inside ESC [  */
static int            par[4];
static int            npar;

static unsigned short *line_of(unsigned long n)
{
	return grid[n % TERM_LINES];
}

static void mark(unsigned long n)
{
	if(!dirty || n < dirty_lo) dirty_lo = n;
	if(!dirty || n > dirty_hi) dirty_hi = n;
	dirty = 1;
}

static void clear_line(unsigned long n)
{
	unsigned short *l = line_of(n);
	unsigned short blank = (unsigned short)(' ' | (attr << 8));
	int i;

	for(i = 0; i < TERM_COLS; i++)
		l[i] = blank;
}

static int rows_of(const gfx_rect *b)
{
	int r = (b->h - 2 * PAD) / CELL_H;

	return (r > 0) ? r : 1;
}

static int rows_now(void)
{
	gfx_rect b;

	wm_body(APP_TERM, &b);
	return rows_of(&b);
}

/* The first line of the "screen": the last rows lines, or fewer at first.
*  What ESC [ H goes home to. */
static unsigned long screen_top(int rows)
{
	unsigned long top = (last + 1 >= (unsigned long)rows) ?
	                    last + 1 - (unsigned long)rows : 0;

	return (top < first) ? first : top;
}

/* To the start of the next line: soft when the text went on past the last
*  column, hard for a \n. The difference is what \b needs, below. */
static void new_line(int wrapped)
{
	soft[cur % TERM_LINES] = (unsigned char)wrapped;
	col = 0;
	wrap_next = 0;

	if(cur < last)
	{
		cur++;
		return;
	}

	last++;
	cur = last;
	if(last - first >= TERM_LINES)
		first = last - TERM_LINES + 1;
	clear_line(last);
	mark(last);
}

static void put(unsigned char ch)
{
	if(wrap_next)
		new_line(1);

	line_of(cur)[col] = (unsigned short)(ch | (attr << 8));
	mark(cur);

	if(col == TERM_COLS - 1)
		wrap_next = 1;
	else
		col++;
}

/* ESC [ 2 J. The screen's lines are not thrown away but scrolled up into
*  the scrollback by as many empty ones, which leaves the screen clear and
*  what was on it one turn of the scroll bar away. */
static void clear_screen(void)
{
	int rows = rows_now();
	int i;

	cur = last;
	for(i = 0; i < rows; i++)
		new_line(0);
}

static void sgr(int p)
{
	int fg = attr & 0x0F;
	int bg = (attr >> 4) & 0x0F;

	if(p == 0)                    { fg = DEFAULT_ATTR & 0x0F; bg = 0; }
	else if(p >= 30 && p <= 37)   fg = ansi_to_vga[p - 30];
	else if(p >= 90 && p <= 97)   fg = ansi_to_vga[p - 90] | 8;
	else if(p == 39)              fg = DEFAULT_ATTR & 0x0F;
	else if(p >= 40 && p <= 47)   bg = ansi_to_vga[p - 40];
	else if(p >= 100 && p <= 107) bg = ansi_to_vga[p - 100] | 8;
	else if(p == 49)              bg = 0;

	attr = (unsigned char)((bg << 4) | fg);
}

static void sequence_end(unsigned char final)
{
	int i;

	switch(final)
	{
		case 'm':
			for(i = 0; i <= npar; i++)
				sgr(par[i]);
			break;

		case 'J':
			if(par[0] == 2)
				clear_screen();
			break;

		case 'H':
			cur = screen_top(rows_now());
			col = 0;
			wrap_next = 0;
			break;

		default:
			break;
	}
}

/* \b, for a shell that does not know the window is 80 columns wide: its
*  "\b \b" means "the last character I wrote", wherever the wrap put it.
*  Just after the last column the cursor is still on it, so it stays there;
*  at the start of a line that the line before ran into, it goes back to
*  the end of that one. Without either, the window would show a different
*  line from the one Enter then runs. */
static void back(void)
{
	if(wrap_next)
		wrap_next = 0;
	else if(col > 0)
		col--;
	else if(cur > first && soft[(cur - 1) % TERM_LINES])
	{
		cur--;
		col = TERM_COLS - 1;
		mark(cur);
	}
}

static void feed(unsigned char ch)
{
	if(esc == 1)
	{
		esc = (ch == '[') ? 2 : 0;
		npar = 0;
		par[0] = par[1] = par[2] = par[3] = 0;
		return;
	}

	if(esc == 2)
	{
		if(ch >= '0' && ch <= '9')
		{
			if(par[npar] < 1000)
				par[npar] = par[npar] * 10 + (ch - '0');
		}
		else if(ch == ';')
		{
			if(npar < 3)
				npar++;
		}
		else if(ch >= 0x40 && ch <= 0x7E)
		{
			sequence_end(ch);
			esc = 0;
		}
		return;
	}

	switch(ch)
	{
		case 0x1B: esc = 1; break;
		case '\n': new_line(0); break;
		case '\r': col = 0; wrap_next = 0; break;
		case '\b': back(); break;
		case '\t':
			col = (col + 8) & ~7;
			if(col > TERM_COLS - 1)
				col = TERM_COLS - 1;
			wrap_next = 0;
			break;
		default:
			if(ch >= ' ')
				put(ch);
			break;
	}
}

static void reset(void)
{
	first = 0;
	last = 0;
	cur = 0;
	col = 0;
	wrap_next = 0;
	attr = DEFAULT_ATTR;
	esc = 0;
	follow = 1;
	thumb_drag = -1;
	conpos = 0;
	clear_line(0);
}

/* ------------------------------------------------------------------ */
/* Scrolling                                                           */
/* ------------------------------------------------------------------ */

static unsigned long top_line(int rows)
{
	unsigned long top = screen_top(rows);

	if(follow)
		return top;
	if(view < first)
		return first;
	return (view > top) ? top : view;
}

static void text_rect(const gfx_rect *b, gfx_rect *t)
{
	t->x = b->x + PAD;
	t->y = b->y + PAD;
	t->w = TERM_COLS * CELL_W;
	t->h = rows_of(b) * CELL_H;
}

static void track_rect(const gfx_rect *b, gfx_rect *t)
{
	t->x = b->x + b->w - SB_W - 2;
	t->y = b->y + 2;
	t->w = SB_W;
	t->h = b->h - 4;
}

/* The thumb, or h == 0 when every line fits. */
static void thumb_rect(const gfx_rect *b, gfx_rect *t)
{
	unsigned long lines = last - first + 1;
	unsigned long span;
	int rows = rows_of(b);
	gfx_rect tr;

	track_rect(b, &tr);
	*t = tr;
	t->h = 0;
	if(lines <= (unsigned long)rows)
		return;

	t->h = (int)((unsigned long)tr.h * (unsigned long)rows / lines);
	if(t->h < SB_MIN_THUMB)
		t->h = SB_MIN_THUMB;

	span = lines - (unsigned long)rows;
	t->y = tr.y + (int)((unsigned long)(tr.h - t->h) *
	                    (top_line(rows) - first) / span);
}

static void set_top(const gfx_rect *b, long top)
{
	long max = (long)(screen_top(rows_of(b)) - first);

	if(top < 0)   top = 0;
	if(top > max) top = max;

	view = first + (unsigned long)top;
	follow = (top == max);
	wm_damage_body(APP_TERM);
}

/* ------------------------------------------------------------------ */
/* The app                                                             */
/* ------------------------------------------------------------------ */

void term_open(void)
{
	reset();
}

/* Called on every turn of the desktop's loop, not from the 100 ms tick:
*  the shell's echo has to come back as fast as the key went in, and a
*  minimised Terminal still has to keep up with the stream, or it would
*  find the oldest bytes overwritten when it comes back. */
void term_pump(void)
{
	gfx_rect b;
	unsigned long top;
	unsigned long first_was = first;
	unsigned long last_was = last;
	int rows;
	int rounds;
	int changed = 0;
	int n;
	int i;

	if(!wm_is_open(APP_TERM))
		return;

	wm_body(APP_TERM, &b);
	rows = rows_of(&b);
	top = top_line(rows);
	dirty = 0;
	mark(cur);                  /* the cursor leaves the row it was on */

	for(rounds = 0; rounds < READ_ROUNDS; rounds++)
	{
		n = tos_con_read(&conpos, rd, READ_CHUNK);
		if(n <= 0)
			break;
		for(i = 0; i < n; i++)
			feed(rd[i]);
		changed = 1;
	}

	if(!changed || wm_is_minimized(APP_TERM))
		return;
	mark(cur);

	/* A new line moves the scroll bar's thumb, and once the window is
	*  full it moves every row up by one as well: then it is all of it.
	*  Otherwise only the rows that were written to, cursor included. */
	if(first != first_was || last != last_was || top_line(rows) != top)
	{
		wm_damage_body(APP_TERM);
		return;
	}

	if(dirty_hi < top || dirty_lo >= top + (unsigned long)rows)
		return;
	if(dirty_lo < top)
		dirty_lo = top;
	if(dirty_hi >= top + (unsigned long)rows)
		dirty_hi = top + (unsigned long)rows - 1;

	damage(b.x, b.y + PAD + (int)(dirty_lo - top) * CELL_H,
	       b.w - SB_W - 4, (int)(dirty_hi - dirty_lo + 1) * CELL_H);
}

static void draw_cell(gfx_surface *c, int x, int y, unsigned short cell)
{
	const unsigned char *g = tk_font8x16[cell & 0xFF];
	int a = cell >> 8;
	int bg = (a >> 4) & 0x0F;
	gfx_color fg = palette[a & 0x0F];
	int r;
	int bit;
	int run;
	unsigned char bits;

	if(bg != 0)
		gfx_fill_rect(c, x, y, CELL_W, CELL_H, palette[bg]);

	if((cell & 0xFF) == ' ' || (cell & 0xFF) == 0)
		return;

	for(r = 0; r < CELL_H; r++)
	{
		bits = g[r];
		bit = 0;
		while(bits != 0 && bit < CELL_W)
		{
			if(!(bits & 0x80))
			{
				bits = (unsigned char)(bits << 1);
				bit++;
				continue;
			}
			run = 0;
			while(bit + run < CELL_W && (bits & 0x80))
			{
				bits = (unsigned char)(bits << 1);
				run++;
			}
			gfx_hline(c, x + bit, y + r, run, fg);
			bit += run;
		}
	}
}

void term_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	gfx_rect t;
	gfx_rect tr;
	gfx_rect th;
	unsigned long top;
	unsigned long n;
	unsigned short *l;
	unsigned short cell;
	int rows;
	int r;
	int i;
	int x;
	int y;

	gfx_fill_rect(c, b->x, b->y, b->w, b->h, TERM_BG);

	rows = rows_of(b);
	top = top_line(rows);
	text_rect(b, &t);

	for(r = 0; r < rows; r++)
	{
		n = top + (unsigned long)r;
		if(n > last)
			break;
		y = t.y + r * CELL_H;
		if(!clip_hits(c, t.x, y, t.w, CELL_H))
			continue;

		l = line_of(n);
		for(i = 0; i < TERM_COLS; i++)
			draw_cell(c, t.x + i * CELL_W, y, l[i]);
	}

	/* The cursor, where the next character goes: a block in the text
	*  colour with the character cut out of it while the window has the
	*  keyboard, an outline when it does not. */
	if(cur >= top && cur < top + (unsigned long)rows)
	{
		x = t.x + (wrap_next ? TERM_COLS - 1 : col) * CELL_W;
		y = t.y + (int)(cur - top) * CELL_H;
		cell = line_of(cur)[wrap_next ? TERM_COLS - 1 : col];
		if(active)
		{
			gfx_fill_rect(c, x, y, CELL_W, CELL_H, palette[7]);
			draw_cell(c, x, y, (unsigned short)((cell & 0xFF) | (0x70 << 8)));
		}
		else
		{
			gfx_draw_rect(c, x, y, CELL_W, CELL_H, palette[8]);
		}
	}

	track_rect(b, &tr);
	thumb_rect(b, &th);
	if(th.h > 0)
	{
		gfx_fill_rrect(c, tr.x, tr.y, tr.w, tr.h, tr.w / 2, SB_TRACK, 255);
		gfx_fill_rrect(c, th.x, th.y, th.w, th.h, th.w / 2, SB_THUMB, 255);
	}
}

void term_press(int x, int y, int clicks)
{
	gfx_rect b;
	gfx_rect tr;
	gfx_rect th;
	int rows;

	(void)clicks;

	wm_body(APP_TERM, &b);
	x += b.x;
	y += b.y;

	track_rect(&b, &tr);
	thumb_rect(&b, &th);
	if(th.h == 0 || x < tr.x - 2)
		return;

	if(y >= th.y && y < th.y + th.h)
	{
		thumb_drag = y - th.y;
		return;
	}

	rows = rows_of(&b);
	set_top(&b, (long)(top_line(rows) - first) + (y < th.y ? -rows : rows));
}

void term_drag(int x, int y)
{
	gfx_rect b;
	gfx_rect tr;
	gfx_rect th;
	unsigned long span;
	int range;

	(void)x;
	if(thumb_drag < 0)
		return;

	wm_body(APP_TERM, &b);
	track_rect(&b, &tr);
	thumb_rect(&b, &th);
	range = tr.h - th.h;
	span = screen_top(rows_of(&b)) - first;
	if(range <= 0 || span == 0)
		return;

	set_top(&b, (long)(((long)(y + b.y - thumb_drag - tr.y) * (long)span +
	                    range / 2) / range));
}

void term_release(int x, int y)
{
	(void)x;
	(void)y;
	thumb_drag = -1;
}

int term_key(int key)
{
	unsigned char k = (unsigned char)key;

	if(k == 0)
		return 0;

	tos_con_write(&k, 1);

	if(!follow)
	{
		follow = 1;
		wm_damage_body(APP_TERM);
	}
	return 1;
}
