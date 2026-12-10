/* TomatOS - gfxtest: the faces, pictures and texts the volume ships
*  Desc: Loads every .TFN face and every .BMP picture in /SHARE, checks that
*        a missing or broken file falls back instead of failing, and reads
*        its own words in English and German.
*
*  Since v0.9 the typefaces, the pictures and the words are files, and a
*  file can be missing or damaged in ways compiled data never was. The
*  desktop only shows the good case; this program goes looking for the bad
*  ones, so that tools/smoke_steps/assets.py can assert on lines rather
*  than on a screenshot:
*
*    - each of the eight faces comes from its file, measures text, and is
*      not the 8x8 fallback;
*    - a face that is missing, cut in half, or has one glyph pointing past
*      its coverage gives the fallback, which still measures 8 pixels per
*      character;
*    - each picture loads at its size, and the ones still compiled into
*      libgfx (gfxassets.c) come out of their files to the bit -- the
*      premultiplication in gfxload.c rounds as the generator did;
*    - a BMP cut short is refused;
*    - the GFXTEST text domain answers in English with no file, and in
*      German from /SHARE/LANG/DE/GFXTEST.TXT for "de", "DE" and
*      "de_DE.UTF-8", including a value that is refused because its printf
*      conversions differ from the English text's.
*
*  The broken files are made here, in the root of the volume, from the
*  good ones, and deleted afterwards. Every check prints one line; the last
*  line says whether all of them held, and so does the exit status.
*/
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <tomatos/gfxlib.h>
#include <tomatos/gfxassets.h>
#include <tomatos/strtab.h>
#include "strings_GFXTEST.h"

#define FONTS     "/SHARE/FONTS/"
#define IMAGES    "/SHARE/IMAGES/"
#define TMP_FONT  "/GFXTEST.TFN"
#define TMP_BMP   "/GFXTEST.BMP"

static int checks;
static int failed;

static void check(int ok, const char *what)
{
	checks++;
	if(!ok)
		failed++;
	printf("gfxtest: %s %s\n", what, ok ? "ok" : "FAILED");
}

/* The whole of a file, for making broken copies of it. */
static unsigned char *slurp(const char *path, long *len)
{
	struct stat st;
	unsigned char *buf;
	int fd;

	fd = open(path, O_RDONLY);
	if(fd < 0)
		return 0;
	buf = 0;
	if(fstat(fd, &st) == 0 && st.st_size > 0)
	{
		buf = malloc((size_t)st.st_size);
		if(buf && read(fd, buf, (size_t)st.st_size) != (long)st.st_size)
		{
			free(buf);
			buf = 0;
		}
		*len = (long)st.st_size;
	}
	close(fd);
	return buf;
}

static int spill(const char *path, const unsigned char *buf, long len)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	int ok;

	if(fd < 0)
		return 0;
	ok = write(fd, buf, (size_t)len) == len;
	close(fd);
	return ok;
}


/* ------------------------------------------------------------------ */
/* Faces                                                               */
/* ------------------------------------------------------------------ */

static void test_faces(void)
{
	char line[96];
	char last[4];
	const gfx_font *f;
	unsigned int code;
	int from_files = 0;
	int i;

	/* Each face is measured on its last glyph, in UTF-8: the subset faces
	*  share no character (the Calculator's operators have no digit), and
	*  the last one is never the space. */
	for(i = 0; i < GFX_FONT_COUNT; i++)
	{
		f = gfx_font_get(i);
		code = f->glyphs[f->nglyphs - 1].code;
		if(code < 0x80)
		{
			last[0] = (char)code;
			last[1] = '\0';
		}
		else if(code < 0x800)
		{
			last[0] = (char)(0xC0 | (code >> 6));
			last[1] = (char)(0x80 | (code & 0x3F));
			last[2] = '\0';
		}
		else
		{
			last[0] = (char)(0xE0 | (code >> 12));
			last[1] = (char)(0x80 | ((code >> 6) & 0x3F));
			last[2] = (char)(0x80 | (code & 0x3F));
			last[3] = '\0';
		}
		snprintf(line, sizeof line, "face %d (%s, %d glyphs, U+%04X %d px)",
		         i, f->name, f->nglyphs, code, gfx_font_width(f, last));
		check(!gfx_font_is_fallback(f) && gfx_font_width(f, last) > 0,
		      line);
		if(!gfx_font_is_fallback(f))
			from_files++;
	}
	snprintf(line, sizeof line, "%d faces from files", from_files);
	check(from_files == GFX_FONT_COUNT, line);
}

/* A face that must come back as the fallback: 8x8, one cell a character. */
static void expect_fallback(const char *path, const char *what)
{
	const gfx_font *f = gfx_font_load(path, GFX_FONT_UI);

	check(gfx_font_is_fallback(f) && gfx_font_width(f, "abc") == 24, what);
	gfx_font_free(f);
}

static void test_broken_faces(void)
{
	unsigned char *buf;
	unsigned long gl_off;
	long len = 0;

	expect_fallback(FONTS "NOPE.TFN", "missing font falls back");

	buf = slurp(FONTS "UI.TFN", &len);
	if(buf == 0 || len < 64)
	{
		check(0, "reading UI.TFN to break it");
		free(buf);
		return;
	}

	/* Cut in half: the header's length no longer matches. */
	if(spill(TMP_FONT, buf, len / 2))
		expect_fallback(TMP_FONT, "truncated font falls back");
	else
		check(0, "writing " TMP_FONT);

	/* Whole, but the first glyph's bitmap starts past the coverage: only
	*  the check of every glyph can see this one. */
	gl_off = buf[28] | (buf[29] << 8) | ((unsigned long)buf[30] << 16) |
	         ((unsigned long)buf[31] << 24);
	if(gl_off + 12 <= (unsigned long)len)
	{
		memset(buf + gl_off + 8, 0xFF, 4);
		if(spill(TMP_FONT, buf, len))
			expect_fallback(TMP_FONT, "font with a bad glyph falls back");
		else
			check(0, "writing " TMP_FONT);
	}

	unlink(TMP_FONT);
	free(buf);

	/* And the loaded faces still work beside a fallback. */
	check(!gfx_font_is_fallback(gfx_font_get(GFX_FONT_UI)),
	      "faces unaffected by the fallbacks");
}


