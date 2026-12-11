/* TomatOS - term: the Terminal
*  Desc: A window with a shell in it: a pseudo-terminal (openpty()), the
*        shell /BIN/SH.ELF on its slave as a session of its own, and an
*        xterm-compatible screen for what comes out of the master.
*
*  ------------------------------------------------------------------------
*  Why a program, and not the desktop's Console any more
*  ------------------------------------------------------------------------
*  Until v0.10 the desktop's Terminal showed the kernel's console and typed
*  into it, so its shell was the kernel shell and there was one of it. A pty
*  gives every window a terminal of its own, with a line discipline, a size
*  and a foreground group, and a shell that is an ordinary program on it --
*  so there can be as many as there are windows, Ctrl+C ends what runs in
*  this one only, and programs that draw a screen (an editor, top) get the
*  escape sequences every Unix program already speaks. The same pty is what
*  an SSH login gets.
*
*  ------------------------------------------------------------------------
*  The screen
*  ------------------------------------------------------------------------
*  What TERM=xterm-256color promises and programs use: cursor addressing
*  (CUP, HVP, CUU/CUD/CUF/CUB, CHA, VPA, CNL, CPL), erasing (ED, EL, ECH),
*  inserting and deleting lines and characters (IL, DL, ICH, DCH), scroll
*  regions (DECSTBM) with IND/RI/NEL and SU/SD, SGR with bold, underline,
*  reverse and 16, 256 and (rounded) direct colours, the alternate screen
*  (1049, 1047, 47), application cursor keys (1), autowrap (7), the cursor
*  shown or hidden (25), save and restore (DECSC/DECRC, CSI s/u), tabs
*  every eight columns, and the answers to DA and DSR 6. OSC titles set the
*  window's title; every other sequence is read to its end and dropped.
*
*  Text is UTF-8, drawn with the console's CP437 font: a character CP437
*  has is drawn as itself, any other as '?'. A byte that does not start or
*  continue valid UTF-8 is taken as CP437 -- that is what the console and
*  the keyboard speak, so an umlaut typed here or printed by an older
*  program still shows.
*
*  The main screen keeps SCROLLBACK lines that scrolled off its top;
*  Shift+Page Up and Shift+Page Down page through them, and any key goes
*  back to the bottom. The alternate screen has none, as in xterm.
*
*  ------------------------------------------------------------------------
*  Keys
*  ------------------------------------------------------------------------
*  Characters go to the master as they are, Return as CR and Backspace as
*  DEL (^?, the pty's VERASE); the arrows, Home, End, Insert, Delete, the
*  page keys and F1-F12 as xterm sends them, with the modifiers in the
*  "1;m" form. The window is made with TOS_WIN_F_KEYS, so Tab is the
*  shell's (completion) and not the desktop's next window; Escape stays the
*  desktop's, the way back to the console.
*
*  ------------------------------------------------------------------------
*  -l: the transcript
*  ------------------------------------------------------------------------
*  With -l, every printable character the shell's side writes, and every
*  line end, is also written to this program's own standard output -- the
*  console, and so COM1, where the smoke test reads what the shell said.
*  The escape sequences and the backspaces are left out. When the window
*  ends with -l, what is still on its way out of the master is read for a
*  moment, so that the last lines of programs ending with the desktop are
*  not lost.
*/
#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <tomatos/sys.h>
#include <tomatos/tk.h>

extern char **environ;

#define SHELL          "/BIN/SH.ELF"

#define CELL_W         8
#define CELL_H         16
#define PAD            4

#define COLS_DEF       80
#define ROWS_DEF       24
#define COLS_MAX       160
#define ROWS_MAX       70
#define SCROLLBACK     1000

#define READ_CHUNK     2048
#define READS_PER_TURN 8
#define OUT_MAX        512
#define LINGER_MS      1500
#define QUIET_MS       300

/* A cell's flags. */
#define F_BOLD         0x01
#define F_UNDER        0x02
#define F_REV          0x04
#define F_FGDEF        0x08      /* the default colours, not fg / bg     */
#define F_BGDEF        0x10

typedef struct
{
	unsigned char ch;            /* CP437                                 */
	unsigned char fl;
	unsigned char fg;            /* 0..255, xterm's palette               */
	unsigned char bg;
} cell;

#define COL_FG_DEF     0xD8D8DC
#define COL_BG_DEF     COL_DARK_BG

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

static cell  scr_main[ROWS_MAX][COLS_MAX];
static cell  scr_alt[ROWS_MAX][COLS_MAX];
static cell  (*scr)[COLS_MAX] = scr_main;
static cell  sb[SCROLLBACK][COLS_MAX];   /* a ring: sb_first is the oldest */
static int   sb_first;
static int   sb_n;
static int   view;                       /* lines scrolled back, 0: bottom */

static int   cols = COLS_DEF;
static int   rows = ROWS_DEF;
static int   cx, cy;
static int   wrap_next;
static int   top, bot;                   /* the scroll region, inclusive   */
static cell  pen;                        /* what new text is drawn with    */
static int   alt_on;
static int   m_appkeys;                  /* DECCKM                         */
static int   m_wrap = 1;                 /* DECAWM                         */
static int   m_cursor = 1;               /* DECTCEM                        */
static int   m_insert;                   /* IRM                            */
static int   m_origin;                   /* DECOM                          */

