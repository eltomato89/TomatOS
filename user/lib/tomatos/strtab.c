/* TomatOS - texts in files, by language
*  Desc: tos_strtab_load() and tos_str(), as tomatos/strtab.h describes them.
*
*  WHICH LANGUAGE. The argument, or $LANG, cut down to its language: "de",
*  "DE", "de_DE" and "de_DE.UTF-8" are all German, read from
*  /SHARE/LANG/DE/<DOMAIN>.TXT. English, "C", "POSIX", an empty value and
*  no $LANG at all read nothing -- English is compiled in (gen-strings.awk),
*  so it needs no file, and a program in English opens none.
*
*  HOW A FILE IS READ. Whole, into one buffer, and cut up in place, the way
*  tos_conf_load() reads the settings: a value is unescaped where it lies
*  and t->text[id] points at it. A line whose key the program knows
*  overrides that one text; everything else -- comments, blank lines, keys
*  the program does not know, lines that are not "KEY = text" -- is passed
*  over without a word, because a translation written for a newer program
*  is still a good file for an older one.
*
*  THE ONE CHECK THAT IS NOT ABOUT FORMAT. A value goes into printf() as a
*  format, and "Quit %s" translated as "%d beenden" would read an int where
*  the program passes a pointer. So each value's conversions are compared
*  with the English text's, one by one -- the conversion letter, the length
*  modifier and any "*" -- and a value whose list differs is ignored, with
*  one line naming the key, and that text stays English. Flags, widths and
*  precisions may differ: they change the look, not what is read.
*/
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <tomatos/strtab.h>

#define STRTAB_DIR        "/SHARE/LANG/"
#define STRTAB_MAX_BYTES  65536

/* The language code of lang (or of $LANG), upper case, in out[3]; 0 when
*  it is English or names no language, so that there is no file to read. */
static int lang_code(const char *lang, char *out)
{
	if(lang == 0)
		lang = getenv("LANG");
	if(lang == 0 || !isalpha((unsigned char)lang[0]) ||
	   !isalpha((unsigned char)lang[1]) || isalpha((unsigned char)lang[2]))
		return 0;

	out[0] = (char)toupper((unsigned char)lang[0]);
	out[1] = (char)toupper((unsigned char)lang[1]);
	out[2] = '\0';
	return strcmp(out, "EN") != 0;
}

/* Undoes \n, \t and \\ in place; any other backslash stays as it is. */
static void unescape(char *s)
{
	char *d = s;

	while(*s)
	{
		if(s[0] == '\\' && (s[1] == 'n' || s[1] == 't' || s[1] == '\\'))
		{
			*d++ = (s[1] == 'n') ? '\n' : (s[1] == 't') ? '\t' : '\\';
			s += 2;
		}
		else
			*d++ = *s++;
	}
	*d = '\0';
}

/* The next conversion at *pp as a short signature in sig -- the stars, the
*  length modifier, the letter -- or 0 at the end of the string. "%%" is
*  no conversion and is skipped. */
static int next_conversion(const char **pp, char *sig, int size)
{
	const char *p = *pp;
	int n;

	for(;;)
	{
		p = strchr(p, '%');
		if(p == 0)
			return 0;
		p++;
		if(*p == '%')
		{
			p++;
			continue;
		}

		n = 0;
		while(*p && strchr("-+ #0123456789.*hljztL", *p))
		{
			if((*p == '*' || strchr("hljztL", *p)) && n < size - 2)
				sig[n++] = *p;
			p++;
		}
		sig[n++] = *p;         /* the letter, or NUL for a '%' at the end */
		sig[n] = '\0';
		if(*p)
			p++;
		*pp = p;
		return 1;
	}
}

/* Whether a translation reads the same arguments as the English text. */
static int same_conversions(const char *english, const char *text)
{
	char a[8];
	char b[8];
	int more_a;
	int more_b;

	for(;;)
	{
		more_a = next_conversion(&english, a, sizeof a);
		more_b = next_conversion(&text, b, sizeof b);
		if(more_a != more_b)
			return 0;
		if(!more_a)
			return 1;
		if(strcmp(a, b) != 0)
			return 0;
	}
}

