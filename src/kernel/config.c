/* TomatOS - the system settings
*  Desc: /ETC/SYSTEM.CFG, as config.h describes it: read at boot, read again
*        on request, changed one setting at a time by kctl().
*
*  ------------------------------------------------------------------------
*  The file
*  ------------------------------------------------------------------------
*      # a comment
*      hostname  = tomatos
*      timezone  = CET-1CEST,M3.5.0,M10.5.0/3
*      keyboard  = de
*      language  = en
*      autostart = gui
*      network   = dhcp            dhcp | static | off
*      address   = 10.0.2.15       these four: static only
*      netmask   = 255.255.255.0
*      gateway   = 10.0.2.2
*      dns       = 10.0.2.3
*
*  The format is libtomatos's (tomatos/conf.h): "key = value", "#" starts a
*  comment line, spaces around key and value do not count, keys without
*  regard to case, and the last of two settings of one key wins. The kernel
*  has no libtomatos, so this is a parser of its own; it is a loop over the
*  lines and one comparison per key, and keeping the two in agreement is a
*  matter of the format being that simple.
*
*  ------------------------------------------------------------------------
*  What a bad file costs
*  ------------------------------------------------------------------------
*  At most the line. A line that is not a setting, a key nobody knows and a
*  value that does not fit its key each print one "config: line N: ..." and
*  leave that key as it was -- the default, unless an earlier line set it.
*  A missing file is the defaults and one line saying so; a file that cannot
*  be read, or is longer than CONFIG_MAX_BYTES, is the same. Nothing here can
*  stop the boot: the worst a file can do is be ignored.
*
*  The defaults are what the machine did before there was a file, and
*  /ETC/SYSTEM.CFG as shipped spells out exactly those values, so a volume
*  with the shipped file and a volume without one boot the same way.
*
*  ------------------------------------------------------------------------
*  Who owns what
*  ------------------------------------------------------------------------
*  The time zone lives in tz.c and the keyboard layout in keymap.c, which
*  are what the clock and the keyboard read; this file parses and hands the
*  value over. The rest -- host name, language, autostart, the network -- is
*  kept here, for the callers in config.h and for kinfo(SYSTEM).
*
*  A setting changed by kctl() holds until the next boot, or until
*  CONFIG_RELOAD reads the file again, which puts every key back to what the
*  file says. Writing a change into the file is the job of the program that
*  asks ("sysconf -w"): /ETC belongs to the user, and the kernel does not
*  rewrite a file somebody wrote by hand. The network keys and autostart are
*  only read at boot; changing the network while it runs is kctl(NET_SET).
*/
#include <system.h>
#include <stdio.h>
#include <string.h>
#include <mm.h>
#include <fat.h>
#include <tz.h>
#include <keymap.h>
#include <config.h>
#include <tomatos/abi.h>

#define CONFIG_PATH       "/ETC/SYSTEM.CFG"

/* Largest file read. A settings file is a dozen lines; anything near this
*  is not one, and a cut-off setting would be worse than none. */
#define CONFIG_MAX_BYTES  4096

#define CONFIG_HOSTNAME_MAX  32   /* tos_ki_system.hostname */
#define CONFIG_LANGUAGE_MAX  8    /* tos_ki_system.language */
#define CONFIG_AUTOSTART_MAX 128  /* RUN_AUTOSTART_MAX in main.c */

#define CONFIG_DEFAULT_HOSTNAME  "tomatos"
#define CONFIG_DEFAULT_KEYBOARD  "de"
#define CONFIG_DEFAULT_LANGUAGE  "en"
#define CONFIG_DEFAULT_AUTOSTART "gui"

static char     cfg_hostname[CONFIG_HOSTNAME_MAX];
static char     cfg_language[CONFIG_LANGUAGE_MAX];
static char     cfg_autostart[CONFIG_AUTOSTART_MAX];
static int      cfg_net;
static int      cfg_sshd;
static uint32_t cfg_ip, cfg_mask, cfg_gateway, cfg_dns;
static char     cfg_source[32];      /* tos_ki_system.config */
static int      cfg_ready;           /* the defaults are in place */

/* The default environment, as config_default_env() hands it to exec.c. TZ
*  and LANG are rebuilt whenever their setting changes, so a program started
*  after "sysconf timezone ..." gets the new zone. Arrays of their own
*  rather than pointers to the settings, because a program is handed whole
*  "NAME=value" strings. */
static char cfg_env_tz[3 + TZ_SPEC_MAX];
static char cfg_env_lang[5 + CONFIG_LANGUAGE_MAX];

