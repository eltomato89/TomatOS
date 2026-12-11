/* TomatOS - gui: the apps
*  Desc: The Console's descriptor, and the apps that are programs: what
*        /SHARE/APPS says about each, which ones the dock shows
*        (/ETC/DESKTOP.CFG), starting them, and knowing their windows when
*        the kernel announces them.
*
*  ------------------------------------------------------------------------
*  An app is a file
*  ------------------------------------------------------------------------
*  /SHARE/APPS/<ID>.APP describes one app in the settings format
*  (tomatos/conf.h):
*
*      exec    = /BIN/CALC.ELF       the program
*      icon    = CALC.BMP            its dock icon, in /SHARE/IMAGES
*      name    = Calculator          what the dock and the menu bar call it
*      name.de = Rechner             ... in another language ($LANG)
*      place   = 780, 200            where its window opens (wm.c)
*
*  Every key may be missing: an app with no file at all is /BIN/<ID>.ELF,
*  named after its id, with a letter for an icon -- so a dock entry for a
*  program that ships no .APP still starts it, and a broken volume still
*  has a working dock. The ids the dock shows, left to right, are
*  DESKTOP.CFG's "dock" line; the Terminal comes last, past the separator.
*  The menus ask for "about", "welcome", "clock" and "files" by id, which
*  loads them on first use whether they are in the dock or not.
*
*  ------------------------------------------------------------------------
*  Which window is whose
*  ------------------------------------------------------------------------
*  A dock icon brings its app's window to the front, so the desktop has to
*  know which window that is. The kernel announces a window with the pid of
*  its program (tos_wm_notice) and nothing else. An app this program
*  started is known by that pid. One started some other way -- typed into
*  the Terminal -- is known by its task's name, which the kernel gives out
*  through kinfo(TOS_KI_TASK) and which is the program file's name
*  ("CALC.ELF"). A kernel that cannot say yet answers -TOS_ENOSYS, and
*  such a window stays nobody's: the dock then starts a second copy, which
*  is harmless.
*
*  ------------------------------------------------------------------------
*  Starting
*  ------------------------------------------------------------------------
*  posix_spawn() with no file actions: the app inherits the desktop's 0, 1
*  and 2 -- the console, so what it prints goes where the Terminal reads --
*  and its environment, LANG and TZ included. Its window arrives through
*  clients_pump() a moment later. Until it does, or START_WAIT_MS have
*  passed, the app counts as starting and a click on its icon does
*  nothing: an impatient second click must not start a second copy. The
*  kernel keeps no zombie for a child nobody waits for (sysproc.c), so
*  nothing here waits for one.
*/
#include <errno.h>
#include <spawn.h>
#include <stdlib.h>
#include <strings.h>
#include <tomatos/conf.h>
#include "ui.h"

#define APPS_DIR         "/SHARE/APPS"
#define DESKTOP_CFG      "/ETC/DESKTOP.CFG"
#define DEFAULT_DOCK     "files calc clock activity welcome"
#define DOCK_MAX         12
#define START_WAIT_MS    10000
#define ID_LEN           9          /* an 8.3 file's name and its end    */
#define TASKS_MAX        64

/* An app's window opens a little above the middle unless its file says
*  where. */
#define HOME_X           500
#define HOME_Y           380

extern char **environ;

/* app_term.c */
extern void term_open(void);
extern void term_paint(gfx_surface *c, const gfx_rect *body, int active);
extern void term_press(int x, int y, int clicks);
extern void term_drag(int x, int y);
extern void term_release(int x, int y);
extern int  term_key(int key);

/* The Terminal: 80 columns of 8 pixels, the padding and the scroll bar
*  across (see app_term.c), 25 rows of 16 down. Zoom makes it taller,
*  which is more rows; it stays 80 columns wide, the width the shell
*  writes for. */
static const app_desc term_desc =
{
	STR_DESKTOP_CONSOLE, 666, 412, TITLE_H, APPF_DARK | APPF_ZOOM,
	380, 420,
	term_open, term_paint, term_press, term_drag, term_release, term_key
};

