/* TomatOS - gui: other programs' windows
*  Desc: The desktop's side of windows for programs: learning that one
*        exists, showing what the program drew, and handing it what the user
*        does to it.
*
*  ------------------------------------------------------------------------
*  What the kernel does and what is left here
*  ------------------------------------------------------------------------
*  A program asks the kernel for a window (src/kernel/syswin.c) and gets a
*  pixel buffer. The kernel keeps a list of what changed about each window
*  -- new, drawn into, retitled, resized, closed -- and hands it to the
*  program holding the screen, this one, through wm_poll(). Everything else
*  is decided here: where the window goes, what is in front of it, who gets
*  the keys. The kernel never draws, and this program never trusts a
*  client with anything but its own window.
*
*  A window that is announced is MAPPED: wm_map() puts the same frames the
*  program draws into into this program's memory, read-only, and that
*  mapping is described as a gfx_surface like any other. Painting the
*  window is then a row copy out of it (gfx_copy_at()) inside the frame
*  wm.c draws around it -- clipped, like every painter here, to whatever
*  damage rectangle is being repainted, so a window behind another costs
*  only its visible part. Nothing is copied ahead of time and nothing is
*  kept: the program's buffer IS the picture, and this program repaints
*  from it whenever it repaints that part of the screen for any reason.
*
*  When a program says it drew (TOS_WM_DAMAGE), the rectangle it named is
*  damaged on the screen like anything else that changed, and once the
*  frame that repaints it is on the screen the program hears TOS_EV_FRAME:
*  it may draw the next picture. A program that waits for that never draws
*  faster than the desktop shows, and a busy desktop slows it down rather
*  than queueing pictures nobody will see.
*
*  ------------------------------------------------------------------------
*  What the user does to a program's window
*  ------------------------------------------------------------------------
*  The frame is the desktop's: dragging the title bar, the minimise button
*  and the Window menu work exactly as for the Terminal, and Tab
*  stays the desktop's key (Escape is the window's since v0.10). What happens INSIDE goes to the program,
*  through wm_post(): presses, releases and moves relative to the window's
*  top left, keys while it has the focus, focus coming and going, being
*  minimised and shown again. The close button and Close Window send
*  TOS_EV_CLOSE_REQ and nothing more: the program closes its window, or
*  does not, and the window goes when the kernel says it has closed. The
*  zoom button, for a window that offers it (TOS_WIN_F_ZOOM), sends
*  TOS_EV_RESIZE with the size the frame now has; the program resizes its
*  buffer, and the frame shows its picture again once it has.
*
*  Since v0.9 the desktop's own apps are such programs, and a window is
*  asked, when it arrives, which app it belongs to (apps_bind() in apps.c):
*  that is what the dock's icon brings to the front, what the menu bar
*  calls the window, and where on the screen it opens.
*
*  ------------------------------------------------------------------------
*  More windows than slots
*  ------------------------------------------------------------------------
*  The desktop has APP_CLIENTS slots for programs' windows, as many as the
*  kernel has windows; the list below is for the day the two differ. The kernel says TOS_WM_NEW ONCE: the notice is
*  cleared as it is reported, and the window counts as announced from then
*  on. So a window that arrives while every slot is taken cannot be left
*  for later and asked about again -- nobody would ever mention it again,
*  and it would stay off the screen until the next desktop. It goes on a
*  WAITING list instead, with its id, its owner and its title, and the
*  oldest waiting window takes the first slot that frees up: it is mapped
*  then, at whatever size it has by then, and comes to the front like any
*  new window. Its program has drawn by then and may be waiting for the
*  TOS_EV_FRAME that says its picture was shown, so it is owed one.
*
*  While it waits, what the kernel says about it is taken in: a new title
*  replaces the old one, and if it closes it simply leaves the list. The
*  rest -- what it drew, how big it is -- is found out when it is mapped.
*  The list holds as many windows as the kernel has (SYSWIN_MAX in
*  syswin.c), so in practice it cannot overflow; if it ever did, the
*  window is reported as not shown, which is what happened to every such
*  window before there was a list.
*
*  ------------------------------------------------------------------------
*  When a program dies
*  ------------------------------------------------------------------------
*  However it dies, the kernel closes its window and the next wm_poll() says
*  so (TOS_WM_CLOSED). The window is unmapped and taken off the screen, and
*  "gui: window N closed" goes to the console -- where the smoke test waits
*  for it after making the demo crash on purpose. Nothing here can tell a
*  crash from a quit, and nothing here needs to: the desktop's own state
*  never pointed into the program, only at the kernel's mapping of its
*  frames, which the kernel keeps alive until this program lets go of it.
*/
#include "ui.h"
#include <spawn.h>