static struct
{
	int  x, y;
	cell pen;
	int  origin;
} saved, saved_alt;

static char  dirty[ROWS_MAX];
static int   dirty_any;
static int   cursor_was_x = -1;
static int   cursor_was_y = -1;
static int   active = 1;

/* The parser. */
enum { S_TEXT, S_ESC, S_CSI, S_OSC, S_OSC_ESC, S_CHARSET, S_STRING, S_STR_ESC };
static int   st;
static int   par[16];
static int   npar;
static int   priv;                       /* '?', '>' or 0 after CSI        */
static int   inter;                      /* an intermediate byte, ' ' etc. */
static char  osc[128];
static int   osc_n;
/* How long a string -- OSC, DCS, APC, PM, SOS -- may run before it is
*  taken for garbage. Strings are swallowed until their terminator, and a
*  program that starts one and never ends it (a crash, "cat" of a binary
*  file) would otherwise swallow everything the shell prints from then
*  on, ESC c included, which is exactly what a person types to recover.
*  xterm, too, gives up on overlong strings. Nothing a terminal takes in a
*  string comes near this: a window title is under 128 bytes. */
#define STRING_MAX   4096
static int   str_n;
static unsigned long u8;                 /* a UTF-8 character so far       */
static int   u8_left;
static unsigned char u8_bytes[4];
static int   u8_n;

/* The pty and the shell. */
static int   master = -1;
static int   shell_pid;
static int   transcript;
static int   ended;
static char  out_buf[OUT_MAX];
static int   out_n;

static void reply(const char *s);

/* ------------------------------------------------------------------ */
/* Colours                                                             */
/* ------------------------------------------------------------------ */

static const gfx_color base16[16] =
{
	0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD,
	0xE5E5E5, 0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6,
	0x29B8DB, 0xFFFFFF
};

static gfx_color colour(int i)
{
	static const int steps[6] = { 0, 95, 135, 175, 215, 255 };
	int v;

	if(i < 16)
		return base16[i];
	if(i < 232)
	{
		i -= 16;
		return ((gfx_color)steps[i / 36] << 16) |
		       ((gfx_color)steps[(i / 6) % 6] << 8) |
		       (gfx_color)steps[i % 6];
	}
	v = 8 + (i - 232) * 10;
	return ((gfx_color)v << 16) | ((gfx_color)v << 8) | (gfx_color)v;
}

/* A direct colour, as the nearest of the 256: the cube or the greys. */
static int nearest(int r, int g, int b)
{
	int ri = (r < 48) ? 0 : (r < 115) ? 1 : (r - 35) / 40;
	int gi = (g < 48) ? 0 : (g < 115) ? 1 : (g - 35) / 40;
	int bi = (b < 48) ? 0 : (b < 115) ? 1 : (b - 35) / 40;

	if(r == g && g == b && r > 8 && r < 238)
		return 232 + (r - 8) / 10;
	return 16 + ri * 36 + gi * 6 + bi;
}

static void cell_colours(const cell *c, gfx_color *fg, gfx_color *bg,
                         int *bg_def)
{
	gfx_color f;
	gfx_color b;
	int fi = c->fg;
	int fdef = (c->fl & F_FGDEF) != 0;
	int bdef = (c->fl & F_BGDEF) != 0;

	if((c->fl & F_BOLD) && !fdef && fi < 8)
		fi += 8;
	f = fdef ? ((c->fl & F_BOLD) ? 0xFFFFFF : COL_FG_DEF) : colour(fi);
	b = bdef ? COL_BG_DEF : colour(c->bg);

	if(c->fl & F_REV)
	{
		*fg = b;
		*bg = f;
		*bg_def = 0;
	}
	else
	{
		*fg = f;
		*bg = b;
		*bg_def = bdef;
	}
}

/* ------------------------------------------------------------------ */
/* UTF-8 to CP437                                                      */
/* ------------------------------------------------------------------ */

/* CP437's upper half, as Unicode. */
static const unsigned short cp437_hi[128] =
{
	0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
	0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
	0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
	0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
	0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
	0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
	0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
	0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
	0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
	0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
	0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
	0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
	0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
	0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
	0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
	0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0
};

static unsigned char to_cp437(unsigned long u)
{
	int i;

	if(u < 0x80)
		return (unsigned char)u;
	for(i = 0; i < 128; i++)
		if(cp437_hi[i] == u)
			return (unsigned char)(0x80 + i);
	/* The rounded corners of the box-drawing block, as square ones. */
	if(u == 0x256D) return 0xDA;
	if(u == 0x256E) return 0xBF;
	if(u == 0x256F) return 0xD9;
	if(u == 0x2570) return 0xC0;
	return '?';
}

/* ------------------------------------------------------------------ */
/* The grid                                                            */
/* ------------------------------------------------------------------ */

static void touch(int y)
{
	if(y >= 0 && y < rows)
	{
		dirty[y] = 1;
		dirty_any = 1;
	}
}

static void touch_all(void)
{
	int y;

	for(y = 0; y < rows; y++)
		dirty[y] = 1;
	dirty_any = 1;
}

