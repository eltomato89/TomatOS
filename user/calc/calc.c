/* TomatOS - calc, the Calculator
*  Desc: The four operations, percent and sign, nine digits on the display,
*        round keys, and the keyboard as well as the mouse.
*
*  ------------------------------------------------------------------------
*  Numbers without floating point
*  ------------------------------------------------------------------------
*  This was written when user code had no floating point at all -- built
*  -mgeneral-regs-only, and the kernel did not save FPU state across task
*  switches. Programs have SSE2 now, and the calculator still does not use
*  it, because the constraint turned out to be an advantage: a calculator in
*  binary floating point
*  shows 0.1 + 0.2 as 0.30000000000000004 unless it is careful, and one in
*  DECIMAL cannot. So a number is a decimal mantissa and a power of ten --
*  m * 10^e, m a signed 64-bit integer -- and the arithmetic is the
*  arithmetic of school:
*
*    - addition lines the exponents up, by scaling the larger one's
*      mantissa up while it has room and rounding the smaller one's down
*      when it does not;
*    - multiplication multiplies mantissas cut to nine digits each, so the
*      product is under 10^18 and fits;
*    - division scales the dividend up to seventeen digits first and
*      divides the integers, rounding on the remainder.
*
*  Results keep fifteen significant digits and the display shows nine,
*  rounded. 64-bit multiplication is an inline instruction sequence on
*  i386, and 64-bit division is a call into libgcc (__udivdi3 and
*  friends), which every program links, so "/" and "%" are what they look
*  like.
*
*  ------------------------------------------------------------------------
*  What the keys do
*  ------------------------------------------------------------------------
*  As on the Mac and the phone: multiplication and division bind tighter
*  than addition and subtraction, so 2 + 3 x 4 = is 14; pressing = again
*  repeats the last operation; an operator pressed straight after another
*  replaces it; C clears the number being typed and AC everything; and %
*  after "+ n" or "- n" means n percent of what came before.
*
*  ------------------------------------------------------------------------
*  A program of its own
*  ------------------------------------------------------------------------
*  Until v0.9 this was a window of the desktop (user/gui/app_calc.c); now
*  it is /BIN/CALC.ELF with a window from the kernel, run by libtk's loop
*  (tomatos/tk.h). It asks for a dark window without a title
*  (TOS_WIN_F_DARK | TOS_WIN_F_NO_TITLE), which is how the desktop drew it
*  before, and says every result on the console as well ("calc: = 5"),
*  which is how the smoke test sees that the keys arrive.
*/
#include <stdio.h>
#include <string.h>
#include <tomatos/abi.h>
#include <tomatos/tk.h>
#include "strings_CALC.h"

#define KEY        54
#define GAP        12
#define DISP_H     96
#define MAX_DIGITS  9
#define KEEP_DIGITS 15

#define COL_KEY_DIGIT  0x505053
#define COL_KEY_FUNC   0x3B3B3E
#define COL_KEY_OP     0xFF9F0A

/* ------------------------------------------------------------------ */
/* Decimal numbers                                                     */
/* ------------------------------------------------------------------ */

typedef struct
{
	long long m;
	int       e;
} dnum;

static const unsigned long long p10[19] =
{
	1ull, 10ull, 100ull, 1000ull, 10000ull, 100000ull, 1000000ull,
	10000000ull, 100000000ull, 1000000000ull, 10000000000ull,
	100000000000ull, 1000000000000ull, 10000000000000ull,
	100000000000000ull, 1000000000000000ull, 10000000000000000ull,
	100000000000000000ull, 1000000000000000000ull
};

static int calc_err;
static tos_strtab calc_str = TOS_STRTAB_INIT(CALC);

/* The magnitude of v, LLONG_MIN included. Not called uabs(): GCC 15 knows
*  a built-in of that name (C2y's, unsigned int uabs(int)) and warns about
*  any other declaration of it. */
static unsigned long long mag(long long v)
{
	return v < 0 ? (unsigned long long)(-(v + 1)) + 1 : (unsigned long long)v;
}