/* What one wm_poll() can report. A burst larger than this -- eight new
*  windows at once -- is taken over the next turns of the loop, which
*  syswin.c makes immediate: tos_input() returns at once while anything is
*  still pending. */
#define CLIENT_NOTICES   8

/* Windows that arrived while every slot was taken; see "More windows than
*  slots" above. Sixteen is every window the kernel can have at once
*  (SYSWIN_MAX in src/kernel/syswin.c, which the ABI does not export). */
#define CLIENT_WAITING   16

/* File menu, "New Demo Window". */
#define DEMO_PATH        "/BIN/WDEMO.ELF"

extern char **environ;

/* What a window shows where its buffer has nothing: before the first
*  mapping, or past its edge while a resize is under way. */
#define COL_CLIENT_EMPTY 0xD8D8DC

typedef struct
{
	int         used;
	uint32_t    id;
	int         pid;
	int         mapped;
	tos_wm_map  map;
	gfx_surface surf;               /* the mapping, read-only            */
	char        title[TOS_WIN_TITLE_MAX];
	int         want_frame;         /* drew; owed a TOS_EV_FRAME        */
	int         hover_x;            /* the last move sent, to send each  */
	int         hover_y;            /* position once                     */
	int         app;                /* apps.c's index, -1 for none       */
	uint32_t    flags;              /* TOS_WIN_F_*, as it was created    */
	app_desc    desc;
} client;

static client        cl[APP_CLIENTS];
static tos_wm_notice notes[CLIENT_NOTICES];   /* 896 bytes: not the stack */

/* Oldest first. Kept as the notice that announced the window, because
*  that is what open_client() takes; only the id, the pid and the title in
*  it are used. 1.8 KiB. */
static tos_wm_notice waiting[CLIENT_WAITING];
static int           n_waiting;

/* How far in from the window's edge the bottom rows of a client's picture
*  start, so that the picture follows the frame's rounded corners instead of
*  poking out of them. See corner_insets(). */
static signed char   inset[WIN_RADIUS];
static int           inset_ready;


/* ------------------------------------------------------------------ */
/* Slots                                                               */
/* ------------------------------------------------------------------ */

static client *slot(int a)
{
	if(!IS_CLIENT(a))
		return 0;
	return &cl[a - APP_COUNT];
}

static int slot_of(uint32_t id)
{
	int i;

	for(i = 0; i < APP_CLIENTS; i++)
		if(cl[i].used && cl[i].id == id)
			return APP_COUNT + i;
	return -1;
}

/* The number people see: the kernel's slot, which wdemo prints too. */
static unsigned win_no(const client *c)
{
	return (unsigned)(c->id & 0xFF);
}

const app_desc *clients_desc(int a)
{
	static const app_desc none = { -1, 200, 100, TITLE_H, 0, 500, 380,
	                               0, 0, 0, 0, 0, 0 };
	client *c = slot(a);

	return (c && c->used) ? &c->desc : &none;
}

const char *clients_title(int a)
{
	client *c = slot(a);

	return (c && c->used) ? c->title : "";
}

const char *clients_name(int a)
{
	client *c = slot(a);

	if(c && c->used && c->app >= 0)
		return apps_name(c->app);
	return clients_title(a);
}

int clients_of_app(int app)
{
	int i;

	if(app < 0)
		return -1;
	for(i = 0; i < APP_CLIENTS; i++)
		if(cl[i].used && cl[i].app == app && wm_is_open(APP_COUNT + i))
			return APP_COUNT + i;
	return -1;
}