static cell blank(void)
{
	cell c;

	c.ch = ' ';
	c.fl = (unsigned char)(pen.fl & (F_BGDEF | F_FGDEF));
	c.fl |= F_FGDEF;
	c.fg = 7;
	c.bg = pen.bg;
	return c;
}

static void clear_cells(cell *l, int from, int to)
{
	cell b = blank();
	int i;

	for(i = from; i < to && i < COLS_MAX; i++)
		l[i] = b;
}

static void sb_push(const cell *l)
{
	int at;

	if(sb_n < SCROLLBACK)
		at = (sb_first + sb_n++) % SCROLLBACK;
	else
	{
		at = sb_first;
		sb_first = (sb_first + 1) % SCROLLBACK;
	}
	memcpy(sb[at], l, sizeof(sb[0]));
	if(view > 0 && view < sb_n)
		view++;
}

/* Lines top..bot up by n; the top ones go to the scrollback when the
*  region is the main screen's whole height. */
static void scroll_up(int t, int b, int n)
{
	int y;

	if(n > b - t + 1)
		n = b - t + 1;
	if(n <= 0)
		return;
	if(!alt_on && t == 0)
		for(y = 0; y < n; y++)
			sb_push(scr[y]);
	memmove(scr[t], scr[t + n], sizeof(scr[0]) * (size_t)(b - t + 1 - n));
	for(y = b - n + 1; y <= b; y++)
		clear_cells(scr[y], 0, COLS_MAX);
	for(y = t; y <= b; y++)
		touch(y);
}

static void scroll_down(int t, int b, int n)
{
	int y;

	if(n > b - t + 1)
		n = b - t + 1;
	if(n <= 0)
		return;
	memmove(scr[t + n], scr[t], sizeof(scr[0]) * (size_t)(b - t + 1 - n));
	for(y = t; y < t + n; y++)
		clear_cells(scr[y], 0, COLS_MAX);
	for(y = t; y <= b; y++)
		touch(y);
}

static void line_feed(void)
{
	if(cy == bot)
		scroll_up(top, bot, 1);
	else if(cy < rows - 1)
		cy++;
}

static void reverse_index(void)
{
	if(cy == top)
		scroll_down(top, bot, 1);
	else if(cy > 0)
		cy--;
}

static void put_char(unsigned char ch)
{
	if(wrap_next && m_wrap)
	{
		cx = 0;
		line_feed();
	}
	wrap_next = 0;

	if(m_insert)
		memmove(&scr[cy][cx + 1], &scr[cy][cx],
		        sizeof(cell) * (size_t)(cols - cx - 1));
	scr[cy][cx] = pen;
	scr[cy][cx].ch = ch;
	touch(cy);

	if(cx == cols - 1)
		wrap_next = 1;
	else
		cx++;
}

static void move_to(int x, int y)
{
	int t = m_origin ? top : 0;
	int b = m_origin ? bot : rows - 1;

	y += t;
	if(x < 0) x = 0;
	if(x >= cols) x = cols - 1;
	if(y < t) y = t;
	if(y > b) y = b;
	cx = x;
	cy = y;
	wrap_next = 0;
}

static void reset_pen(void)
{
	pen.ch = ' ';
	pen.fl = F_FGDEF | F_BGDEF;
	pen.fg = 7;
	pen.bg = 0;
}

static void erase_display(int how)
{
	int y;

	if(how == 0)
	{
		clear_cells(scr[cy], cx, cols);
		for(y = cy + 1; y < rows; y++)
			clear_cells(scr[y], 0, COLS_MAX);
	}
	else if(how == 1)
	{
		clear_cells(scr[cy], 0, cx + 1);
		for(y = 0; y < cy; y++)
			clear_cells(scr[y], 0, COLS_MAX);
	}
	else if(how == 2)
	{
		for(y = 0; y < rows; y++)
			clear_cells(scr[y], 0, COLS_MAX);
	}
	else if(how == 3 && !alt_on)
	{
		sb_n = 0;
		view = 0;
	}
	touch_all();
}

static void erase_line(int how)
{
	if(how == 0)
		clear_cells(scr[cy], cx, cols);
	else if(how == 1)
		clear_cells(scr[cy], 0, cx + 1);
	else
		clear_cells(scr[cy], 0, COLS_MAX);
	touch(cy);
}

static void save_cursor(void)
{
	saved.x = cx;
	saved.y = cy;
	saved.pen = pen;
	saved.origin = m_origin;
}

static void restore_cursor(void)
{
	cx = saved.x < cols ? saved.x : cols - 1;
	cy = saved.y < rows ? saved.y : rows - 1;
	pen = saved.pen;
	m_origin = saved.origin;
	wrap_next = 0;
}

static void alt_screen(int on, int with_cursor)
{
	int y;

	if(on == alt_on)
		return;
	if(on)
	{
		if(with_cursor)
			save_cursor();
		saved_alt = saved;
		scr = scr_alt;
		alt_on = 1;
		for(y = 0; y < ROWS_MAX; y++)
			clear_cells(scr_alt[y], 0, COLS_MAX);
	}
	else
	{
		scr = scr_main;
		alt_on = 0;
		saved = saved_alt;
		if(with_cursor)
			restore_cursor();
	}
	view = 0;
	touch_all();
}

