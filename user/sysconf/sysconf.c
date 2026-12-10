/* TomatOS - sysconf: show and change the system settings
*  Desc: The settings of /ETC/SYSTEM.CFG, as the kernel has them now.
*
*      sysconf                     what is in force, and what the file says
*      sysconf KEY VALUE           change one setting now, until the reboot
*      sysconf -w KEY VALUE        the same, and write it into the file
*      sysconf -r                  read the file again
*
*  ------------------------------------------------------------------------
*  Two places a setting lives
*  ------------------------------------------------------------------------
*  The kernel reads /ETC/SYSTEM.CFG once at boot (src/kernel/config.c) and
*  from then on holds the settings itself: the clock asks it for the time
*  zone, the keyboard for its layout, every program started for TZ and
*  LANG. kinfo(SYSTEM) says what it holds and kctl() changes it. That is
*  "now": it takes effect at once and is gone at the next boot.
*
*  The file is "from the next boot on". -w writes the change there as well,
*  with tos_conf_write(), which replaces the one line and keeps every other
*  line and comment of a file a person may have laid out by hand. Without
*  -w the file is not touched -- /ETC belongs to the user, and a command
*  that tries a keyboard layout should not leave it behind by surprise.
*
*  Four settings can change now: hostname, timezone, keyboard, language.
*  The other keys -- autostart and the network's -- mean something only at
*  boot (the network has its own programs while it runs), so for them -w is
*  the only way and is required.
*
*  -r is kctl(CONFIG_RELOAD): every setting back to what the file says,
*  which also undoes changes made without -w. A line the kernel cannot use
*  is reported on the console as at boot.
*
*  ------------------------------------------------------------------------
*  Exit status
*  ------------------------------------------------------------------------
*  0 when the setting is in force (and written, with -w), 1 when the kernel
*  or the file refused it, 2 for a command line that was wrong.
*/
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <tomatos/conf.h>
#include <tomatos/sys.h>

#define SYSCONF_PATH  "/ETC/SYSTEM.CFG"

#define SC_OK      0
#define SC_FAILED  1
#define SC_USAGE   2

/* The keys, what each one does now, and what it is for the usage text. */
typedef struct
{
	const char *key;
	int         op;       /* TOS_KC_*, or 0: only the file, only at boot */
	const char *what;
} sc_key;

static const sc_key sc_keys[] =
{
	{ "hostname",  TOS_KC_HOSTNAME, "the machine's name"                  },
	{ "timezone",  TOS_KC_TIMEZONE, "a POSIX TZ string, e.g. UTC0"        },
	{ "keyboard",  TOS_KC_KEYMAP,   "de or us"                            },
	{ "language",  TOS_KC_LANGUAGE, "en or de"                            },
	{ "autostart", 0,               "the command started at boot, or none" },
	{ "network",   0,               "dhcp, static or off"                 },
	{ "address",   0,               "static: this machine's address"      },
	{ "netmask",   0,               "static: the network's mask"          },
	{ "gateway",   0,               "static: the router"                  },
	{ "dns",       0,               "static: the name server"             }
};

#define SC_KEYS ((int)(sizeof(sc_keys) / sizeof(sc_keys[0])))

static void usage(void)
{
	int i;

	iprintf("Syntax: sysconf                   show the settings\n");
	iprintf("        sysconf KEY VALUE         change one until the reboot\n");
	iprintf("        sysconf -w KEY VALUE      ... and write it to %s\n",
	        SYSCONF_PATH);
	iprintf("        sysconf -r                read %s again\n",
	        SYSCONF_PATH);
	iprintf("Keys:\n");
	for (i = 0; i < SC_KEYS; i++)
		iprintf("  %-10s %s%s\n", sc_keys[i].key, sc_keys[i].what,
		        sc_keys[i].op == 0 ? " (-w, at boot)" : "");
}

static const sc_key *find_key(const char *name)
{
	int i;

	for (i = 0; i < SC_KEYS; i++)
		if (strcasecmp(sc_keys[i].key, name) == 0) return &sc_keys[i];
	return 0;
}

/* A field of the kernel's record, terminated whatever it holds. */
static const char *field(char *f, size_t size)
{
	f[size - 1] = '\0';
	return f;
}