typedef struct
{
	char        id[ID_LEN];       /* "calc", the file's name in lower case */
	char        exec[64];
	char        name[40];
	char        icon_file[40];    /* the "icon" key                        */
	gfx_image  *icon;             /* 0: the dock draws a letter            */
	short       home_x;
	short       home_y;
	int         pid;              /* the last copy started here, 0 none    */
	int         started_at;
	int         starting;
} app_entry;

static app_entry apps[APPS_MAX];
static int       n_apps;
static int       dock[DOCK_MAX];
static int       n_dock;
static int       terminal_first;


/* ------------------------------------------------------------------ */
/* Descriptors                                                         */
/* ------------------------------------------------------------------ */

const app_desc *app_get(int app)
{
	if(IS_CLIENT(app))
		return clients_desc(app);
	return &term_desc;
}

const char *app_title(int app)
{
	if(IS_CLIENT(app))
		return clients_title(app);
	return S(app_get(app)->name);
}

/* A client is called by its app's name when apps_bind() knew it, and by
*  its title otherwise: the title is what the program chose to be known
*  by. */
const char *app_name(int app)
{
	if(IS_CLIENT(app))
		return clients_name(app);
	return S(app_get(app)->name);
}


/* ------------------------------------------------------------------ */
/* Reading the files                                                   */
/* ------------------------------------------------------------------ */

/* "780, 200" into two thousandths; anything else keeps the defaults. */
static void parse_place(const char *v, short *x, short *y)
{
	char *end;
	long a;
	long b;

	a = strtol(v, &end, 10);
	if(end == v)
		return;
	while(*end == ' ' || *end == ',')
		end++;
	b = strtol(end, 0, 10);
	if(a < 0 || a > 1000 || b < 0 || b > 1000)
		return;
	*x = (short)a;
	*y = (short)b;
}

/* An icon is drawn at DOCK_ICON pixels square and only then: the dock
*  does not scale, and a picture of another size would hang over its
*  neighbours. */
static gfx_image *load_icon(const char *v)
{
	char path[80];
	gfx_image *img;

	if(v[0] == '\0')
		return 0;
	if(v[0] == '/')
		strlcpy(path, v, sizeof path);
	else
		snprintf(path, sizeof path, "/SHARE/IMAGES/%s", v);

	img = gfx_image_load(path);
	if(img == 0)
	{
		printf("gui: no icon %s, a letter instead\n", path);
		return 0;
	}
	if(img->w != DOCK_ICON || img->h != DOCK_ICON)
	{
		printf("gui: %s is not %dx%d, a letter instead\n", path, DOCK_ICON,
		       DOCK_ICON);
		gfx_image_free(img);
		return 0;
	}
	return img;
}