static void hard_reset(void)
{
	int y;

	scr = scr_main;
	alt_on = 0;
	reset_pen();
	for(y = 0; y < ROWS_MAX; y++)
		clear_cells(scr_main[y], 0, COLS_MAX);
	cx = cy = 0;
	wrap_next = 0;
	top = 0;
	bot = rows - 1;
	m_appkeys = 0;
	m_wrap = 1;
	m_cursor = 1;
	m_insert = 0;
	m_origin = 0;
	save_cursor();
	touch_all();
}

/* ------------------------------------------------------------------ */
/* Escape sequences                                                    */
/* ------------------------------------------------------------------ */

static int arg(int i, int def)
{
	return (i < npar && par[i] > 0) ? par[i] : def;
}

static void sgr(void)
{
	int i;
	int p;

	if(npar == 0)
	{
		reset_pen();
		return;
	}
	for(i = 0; i < npar; i++)
	{
		p = par[i];
		if(p == 0) reset_pen();
		else if(p == 1) pen.fl |= F_BOLD;
		else if(p == 4) pen.fl |= F_UNDER;
		else if(p == 7) pen.fl |= F_REV;
		else if(p == 22) pen.fl &= (unsigned char)~F_BOLD;
		else if(p == 24) pen.fl &= (unsigned char)~F_UNDER;
		else if(p == 27) pen.fl &= (unsigned char)~F_REV;
		else if(p >= 30 && p <= 37) { pen.fg = (unsigned char)(p - 30); pen.fl &= (unsigned char)~F_FGDEF; }
		else if(p == 39) pen.fl |= F_FGDEF;
		else if(p >= 40 && p <= 47) { pen.bg = (unsigned char)(p - 40); pen.fl &= (unsigned char)~F_BGDEF; }
		else if(p == 49) pen.fl |= F_BGDEF;
		else if(p >= 90 && p <= 97) { pen.fg = (unsigned char)(p - 90 + 8); pen.fl &= (unsigned char)~F_FGDEF; }
		else if(p >= 100 && p <= 107) { pen.bg = (unsigned char)(p - 100 + 8); pen.fl &= (unsigned char)~F_BGDEF; }
		else if((p == 38 || p == 48) && i + 1 < npar)
		{
			int c = -1;

			if(par[i + 1] == 5 && i + 2 < npar)
			{
				c = par[i + 2] & 0xFF;
				i += 2;
			}
			else if(par[i + 1] == 2 && i + 4 < npar)
			{
				c = nearest(par[i + 2] & 0xFF, par[i + 3] & 0xFF,
				            par[i + 4] & 0xFF);
				i += 4;
			}
			if(c >= 0 && p == 38) { pen.fg = (unsigned char)c; pen.fl &= (unsigned char)~F_FGDEF; }
			if(c >= 0 && p == 48) { pen.bg = (unsigned char)c; pen.fl &= (unsigned char)~F_BGDEF; }
		}
	}
}

static void set_mode(int on)
{
	int i;

	for(i = 0; i < npar; i++)
	{
		if(priv == '?')
		{
			switch(par[i])
			{
				case 1:    m_appkeys = on; break;
				case 6:    m_origin = on; move_to(0, 0); break;
				case 7:    m_wrap = on; break;
				case 25:   m_cursor = on; touch(cy); break;
				case 47:
				case 1047: alt_screen(on, 0); break;
				case 1048: if(on) save_cursor(); else restore_cursor(); break;
				case 1049: alt_screen(on, 1); break;
				default:   break;
			}
		}
		else if(par[i] == 4)
			m_insert = on;
	}
}