static int show(void)
{
	tos_ki_system sys;
	tos_conf file;
	int rc, i;

	memset(&sys, 0, sizeof sys);
	rc = tos_kinfo(TOS_KI_SYSTEM, 0, &sys, sizeof sys);
	if (rc < 0)
	{
		fiprintf(stderr, "sysconf: the kernel does not say (%s)\n",
		         strerror(-rc));
		return SC_FAILED;
	}

	iprintf("In force now:\n");
	iprintf("  hostname   = %s\n", field(sys.hostname, sizeof sys.hostname));
	iprintf("  timezone   = %s\n", field(sys.timezone, sizeof sys.timezone));
	iprintf("  keyboard   = %s\n", field(sys.keyboard, sizeof sys.keyboard));
	iprintf("  language   = %s\n", field(sys.language, sizeof sys.language));
	iprintf("  kernel     %s, build %s\n",
	        field(sys.version, sizeof sys.version),
	        field(sys.build, sizeof sys.build));

	/* The file, for the keys that only it holds -- and for the four above,
	*  which may differ from it after a change without -w. */
	memset(&file, 0, sizeof file);
	if (tos_conf_load(&file, SYSCONF_PATH) != 0)
	{
		iprintf("%s: %s -- the defaults are in force\n", SYSCONF_PATH,
		        strerror(errno));
		return SC_OK;
	}

	iprintf("In %s%s:\n", SYSCONF_PATH,
	        sys.config[0] != '\0' ? "" : " (not read at boot)");
	for (i = 0; i < SC_KEYS; i++)
	{
		const char *v = tos_conf_get(&file, sc_keys[i].key, 0);
		if (v != 0) iprintf("  %-10s = %s\n", sc_keys[i].key, v);
	}
	if (file.bad > 0)
		iprintf("  (%d line%s that %s not a setting, the first is line %d)\n",
		        file.bad, file.bad == 1 ? "" : "s",
		        file.bad == 1 ? "is" : "are", file.bad_line);
	tos_conf_free(&file);
	return SC_OK;
}

static int reload(void)
{
	int rc = tos_kctl(TOS_KC_CONFIG_RELOAD, 0, 0);

	if (rc < 0)
	{
		fiprintf(stderr, "sysconf: reading %s again: %s\n", SYSCONF_PATH,
		         strerror(-rc));
		return SC_FAILED;
	}
	iprintf("sysconf: read %s again\n", SYSCONF_PATH);
	return SC_OK;
}

/* The VALUE is the rest of the command line, so that "autostart gui -t"
*  needs no quotes -- the shell has none. */
static char *join(int argc, char **argv)
{
	size_t len = 1;
	char *out;
	int i;

	for (i = 0; i < argc; i++) len += strlen(argv[i]) + 1;
	out = malloc(len);
	if (out == 0) return 0;
	out[0] = '\0';
	for (i = 0; i < argc; i++)
	{
		if (i > 0) strcat(out, " ");
		strcat(out, argv[i]);
	}
	return out;
}

static int set(const sc_key *k, const char *value, int write)
{
	int rc;

	if (k->op != 0)
	{
		rc = tos_kctl((uint32_t)k->op, value, (uint32_t)strlen(value) + 1);
		if (rc < 0)
		{
			fiprintf(stderr, "sysconf: %s = %s: %s\n", k->key, value,
			         rc == -TOS_EINVAL ? "the kernel does not take that value"
			                           : strerror(-rc));
			return SC_FAILED;
		}
	}
	else if (!write)
	{
		fiprintf(stderr, "sysconf: %s is only read at boot -- "
		         "\"sysconf -w %s ...\" writes it for the next one\n",
		         k->key, k->key);
		return SC_USAGE;
	}

	if (write && tos_conf_write(SYSCONF_PATH, k->key, value) != 0)
	{
		fiprintf(stderr, "sysconf: writing %s: %s\n", SYSCONF_PATH,
		         strerror(errno));
		if (k->op != 0)
			fiprintf(stderr, "sysconf: %s = %s is in force until the "
			         "reboot all the same\n", k->key, value);
		return SC_FAILED;
	}

	iprintf("%s = %s%s\n", k->key, value,
	        !write ? " (until the reboot)" :
	        k->op != 0 ? " (written to " SYSCONF_PATH ")" :
	        " (written to " SYSCONF_PATH ", from the next boot on)");
	return SC_OK;
}

int main(int argc, char **argv)
{
	const sc_key *k;
	char *value;
	int write = 0, arg = 1, rc;

	if (argc == 1) return show();

	if (strcmp(argv[1], "-r") == 0)
	{
		if (argc != 2) { usage(); return SC_USAGE; }
		return reload();
	}
	if (strcmp(argv[1], "-w") == 0)
	{
		write = 1;
		arg = 2;
	}
	if (argc - arg < 2 || argv[arg][0] == '-')
	{
		usage();
		return SC_USAGE;
	}

	k = find_key(argv[arg]);
	if (k == 0)
	{
		fiprintf(stderr, "sysconf: no setting \"%s\"\n", argv[arg]);
		usage();
		return SC_USAGE;
	}

	value = join(argc - arg - 1, argv + arg + 1);
	if (value == 0)
	{
		fiprintf(stderr, "sysconf: out of memory\n");
		return SC_FAILED;
	}
	rc = set(k, value, write);
	free(value);
	return rc;
}