/* One app, from its file or without it. id is a plain name of at most
*  eight letters, digits, "_" or "-" (parse_dock() and the menus see to
*  it). */
static int load_app(const char *id)
{
	app_entry *e;
	tos_conf conf;
	char path[64];
	char upper[ID_LEN];
	char key[16];
	const char *v;
	int i;

	if(n_apps == APPS_MAX)
		return -1;

	e = &apps[n_apps];
	memset(e, 0, sizeof *e);
	for(i = 0; id[i] != '\0' && i < ID_LEN - 1; i++)
	{
		upper[i] = (id[i] >= 'a' && id[i] <= 'z') ? id[i] - 32 : id[i];
		e->id[i] = (id[i] >= 'A' && id[i] <= 'Z') ? id[i] + 32 : id[i];
	}
	upper[i] = '\0';
	e->id[i] = '\0';
	e->home_x = HOME_X;
	e->home_y = HOME_Y;

	memset(&conf, 0, sizeof conf);
	snprintf(path, sizeof path, "%s/%s.APP", APPS_DIR, upper);
	if(tos_conf_load(&conf, path) != 0)
		printf("gui: no %s (%s), starting /BIN/%s.ELF\n", path,
		       strerror(errno), upper);
	else if(conf.bad > 0)
		printf("gui: %s: line %d is not a setting, ignored\n", path,
		       conf.bad_line);

	snprintf(e->exec, sizeof e->exec, "/BIN/%s.ELF", upper);
	strlcpy(e->exec, tos_conf_get(&conf, "exec", e->exec), sizeof e->exec);

	snprintf(e->icon_file, sizeof e->icon_file, "%s.BMP", upper);
	strlcpy(e->icon_file, tos_conf_get(&conf, "icon", e->icon_file),
	        sizeof e->icon_file);

	/* "name.de" in German, "name" in anything else or when that is not
	*  there; the id itself, capitalised, without a file. */
	snprintf(key, sizeof key, "name.%s", tk_lang());
	v = tos_conf_get(&conf, key, 0);
	if(v == 0)
		v = tos_conf_get(&conf, "name", 0);
	if(v != 0)
		strlcpy(e->name, v, sizeof e->name);
	else
	{
		strlcpy(e->name, e->id, sizeof e->name);
		if(e->name[0] >= 'a' && e->name[0] <= 'z')
			e->name[0] = (char)(e->name[0] - 32);
	}

	v = tos_conf_get(&conf, "place", 0);
	if(v != 0)
		parse_place(v, &e->home_x, &e->home_y);

	tos_conf_free(&conf);
	return n_apps++;
}

int apps_find(const char *id)
{
	int i;

	for(i = 0; i < n_apps; i++)
		if(strcasecmp(apps[i].id, id) == 0)
			return i;
	return load_app(id);
}

/* The dock's list: ids separated by spaces or commas. An id that is not a
*  plain name is left out rather than turned into a path. */
static void parse_dock(const char *list)
{
	char id[ID_LEN];
	const char *p = list;
	int n;
	int ok;
	int i;
	int k;

	while(*p != '\0' && n_dock < DOCK_MAX)
	{
		while(*p == ' ' || *p == ',' || *p == '\t')
			p++;
		if(*p == '\0')
			break;
		n = 0;
		ok = 1;
		while(*p != '\0' && *p != ' ' && *p != ',' && *p != '\t')
		{
			if(!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
			     (*p >= '0' && *p <= '9') || *p == '_' || *p == '-'))
				ok = 0;
			if(n < ID_LEN - 1)
				id[n] = *p;
			n++;
			p++;
		}
		id[n < ID_LEN ? n : ID_LEN - 1] = '\0';
		if(!ok || n >= ID_LEN)
		{
			printf("gui: %s: \"%s\" is not an app's name, left out\n",
			       DESKTOP_CFG, id);
			continue;
		}

		k = apps_find(id);
		if(k < 0)
			continue;
		for(i = 0; i < n_dock && dock[i] != k; i++)
			;
		if(i == n_dock)
			dock[n_dock++] = k;
	}
}

void apps_load(void)
{
	tos_conf conf;
	int i;

	memset(&conf, 0, sizeof conf);
	if(tos_conf_load(&conf, DESKTOP_CFG) != 0)
		printf("gui: no %s (%s), the usual dock\n", DESKTOP_CFG,
		       strerror(errno));
	else if(conf.bad > 0)
		printf("gui: %s: line %d is not a setting, ignored\n", DESKTOP_CFG,
		       conf.bad_line);

	parse_dock(tos_conf_get(&conf, "dock", DEFAULT_DOCK));
	terminal_first = tos_conf_bool(&conf, "terminal", 0);
	tos_conf_free(&conf);

	/* Only the dock's apps have their icons loaded: the menus show none.
	*  The Terminal is the dock's too, past the separator (dock.c). */
	for(i = 0; i < n_dock; i++)
		apps[dock[i]].icon = load_icon(apps[dock[i]].icon_file);
	i = apps_find("term");
	if(i >= 0 && apps[i].icon == 0)
		apps[i].icon = load_icon(apps[i].icon_file);
}

int apps_terminal_first(void)
{
	return terminal_first;
}


/* ------------------------------------------------------------------ */
/* Starting and finding                                                */
/* ------------------------------------------------------------------ */