static int ndigits(unsigned long long v)
{
	int n = 1;

	while(n < 19 && v >= p10[n])
		n++;
	return n;
}

/* m / 10^k, rounded half away from zero. */
static long long div_round(long long m, int k)
{
	unsigned long long a = mag(m);
	unsigned long long r;
	unsigned long long q;

	if(k <= 0)
		return m;
	if(k > 18)
		return 0;
	q = a / p10[k];
	r = a % p10[k];
	if(r * 2 >= p10[k])
		q++;
	return m < 0 ? -(long long)q : (long long)q;
}

static dnum norm(dnum d)
{
	int n;

	if(d.m == 0)
	{
		d.e = 0;
		return d;
	}

	n = ndigits(mag(d.m));
	if(n > KEEP_DIGITS)
	{
		d.m = div_round(d.m, n - KEEP_DIGITS);
		d.e += n - KEEP_DIGITS;
	}
	for(;;)
	{
		if(mag(d.m) % 10 != 0 || d.m == 0)
			break;
		d.m = div_round(d.m, 1);
		d.e++;
	}

	if(d.e + ndigits(mag(d.m)) > 100)
		calc_err = 1;
	if(d.e + ndigits(mag(d.m)) < -99)
	{
		d.m = 0;
		d.e = 0;
	}
	return d;
}

static dnum cut(dnum d, int digits)
{
	int n = ndigits(mag(d.m));

	if(n > digits)
	{
		d.m = div_round(d.m, n - digits);
		d.e += n - digits;
	}
	return norm(d);
}

static dnum d_add(dnum a, dnum b)
{
	dnum hi;
	dnum lo;
	dnum r;
	int k;

	if(a.m == 0)
		return b;
	if(b.m == 0)
		return a;

	hi = (a.e >= b.e) ? a : b;
	lo = (a.e >= b.e) ? b : a;
	k = hi.e - lo.e;

	while(k > 0 && mag(hi.m) < p10[17])
	{
		hi.m *= 10;
		hi.e--;
		k--;
	}
	if(k > 0)
	{
		lo.m = div_round(lo.m, k);
		lo.e += k;
	}

	r.m = hi.m + lo.m;
	r.e = hi.e;
	return norm(r);
}

static dnum d_neg(dnum a)
{
	a.m = -a.m;
	return a;
}

static dnum d_mul(dnum a, dnum b)
{
	dnum r;

	a = cut(a, 9);
	b = cut(b, 9);
	r.m = a.m * b.m;
	r.e = a.e + b.e;
	return norm(r);
}

static dnum d_div(dnum a, dnum b)
{
	unsigned long long q;
	unsigned long long rem;
	unsigned long long den;
	dnum r;

	if(b.m == 0)
	{
		calc_err = 1;
		r.m = 0;
		r.e = 0;
		return r;
	}
	if(a.m == 0)
		return a;

	b = cut(b, 9);
	den = mag(b.m);
	while(mag(a.m) < p10[17])
	{
		a.m *= 10;
		a.e--;
	}

	q = mag(a.m) / den;
	rem = mag(a.m) % den;
	if(rem * 2 >= den)
		q++;

	r.m = ((a.m < 0) != (b.m < 0)) ? -(long long)q : (long long)q;
	r.e = a.e - b.e;
	return norm(r);
}

static dnum apply(dnum a, int op, dnum b)
{
	switch(op)
	{
		case '+': return d_add(a, b);
		case '-': return d_add(a, d_neg(b));
		case '*': return d_mul(a, b);
		case '/': return d_div(a, b);
	}
	return b;
}

static dnum d_int(long long v)
{
	dnum d;

	d.m = v;
	d.e = 0;
	return norm(d);
}


/* ------------------------------------------------------------------ */
/* The display text                                                    */
/* ------------------------------------------------------------------ */

/* Appends the integer digits in s[0..n) to out with the locale's group
*  separator every three digits from the right. */
static void put_grouped(char *out, int size, const char *s, int n)
{
	const char *sep = tk_group_sep();
	int len = strlen(out);
	int i;

	for(i = 0; i < n && len < size - 4; i++)
	{
		if(i > 0 && (n - i) % 3 == 0)
		{
			strlcpy(out + len, sep, size - len);
			len = strlen(out);
		}
		out[len++] = s[i];
		out[len] = '\0';
	}
}