static void csi(int final)
{
	char buf[32];
	int n;

	if(priv == '>' || priv == '=' || inter != 0)
	{
		/* DA2 is the only one of these anything asks: "a VT100". */
		if(final == 'c' && priv == '>')
			reply("\033[>0;10;0c");
		return;
	}

	switch(final)
	{
		case 'A': move_to(cx, cy - (m_origin ? top : 0) - arg(0, 1)); break;
		case 'B': move_to(cx, cy - (m_origin ? top : 0) + arg(0, 1)); break;
		case 'C': move_to(cx + arg(0, 1), cy - (m_origin ? top : 0)); break;
		case 'D': move_to(cx - arg(0, 1), cy - (m_origin ? top : 0)); break;
		case 'E': move_to(0, cy - (m_origin ? top : 0) + arg(0, 1)); break;
		case 'F': move_to(0, cy - (m_origin ? top : 0) - arg(0, 1)); break;
		case 'G':
		case '`': move_to(arg(0, 1) - 1, cy - (m_origin ? top : 0)); break;
		case 'd': move_to(cx, arg(0, 1) - 1); break;
		case 'H':
		case 'f': move_to(arg(1, 1) - 1, arg(0, 1) - 1); break;
		case 'J': erase_display(npar > 0 ? par[0] : 0); break;
		case 'K': erase_line(npar > 0 ? par[0] : 0); break;
		case 'X':
			n = arg(0, 1);
			clear_cells(scr[cy], cx, cx + n < cols ? cx + n : cols);
			touch(cy);
			break;
		case '@':
			n = arg(0, 1);
			if(n > cols - cx) n = cols - cx;
			memmove(&scr[cy][cx + n], &scr[cy][cx],
			        sizeof(cell) * (size_t)(cols - cx - n));
			clear_cells(scr[cy], cx, cx + n);
			touch(cy);
			break;
		case 'P':
			n = arg(0, 1);
			if(n > cols - cx) n = cols - cx;
			memmove(&scr[cy][cx], &scr[cy][cx + n],
			        sizeof(cell) * (size_t)(cols - cx - n));
			clear_cells(scr[cy], cols - n, cols);
			touch(cy);
			break;
		case 'L':
			if(cy >= top && cy <= bot)
				scroll_down(cy, bot, arg(0, 1));
			cx = 0;
			wrap_next = 0;
			break;
		case 'M':
			if(cy >= top && cy <= bot)
				scroll_up(cy, bot, arg(0, 1));
			cx = 0;
			wrap_next = 0;
			break;
		case 'S': scroll_up(top, bot, arg(0, 1)); break;
		case 'T': scroll_down(top, bot, arg(0, 1)); break;
		case 'r':
		{
			int t = arg(0, 1) - 1;
			int b = arg(1, rows) - 1;

			if(b >= rows) b = rows - 1;
			if(t < b)
			{
				top = t;
				bot = b;
				move_to(0, 0);
			}
			break;
		}
		case 'm': sgr(); break;
		case 'h': set_mode(1); break;
		case 'l': set_mode(0); break;
		case 's': save_cursor(); break;
		case 'u': restore_cursor(); break;
		case 'c': if(priv == 0) reply("\033[?1;2c"); break;
		case 'n':
			if(priv == 0 && npar > 0 && par[0] == 5)
				reply("\033[0n");
			else if(npar > 0 && par[0] == 6)
			{
				snprintf(buf, sizeof buf, "\033[%d;%dR",
				         cy - (m_origin ? top : 0) + 1, cx + 1);
				reply(buf);
			}
			break;
		case 't':
			/* The window's size in characters, for resize(1). */
			if(npar > 0 && par[0] == 18)
			{
				snprintf(buf, sizeof buf, "\033[8;%d;%dt", rows, cols);
				reply(buf);
			}
			break;
		default:
			break;
	}
}

static void osc_done(void)
{
	osc[osc_n] = '\0';
	/* "0;title" and "2;title": the window's title. */
	if((osc[0] == '0' || osc[0] == '2') && osc[1] == ';')
		tk_set_title(osc + 2);
}

static void esc(int c)
{
	st = S_TEXT;
	switch(c)
	{
		case '[':
			st = S_CSI;
			npar = 0;
			par[0] = 0;
			priv = 0;
			inter = 0;
			break;
		case ']': st = S_OSC; osc_n = 0; str_n = 0; break;
		case 'P': case 'X': case '^': case '_': st = S_STRING; str_n = 0; break;
		case '(': case ')': case '*': case '+': case '#': case '%':
			st = S_CHARSET;
			break;
		case '7': save_cursor(); break;
		case '8': restore_cursor(); break;
		case 'D': line_feed(); break;
		case 'E': cx = 0; line_feed(); break;
		case 'M': reverse_index(); break;
		case 'c': hard_reset(); break;
		default: break;              /* =, > (keypad modes) and the rest */
	}
}

static void control(int c)
{
	switch(c)
	{
		case 7: break;
		case 8:
			if(wrap_next) wrap_next = 0;
			else if(cx > 0) cx--;
			break;
		case 9:
			cx = (cx / 8 + 1) * 8;
			if(cx >= cols) cx = cols - 1;
			wrap_next = 0;
			break;
		case 10: case 11: case 12:
			line_feed();
			wrap_next = 0;
			break;
		case 13:
			cx = 0;
			wrap_next = 0;
			break;
		case 27: st = S_ESC; break;
		default: break;
	}
}

/* -l: what the shell printed, as text. */
static char tr_buf[READ_CHUNK];
static int  tr_n;

static void tr_put(int c)
{
	if(!transcript)
		return;
	if(tr_n >= (int)sizeof tr_buf)
	{
		write(1, tr_buf, (size_t)tr_n);
		tr_n = 0;
	}
	tr_buf[tr_n++] = (char)c;
}

static void tr_flush(void)
{
	if(tr_n > 0)
		write(1, tr_buf, (size_t)tr_n);
	tr_n = 0;
}

static void text(unsigned char c)
{
	int i;

	/* UTF-8, or a CP437 byte. */
	if(u8_left > 0)
	{
		if((c & 0xC0) == 0x80)
		{
			u8 = (u8 << 6) | (c & 0x3F);
			u8_bytes[u8_n++] = c;
			if(--u8_left == 0)
			{
				put_char(to_cp437(u8));
				tr_put(to_cp437(u8));
			}
			return;
		}
		/* Not a continuation: what came so far was CP437. */
		for(i = 0; i < u8_n; i++)
		{
			put_char(u8_bytes[i]);
			tr_put(u8_bytes[i]);
		}
		u8_left = 0;
	}
	if(c >= 0xC2 && c <= 0xF4)
	{
		u8_left = (c >= 0xF0) ? 3 : (c >= 0xE0) ? 2 : 1;
		u8 = c & ((c >= 0xF0) ? 0x07 : (c >= 0xE0) ? 0x0F : 0x1F);
		u8_bytes[0] = c;
		u8_n = 1;
		return;
	}
	put_char(c);
	tr_put(c);
}

