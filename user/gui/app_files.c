/* TomatOS - gui: Files
*  Desc: The startup disk as a list: a toolbar with back and forward and
*        the folder's name, a sidebar of places, the entries with size and
*        kind, and a status bar with the count and the free space. It only
*        looks -- nothing is opened, moved or deleted from here.
*
*  WHAT A DIRECTORY COSTS TO READ. A folder is read with opendir() and
*  readdir(), which hand over the names -- long names, as the volume keeps
*  them -- and whether each is a folder (d_type). The size is not in a
*  directory record, so every file costs a stat() of its own, and stat()
*  looks its name up from the root again. That is fine once and wrong per
*  frame, so a folder is read ONCE when it is entered, into a fixed table,
*  and every repaint draws from the table. FILES_MAX entries are kept; a
*  folder with more says so in the status bar rather than pretending to be
*  shorter.
*
*  The list is sorted folders first and then by name, which ls does not
*  do -- ls streams, this has the whole folder in hand. Names compare
*  without regard to case, because FAT does too: a short name comes back
*  in capitals (HELLO.ELF) and a long one as it was typed (notizen.txt),
*  and a strict byte order would put every capitalised name above every
*  lower-case one. The kind of a file is its LAST extension, also without
*  regard to case, now that a name can have more than one dot.
*
*  SCROLLING has no wheel to come from (the kernel's mouse driver reads
*  three-byte packets), so it is the scroll bar: drag the thumb, or click
*  the track above or below it for a page.
*/
#include "ui.h"
#include <dirent.h>
#include <errno.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

/* The table is static and the names in it are as long as a FAT long name
*  can be: 128 x 264 bytes, 33 KiB of .bss, which is nothing beside the
*  back buffer. A path is as long as the kernel takes one (TOS_PATH_MAX). */
#define FILES_MAX     128
#define NAME_LEN      (TOS_NAME_MAX + 1)
#define PATH_LEN      TOS_PATH_MAX
#define HISTORY         8

#define SIZE_UNKNOWN  (~0ull)    /* stat() failed: shown as "--"          */

#define SIDEBAR_W     176
#define STATUS_H       26
#define HEAD_H         28
#define ROW_H          24
#define SCROLL_W       10

#define BTN_BACK_X     92        /* toolbar buttons, from the frame's left */
#define BTN_FWD_X     124
#define BTN_W          28
#define BTN_H          24
#define TITLE_X       166

typedef struct
{
	char               name[NAME_LEN];
	unsigned long long size;
	int                dir;
} fentry;

static fentry ents[FILES_MAX];
static int    n_ents;
static int    truncated;
static int    read_error;

static fentry places[8];         /* the root's folders, for the sidebar */
static int    n_places;

static char   path[PATH_LEN] = "/";
static char   hist[HISTORY][PATH_LEN];
static int    hist_n;
static int    hist_pos;

static int    selected = -1;
static int    scroll;            /* first row shown */
static int    btn_down = -1;     /* 0 back, 1 forward */
static int    thumb_drag = -1;   /* the pointer's offset into the thumb */
static char   free_text[24];


/* ------------------------------------------------------------------ */
/* Reading                                                             */
/* ------------------------------------------------------------------ */

/* Folders first, then by name without regard to case; two names that
*  differ only in case (FAT will not hold both, other file systems might)
*  fall back to the bytes, so the order does not depend on the order they
*  were read in. */
static int before(const fentry *a, const fentry *b)
{
	int c;

	if(a->dir != b->dir)
		return a->dir;
	c = strcasecmp(a->name, b->name);
	if(c == 0)
		c = strcmp(a->name, b->name);
	return c < 0;
}

/* dir/name into buf; 0 when it does not fit, which a name the kernel
*  handed out next to a path it accepted cannot quite rule out. */
static int join(char *buf, int size, const char *dir, const char *name)
{
	int n;

	if(strcmp(dir, "/") == 0)
		n = snprintf(buf, size, "/%s", name);
	else
		n = snprintf(buf, size, "%s/%s", dir, name);
	return n > 0 && n < size;
}