static const char *const cfg_env[] =
{
	"PATH=/BIN",
	"HOME=/",
	cfg_env_tz,
	"TERM=tomatos",
	cfg_env_lang
};
#define CONFIG_ENVC ((int)(sizeof(cfg_env) / sizeof(cfg_env[0])))

typedef char config_env_fits[(CONFIG_ENVC <= CONFIG_ENV_MAX) ? 1 : -1];

/* --- Small helpers -------------------------------------------------------- */

/* Settings are read by every program start and changed from a system call;
*  a string is copied with interrupts off so that nobody reads half of one.
*  A pair of its own, as kb.c explains. */
static unsigned long config_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void config_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

static char config_lower(char c)
{
	return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* Equal without regard to case. */
static int config_same(const char *a, const char *b)
{
	while(*a != '\0' && config_lower(*a) == config_lower(*b))
	{
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

/* Copies src into dst of size max, cut to fit. */
static void config_copy(char *dst, const char *src, size_t max)
{
	size_t n = strlen(src);

	if(n >= max) n = max - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

/* The same, with interrupts off: for the strings somebody else may read. */
static void config_store(char *dst, const char *src, size_t max)
{
	unsigned long flags;

	flags = config_irq_save();
	config_copy(dst, src, max);
	config_irq_restore(flags);
}

/* "NAME=" and a value, into dst of size max. */
static void config_env_put(char *dst, size_t max, const char *name,
                           const char *value)
{
	unsigned long flags;
	size_t n = strlen(name);

	flags = config_irq_save();
	memcpy(dst, name, n);
	config_copy(dst + n, value, max - n);
	config_irq_restore(flags);
}

static void config_env_update(void)
{
	config_env_put(cfg_env_tz, sizeof(cfg_env_tz), "TZ=", tz_spec());
	config_env_put(cfg_env_lang, sizeof(cfg_env_lang), "LANG=", cfg_language);
}

/* A dotted quad, in host byte order. 1 on success. */
static int config_parse_ip(const char *s, uint32_t *out)
{
	uint32_t ip = 0;
	unsigned int part, digits;
	int i;

	for(i = 0; i < 4; i++)
	{
		part = 0;
		digits = 0;
		while(*s >= '0' && *s <= '9' && digits < 3)
		{
			part = part * 10 + (unsigned int)(*s - '0');
			s++;
			digits++;
		}
		if(digits == 0 || part > 255) return 0;
		ip = (ip << 8) | part;
		if(i < 3)
		{
			if(*s != '.') return 0;
			s++;
		}
	}
	if(*s != '\0') return 0;
	*out = ip;
	return 1;
}

/* --- The settings, one at a time ------------------------------------------- */

/* Letters, digits, '-' and '.', starting with a letter or digit: what a
*  host name may hold (RFC 1123), at most 31 characters. */
static int config_set_hostname(const char *v)
{
	const char *p;
	size_t n = strlen(v);

	if(n == 0 || n >= CONFIG_HOSTNAME_MAX || *v == '-' || *v == '.')
		return -1;
	for(p = v; *p != '\0'; p++)
	{
		if(!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
		     (*p >= '0' && *p <= '9') || *p == '-' || *p == '.'))
			return -1;
	}
	config_store(cfg_hostname, v, sizeof(cfg_hostname));
	return 0;
}

static int config_set_timezone(const char *v)
{
	if(tz_set(v) != 0) return -1;
	config_env_update();
	return 0;
}

static int config_set_keyboard(const char *v)
{
	char name[8];
	size_t i;

	for(i = 0; v[i] != '\0' && i < sizeof(name) - 1; i++)
		name[i] = config_lower(v[i]);
	name[i] = '\0';
	if(v[i] != '\0') return -1;
	return keymap_select(name);
}

/* Two to seven letters, kept in lower case: "en", "de". Whether there are
*  texts for one is the programs' business (/SHARE/LANG); one without falls
*  back to English there. */
static int config_set_language(const char *v)
{
	char name[CONFIG_LANGUAGE_MAX];
	size_t i;

	for(i = 0; v[i] != '\0'; i++)
	{
		if(i >= sizeof(name) - 1) return -1;
		name[i] = config_lower(v[i]);
		if(name[i] < 'a' || name[i] > 'z') return -1;
	}
	if(i < 2) return -1;
	name[i] = '\0';

	config_store(cfg_language, name, sizeof(cfg_language));
	config_env_update();
	return 0;
}

/* A command line, or "none" for no autostart. */
static int config_set_autostart(const char *v)
{
	if(strlen(v) >= CONFIG_AUTOSTART_MAX) return -1;
	if(config_same(v, "none")) v = "";
	config_store(cfg_autostart, v, sizeof(cfg_autostart));
	return 0;
}

static int config_set_network(const char *v)
{
	if(config_same(v, "dhcp"))        cfg_net = CONFIG_NET_DHCP;
	else if(config_same(v, "static")) cfg_net = CONFIG_NET_STATIC;
	else if(config_same(v, "off"))    cfg_net = CONFIG_NET_OFF;
	else return -1;
	return 0;
}

static int config_set_sshd(const char *v)
{
	if(config_same(v, "on"))       cfg_sshd = 1;
	else if(config_same(v, "off")) cfg_sshd = 0;
	else return -1;
	return 0;
}

static int config_set_ip(const char *v, uint32_t *out)
{
	return config_parse_ip(v, out) ? 0 : -1;
}

/* Back to what the machine does without a file. */
static void config_defaults(void)
{
	config_set_hostname(CONFIG_DEFAULT_HOSTNAME);
	tz_set(TZ_DEFAULT);
	keymap_select(CONFIG_DEFAULT_KEYBOARD);
	config_store(cfg_language, CONFIG_DEFAULT_LANGUAGE, sizeof(cfg_language));
	config_set_autostart(CONFIG_DEFAULT_AUTOSTART);
	cfg_net = CONFIG_NET_DHCP;
	cfg_sshd = 0;
	cfg_ip = cfg_mask = cfg_gateway = cfg_dns = 0;
	cfg_source[0] = '\0';
	config_env_update();
	cfg_ready = 1;
}

/* One "key = value" from the file: 0, -1 for a value the key refuses, -2
*  for a key nobody knows. */
static int config_apply(const char *key, const char *value)
{
	if(config_same(key, "hostname"))  return config_set_hostname(value);
	if(config_same(key, "timezone"))  return config_set_timezone(value);
	if(config_same(key, "keyboard"))  return config_set_keyboard(value);
	if(config_same(key, "language"))  return config_set_language(value);
	if(config_same(key, "autostart")) return config_set_autostart(value);
	if(config_same(key, "sshd"))      return config_set_sshd(value);
	if(config_same(key, "network"))   return config_set_network(value);
	if(config_same(key, "address"))   return config_set_ip(value, &cfg_ip);
	if(config_same(key, "netmask"))   return config_set_ip(value, &cfg_mask);
	if(config_same(key, "gateway"))   return config_set_ip(value, &cfg_gateway);
	if(config_same(key, "dns"))       return config_set_ip(value, &cfg_dns);
	return -2;
}

/* --- Reading the file --------------------------------------------------- */

static int config_key_char(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
	       (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}

static char *config_trim(char *s, char *end)
{
	while(s < end && (*s == ' ' || *s == '\t')) s++;
	while(end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
		end--;
	*end = '\0';
	return s;
}

/* Cuts text (len bytes) into lines and applies each. */
static void config_parse(char *text, uint32_t len)
{
	char *p, *eol, *eq, *key, *value, *k, *end;
	int line = 0;
	int rc;

	end = text + len;
	for(p = text; p < end; p = eol + 1)
	{
		line++;
		for(eol = p; eol < end && *eol != '\n'; eol++)
			;

		key = config_trim(p, eol);
		if(*key == '\0' || *key == '#') continue;

		for(eq = key; *eq != '\0' && *eq != '='; eq++)
			;
		if(*eq != '=')
		{
			printf("config: line %d: not \"key = value\", ignored\n", line);
			continue;
		}
		value = config_trim(eq + 1, eq + 1 + strlen(eq + 1));
		key = config_trim(key, eq);
		for(k = key; *k != '\0' && config_key_char(*k); k++)
			;
		if(*key == '\0' || *k != '\0')
		{
			printf("config: line %d: not \"key = value\", ignored\n", line);
			continue;
		}

		rc = config_apply(key, value);
		if(rc == -2)
			printf("config: line %d: unknown setting \"%s\", ignored\n",
			       line, key);
		else if(rc != 0)
			printf("config: line %d: \"%s\" is not a valid %s, ignored\n",
			       line, value, key);
	}
}

/* Reads the file and applies it on top of the defaults. 0, or -1 when there
*  was no file to read (the defaults then stand, and the reason is printed). */
static int config_read(void)
{
	fat_node *node;
	uint32_t size;
	char *text;
	int got;

	config_defaults();

	if(!fat_mounted())
	{
		printf("Settings: no volume -- the defaults\n");
		return -1;
	}
	if(fat_open_node(CONFIG_PATH, 0, &node) != 0)
	{
		printf("Settings: no %s -- the defaults\n", CONFIG_PATH);
		return -1;
	}

	if(fat_node_is_dir(node))
	{
		fat_node_put(node);
		printf("config: %s is a directory -- the defaults\n", CONFIG_PATH);
		return -1;
	}

	size = fat_node_size(node);
	if(size > CONFIG_MAX_BYTES)
	{
		fat_node_put(node);
		printf("config: %s is larger than 4 KiB, not read -- the defaults\n",
		       CONFIG_PATH);
		return -1;
	}

	/* On the heap: a 4 KiB kernel stack has no room for the file. */
	text = (char *)malloc(size + 1);
	if(text == 0)
	{
		fat_node_put(node);
		printf("config: no memory for %s -- the defaults\n", CONFIG_PATH);
		return -1;
	}

	got = (size > 0) ? fat_node_read(node, 0, size, text) : 0;
	fat_node_put(node);
	if(got < 0)
	{
		free(text);
		printf("config: %s could not be read -- the defaults\n", CONFIG_PATH);
		return -1;
	}
	text[got] = '\0';

	config_parse(text, (uint32_t)got);
	free(text);

	/* Static addresses without an address are no configuration at all;
	*  asking DHCP is the better guess than an interface with nothing. */
	if(cfg_net == CONFIG_NET_STATIC && cfg_ip == 0)
	{
		printf("config: network = static, but no address -- using dhcp\n");
		cfg_net = CONFIG_NET_DHCP;
	}

	config_store(cfg_source, CONFIG_PATH, sizeof(cfg_source));
	return 0;
}

void config_load(void)
{
	if(config_read() == 0)
		printf("Settings: %s -- host %s, keyboard %s, zone %s\n",
		       CONFIG_PATH, cfg_hostname, keymap_name(), tz_spec());
}

/* --- What the rest of the kernel asks -------------------------------------- */

const char *config_autostart(void)
{
	return cfg_ready ? cfg_autostart : CONFIG_DEFAULT_AUTOSTART;
}

int config_sshd(void)
{
	return cfg_ready ? cfg_sshd : 0;
}

int config_net_mode(void)
{
	return cfg_ready ? cfg_net : CONFIG_NET_DHCP;
}

void config_net_static(uint32_t *ip, uint32_t *mask, uint32_t *gateway,
                       uint32_t *dns)
{
	*ip = cfg_ip;
	*mask = cfg_mask;
	*gateway = cfg_gateway;
	*dns = cfg_dns;
}

int config_default_env(const char **out, int max)
{
	int i;

	/* A program started before config_load() would find the buffers
	*  empty. */
	if(!cfg_ready)
		config_defaults();

	for(i = 0; i < CONFIG_ENVC && i < max; i++)
		out[i] = cfg_env[i];

	return i;
}

/* --- kinfo(SYSTEM) and kctl() ---------------------------------------------- */

int config_kinfo_system(tos_ki_system *out)
{
	unsigned long flags;

	if(!cfg_ready)
		config_defaults();

	flags = config_irq_save();
	config_copy(out->hostname, cfg_hostname, sizeof(out->hostname));
	config_copy(out->timezone, tz_spec(), sizeof(out->timezone));
	config_copy(out->keyboard, keymap_name(), sizeof(out->keyboard));
	config_copy(out->language, cfg_language, sizeof(out->language));
	config_copy(out->config, cfg_source, sizeof(out->config));
	config_irq_restore(flags);

	config_copy(out->version, tomatos_version(), sizeof(out->version));
	config_copy(out->build, tomatos_build(), sizeof(out->build));
	return 0;
}

int config_kctl(uint32_t op, const void *arg, uint32_t len)
{
	char value[TZ_SPEC_MAX];
	uint32_t i;
	int rc;

	if(op == TOS_KC_CONFIG_RELOAD)
	{
		config_read();
		return 0;
	}

	if(op < TOS_KC_HOSTNAME || op > TOS_KC_LANGUAGE)
		return -TOS_EINVAL;

	/* A string, not necessarily terminated within len. */
	for(i = 0; i < len && ((const char *)arg)[i] != '\0'; i++)
		;
	if(i == 0 || i >= sizeof(value)) return -TOS_EINVAL;
	memcpy(value, arg, i);
	value[i] = '\0';

	if(!cfg_ready)
		config_defaults();

	switch(op)
	{
	case TOS_KC_HOSTNAME: rc = config_set_hostname(value); break;
	case TOS_KC_TIMEZONE: rc = config_set_timezone(value); break;
	case TOS_KC_KEYMAP:   rc = config_set_keyboard(value); break;
	default:              rc = config_set_language(value); break;
	}
	return rc == 0 ? 0 : -TOS_EINVAL;
}
