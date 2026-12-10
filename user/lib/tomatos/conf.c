/* TomatOS - settings files
*  Desc: tos_conf_load() and its readers, as tomatos/conf.h describes them.
*
*  The file is read whole into one buffer and cut up in place: every key
*  and value is a terminated string inside that buffer, and the three
*  arrays point into it. One allocation for the text, one for the index,
*  and a lookup is a walk over count entries -- these files hold a dozen
*  settings, and a hash table would be the larger part of the code.
*/
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>
#include <tomatos/conf.h>

static int conf_key_char(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
	       (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}

static char *conf_trim(char *s, char *end)
{
	while (s < end && (*s == ' ' || *s == '\t')) s++;
	while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
		end--;
	*end = '\0';
	return s;
}

void tos_conf_free(tos_conf *c)
{
	if (c == 0) return;
	free(c->buf);
	free(c->key);
	memset(c, 0, sizeof(*c));
}

int tos_conf_load(tos_conf *c, const char *path)
{
	struct stat st;
	char *p, *eol, *eq, *k, *end;
	char *v = 0;
	int fd, lines, n, got, lineno;

	tos_conf_free(c);

	fd = open(path, O_RDONLY);
	if (fd < 0) return -1;
	if (fstat(fd, &st) != 0) { close(fd); return -1; }
	if (st.st_size > TOS_CONF_MAX_BYTES)
	{
		close(fd);
		errno = EFBIG;
		return -1;
	}

	c->buf = malloc((size_t)st.st_size + 1);
	if (c->buf == 0) { close(fd); errno = ENOMEM; return -1; }

	n = 0;
	while (n < (int)st.st_size)
	{
		got = (int)read(fd, c->buf + n, (size_t)st.st_size - (size_t)n);
		if (got < 0) { close(fd); tos_conf_free(c); return -1; }
		if (got == 0) break;
		n += got;
	}
	close(fd);
	c->buf[n] = '\0';
	end = c->buf + n;

	/* Room for one setting per line, the most there can be. */
	lines = 1;
	for (p = c->buf; p < end; p++)
		if (*p == '\n') lines++;

	c->key = malloc((size_t)lines * (2 * sizeof(char *) + sizeof(int)));
	if (c->key == 0) { tos_conf_free(c); errno = ENOMEM; return -1; }
	c->value = c->key + lines;
	c->line  = (int *)(c->value + lines);

	lineno = 0;
	for (p = c->buf; p < end; p = eol + 1)
	{
		lineno++;
		eol = memchr(p, '\n', (size_t)(end - p));
		if (eol == 0) eol = end;

		k = conf_trim(p, eol);
		if (*k == '\0' || *k == '#') continue;

		eq = strchr(k, '=');
		if (eq != 0)
		{
			v = conf_trim(eq + 1, eol);
			k = conf_trim(k, eq);
			for (p = k; *p != '\0' && conf_key_char(*p); p++)
				;
		}
		if (eq == 0 || *k == '\0' || *p != '\0')
		{
			if (c->bad++ == 0) c->bad_line = lineno;
			continue;
		}

		c->key[c->count]   = k;
		c->value[c->count] = v;
		c->line[c->count]  = lineno;
		c->count++;
	}

	return 0;
}

const char *tos_conf_get(const tos_conf *c, const char *key, const char *dflt)
{
	int i;

	if (c == 0) return dflt;

	/* From the end: the last of two settings of one key wins. */
	for (i = c->count - 1; i >= 0; i--)
		if (strcasecmp(c->key[i], key) == 0) return c->value[i];

	return dflt;
}

long tos_conf_long(const tos_conf *c, const char *key, long dflt)
{
	const char *v;
	char *rest;
	long n;

	v = tos_conf_get(c, key, 0);
	if (v == 0 || *v == '\0') return dflt;

	n = strtol(v, &rest, 0);
	return (*rest == '\0') ? n : dflt;
}

int tos_conf_bool(const tos_conf *c, const char *key, int dflt)
{
	const char *v;

	v = tos_conf_get(c, key, 0);
	if (v == 0) return dflt;

	if (!strcasecmp(v, "yes") || !strcasecmp(v, "true") ||
	    !strcasecmp(v, "on")  || !strcmp(v, "1"))
		return 1;
	if (!strcasecmp(v, "no") || !strcasecmp(v, "false") ||
	    !strcasecmp(v, "off") || !strcmp(v, "0"))
		return 0;

	return dflt;
}