static void post(client *c, int type, int x, int y, int buttons, int key)
{
	tos_win_event ev;

	if(c == 0 || !c->used)
		return;

	memset(&ev, 0, sizeof ev);
	ev.type    = (uint16_t)type;
	ev.time_ms = (uint32_t)now_ms();
	ev.x       = x;
	ev.y       = y;
	ev.buttons = (uint32_t)buttons;
	ev.key     = (uint32_t)key;

	/* A window that closed a moment ago answers TOS_EPIPE or TOS_ENOENT;
	*  the notice that says so is on its way, and nothing else is to be
	*  done about it. */
	tos_wm_post(c->id, &ev);
}


/* ------------------------------------------------------------------ */
/* Mapping                                                             */
/* ------------------------------------------------------------------ */

static int map_client(client *c)
{
	int rc;

	rc = tos_wm_map_window(c->id, &c->map);
	if(rc < 0)
		return rc;

	/* The kernel's buffers are XRGB8888 with a packed pitch, which is the
	*  canvas's own layout: the copy is a copy, no conversion. */
	if(c->map.format != TOS_PIXEL_XRGB8888 ||
	   !gfx_surface_init(&c->surf, (void *)c->map.addr, (int)c->map.w,
	                     (int)c->map.h, c->map.pitch, 32,
	                     16, 8, 8, 8, 0, 8))
	{
		tos_wm_unmap(c->id);
		return -TOS_EINVAL;
	}

	c->mapped = 1;
	return 0;
}

static void unmap_client(client *c)
{
	if(!c->mapped)
		return;
	tos_wm_unmap(c->id);
	c->mapped = 0;
	c->surf.mem = 0;
}


/* ------------------------------------------------------------------ */
/* What the kernel reports                                             */
/* ------------------------------------------------------------------ */

static void take_title(client *c, const tos_wm_notice *n)
{
	memcpy(c->title, n->title, TOS_WIN_TITLE_MAX);
	c->title[TOS_WIN_TITLE_MAX - 1] = '\0';
}

/* A window the desktop has not seen: a slot, a mapping, a place on the
*  screen, in front and with the focus -- the program was just started, so
*  the user is looking at it. Answers the slot; NO_ROOM when every slot is
*  taken, and -1 when the window cannot be mapped, which leaves it
*  unshown for good. */
#define NO_ROOM  (-2)

static int open_client(const tos_wm_notice *n)
{
	client *c;
	int rc;
	int a;
	int i;

	for(i = 0; i < APP_CLIENTS && cl[i].used; i++)
		;
	if(i == APP_CLIENTS)
		return NO_ROOM;

	a = APP_COUNT + i;
	c = &cl[i];
	memset(c, 0, sizeof *c);
	c->id  = n->id;
	c->pid = (int)n->pid;
	take_title(c, n);

	rc = map_client(c);
	if(rc < 0)
	{
		printf("gui: window %u could not be mapped, error %d\n",
		       win_no(c), -rc);
		return -1;
	}

	c->used        = 1;
	c->hover_x     = -1;
	c->app         = apps_bind(c->pid);
	c->desc.name   = -1;
	c->desc.body_w = (int)c->map.w;
	c->desc.body_h = (int)c->map.h;
	c->desc.bar_h  = TITLE_H;
	c->desc.flags  = (int)(n->flags & (TOS_WIN_F_DARK | TOS_WIN_F_ZOOM |
	                                   TOS_WIN_F_NO_TITLE));
	c->flags       = n->flags;
	apps_home(c->app, &c->desc.home_x, &c->desc.home_y);

	wm_open(a);
	printf("gui: window %u opened (pid %d, %dx%d)\n", win_no(c), c->pid,
	       (int)c->map.w, (int)c->map.h);
	return a;
}

/* ------------------------------------------------------------------ */
/* Waiting for a slot                                                  */
/* ------------------------------------------------------------------ */

static int waiting_of(uint32_t id)
{
	int i;

	for(i = 0; i < n_waiting; i++)
		if(waiting[i].id == id)
			return i;
	return -1;
}

static void unwait(int i)
{
	n_waiting--;
	memmove(&waiting[i], &waiting[i + 1],
	        (size_t)(n_waiting - i) * sizeof waiting[0]);
}