int apps_starting(int i)
{
	if(i < 0 || i >= n_apps || !apps[i].starting)
		return 0;
	if(now_ms() - apps[i].started_at >= START_WAIT_MS)
		{ apps[i].starting = 0; apps[i].pid = 0; dock_damage(); }
	return apps[i].starting;
}

void apps_tick(void)
{
	int i;

	for(i = 0; i < n_apps; i++)
		apps_starting(i);
}

int apps_running(int i)
{
	return clients_of_app(i) >= 0;
}

void apps_open(int i, const char *arg)
{
	int a;

	if(i < 0 || i >= n_apps)
		return;

	a = clients_of_app(i);
	if(a >= 0)
	{
		wm_open(a);              /* restores, raises, focuses */
		return;
	}
	if(apps_starting(i))
		return;
	apps_new(i, arg);
}

void apps_new(int i, const char *arg)
{
	char *argv[3];
	pid_t pid;
	int rc;

	if(i < 0 || i >= n_apps)
		return;

	argv[0] = apps[i].id;
	argv[1] = (char *)arg;
	argv[2] = 0;
	rc = posix_spawn(&pid, apps[i].exec, 0, 0, argv, environ);
	if(rc != 0)
	{
		printf("gui: could not start %s: %s\n", apps[i].exec, strerror(rc));
		return;
	}
	apps[i].pid = (int)pid;
	apps[i].starting = 1;
	apps[i].started_at = now_ms();
	dock_damage();
}

void apps_open_id(const char *id, const char *arg)
{
	apps_open(apps_find(id), arg);
}

/* The task's name, from the kernel: its program file's name. 0 when the
*  kernel cannot say. */
static int task_name(int pid, char *buf, int size)
{
	tos_ki_task t;
	int i;

	for(i = 0; i < TASKS_MAX; i++)
	{
		memset(&t, 0, sizeof t);
		if(tos_kinfo(TOS_KI_TASK, (uint32_t)i, &t, sizeof t) < 0)
			return 0;
		if(t.pid == pid)
		{
			t.name[sizeof t.name - 1] = '\0';
			strlcpy(buf, t.name, size);
			return 1;
		}
	}
	return 0;
}

/* "CALC.ELF", "/BIN/CALC.ELF" and "calc" are all the app "calc". */
static int name_is(const char *name, const app_entry *e)
{
	const char *base = strrchr(name, '/');
	const char *dot;
	size_t n;

	base = base ? base + 1 : name;
	dot = strrchr(base, '.');
	n = dot ? (size_t)(dot - base) : strlen(base);
	return n == strlen(e->id) && strncasecmp(base, e->id, n) == 0;
}

int apps_bind(int pid)
{
	char name[32];
	int i;

	/* The pid the dock started is only good until it has bound once, and
	   only while the start is pending: a pid is a task slot, and once the
	   app has ended the next program in that slot is somebody else. */
	for(i = 0; i < n_apps; i++)
		if(pid > 0 && apps[i].pid == pid && apps[i].starting)
		{
			apps[i].starting = 0;
			apps[i].pid = 0;
			dock_damage();
			return i;
		}

	if(!task_name(pid, name, sizeof name))
		return -1;
	for(i = 0; i < n_apps; i++)
		if(name_is(name, &apps[i]))
		{
			dock_damage();
			return i;
		}
	return -1;
}

const char *apps_name(int i)
{
	return (i >= 0 && i < n_apps) ? apps[i].name : "";
}

const gfx_image *apps_icon(int i)
{
	return (i >= 0 && i < n_apps) ? apps[i].icon : 0;
}

void apps_home(int i, short *x, short *y)
{
	*x = (i >= 0 && i < n_apps) ? apps[i].home_x : HOME_X;
	*y = (i >= 0 && i < n_apps) ? apps[i].home_y : HOME_Y;
}

int apps_dock_count(void)
{
	return n_dock;
}

int apps_dock_at(int n)
{
	return (n >= 0 && n < n_dock) ? dock[n] : -1;
}
