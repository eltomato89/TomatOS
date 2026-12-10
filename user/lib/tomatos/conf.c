/* TomatOS - settings files
*  Desc: tos_conf_load() and its readers, as tomatos/conf.h describes them.
*
*  The file is read whole into one buffer and cut up in place: every key
*  and value is a terminated string inside that buffer, and the three
*  arrays point into it. One allocation for the text, one for the index,
*  and a lookup is a walk over count entries -- these files hold a dozen
*  settings, and a hash table would be the larger part of the code.
*
*  tos_conf_write() works on the raw text instead, line by line, because
*  what it must keep is exactly what the reader throws away: the comments,
*  the blank lines and the way a person laid the file out.
*/
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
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

/* --- Writing ---------------------------------------------------------------- */

/* The whole file into a buffer of its own, terminated; *len gets its length.
*  A missing file is an empty one. 0 or -1 with errno set. */
static int conf_read_raw(const char *path, char **out, size_t *len)
{
	struct stat st;
	char *buf;
	int fd, got;
	size_t n = 0;

	*out = 0;
	*len = 0;

	fd = open(path, O_RDONLY);
	if (fd < 0)
	{
		if (errno != ENOENT) return -1;
		buf = malloc(1);
		if (buf == 0) { errno = ENOMEM; return -1; }
		buf[0] = '\0';
		*out = buf;
		return 0;
	}
	if (fstat(fd, &st) != 0) { close(fd); return -1; }
	if (st.st_size > TOS_CONF_MAX_BYTES)
	{
		close(fd);
		errno = EFBIG;
		return -1;
	}

	buf = malloc((size_t)st.st_size + 1);
	if (buf == 0) { close(fd); errno = ENOMEM; return -1; }

	while (n < (size_t)st.st_size)
	{
		got = (int)read(fd, buf + n, (size_t)st.st_size - n);
		if (got < 0) { close(fd); free(buf); return -1; }
		if (got == 0) break;
		n += (size_t)got;
	}
	close(fd);
	/* The writer puts back what it read: a file that came up short must
	*  not be written out short, losing its tail without a word. */
	if (n != (size_t)st.st_size)
	{
		free(buf);
		errno = EIO;
		return -1;
	}
	buf[n] = '\0';
	*out = buf;
	*len = n;
	return 0;
}

/* Whether the line [p, eol) sets key: the reader's rule, a key of key
*  characters before the first '=', compared without regard to case. */
static int conf_line_sets(const char *p, const char *eol, const char *key)
{
	const char *k, *end;
	size_t n = strlen(key);

	while (p < eol && (*p == ' ' || *p == '\t')) p++;
	if (p == eol || *p == '#') return 0;

	for (k = p; k < eol && conf_key_char(*k); k++)
		;
	end = k;
	while (k < eol && (*k == ' ' || *k == '\t')) k++;
	if (k == eol || *k != '=') return 0;

	return (size_t)(end - p) == n && strncasecmp(p, key, n) == 0;
}

static int conf_write_all(int fd, const char *buf, size_t len)
{
	ssize_t n;

	while (len > 0)
	{
		n = write(fd, buf, len);
		if (n <= 0) return -1;
		buf += n;
		len -= (size_t)n;
	}
	return 0;
}

int tos_conf_write(const char *path, const char *key, const char *value)
{
	char *old, *tmp;
	const char *p, *eol, *line = 0, *line_end = 0, *nl;
	size_t len, keylen, vallen, total;
	int fd, rc, crlf = 0, saved;

	if (path == 0 || key == 0 || value == 0) { errno = EINVAL; return -1; }

	keylen = strlen(key);
	if (keylen == 0) { errno = EINVAL; return -1; }
	for (p = key; *p != '\0'; p++)
		if (!conf_key_char(*p)) { errno = EINVAL; return -1; }
	if (strchr(value, '\n') != 0 || strchr(value, '\r') != 0)
	{
		errno = EINVAL;
		return -1;
	}
	vallen = strlen(value);

	if (conf_read_raw(path, &old, &len) != 0) return -1;

	/* The last line that sets key, and whether the file speaks CRLF. */
	for (p = old; p < old + len; p = eol + 1)
	{
		eol = memchr(p, '\n', (size_t)(old + len - p));
		if (eol == 0) eol = old + len;
		if (eol > p && eol < old + len && eol[-1] == '\r') crlf = 1;
		if (conf_line_sets(p, eol, key))
		{
			line = p;
			line_end = eol;
		}
		if (eol == old + len) break;
	}
	nl = crlf ? "\r\n" : "\n";

	/* At most: the old text, "key = value", and two line breaks of two
	*  bytes -- one for a last line that had none. A file the reader would
	*  refuse is not written. */
	total = len + keylen + 3 + vallen + 4;
	if (total > TOS_CONF_MAX_BYTES)
	{
		free(old);
		errno = EFBIG;
		return -1;
	}

	tmp = malloc(strlen(path) + 5);
	if (tmp == 0) { free(old); errno = ENOMEM; return -1; }
	strcpy(tmp, path);
	strcat(tmp, ".new");

	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) { saved = errno; free(old); free(tmp); errno = saved; return -1; }

	if (line != 0)
	{
		/* Everything before the line, the new line in its place (the old
		*  line's own break stays, so CRLF or not is kept), the rest. A
		*  line that ended in CR keeps it after the new text. */
		if (line_end > line && line_end < old + len && line_end[-1] == '\r')
			line_end--;
		rc = conf_write_all(fd, old, (size_t)(line - old));
		if (rc == 0) rc = conf_write_all(fd, key, keylen);
		if (rc == 0) rc = conf_write_all(fd, " = ", 3);
		if (rc == 0) rc = conf_write_all(fd, value, vallen);
		if (rc == 0) rc = conf_write_all(fd, line_end,
		                                 (size_t)(old + len - line_end));
	}
	else
	{
		rc = conf_write_all(fd, old, len);
		if (rc == 0 && len > 0 && old[len - 1] != '\n')
			rc = conf_write_all(fd, nl, strlen(nl));
		if (rc == 0) rc = conf_write_all(fd, key, keylen);
		if (rc == 0) rc = conf_write_all(fd, " = ", 3);
		if (rc == 0) rc = conf_write_all(fd, value, vallen);
		if (rc == 0) rc = conf_write_all(fd, nl, strlen(nl));
	}

	saved = errno;
	if (close(fd) != 0 && rc == 0) { rc = -1; saved = errno; }
	free(old);

	if (rc == 0 && rename(tmp, path) != 0)
	{
		rc = -1;
		saved = errno;
	}
	if (rc != 0) unlink(tmp);
	free(tmp);

	if (rc != 0) errno = saved;
	return rc;
}