/* A window that is new and finds every slot taken. */
static void wait_for_slot(const tos_wm_notice *n)
{
	unsigned no = (unsigned)(n->id & 0xFF);

	if(n_waiting == CLIENT_WAITING)
	{
		printf("gui: no room for window %u of pid %d\n", no, (int)n->pid);
		return;
	}
	waiting[n_waiting++] = *n;
	printf("gui: no room for window %u of pid %d yet; it is shown when "
	       "another closes\n", no, (int)n->pid);
}

/* What the kernel says about a window on the list: only a new title and
*  the end matter until it has a slot. */
static void update_waiting(int i, const tos_wm_notice *n)
{
	if(n->what & TOS_WM_CLOSED)
	{
		printf("gui: window %u closed before it was shown\n",
		       (unsigned)(n->id & 0xFF));
		unwait(i);
		return;
	}
	if(n->what & TOS_WM_TITLE)
		memcpy(waiting[i].title, n->title, TOS_WIN_TITLE_MAX);
}

/* A slot is free: the oldest waiting window gets it. A window that cannot
*  be mapped (open_client() said why) leaves the list all the same, and
*  the next one is tried, so one bad window cannot keep the rest out. */
static void admit_waiting(void)
{
	int a;

	while(n_waiting > 0)
	{
		a = open_client(&waiting[0]);
		if(a == NO_ROOM)
			return;
		unwait(0);
		if(a >= 0)
		{
			/* It drew long ago, and its program may be waiting to
			*  hear that the picture is on the screen. */
			slot(a)->want_frame = 1;
			return;
		}
	}
}

static void close_client(int a)
{
	client *c = slot(a);

	unmap_client(c);
	wm_close(a);
	printf("gui: window %u closed\n", win_no(c));
	c->used = 0;

	/* The focus moves on to whatever is in front now, and is settled
	*  before the slot is given out again: a window waiting for it, or a
	*  new one later in this same batch of notices, would otherwise take
	*  over a slot that already looks focused (gui_check_focus()). */
	gui_check_focus();
	admit_waiting();
}

/* The program changed its buffer's size: the old mapping goes, the new one
*  comes, the frame follows the body. */
static void resize_client(int a, const tos_wm_notice *n)
{
	client *c = slot(a);

	wm_damage(a);
	unmap_client(c);
	if(map_client(c) == 0)
	{
		c->desc.body_w = (int)c->map.w;
		c->desc.body_h = (int)c->map.h;
		wm_set_body(a, (int)c->map.w, (int)c->map.h);
		printf("gui: window %u resized to %dx%d\n", win_no(c),
		       (int)c->map.w, (int)c->map.h);
	}
	else
	{
		printf("gui: window %u could not be mapped again after a resize\n",
		       win_no(c));
	}
	(void)n;
	wm_damage(a);
}

/* The rectangle the program drew, in its window's coordinates, damaged on
*  the screen. Clipped to the body here rather than trusted: the kernel
*  already clips it to the buffer, but the body may be smaller than the
*  buffer on a screen too small for the window. */
static void damage_client(int a, const tos_rect *d)
{
	gfx_rect body;
	int x0;
	int y0;
	int x1;
	int y1;

	if(!wm_is_open(a) || wm_is_minimized(a))
		return;

	wm_body(a, &body);
	x0 = body.x + clampi(d->x, 0, body.w);
	y0 = body.y + clampi(d->y, 0, body.h);
	x1 = body.x + clampi(d->x + d->w, 0, body.w);
	y1 = body.y + clampi(d->y + d->h, 0, body.h);
	if(x1 > x0 && y1 > y0)
		damage(x0, y0, x1 - x0, y1 - y0);
}

static void handle(const tos_wm_notice *n)
{
	client *c;
	int a;
	int w;

	a = slot_of(n->id);
	if(a < 0)
	{
		w = waiting_of(n->id);
		if(w >= 0)
		{
			update_waiting(w, n);
			return;
		}
	}
	if(a < 0 && (n->what & TOS_WM_NEW) && !(n->what & TOS_WM_CLOSED))
	{
		a = open_client(n);
		if(a == NO_ROOM)
			wait_for_slot(n);
	}
	if(a < 0)
		return;
	c = slot(a);

	if(n->what & TOS_WM_CLOSED)
	{
		close_client(a);
		return;
	}

	if(n->what & TOS_WM_TITLE)
	{
		take_title(c, n);
		wm_damage_bar(a);
		if(wm_focused() == a)
		{
			menu_layout();
			damage(0, 0, scr_w, MENUBAR_H);
		}
	}

	if((n->what & TOS_WM_RESIZED) ||
	   (c->mapped && (c->map.w != n->w || c->map.h != n->h)))
		resize_client(a, n);

	if(n->what & TOS_WM_DAMAGE)
	{
		damage_client(a, &n->damage);
		c->want_frame = 1;
	}
}