/* ------------------------------------------------------------------ */
/* Pictures                                                            */
/* ------------------------------------------------------------------ */

static const struct
{
	const char      *file;
	int              w;
	int              h;
	const gfx_image *compiled;    /* still in gfxassets.c, or 0 */
} pictures[] =
{
	{ "WALLPAPR.BMP", 240, 135, 0 },
	{ "DISK64.BMP",    64,  64, 0 },
	{ "TOMATO96.BMP",  96,  96, &img_tomato96 },
	{ "TOMATO32.BMP",  32,  32, &img_tomato32 },
	{ "FILES.BMP",     56,  56, &img_dock_files },
	{ "CALC.BMP",      56,  56, &img_dock_calc },
	{ "CLOCK.BMP",     56,  56, &img_dock_clock },
	{ "ACTIVITY.BMP",  56,  56, &img_dock_activity },
	{ "WELCOME.BMP",   56,  56, &img_dock_help },
	{ "TERMINAL.BMP",  56,  56, &img_dock_console }
};

#define NPICTURES  ((int)(sizeof pictures / sizeof pictures[0]))

static void test_pictures(void)
{
	char path[48];
	char line[96];
	gfx_image *img;
	int loaded = 0;
	int ok;
	int i;

	for(i = 0; i < NPICTURES; i++)
	{
		snprintf(path, sizeof path, IMAGES "%s", pictures[i].file);
		img = gfx_image_load(path);
		ok = img != 0 && img->w == pictures[i].w && img->h == pictures[i].h;
		if(ok && pictures[i].compiled)
			ok = memcmp(img->px, pictures[i].compiled->px,
			            (size_t)img->w * img->h * 4) == 0;
		snprintf(line, sizeof line, "picture %s %dx%d%s", pictures[i].file,
		         img ? img->w : 0, img ? img->h : 0,
		         pictures[i].compiled ? ", same as compiled" : "");
		check(ok, line);
		if(img)
			loaded++;
		gfx_image_free(img);
	}
	snprintf(line, sizeof line, "%d pictures from files", loaded);
	check(loaded == NPICTURES, line);
}

static void test_broken_picture(void)
{
	unsigned char *buf;
	gfx_image *img;
	long len = 0;

	check(gfx_image_load(IMAGES "NOPE.BMP") == 0, "missing BMP refused");

	buf = slurp(IMAGES "TOMATO32.BMP", &len);
	if(buf == 0 || !spill(TMP_BMP, buf, len / 2))
	{
		check(0, "making a truncated BMP");
		free(buf);
		return;
	}
	img = gfx_image_load(TMP_BMP);
	check(img == 0, "truncated BMP refused");
	gfx_image_free(img);
	unlink(TMP_BMP);
	free(buf);
}


/* ------------------------------------------------------------------ */
/* Texts                                                               */
/* ------------------------------------------------------------------ */

static tos_strtab words = TOS_STRTAB_INIT(GFXTEST);

static void test_strings(void)
{
	char line[96];
	int ok;

	/* English: no file read, the compiled table. */
	ok = tos_strtab_load(&words, "en") == -1 &&
	     strcmp(words.lang, "en") == 0 &&
	     strcmp(tos_str(&words, STR_GFXTEST_GREETING),
	            "Hello from the compiled table") == 0 &&
	     strcmp(tos_str(&words, STR_GFXTEST_ESCAPES), "one\ttwo\\three") == 0;
	check(ok, "strtab en");

	/* German, by each of the names it goes by. */
	ok = tos_strtab_load(&words, "DE") == 0 &&
	     strcmp(tos_str(&words, STR_GFXTEST_GREETING),
	            "Hallo aus der Datei") == 0;
	ok = ok && tos_strtab_load(&words, "de_DE.UTF-8") == 0 &&
	     strcmp(words.lang, "de") == 0 &&
	     strcmp(tos_str(&words, STR_GFXTEST_GREETING),
	            "Hallo aus der Datei") == 0 &&
	     strcmp(tos_str(&words, STR_GFXTEST_ESCAPES), "eins\tzwei\\drei") == 0 &&
	     strcmp(tos_str(&words, STR_GFXTEST_ONLY_EN), "only in English") == 0;
	snprintf(line, sizeof line, tos_str(&words, STR_GFXTEST_OF), 2, 3);
	ok = ok && strcmp(line, "2 von 3") == 0;
	check(ok, "strtab de");

	/* "%d Bilder" for "%s pictures": refused, the English text stays. */
	check(strcmp(tos_str(&words, STR_GFXTEST_FORMAT), "%s pictures") == 0,
	      "strtab refuses other conversions");

	/* And back: the German file is given up. */
	tos_strtab_free(&words);
	ok = strcmp(words.lang, "en") == 0 &&
	     strcmp(tos_str(&words, STR_GFXTEST_GREETING),
	            "Hello from the compiled table") == 0;
	check(ok, "strtab back to English");
}

int main(void)
{
	test_faces();
	test_broken_faces();
	test_pictures();
	test_broken_picture();
	test_strings();

	if(failed)
		printf("gfxtest: %d of %d checks FAILED\n", failed, checks);
	else
		printf("gfxtest: all %d checks passed\n", checks);
	return failed ? 1 : 0;
}