static void format(dnum v, char *out, int size)
{
	char dig[24];
	char tmp[8];
	int n;
	int lead;
	int intn;
	int i;

	out[0] = '\0';
	if(calc_err)
	{
		strlcpy(out, tos_str(&calc_str, STR_CALC_ERROR), size);
		return;
	}

	v = cut(v, MAX_DIGITS);
	if(v.m == 0)
	{
		strlcpy(out, "0", size);
		return;
	}

	n = snprintf(dig, sizeof dig, "%llu", mag(v.m));
	lead = n - 1 + v.e;              /* the power of ten of the first digit */
	if(v.m < 0)
		strlcpy(out, "-", size);

	if(lead >= MAX_DIGITS || lead < -(MAX_DIGITS - 1))
	{
		/* 1.2345e12 */
		i = strlen(out);
		out[i++] = dig[0];
		out[i] = '\0';
		if(n > 1)
		{
			strlcpy(out + i, tk_dec_sep(), size - i);
			i = strlen(out);
			strlcpy(out + i, dig + 1, size - i);
		}
		snprintf(tmp, sizeof tmp, "e%d", lead);
		i = strlen(out);
		strlcpy(out + i, tmp, size - i);
		return;
	}

	if(v.e >= 0)
	{
		/* An integer: the digits and e zeros, grouped. */
		for(i = 0; i < v.e && n < (int)sizeof dig - 1; i++)
			dig[n++] = '0';
		dig[n] = '\0';
		put_grouped(out, size, dig, n);
		return;
	}

	intn = n + v.e;                  /* digits before the point */
	if(intn > 0)
		put_grouped(out, size, dig, intn);
	else
		put_grouped(out, size, "0", 1);

	i = strlen(out);
	strlcpy(out + i, tk_dec_sep(), size - i);
	i = strlen(out);
	for(; intn < 0 && i < size - 2; intn++)
		out[i++] = '0';
	out[i] = '\0';
	strlcpy(out + i, dig + (intn > 0 ? intn : 0), size - i);
}


/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

typedef struct
{
	dnum sum;
	int  sum_op;           /* '+', '-' or 0 */
	dnum prod;
	int  prod_op;          /* '*', '/' or 0 */
	dnum shown;            /* what the display holds when not typing */
} calc_state;

static calc_state st;
static calc_state before_op;     /* to undo an operator replaced by another */
static char  entry[16];          /* what is being typed, "" when nothing  */
static int   typing;
static int   pending_op;         /* the operator key lit up, 0 for none   */
static int   last_op;
static dnum  last_val;
static int   pressed = -1;
static int   pressed_inside;

static dnum parse_entry(void)
{
	dnum d;
	const char *p = entry;
	int neg = 0;
	int frac = -1;

	d.m = 0;
	d.e = 0;
	if(*p == '-')
	{
		neg = 1;
		p++;
	}
	for(; *p; p++)
	{
		if(*p == '.')
		{
			frac = 0;
			continue;
		}
		d.m = d.m * 10 + (*p - '0');
		if(frac >= 0)
			frac++;
	}
	if(frac > 0)
		d.e = -frac;
	if(neg)
		d.m = -d.m;
	return norm(d);
}

static dnum current(void)
{
	return typing ? parse_entry() : st.shown;
}

static void reset_all(void)
{
	memset(&st, 0, sizeof st);
	entry[0] = '\0';
	typing = 0;
	pending_op = 0;
	last_op = 0;
	calc_err = 0;
}



/* ------------------------------------------------------------------ */
/* Keys                                                                */
/* ------------------------------------------------------------------ */

enum
{
	K_CLEAR, K_NEG, K_PCT, K_DIV,
	K_7, K_8, K_9, K_MUL,
	K_4, K_5, K_6, K_SUB,
	K_1, K_2, K_3, K_ADD,
	K_0, K_DOT, K_EQ,
	K_COUNT
};