void clients_pump(void)
{
	int n;
	int i;

	n = tos_wm_poll(notes, CLIENT_NOTICES);
	for(i = 0; i < n; i++)
		handle(&notes[i]);
}

void clients_frame_done(void)
{
	int i;

	for(i = 0; i < APP_CLIENTS; i++)
	{
		if(!cl[i].used || !cl[i].want_frame)
			continue;
		cl[i].want_frame = 0;
		post(&cl[i], TOS_EV_FRAME, 0, 0, 0, 0);
	}
}


/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

/* For each of the last WIN_RADIUS rows of a window, the first column whose
*  centre lies inside the frame's rounded corner. Worked out in doubled
*  coordinates, so the half-pixel centres are whole numbers, and once. */
static void corner_insets(void)
{
	int r2 = 4 * WIN_RADIUS * WIN_RADIUS;
	int k;
	int i;
	int dy;
	int dx;

	for(k = 0; k < WIN_RADIUS; k++)
	{
		/* k counts rows up from the bottom edge; the corner's centre is
		*  WIN_RADIUS rows above it and WIN_RADIUS columns in. */
		dy = 2 * WIN_RADIUS - 2 * k - 1;
		for(i = 0; i < WIN_RADIUS; i++)
		{
			dx = 2 * WIN_RADIUS - 2 * i - 1;
			if(dx * dx + dy * dy <= r2)
				break;
		}
		inset[k] = (signed char)i;
	}
	inset_ready = 1;
}

/* The program's picture, at the body's top left. The rows above the bottom
*  corners are one copy; the last WIN_RADIUS rows are copied one by one,
*  each shortened at both ends to stay inside the rounded frame wm.c filled
*  and will outline. */
void clients_paint(int a, gfx_surface *c, const gfx_rect *body, int active)
{
	client *cc = slot(a);
	int w;
	int h;
	int top;
	int y;
	int k;
	int x0;
	int x1;

	(void)active;

	if(cc == 0 || !cc->used || !cc->mapped)
	{
		gfx_fill_rect(c, body->x, body->y, body->w, body->h,
		              COL_CLIENT_EMPTY);
		return;
	}
	if(!inset_ready)
		corner_insets();

	w = (body->w < cc->surf.w) ? body->w : cc->surf.w;
	h = (body->h < cc->surf.h) ? body->h : cc->surf.h;

	/* Past the buffer, for the moment of a resize: the frame's colour
	*  would do, but a visible "nothing here yet" is more honest. */
	if(w < body->w)
		gfx_fill_rect(c, body->x + w, body->y, body->w - w, body->h,
		              COL_CLIENT_EMPTY);
	if(h < body->h)
		gfx_fill_rect(c, body->x, body->y + h, w, body->h - h,
		              COL_CLIENT_EMPTY);

	top = body->h - WIN_RADIUS;
	if(top > h)
		top = h;
	if(top > 0)
		gfx_copy_at(c, body->x, body->y, &cc->surf, 0, 0, w, top);

	for(y = (top > 0 ? top : 0); y < h; y++)
	{
		k = body->h - 1 - y;            /* rows above the bottom edge */
		x0 = (k < WIN_RADIUS) ? inset[k] : 0;
		x1 = (k < WIN_RADIUS) ? body->w - inset[k] : body->w;
		if(x1 > w)
			x1 = w;
		if(x1 > x0 && clip_hits(c, body->x + x0, body->y + y, x1 - x0, 1))
			gfx_copy_at(c, body->x + x0, body->y + y, &cc->surf, x0, y,
			            x1 - x0, 1);
	}
}


/* ------------------------------------------------------------------ */
/* What the user does                                                  */
/* ------------------------------------------------------------------ */