static void feed(unsigned char c)
{
	switch(st)
	{
		case S_TEXT:
			if(c < 32 || c == 127)
			{
				if(u8_left > 0)
				{
					int i;

					for(i = 0; i < u8_n; i++)
						put_char(u8_bytes[i]);
					u8_left = 0;
				}
				if(c == '\n')
					tr_put('\n');
				control(c);
			}
			else
				text(c);
			break;
		case S_ESC:
			esc(c);
			break;
		case S_CSI:
			if(c >= '0' && c <= '9')
			{
				if(npar == 0) npar = 1;
				if(par[npar - 1] < 10000)
					par[npar - 1] = par[npar - 1] * 10 + (c - '0');
			}
			else if(c == ';' || c == ':')
			{
				if(npar == 0) npar = 1;
				if(npar < 16)
					par[npar++] = 0;
			}
			else if(c == '?' || c == '>' || c == '=' || c == '<')
				priv = c;
			else if(c >= 0x20 && c <= 0x2F)
				inter = c;
			else if(c >= 0x40 && c <= 0x7E)
			{
				st = S_TEXT;
				csi(c);
			}
			else if(c == 27)
				st = S_ESC;
			else if(c == 0x18 || c == 0x1A)
				st = S_TEXT;             /* CAN, SUB: the sequence is off */
			else if(c < 32)
				control(c);
			break;
		/* In a string, CAN and SUB abandon it, as in any sequence (ECMA-48;
		*  xterm does the same), and ESC followed by anything but '\\' ends
		*  it and starts that escape sequence -- so ESC c resets a terminal
		*  stuck in an unterminated string. Before, an ESC inside DCS or APC
		*  only went back to swallowing. */
		case S_OSC:
			if(c == 7) { osc_done(); st = S_TEXT; }
			else if(c == 27) st = S_OSC_ESC;
			else if(c == 0x18 || c == 0x1A || ++str_n > STRING_MAX) st = S_TEXT;
			else if(osc_n < (int)sizeof osc - 1) osc[osc_n++] = (char)c;
			break;
		case S_OSC_ESC:
			osc_done();
			st = (c == '\\') ? S_TEXT : S_ESC;
			if(st == S_ESC) esc(c);
			break;
		case S_STRING:
			if(c == 27) st = S_STR_ESC;
			else if(c == 7 || c == 0x18 || c == 0x1A || ++str_n > STRING_MAX)
				st = S_TEXT;
			break;
		case S_STR_ESC:
			if(c == '\\')
				st = S_TEXT;
			else
				esc(c);              /* sets st itself */
			break;
		case S_CHARSET:
		default:
			st = S_TEXT;
			break;
	}
}

/* ------------------------------------------------------------------ */
/* The pty                                                             */
/* ------------------------------------------------------------------ */

static void flush_out(void)
{
	int n;

	while(out_n > 0 && master >= 0)
	{
		n = (int)write(master, out_buf, (size_t)out_n);
		if(n <= 0)
			return;              /* EAGAIN: on the next tick */
		memmove(out_buf, out_buf + n, (size_t)(out_n - n));
		out_n -= n;
	}
}

static void send(const char *s, int n)
{
	if(n > OUT_MAX - out_n)
		n = OUT_MAX - out_n;
	memcpy(out_buf + out_n, s, (size_t)n);
	out_n += n;
	flush_out();
}

static void reply(const char *s)
{
	send(s, (int)strlen(s));
}

/* Repaints what changed: the rows written to, and the cursor's old and
*  new place. */
static void damage(void)
{
	int y;

	if(cursor_was_y >= 0 && (cursor_was_x != cx || cursor_was_y != cy))
		touch(cursor_was_y);
	touch(cy);
	if(!dirty_any)
		return;
	for(y = 0; y < rows; y++)
	{
		if(!dirty[y])
			continue;
		tk_redraw_rect(0, PAD + y * CELL_H, tk_width(), CELL_H);
		dirty[y] = 0;
	}
	dirty_any = 0;
	cursor_was_x = cx;
	cursor_was_y = cy;
}

static void pty_read(void)
{
	static unsigned char buf[READ_CHUNK];
	int rounds;
	int n;
	int i;

	for(rounds = 0; rounds < READS_PER_TURN; rounds++)
	{
		n = (int)read(master, buf, sizeof buf);
		if(n == 0 || (n < 0 && errno != EAGAIN))
		{
			/* Every program on the slave has closed it. */
			tk_unwatch();
			ended = 1;
			break;
		}
		if(n < 0)
			break;
		if(view != 0)
		{
			view = 0;
			touch_all();
		}
		for(i = 0; i < n; i++)
			feed(buf[i]);
	}
	tr_flush();
	damage();
	if(ended)
		tk_quit();
}

static void set_winsize(void)
{
	struct winsize ws;

	ws.ws_row = (unsigned short)rows;
	ws.ws_col = (unsigned short)cols;
	ws.ws_xpixel = (unsigned short)(cols * CELL_W);
	ws.ws_ypixel = (unsigned short)(rows * CELL_H);
	if(master >= 0)
		ioctl(master, TIOCSWINSZ, &ws);
}