static const char key_digit[K_COUNT] =
{
	0, 0, 0, 0,  '7', '8', '9', 0,  '4', '5', '6', 0,  '1', '2', '3', 0,
	'0', 0, 0
};

static int key_op(int k)
{
	switch(k)
	{
		case K_DIV: return '/';
		case K_MUL: return '*';
		case K_SUB: return '-';
		case K_ADD: return '+';
	}
	return 0;
}

/* Key k's rectangle relative to the body. Row 5 holds a wide 0, the
*  point and =. */
static void key_rect(int k, gfx_rect *r)
{
	int col;
	int row;

	if(k >= K_0)
	{
		row = 4;
		col = (k == K_0) ? 0 : (k == K_DOT ? 2 : 3);
	}
	else
	{
		row = k / 4;
		col = k % 4;
	}
	r->x = GAP + col * (KEY + GAP);
	r->y = DISP_H + row * (KEY + GAP);
	r->w = (k == K_0) ? 2 * KEY + GAP : KEY;
	r->h = KEY;
}

static int key_at(int x, int y)
{
	gfx_rect r;
	int k;

	for(k = 0; k < K_COUNT; k++)
	{
		key_rect(k, &r);
		if(rect_has(&r, x, y))
			return k;
	}
	return -1;
}

static void damage_all(void)
{
	tk_redraw();
}

static void press_digit(char ch)
{
	int n = 0;
	const char *p;

	if(calc_err)
		reset_all();
	if(!typing)
	{
		entry[0] = '\0';
		typing = 1;
	}
	for(p = entry; *p; p++)
		if(*p >= '0' && *p <= '9')
			n++;

	if(ch == '.')
	{
		if(strchr(entry, '.'))
			return;
		if(entry[0] == '\0' || strcmp(entry, "-") == 0)
			strlcpy(entry + strlen(entry), "0", sizeof entry - strlen(entry));
	}
	else
	{
		if(n >= MAX_DIGITS)
			return;
		/* A lone 0 is replaced, not extended: "007" is not a number. */
		if(strcmp(entry, "0") == 0 || strcmp(entry, "-0") == 0)
			entry[strlen(entry) - 1] = '\0';
	}

	n = strlen(entry);
	if(n < (int)sizeof entry - 1)
	{
		entry[n] = ch;
		entry[n + 1] = '\0';
	}
	pending_op = 0;
}

static void press_op(int op)
{
	dnum v;
	dnum t;

	if(calc_err)
		return;

	/* An operator straight after another replaces it. */
	if(!typing && pending_op)
		st = before_op;
	before_op = st;

	v = current();
	if(op == '*' || op == '/')
	{
		st.prod = st.prod_op ? apply(st.prod, st.prod_op, v) : v;
		st.prod_op = op;
		st.shown = st.prod;
	}
	else
	{
		t = st.prod_op ? apply(st.prod, st.prod_op, v) : v;
		st.prod_op = 0;
		st.sum = st.sum_op ? apply(st.sum, st.sum_op, t) : t;
		st.sum_op = op;
		st.shown = st.sum;
	}
	typing = 0;
	pending_op = op;
}

/* The result on the console too: what the smoke test reads to know that
*  the keys it typed arrived and were understood. */
static void say_result(void)
{
	char text[48];

	format(st.shown, text, sizeof text);
	printf("calc: = %s\n", text);
}

static void press_equals(void)
{
	dnum v;
	dnum t;

	if(calc_err)
		return;

	v = current();
	if(st.sum_op || st.prod_op)
	{
		t = st.prod_op ? apply(st.prod, st.prod_op, v) : v;
		st.shown = st.sum_op ? apply(st.sum, st.sum_op, t) : t;
		last_op = st.prod_op ? st.prod_op : st.sum_op;
		last_val = v;
		st.sum_op = 0;
		st.prod_op = 0;
	}
	else if(last_op)
	{
		st.shown = apply(v, last_op, last_val);
	}
	else
	{
		st.shown = v;
	}
	typing = 0;
	pending_op = 0;
	say_result();
}

