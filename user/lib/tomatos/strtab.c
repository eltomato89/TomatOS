/* TomatOS - texts in files, by language
*  Desc: tos_strtab_load() and tos_str(), as tomatos/strtab.h describes them.
*
*  THE STUB. Phase 0 of v0.9 fixed the interface and the generator, so that
*  the programs can name their words by key from the start. Loading is not
*  written yet: every table answers in English, from the texts
*  gen-strings.awk compiled in. Stream B reads the files; nothing outside
*  this file changes when it does.
*/
#include <tomatos/strtab.h>

int tos_strtab_load(tos_strtab *t, const char *lang)
{
	(void)lang;
	tos_strtab_free(t);
	return -1;
}

const char *tos_str(const tos_strtab *t, int id)
{
	const char *s;

	if (t == 0 || id < 0 || id >= t->count) return "";

	s = (t->text != 0) ? t->text[id] : 0;
	if (s == 0) s = t->english[id];

	return (s != 0) ? s : "";
}

void tos_strtab_free(tos_strtab *t)
{
	if (t == 0) return;
	t->text = 0;
	t->file = 0;
	t->lang[0] = 'e';
	t->lang[1] = 'n';
	t->lang[2] = '\0';
}