/* The folder's entries, sorted, at most max of them; -errno when the
*  folder cannot be opened, or fails before its first entry. A failure
*  later keeps what was read, as the end of the folder would. A file whose
*  stat() fails is listed without a size rather than left out: it IS in
*  the folder. */
static int read_dir(const char *p, fentry *out, int max, int dirs_only,
                    int *more)
{
	/* Static, like every buffer here that is sized by a path or a name. */
	static char full[PATH_LEN];
	static fentry t;
	struct dirent *de;
	struct stat st;
	DIR *d;
	int n = 0;
	int err;
	int j;

	*more = 0;
	d = opendir(p);
	if(d == 0)
		return -errno;

	for(;;)
	{
		errno = 0;
		de = readdir(d);
		if(de == 0)
		{
			err = errno;
			closedir(d);
			return (err != 0 && n == 0) ? -err : n;
		}
		if(strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
			continue;

		t.dir = (de->d_type == DT_DIR);
		t.size = t.dir ? 0 : SIZE_UNKNOWN;
		if(de->d_type == DT_UNKNOWN || (!t.dir && !dirs_only))
		{
			if(join(full, sizeof full, p, de->d_name) &&
			   stat(full, &st) == 0)
			{
				t.dir = S_ISDIR(st.st_mode);
				t.size = t.dir ? 0 : (unsigned long long)st.st_size;
			}
		}
		if(dirs_only && !t.dir)
			continue;
		if(n >= max)
		{
			*more = 1;
			break;
		}

		strlcpy(t.name, de->d_name, sizeof t.name);

		/* Insertion sort: a few dozen entries, read once. */
		for(j = n; j > 0 && before(&t, &out[j - 1]); j--)
			out[j] = out[j - 1];
		out[j] = t;
		n++;
	}

	closedir(d);
	return n;
}

/* The free space, in the units Finder uses; empty when nothing is
*  mounted, which statvfs() says as a volume of no blocks (or by failing:
*  without a volume there is no "/" to stat). */
static void read_free(void)
{
	struct statvfs fs;

	if(statvfs("/", &fs) != 0 || fs.f_blocks == 0)
	{
		free_text[0] = '\0';
		return;
	}
	fmt_size(free_text, sizeof free_text,
	         (unsigned long long)fs.f_bavail * fs.f_frsize);
}

static void load(void)
{
	int more;
	int n;

	n = read_dir(path, ents, FILES_MAX, 0, &more);
	read_error = (n < 0) ? n : 0;
	n_ents = (n < 0) ? 0 : n;
	truncated = more;

	n = read_dir("/", places, (int)(sizeof places / sizeof places[0]), 1,
	             &more);
	n_places = (n < 0) ? 0 : n;

	read_free();
	selected = -1;
	scroll = 0;
}

static void go(const char *p, int remember)
{
	strlcpy(path, p, sizeof path);
	if(remember)
	{
		if(hist_n == 0 || strcmp(hist[hist_pos], path) != 0)
		{
			if(hist_n > 0)
				hist_n = hist_pos + 1;
			if(hist_n == HISTORY)
			{
				memmove(hist[0], hist[1], (HISTORY - 1) * PATH_LEN);
				hist_n--;
			}
			strlcpy(hist[hist_n], path, PATH_LEN);
			hist_pos = hist_n;
			hist_n++;
		}
	}
	load();
	wm_damage(APP_FILES);
}

/* A folder whose path would not fit is not entered at all: entering a
*  truncated path would show some other folder, or none, under its name. */
static void enter(const char *name)
{
	static char p[PATH_LEN];

	if(join(p, sizeof p, path, name))
		go(p, 1);
}

static void back(void)
{
	if(hist_pos > 0)
	{
		hist_pos--;
		go(hist[hist_pos], 0);
	}
}

static void forward(void)
{
	if(hist_pos + 1 < hist_n)
	{
		hist_pos++;
		go(hist[hist_pos], 0);
	}
}

void files_open(void)
{
	hist_n = 0;
	hist_pos = 0;
	go("/", 1);
}

void files_show(const char *p)
{
	wm_open(APP_FILES);
	if(strcmp(path, p) != 0)
		go(p, 1);
}


/* ------------------------------------------------------------------ */
/* Geometry                                                            */
/* ------------------------------------------------------------------ */

static void list_rect(const gfx_rect *b, gfx_rect *r)
{
	r->x = b->x + SIDEBAR_W;
	r->y = b->y + HEAD_H;
	r->w = b->w - SIDEBAR_W;
	r->h = b->h - HEAD_H - STATUS_H;
}

static int rows_visible(const gfx_rect *b)
{
	int h = b->h - HEAD_H - STATUS_H;

	return (h > 0) ? h / ROW_H : 0;
}

static int max_scroll(const gfx_rect *b)
{
	int m = n_ents - rows_visible(b);

	return (m > 0) ? m : 0;
}

/* The thumb, or w == 0 when everything fits. */
static void thumb_rect(const gfx_rect *b, gfx_rect *t)
{
	gfx_rect l;
	int vis = rows_visible(b);
	int h;

	list_rect(b, &l);
	t->w = 0;
	if(n_ents <= vis || vis <= 0)
		return;

	h = l.h * vis / n_ents;
	if(h < 24)
		h = 24;
	t->x = l.x + l.w - SCROLL_W - 2;
	t->w = SCROLL_W - 2;
	t->h = h;
	t->y = l.y + (l.h - h) * scroll / max_scroll(b);
}

/* Whether the name ends in ext (".elf"), in any case. The last dot
*  counts: "notes.2024.txt" is text. A name that is nothing but its
*  extension (".txt") is a hidden file on other systems and nothing in
*  particular here, so the dot has to have something before it. */
static int has_ext(const char *name, const char *ext)
{
	const char *dot = strrchr(name, '.');

	return dot != 0 && dot != name && strcasecmp(dot, ext) == 0;
}

static const char *kind_of(const fentry *e)
{
	if(e->dir)
		return S(STR_F_FOLDER);
	if(has_ext(e->name, ".elf"))
		return S(STR_F_PROGRAM);
	if(has_ext(e->name, ".txt"))
		return S(STR_F_TEXT);
	return S(STR_F_DOCUMENT);
}

static const gfx_image *icon_of(const fentry *e)
{
	if(e->dir)
		return &img_folder16;
	if(has_ext(e->name, ".elf"))
		return &img_program16;
	return &img_document16;
}

static const char *folder_title(void)
{
	static char label[20];
	const char *slash;

	if(strcmp(path, "/") == 0)
	{
		desk_volume_label(label, sizeof label);
		return label[0] ? label : "/";
	}
	slash = path + strlen(path);
	while(slash > path && slash[-1] != '/')
		slash--;
	return slash;
}


/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

void files_paint_bar(gfx_surface *c, const gfx_rect *bar, int active)
{
	int cy = bar->y + bar->h / 2;
	int i;
	int on;
	int x;
	gfx_color ink = active ? COL_TEXT : COL_TEXT3;

	for(i = 0; i < 2; i++)
	{
		x = bar->x + (i ? BTN_FWD_X : BTN_BACK_X);
		on = i ? (hist_pos + 1 < hist_n) : (hist_pos > 0);
		if(btn_down == i)
			gfx_fill_rrect(c, x, cy - BTN_H / 2, BTN_W, BTN_H, 6,
			               COL_BLACK, 26);
		gfx_draw_mask(c, x + (BTN_W - 12) / 2, cy - 6,
		              i ? &mask_forward : &mask_back, ink, on ? 230 : 70);
	}

	gfx_font_text_fit(c, gfx_font_get(GFX_FONT_UI_BOLD), bar->x + TITLE_X, cy + 5,
	                  folder_title(), bar->w - TITLE_X - 16, ink);
}

static void paint_sidebar(gfx_surface *c, const gfx_rect *b, int active)
{
	static char p[PATH_LEN];
	char label[20];
	int y = b->y + 14;
	int i;
	int on;

	if(!clip_hits(c, b->x, b->y, SIDEBAR_W, b->h - STATUS_H))
		return;

	gfx_fill_rect_a(c, b->x, b->y, SIDEBAR_W, b->h - STATUS_H, COL_SIDEBAR,
	                255);
	gfx_fill_rect_a(c, b->x + SIDEBAR_W - 1, b->y, 1, b->h - STATUS_H,
	                COL_BLACK, 22);

	gfx_font_text(c, gfx_font_get(GFX_FONT_SMALL), b->x + 14, y + 11, S(STR_F_LOCATIONS),
	              COL_TEXT3);
	y += 20;

	desk_volume_label(label, sizeof label);
	for(i = -1; i < n_places; i++)
	{
		if(i < 0)
			on = strcmp(path, "/") == 0;
		else
		{
			snprintf(p, sizeof p, "/%s", places[i].name);
			on = strcmp(path, p) == 0;
		}
		if(on)
			gfx_fill_rrect(c, b->x + 8, y, SIDEBAR_W - 16, 26, 6, COL_BLACK,
			               active ? 26 : 16);
		gfx_draw_image(c, b->x + 16, y + 5,
		               i < 0 ? &img_disk16 : &img_folder16, 255, 0);
		gfx_font_text_fit(c, gfx_font_get(GFX_FONT_UI), b->x + 40, y + 17,
		                  i < 0 ? label : places[i].name,
		                  SIDEBAR_W - 52, COL_TEXT);
		y += 28;
	}
}

static void paint_list(gfx_surface *c, const gfx_rect *b, int active)
{
	gfx_rect l;
	gfx_rect t;
	gfx_rect saved;
	char size[24];
	int size_r;
	int kind_x;
	int name_w;
	int vis;
	int i;
	int y;
	int sel;
	gfx_color ink;
	gfx_color ink2;
	const fentry *e;

	list_rect(b, &l);
	size_r = l.x + l.w - 170;
	kind_x = l.x + l.w - 150;
	name_w = size_r - 70 - (l.x + 34);

	/* The column headings. */
	if(clip_hits(c, l.x, b->y, l.w, HEAD_H))
	{
		gfx_font_text(c, gfx_font_get(GFX_FONT_SMALL), l.x + 34, b->y + 18, S(STR_F_NAME),
		              COL_TEXT2);
		text_right(c, gfx_font_get(GFX_FONT_SMALL), size_r, b->y + 18, S(STR_F_SIZE),
		           COL_TEXT2);
		gfx_font_text(c, gfx_font_get(GFX_FONT_SMALL), kind_x, b->y + 18, S(STR_F_KIND),
		              COL_TEXT2);
		gfx_fill_rect_a(c, l.x, b->y + HEAD_H - 1, l.w, 1, COL_BLACK, 22);
		gfx_fill_rect_a(c, size_r + 10, b->y + 6, 1, HEAD_H - 12,
		                COL_BLACK, 26);
		gfx_fill_rect_a(c, kind_x - 10, b->y + 6, 1, HEAD_H - 12,
		                COL_BLACK, 26);
	}

	gfx_clip_get(c, &saved);
	gfx_clip_intersect(c, l.x, l.y, l.w, l.h);

	if(n_ents == 0)
	{
		text_centre(c, gfx_font_get(GFX_FONT_UI), l.x + l.w / 2, l.y + l.h / 2,
		            S(read_error ? STR_F_UNREADABLE : STR_F_EMPTY),
		            COL_TEXT3);
	}

	vis = rows_visible(b) + 1;
	for(i = 0; i < vis && scroll + i < n_ents; i++)
	{
		e = &ents[scroll + i];
		y = l.y + i * ROW_H;
		if(!clip_hits(c, l.x, y, l.w, ROW_H))
			continue;

		sel = (scroll + i == selected);
		ink = COL_TEXT;
		ink2 = COL_TEXT2;
		if(sel)
		{
			gfx_fill_rrect(c, l.x + 6, y, l.w - 12 - SCROLL_W, ROW_H, 5,
			               active ? COL_ACCENT : COL_ACCENT_DIM, 255);
			if(active)
				ink = ink2 = COL_WHITE;
		}
		else if((scroll + i) & 1)
		{
			gfx_fill_rrect(c, l.x + 6, y, l.w - 12 - SCROLL_W, ROW_H, 5,
			               0xF4F4F6, 255);
		}

		gfx_draw_image(c, l.x + 12, y + 4, icon_of(e), 255, 0);
		gfx_font_text_fit(c, gfx_font_get(GFX_FONT_UI), l.x + 34, y + 16, e->name, name_w,
		                  ink);
		if(e->dir || e->size == SIZE_UNKNOWN)
			strlcpy(size, "--", sizeof size);
		else
			fmt_size(size, sizeof size, e->size);
		text_right(c, gfx_font_get(GFX_FONT_UI), size_r, y + 16, size, ink2);
		gfx_font_text_fit(c, gfx_font_get(GFX_FONT_UI), kind_x, y + 16, kind_of(e),
		                  l.x + l.w - kind_x - 16, ink2);
	}

	thumb_rect(b, &t);
	if(t.w > 0)
		gfx_fill_rrect(c, t.x, t.y, t.w, t.h, t.w / 2, COL_BLACK,
		               thumb_drag >= 0 ? 130 : 90);

	gfx_clip_set(c, saved.x, saved.y, saved.w, saved.h);
}

void files_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	char text[64];
	int sy = b->y + b->h - STATUS_H;

	paint_sidebar(c, b, active);
	paint_list(c, b, active);

	/* The status bar, along the rounded bottom edge. */
	if(clip_hits(c, b->x, sy, b->w, STATUS_H))
	{
		wm_fill_frame(c, APP_FILES, b->x, sy, b->w, STATUS_H, 0xF7F7F7, 255);
		gfx_fill_rect_a(c, b->x, sy, b->w, 1, COL_BLACK, 22);
		if(free_text[0] == '\0')
			strlcpy(text, S(STR_F_NO_VOLUME), sizeof text);
		else if(n_ents == 1 && !truncated)
			snprintf(text, sizeof text, S(STR_F_ITEM), free_text);
		else
			snprintf(text, sizeof text, S(STR_F_ITEMS), n_ents, free_text);
		text_centre(c, gfx_font_get(GFX_FONT_SMALL), b->x + b->w / 2, sy + 17, text,
		            COL_TEXT2);
	}
}