static char *read_file(const char *path)
{
	struct stat st;
	char *buf;
	long n = 0;
	long got;
	int fd;

	fd = open(path, O_RDONLY);
	if(fd < 0)
		return 0;
	if(fstat(fd, &st) != 0)
	{
		close(fd);
		return 0;
	}
	if(st.st_size > STRTAB_MAX_BYTES)
	{
		close(fd);
		fprintf(stderr, "strtab: %s: larger than %d bytes, ignored\n",
		        path, STRTAB_MAX_BYTES);
		return 0;
	}

	buf = malloc((size_t)st.st_size + 1);
	if(buf == 0)
	{
		close(fd);
		return 0;
	}
	while(n < (long)st.st_size)
	{
		got = (long)read(fd, buf + n, (size_t)(st.st_size - n));
		if(got <= 0)
			break;
		n += got;
	}
	close(fd);
	buf[n] = '\0';
	return buf;
}

/* Cuts the file up and points t->text at the values it overrides. */
static void parse(tos_strtab *t, const char *path)
{
	char *p = t->file;
	char *eol;
	char *eq;
	char *key;
	char *val;
	char *end;
	int lineno = 0;
	int id;

	while(*p)
	{
		lineno++;
		eol = strchr(p, '\n');
		if(eol)
			*eol = '\0';
		end = p + strlen(p);
		key = p;
		p = eol ? eol + 1 : end;

		while(end > key && (end[-1] == '\r' || end[-1] == ' ' ||
		                    end[-1] == '\t'))
			*--end = '\0';
		while(*key == ' ' || *key == '\t')
			key++;
		if(*key == '\0' || *key == '#')
			continue;
		eq = strchr(key, '=');
		if(eq == 0)
			continue;

		val = eq + 1;
		while(eq > key && (eq[-1] == ' ' || eq[-1] == '\t'))
			eq--;
		*eq = '\0';
		while(*val == ' ' || *val == '\t')
			val++;

		for(id = 0; id < t->count; id++)
			if(strcmp(key, t->keys[id]) == 0)
				break;
		if(id == t->count)
			continue;

		unescape(val);
		if(!same_conversions(t->english[id], val))
		{
			fprintf(stderr, "strtab: %s line %d: %s has other %% "
			        "conversions than the English text, ignored\n",
			        path, lineno, key);
			continue;
		}
		t->text[id] = val;
	}
}

int tos_strtab_load(tos_strtab *t, const char *lang)
{
	char code[3];
	char path[64];

	if(t == 0)
		return -1;
	tos_strtab_free(t);
	if(t->count <= 0 || !lang_code(lang, code))
		return -1;

	snprintf(path, sizeof path, "%s%s/%s.TXT", STRTAB_DIR, code, t->domain);
	t->file = read_file(path);
	if(t->file == 0)
		return -1;

	t->text = calloc((size_t)t->count, sizeof *t->text);
	if(t->text == 0)
	{
		tos_strtab_free(t);
		return -1;
	}

	parse(t, path);
	t->lang[0] = (char)tolower((unsigned char)code[0]);
	t->lang[1] = (char)tolower((unsigned char)code[1]);
	t->lang[2] = '\0';
	return 0;
}

const char *tos_str(const tos_strtab *t, int id)
{
	const char *s;

	if(t == 0 || id < 0 || id >= t->count)
		return "";

	s = (t->text != 0) ? t->text[id] : 0;
	if(s == 0)
		s = t->english[id];

	return (s != 0) ? s : "";
}

void tos_strtab_free(tos_strtab *t)
{
	if(t == 0)
		return;
	free((void *)t->text);
	free(t->file);
	t->text = 0;
	t->file = 0;
	t->lang[0] = 'e';
	t->lang[1] = 'n';
	t->lang[2] = '\0';
}
