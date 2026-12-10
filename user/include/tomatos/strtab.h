/* TomatOS - texts in files, by language
*  Desc: The words a program shows, kept in /SHARE/LANG/<L>/<DOMAIN>.TXT
*        rather than compiled in, so that a translation is a file.
*
*  ONE FILE FORMAT, shared with the settings files (tomatos/conf.h): lines
*  of "KEY = text", "#" comments, blank lines ignored. The text runs to the
*  end of the line, with \n, \t and \\ for what a line cannot hold. A
*  value with a printf conversion in it ("Quit %s") must keep the same
*  conversions in every language.
*
*  THE ENGLISH FILE IS THE SOURCE. tools/gen-strings.awk reads
*  /SHARE/LANG/EN/<DOMAIN>.TXT at build time and writes a header with an
*  enum of the keys and the English texts as the compiled fallback. So a
*  program never runs without words: a missing file, a missing key or a
*  broken line falls back to English for exactly that text, and a key the
*  file has that the program does not know is ignored.
*
*  USE:
*
*      #include "strings_CALC.h"          generated, see the Makefile
*
*      static tos_strtab calc_str = TOS_STRTAB_INIT(CALC);
*      ...
*      tos_strtab_load(&calc_str, 0);     the language from $LANG
*      puts(tos_str(&calc_str, STR_CALC_TITLE));
*/
#ifndef TOMATOS_STRTAB_H
#define TOMATOS_STRTAB_H

typedef struct
{
	const char         *domain;   /* the file's name: "CALC"              */
	int                 count;    /* keys the program knows               */
	const char *const  *keys;     /* "TITLE", generated                   */
	const char *const  *english;  /* the fallback, generated              */
	const char        **text;     /* what tos_str() returns; 0 = English  */
	char               *file;     /* the loaded file, owned               */
	char                lang[8];  /* what was loaded: "en", "de"          */
} tos_strtab;

/* What gen-strings.awk generates for DOMAIN is named after it. */
#define TOS_STRTAB_INIT(DOMAIN) \
	{ #DOMAIN, STR_##DOMAIN##_COUNT, strtab_##DOMAIN##_keys, \
	  strtab_##DOMAIN##_en, 0, 0, "en" }

/* Loads the texts for lang ("de", "DE", "de_DE.UTF-8" all mean German; 0
*  takes $LANG, and no $LANG means English). Returns 0 when a file was
*  read, -1 when the program goes on in English. Loading again replaces
*  what was loaded. */
extern int tos_strtab_load(tos_strtab *t, const char *lang);

/* The text for id, never 0: the loaded one, else the English one, else "". */
extern const char *tos_str(const tos_strtab *t, int id);

/* Gives the loaded file back; the table answers in English again. */
extern void tos_strtab_free(tos_strtab *t);

#endif