static void press_percent(void)
{
	dnum v = current();
	dnum hundred = d_int(100);

	if(calc_err)
		return;
	if(st.sum_op && !st.prod_op)
		v = d_div(d_mul(st.sum, v), hundred);
	else
		v = d_div(v, hundred);
	st.shown = v;
	typing = 0;
}

static void press_negate(void)
{
	int n;

	if(calc_err)
		return;
	if(typing)
	{
		n = strlen(entry);
		if(entry[0] == '-')
			memmove(entry, entry + 1, n);
		else if(n < (int)sizeof entry - 1)
		{
			memmove(entry + 1, entry, n + 1);
			entry[0] = '-';
		}
	}
	else
	{
		st.shown = d_neg(st.shown);
	}
}

/* C while something is being typed, AC otherwise -- and the key says
*  which it is going to be. */
static int clear_is_c(void)
{
	return typing && entry[0] != '\0' && strcmp(entry, "0") != 0;
}

static void press_clear(void)
{
	if(clear_is_c())
		strlcpy(entry, "0", sizeof entry);
	else
		reset_all();
}

static void press_back(void)
{
	int n;

	if(!typing)
		return;
	n = strlen(entry);
	if(n > 0)
		entry[n - 1] = '\0';
	if(entry[0] == '\0' || strcmp(entry, "-") == 0)
		strlcpy(entry, "0", sizeof entry);
}

static void activate(int k)
{
	if(key_digit[k])
		press_digit(key_digit[k]);
	else if(k == K_DOT)
		press_digit('.');
	else if(key_op(k))
		press_op(key_op(k));
	else if(k == K_EQ)
		press_equals();
	else if(k == K_PCT)
		press_percent();
	else if(k == K_NEG)
		press_negate();
	else if(k == K_CLEAR)
		press_clear();
	damage_all();
}

static void calc_press(int x, int y, int clicks)
{
	(void)clicks;
	pressed = key_at(x, y);
	pressed_inside = 1;
	if(pressed >= 0)
		damage_all();
}

static void calc_drag(int x, int y)
{
	int inside;

	if(pressed < 0)
		return;
	inside = key_at(x, y) == pressed;
	if(inside != pressed_inside)
	{
		pressed_inside = inside;
		damage_all();
	}
}

static void calc_release(int x, int y)
{
	int k = pressed;

	pressed = -1;
	if(k < 0)
		return;
	if(key_at(x, y) == k)
		activate(k);
	damage_all();
}

static int calc_key(int key)
{
	int k = -1;

	if(key >= '0' && key <= '9')
	{
		press_digit((char)key);
		damage_all();
		return 1;
	}
	switch(key)
	{
		case '.': case ',':          k = K_DOT;   break;
		case '+':                    k = K_ADD;   break;
		case '-':                    k = K_SUB;   break;
		case '*': case 'x': case 'X': k = K_MUL;  break;
		case '/': case ':':          k = K_DIV;   break;
		case '=': case '\n':         k = K_EQ;    break;
		case '%':                    k = K_PCT;   break;
		case 'c': case 'C':          k = K_CLEAR; break;
		case '\b':
			press_back();
			damage_all();
			return 1;
	}
	if(k < 0)
		return 0;
	activate(k);
	return 1;
}


/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

static const char *key_label(int k)
{
	switch(k)
	{
		case K_CLEAR: return clear_is_c() ? "C" : "AC";
		case K_NEG:   return "\xC2\xB1";            /* ± */
		case K_PCT:   return "%";
		case K_DIV:   return "\xC3\xB7";            /* ÷ */
		case K_MUL:   return "\xC3\x97";            /* × */
		case K_SUB:   return "\xE2\x88\x92";        /* − */
		case K_ADD:   return "+";
		case K_DOT:   return tk_dec_sep();
		case K_EQ:    return "=";
	}
	return 0;
}