void clients_mouse(int a, int type, int x, int y, int buttons)
{
	client *c = slot(a);

	if(c == 0)
		return;
	if(type == TOS_EV_MOUSE_MOVE)
	{
		if(x == c->hover_x && y == c->hover_y)
			return;
		c->hover_x = x;
		c->hover_y = y;
	}
	post(c, type, x, y, buttons, 0);
}

/* The pointer moving with no button down, over a program's window: a move
*  for the program under it. With a button down the window that was pressed
*  gets the moves instead, through wm.c, wherever the pointer goes -- that
*  is a drag. */
void clients_hover(int x, int y, int buttons)
{
	gfx_rect body;
	int a;

	if(buttons != 0 || wm_dragging())
		return;

	a = wm_hit(x, y);
	if(!IS_CLIENT(a))
		return;

	wm_body(a, &body);
	if(!rect_has(&body, x, y))
		return;

	clients_mouse(a, TOS_EV_MOUSE_MOVE, x - body.x, y - body.y, 0);
}

int clients_key(int a, int key, int mods)
{
	tos_win_event ev;
	client *c = slot(a);

	if(c == 0 || !c->used)
		return 0;

	/* post() with the modifiers in a, which only a key has. */
	memset(&ev, 0, sizeof ev);
	ev.type    = TOS_EV_KEY;
	ev.time_ms = (uint32_t)now_ms();
	ev.key     = (uint32_t)key;
	ev.a       = (uint32_t)mods;
	tos_wm_post(c->id, &ev);
	return 1;
}

int clients_wants_tab(int a)
{
	client *c;

	if(!IS_CLIENT(a))
		return 0;
	c = slot(a);
	return c != 0 && c->used && (c->flags & TOS_WIN_F_KEYS) != 0;
}

void clients_close_req(int a)
{
	post(slot(a), TOS_EV_CLOSE_REQ, 0, 0, 0, 0);
}

void clients_focus(int before, int after)
{
	if(IS_CLIENT(before))
		post(slot(before), TOS_EV_FOCUS_OUT, 0, 0, 0, 0);
	if(IS_CLIENT(after))
		post(slot(after), TOS_EV_FOCUS_IN, 0, 0, 0, 0);
}

void clients_shown(int a, int shown)
{
	if(IS_CLIENT(a))
		post(slot(a), shown ? TOS_EV_SHOWN : TOS_EV_HIDDEN, 0, 0, 0, 0);
}

/* Zoomed or put back: the size the body has now, for the program to
*  resize its buffer to. Clamped to what the kernel takes, and a program
*  that does not offer zoom is never asked. */
void clients_resize_req(int a, int w, int h)
{
	tos_win_event ev;
	client *c = slot(a);

	if(c == 0 || !c->used || !(c->desc.flags & APPF_ZOOM))
		return;
	memset(&ev, 0, sizeof ev);
	ev.type    = TOS_EV_RESIZE;
	ev.time_ms = (uint32_t)now_ms();
	ev.a       = (uint32_t)clampi(w, TOS_WIN_MIN, TOS_WIN_MAX_W);
	ev.b       = (uint32_t)clampi(h, TOS_WIN_MIN, TOS_WIN_MAX_H);
	tos_wm_post(c->id, &ev);
}

/* File menu, "New Demo Window": the demo is a program like any other, and
*  starting it here is starting it from the shell without the shell. Its
*  window arrives through clients_pump() a moment later, like anybody's.
*
*  posix_spawn() with no file actions: the demo inherits the desktop's 0, 1
*  and 2 -- the console, so what it prints goes where the Terminal reads --
*  and its environment, TZ and PATH included. It becomes the desktop's
*  child, and nothing here waits for it. That costs nothing: the kernel
*  keeps no zombie for a child nobody waits for, only an exit record in
*  the parent, and drops the oldest of those when a ninth arrives
*  (src/kernel/sysproc.c). posix_spawn() answers an errno, not -1. */
void clients_new_demo(void)
{
	char *argv[] = { "wdemo", 0 };
	pid_t pid;
	int rc;

	rc = posix_spawn(&pid, DEMO_PATH, 0, 0, argv, environ);
	if(rc != 0)
		printf("gui: could not start %s: %s\n", DEMO_PATH, strerror(rc));
}