/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */

static void set_scroll(const gfx_rect *b, int s)
{
	s = clampi(s, 0, max_scroll(b));
	if(s != scroll)
	{
		scroll = s;
		wm_damage_body(APP_FILES);
	}
}

int files_bar_press(int x, int y)
{
	const app_desc *d = app_get(APP_FILES);
	int cy = d->bar_h / 2;

	if(y < cy - BTN_H / 2 || y >= cy + BTN_H / 2)
		return 0;
	if(x >= BTN_BACK_X && x < BTN_BACK_X + BTN_W)
		btn_down = 0;
	else if(x >= BTN_FWD_X && x < BTN_FWD_X + BTN_W)
		btn_down = 1;
	else
		return 0;

	wm_damage_bar(APP_FILES);
	if(btn_down == 0)
		back();
	else
		forward();
	return 1;
}

static void sidebar_press(int y)
{
	static char p[PATH_LEN];
	int i = (y - 34) / 28 - 1;

	if(y < 34 || i >= n_places)
		return;
	if(i < 0)
		go("/", 1);
	else
	{
		snprintf(p, sizeof p, "/%s", places[i].name);
		go(p, 1);
	}
}

void files_press(int x, int y, int clicks)
{
	gfx_rect b;
	gfx_rect l;
	gfx_rect t;
	int row;

	wm_body(APP_FILES, &b);
	x += b.x;
	y += b.y;

	if(btn_down >= 0)
	{
		btn_down = -1;
		wm_damage_bar(APP_FILES);
	}

	if(x < b.x + SIDEBAR_W)
	{
		if(y < b.y + b.h - STATUS_H)
			sidebar_press(y - b.y);
		return;
	}

	list_rect(&b, &l);
	if(!rect_has(&l, x, y))
		return;

	thumb_rect(&b, &t);
	if(t.w > 0 && x >= t.x - 2)
	{
		if(y >= t.y && y < t.y + t.h)
		{
			thumb_drag = y - t.y;
			wm_damage_body(APP_FILES);
		}
		else
		{
			set_scroll(&b, scroll + (y < t.y ? -1 : 1) * rows_visible(&b));
		}
		return;
	}

	row = scroll + (y - l.y) / ROW_H;
	if(row >= n_ents)
		row = -1;
	if(row != selected)
	{
		selected = row;
		wm_damage_body(APP_FILES);
	}
	if(clicks == 2 && row >= 0 && ents[row].dir)
		enter(ents[row].name);
}

void files_drag(int x, int y)
{
	gfx_rect b;
	gfx_rect l;
	gfx_rect t;
	int range;

	(void)x;
	if(thumb_drag < 0)
		return;

	wm_body(APP_FILES, &b);
	list_rect(&b, &l);
	thumb_rect(&b, &t);
	range = l.h - t.h;
	if(range <= 0)
		return;
	set_scroll(&b, ((y + b.y - thumb_drag - l.y) * max_scroll(&b) + range / 2)
	               / range);
}

void files_release(int x, int y)
{
	(void)x;
	(void)y;
	if(thumb_drag >= 0)
	{
		thumb_drag = -1;
		wm_damage_body(APP_FILES);
	}
	if(btn_down >= 0)
	{
		btn_down = -1;
		wm_damage_bar(APP_FILES);
	}
}

int files_key(int key)
{
	if(key == '\b')
	{
		back();
		return 1;
	}
	if(key == '\n' && selected >= 0 && selected < n_ents &&
	   ents[selected].dir)
	{
		enter(ents[selected].name);
		return 1;
	}
	return 0;
}