static void entry_text(char *out, int size)
{
	const char *dot = strchr(entry, '.');
	const char *p = entry;
	int intn;

	out[0] = '\0';
	if(*p == '-')
	{
		strlcpy(out, "-", size);
		p++;
	}
	intn = dot ? (int)(dot - p) : (int)strlen(p);
	if(intn == 0)
		put_grouped(out, size, "0", 1);
	else
		put_grouped(out, size, p, intn);
	if(dot)
	{
		intn = strlen(out);
		strlcpy(out + intn, tk_dec_sep(), size - intn);
		intn = strlen(out);
		strlcpy(out + intn, dot + 1, size - intn);
	}
}

static void calc_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	char text[48];
	char ch[2];
	const gfx_font *f;
	const char *label;
	gfx_rect r;
	gfx_color bg;
	gfx_color ink;
	int k;
	int op;
	int w;
	int lit;

	(void)active;

	/* The display. */
	if(typing && !calc_err)
		entry_text(text, sizeof text);
	else
		format(st.shown, text, sizeof text);

	f = gfx_font_get(GFX_FONT_DISPLAY);
	w = gfx_font_width(f, text);
	if(w > b->w - 2 * GAP - 6)
	{
		f = gfx_font_get(GFX_FONT_DISPLAY_S);
		w = gfx_font_width(f, text);
	}
	gfx_font_text_fit(c, f, b->x + b->w - GAP - 6 - w, b->y + DISP_H - 22,
	                  text, b->w - 2 * GAP - 6, COL_WHITE);

	/* The keys. */
	for(k = 0; k < K_COUNT; k++)
	{
		key_rect(k, &r);
		r.x += b->x;
		r.y += b->y;
		if(!clip_hits(c, r.x, r.y, r.w, r.h))
			continue;

		op = key_op(k);
		lit = op && op == pending_op && !typing;
		if(op || k == K_EQ)
			bg = COL_KEY_OP;
		else if(k == K_CLEAR || k == K_NEG || k == K_PCT)
			bg = COL_KEY_FUNC;
		else
			bg = COL_KEY_DIGIT;
		ink = COL_WHITE;
		if(lit)
		{
			bg = COL_WHITE;
			ink = COL_KEY_OP;
		}

		gfx_fill_rrect(c, r.x, r.y, r.w, r.h, KEY / 2, bg, 255);
		if(k == pressed && pressed_inside)
			gfx_fill_rrect(c, r.x, r.y, r.w, r.h, KEY / 2, COL_WHITE, 70);

		if(key_digit[k])
		{
			ch[0] = key_digit[k];
			ch[1] = '\0';
			label = ch;
			f = gfx_font_get(GFX_FONT_BUTTON);
		}
		else
		{
			label = key_label(k);
			f = (op || k == K_EQ) ? gfx_font_get(GFX_FONT_OP) : gfx_font_get(GFX_FONT_BUTTON);
		}

		/* Centred on the cap height, so that a digit and an operator sit
		*  on the same optical middle. The wide 0 keeps its label over the
		*  left half, where it would be on a round key. */
		w = gfx_font_width(f, label);
		if(k == K_0)
			gfx_font_text(c, f, r.x + KEY / 2 - w / 2,
			              r.y + (r.h + f->cap_height) / 2, label, ink);
		else if(op || k == K_EQ)
			gfx_font_text(c, f, r.x + (r.w - w) / 2,
			              r.y + r.h / 2 + f->x_height / 2 + 2, label, ink);
		else
			gfx_font_text(c, f, r.x + (r.w - w) / 2,
			              r.y + (r.h + f->cap_height) / 2, label, ink);
	}
}


/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
	tk_app app;

	(void)argc;
	(void)argv;

	tos_strtab_load(&calc_str, 0);
	reset_all();

	memset(&app, 0, sizeof app);
	app.name    = "calc";
	app.w       = 276;
	app.h       = 426;
	app.flags   = TOS_WIN_F_DARK | TOS_WIN_F_NO_TITLE;
	app.paint   = calc_paint;
	app.press   = calc_press;
	app.drag    = calc_drag;
	app.release = calc_release;
	app.key     = calc_key;
	return tk_run(&app, tos_str(&calc_str, STR_CALC_TITLE));
}