static int start_shell(void)
{
	struct winsize ws;
	tos_spawn_opts o;
	char *argv[2];
	int slave;
	int rc;

	memset(&ws, 0, sizeof ws);
	ws.ws_row = (unsigned short)rows;
	ws.ws_col = (unsigned short)cols;
	if(openpty(&master, &slave, 0, 0, &ws) != 0)
	{
		printf("term: no pseudo-terminal: %s\n", strerror(errno));
		return -1;
	}
	fcntl(master, F_SETFD, FD_CLOEXEC);
	fcntl(master, F_SETFL, O_NONBLOCK);

	setenv("TERM", "xterm-256color", 1);
	argv[0] = "sh";
	argv[1] = 0;
	memset(&o, 0, sizeof o);
	o.fd_in  = slave;
	o.fd_out = slave;
	o.fd_err = slave;
	o.flags  = TOS_SPAWN_SETSID;
	rc = tos_spawnv(SHELL, argv, environ, &o);
	close(slave);
	if(rc < 0)
	{
		printf("term: could not start %s: %s\n", SHELL, strerror(-rc));
		close(master);
		master = -1;
		return -1;
	}
	shell_pid = rc;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Keys                                                                */
/* ------------------------------------------------------------------ */

static void page(int dir)
{
	int max = alt_on ? 0 : sb_n;

	view += dir * (rows - 1);
	if(view < 0) view = 0;
	if(view > max) view = max;
	touch_all();
	damage();
}

static void on_keymod(int key, int mods)
{
	static const char *const fkeys[12] =
	{
		"\033OP", "\033OQ", "\033OR", "\033OS", "\033[15~", "\033[17~",
		"\033[18~", "\033[19~", "\033[20~", "\033[21~", "\033[23~", "\033[24~"
	};
	char buf[16];
	char ch;
	int m;

	if(key >= 0x100 && (mods & TOS_KMOD_SHIFT) &&
	   (key == TOS_KEY_PGUP || key == TOS_KEY_PGDN))
	{
		page(key == TOS_KEY_PGUP ? 1 : -1);
		return;
	}
	if(view != 0)
	{
		view = 0;
		touch_all();
		damage();
	}

	if(key < 0x100)
	{
		ch = (char)key;
		if(key == '\n') ch = '\r';
		if(key == '\b') ch = 127;
		send(&ch, 1);
		return;
	}

	/* xterm's modifier parameter: 1 + shift + 2 alt + 4 ctrl. */
	m = 1 + ((mods & TOS_KMOD_SHIFT) ? 1 : 0) + ((mods & TOS_KMOD_ALT) ? 2 : 0) +
	    ((mods & TOS_KMOD_CTRL) ? 4 : 0);

	if(key >= TOS_KEY_UP && key <= TOS_KEY_END)
	{
		static const char fin[6] = { 'A', 'B', 'D', 'C', 'H', 'F' };
		char f = fin[key - TOS_KEY_UP];

		if(m > 1)
			snprintf(buf, sizeof buf, "\033[1;%d%c", m, f);
		else
			snprintf(buf, sizeof buf, "\033%c%c", m_appkeys ? 'O' : '[', f);
		reply(buf);
		return;
	}
	if(key >= TOS_KEY_PGUP && key <= TOS_KEY_DEL)
	{
		static const int num[4] = { 5, 6, 2, 3 };
		int k = num[key - TOS_KEY_PGUP];

		if(m > 1)
			snprintf(buf, sizeof buf, "\033[%d;%d~", k, m);
		else
			snprintf(buf, sizeof buf, "\033[%d~", k);
		reply(buf);
		return;
	}
	if(key >= TOS_KEY_F1 && key < TOS_KEY_F1 + 12)
		reply(fkeys[key - TOS_KEY_F1]);

	/* Ctrl+Backspace: ^H, as xterm sends it -- plain Backspace is DEL
	*  above, so a program can tell the two apart (emacs, readline's
	*  backward-kill-word on some setups). Ctrl+Shift+Backspace never gets
	*  here; the desktop keeps it to leave. */
	if(key == TOS_KEY_BACKSPACE)
	{
		ch = 8;
		send(&ch, 1);
	}
}

/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

static void draw_glyph(gfx_surface *c, int x, int y, unsigned char ch,
                       gfx_color fg)
{
	const unsigned char *g = tk_font8x16[ch];
	unsigned char bits;
	int r;
	int bit;
	int run;

	if(ch == ' ' || ch == 0)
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

static void draw_cell(gfx_surface *c, int x, int y, const cell *k, int cur)
{
	gfx_color fg;
	gfx_color bg;
	int bg_def;

	cell_colours(k, &fg, &bg, &bg_def);
	if(cur && active)
	{
		gfx_color t = fg;

		fg = bg_def ? COL_BG_DEF : bg;
		bg = t;
		bg_def = 0;
	}
	if(!bg_def)
		gfx_fill_rect(c, x, y, CELL_W, CELL_H, bg);
	draw_glyph(c, x, y, k->ch, fg);
	if(k->fl & F_UNDER)
		gfx_hline(c, x, y + CELL_H - 2, CELL_W, fg);
	if(cur && !active)
		gfx_draw_rect(c, x, y, CELL_W, CELL_H, COL_FG_DEF);
}

/* The row at screen line y, scrollback included. */
static const cell *row_at(int y)
{
	int back = view - y;

	if(back > 0)
		return sb[(sb_first + sb_n - back) % SCROLLBACK];
	return scr[y - view];
}

static void on_paint(gfx_surface *c, const gfx_rect *body, int act)
{
	const cell *l;
	int y0;
	int y1;
	int y;
	int x;
	int ccx;

	active = act;
	(void)body;

	y0 = (c->clip.y - PAD) / CELL_H;
	y1 = (c->clip.y + c->clip.h - PAD + CELL_H - 1) / CELL_H;
	if(y0 < 0) y0 = 0;
	if(y1 > rows) y1 = rows;

	ccx = wrap_next ? cols - 1 : cx;
	for(y = y0; y < y1; y++)
	{
		l = row_at(y);
		for(x = 0; x < cols; x++)
			draw_cell(c, PAD + x * CELL_W, PAD + y * CELL_H, &l[x],
			          view == 0 && m_cursor && y == cy && x == ccx);
	}
}

/* ------------------------------------------------------------------ */
/* The window                                                          */
/* ------------------------------------------------------------------ */

static void on_resize(int w, int h)
{
	int nc = (w - 2 * PAD) / CELL_W;
	int nr = (h - 2 * PAD) / CELL_H;
	int y;

	if(nc < 2) nc = 2;
	if(nr < 2) nr = 2;
	if(nc > COLS_MAX) nc = COLS_MAX;
	if(nr > ROWS_MAX) nr = ROWS_MAX;

	/* Fewer rows: the top ones go up -- into the scrollback on the main
	*  screen, away on the alternate one -- so that the cursor's line stays
	*  on the screen. It is the screen being shown that moves, the one the
	*  cursor is on: with the alternate screen up (an editor, less), the
	*  main one used to be shifted by the alternate cursor's row instead,
	*  and the shell's lines came back cut and moved when it closed. */
	if(nr < rows && cy >= nr)
	{
		int n = cy - nr + 1;

		if(!alt_on)
			for(y = 0; y < n; y++)
				sb_push(scr_main[y]);
		memmove(scr[0], scr[n], sizeof(scr[0]) * (size_t)(rows - n));
		for(y = rows - n; y < ROWS_MAX; y++)
			clear_cells(scr[y], 0, COLS_MAX);
		cy -= n;
	}
	for(y = rows; y < nr; y++)
		clear_cells(scr[y], 0, COLS_MAX);
	if(nc > cols)
		for(y = 0; y < ROWS_MAX; y++)
		{
			clear_cells(scr_main[y], cols, nc);
			clear_cells(scr_alt[y], cols, nc);
		}

	cols = nc;
	rows = nr;
	if(cx >= cols) cx = cols - 1;
	if(cy >= rows) cy = rows - 1;
	top = 0;
	bot = rows - 1;
	wrap_next = 0;
	view = 0;
	set_winsize();
	touch_all();
	damage();
}

static void on_tick(int now)
{
	int st_;

	(void)now;
	flush_out();

	/* The shell has ended: the window goes too, even if a program it left
	*  running beside it still holds the terminal open. */
	if(shell_pid > 0 && waitpid(shell_pid, &st_, WNOHANG) == shell_pid)
	{
		shell_pid = 0;
		tk_quit();
	}
}

static tk_app app =
{
	"term", PAD * 2 + COLS_DEF * CELL_W, PAD * 2 + ROWS_DEF * CELL_H,
	TOS_WIN_F_DARK | TOS_WIN_F_ZOOM | TOS_WIN_F_KEYS, 100,
	on_paint, 0, 0, 0, 0, on_tick, on_resize,
	on_keymod, -1, pty_read
};

/* -l: what is still in the master, for a moment, once the window is gone. */
static void linger(void)
{
	tos_pollfd p;
	int quiet;
	int t0;
	int n;
	static unsigned char buf[READ_CHUNK];
	int i;

	t0 = now_ms();
	quiet = now_ms();
	while(!ended && now_ms() - t0 < LINGER_MS && now_ms() - quiet < QUIET_MS)
	{
		p.fd = master;
		p.events = TOS_POLLIN;
		p.revents = 0;
		if(tos_poll(&p, 1, 50) <= 0)
			continue;
		n = (int)read(master, buf, sizeof buf);
		if(n <= 0)
			break;
		for(i = 0; i < n; i++)
			feed(buf[i]);
		tr_flush();
		quiet = now_ms();
	}
}

int main(int argc, char **argv)
{
	int rc;
	int i;

	for(i = 1; i < argc; i++)
	{
		if(strcmp(argv[i], "-l") == 0)
			transcript = 1;
		else
		{
			printf("usage: term [-l]\n");
			return 2;
		}
	}

	hard_reset();
	if(start_shell() != 0)
		return 1;
	app.watch_fd = master;

	rc = tk_run(&app, "Terminal");

	if(transcript)
		linger();
	tr_flush();
	if(master >= 0)
		close(master);            /* the hang-up: SIGHUP to the session */
	if(shell_pid > 0)
		waitpid(shell_pid, 0, WNOHANG);
	return rc;
}
