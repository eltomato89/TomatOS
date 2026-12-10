/* TomatOS - faces and pictures from files
*  Desc: gfx_font_get(), gfx_font_load() and gfx_image_load(): the typefaces
*        in /SHARE/FONTS (.TFN) and the pictures in /SHARE/IMAGES (.BMP),
*        read and checked at run time, with a fallback for every failure.
*
*  ------------------------------------------------------------------------
*  Why the faces and pictures are files
*  ------------------------------------------------------------------------
*  Until v0.9 the eight Inter faces and the larger pictures were C arrays
*  linked into every program that drew -- about 350 KB of the desktop's
*  500 KB -- and every program that drew a word carried its own copy. As
*  files on the volume they cost a program nothing until it draws, and a
*  new wallpaper or a fixed glyph is a copied file rather than a rebuilt
*  desktop.
*
*  What this costs is the guarantee: a file can be missing, cut short or
*  plain wrong, and a compiled array could not. So both readers below treat
*  the file as hostile. Every offset, size and count in it is checked
*  against the bytes that were actually read before anything points into
*  them, and a file that fails one check is refused WHOLE -- a face with one
*  glyph pointing past the end would draw garbage, or fault, on exactly the
*  string that uses that glyph, long after loading said yes. A refusal
*  prints one line and the program goes on with its fallback.
*
*  ------------------------------------------------------------------------
*  Faces: .TFN
*  ------------------------------------------------------------------------
*  tools/gen-assets.py writes them; docs/graphics.md has the layout. The
*  file is built so that loading is one read and a check: the glyph records
*  are gfx_glyph field for field, the Latin-1 index is the face's latin1[]
*  as it stands, and the coverage offsets count from the coverage block --
*  so the gfx_font handed out points INTO the file's buffer, and nothing is
*  copied or converted. That only works because this is a little-endian
*  machine and gfx_glyph has no padding; the typedef below stops the build
*  the day the second stops being true.
*
*  gfx_font_get() loads each face the first time it is asked for and keeps
*  it for the life of the process. A missing or broken file gives the
*  FALLBACK FACE instead: libgfx's own 8x8 font (gfxdraw.c), drawn once
*  into coverage bytes by gfx_char() at an integer scale that brings it near
*  the size of the face it stands in for. Plain, but every ASCII character
*  is there and every program keeps its words.
*
*  ------------------------------------------------------------------------
*  Pictures: .BMP
*  ------------------------------------------------------------------------
*  The subset tools/gen-assets.py writes and docs/graphics.md describes:
*  uncompressed 24 bits per pixel, or 32 with BI_BITFIELDS and the masks
*  A8R8G8B8 (a BITMAPV4HEADER or larger, since the plain 40-byte header has
*  no alpha mask); bottom-up or top-down; at most 2048 pixels a side. That
*  is what a picture with soft edges needs and what every editor can write.
*  Palettes, RLE and 16-bit pixels are refused.
*
*  BMP keeps the alpha straight; gfx_image wants it premultiplied, so the
*  pixels are multiplied here, with the rounding the generator used when the
*  pictures were compiled in -- a picture draws to the bit as it did then.
*  It is read a row at a time, so a 2048 x 2048 one costs its 16 MB of
*  pixels and not twice that.
*/
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <tomatos/gfxlib.h>

/* The records in the file are gfx_glyph exactly; see the header. */
typedef char gfxload_glyph_is_12_bytes[(sizeof(gfx_glyph) == 12) ? 1 : -1];

#define FONT_DIR          "/SHARE/FONTS/"

#define TFN_HEADER        64
#define TFN_LATIN1_BYTES  (256 * 2)
#define TFN_MAX_BYTES     (1024L * 1024L)
#define TFN_MAX_GLYPHS    8192

#define BMP_FILE_HEADER   14
#define BMP_MAX_INFO      124        /* BITMAPV5HEADER, the largest there is */
#define BMP_MAX_SIDE      2048

/* The faces, in GFX_FONT_* order, and the size each was rendered at -- which
*  is what picks the fallback's scale. */
static const struct
{
	const char *file;
	int         size;
} face_files[GFX_FONT_COUNT] =
{
	{ "UI.TFN",      13 },
	{ "UIBOLD.TFN",  13 },
	{ "SMALL.TFN",   11 },
	{ "LARGE.TFN",   22 },
	{ "BUTTON.TFN",  24 },
	{ "OP.TFN",      36 },
	{ "DISPLAY.TFN", 48 },
	{ "DISPLYS.TFN", 30 }
};

/* A face read from a file: the gfx_font first, so the pointer handed out is
*  the pointer to free. */
typedef struct
{
	gfx_font       font;
	unsigned char *data;
} loaded_font;

static const gfx_font *faces[GFX_FONT_COUNT];
static int             pictures_loaded;

static unsigned int rd16(const unsigned char *p)
{
	return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static unsigned long rd32(const unsigned char *p)
{
	return (unsigned long)p[0] | ((unsigned long)p[1] << 8) |
	       ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

/* Whether [off, off + size) lies inside len bytes, without the sum
*  overflowing. */
static int span_ok(unsigned long off, unsigned long size, unsigned long len)
{
	return off <= len && size <= len - off;
}

/* One line, and the program goes on. */
static void note(const char *path, const char *why, const char *then)
{
	fprintf(stderr, "gfx: %s: %s%s\n", path, why, then);
}

static const char *open_error(void)
{
	return (errno == ENOENT) ? "missing" : strerror(errno);
}

/* The whole file, or 0 with *why set. A file larger than max is refused
*  rather than read in part. */
static unsigned char *read_whole(const char *path, long max,
                                 unsigned long *len, const char **why)
{
	struct stat st;
	unsigned char *buf;
	long n = 0;
	long got;
	int fd;

	fd = open(path, O_RDONLY);
	if(fd < 0)
	{
		*why = open_error();
		return 0;
	}
	if(fstat(fd, &st) != 0)
	{
		close(fd);
		*why = "unreadable";
		return 0;
	}
	if(st.st_size <= 0 || st.st_size > max)
	{
		close(fd);
		*why = (st.st_size > max) ? "too large" : "empty";
		return 0;
	}

	buf = malloc((size_t)st.st_size);
	if(buf == 0)
	{
		close(fd);
		*why = "out of memory";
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
	if(n != (long)st.st_size)
	{
		free(buf);
		*why = "read error";
		return 0;
	}

	*len = (unsigned long)n;
	return buf;
}


/* ------------------------------------------------------------------ */
/* .TFN                                                                */
/* ------------------------------------------------------------------ */

/* Fills f from the file in b, or says why not. Nothing is pointed at
*  until everything has been checked. */
static const char *tfn_parse(const unsigned char *b, unsigned long len,
                             gfx_font *f)
{
	const gfx_glyph *g;
	const short *latin1;
	unsigned long lat_off;
	unsigned long gl_off;
	unsigned long cov_off;
	unsigned long cov_len;
	unsigned long area;
	int n;
	int missing;
	int i;

	if(len < TFN_HEADER)
		return "shorter than its header";
	if(memcmp(b, "TFN1", 4) != 0)
		return "not a TFN1 face";
	if(rd32(b + 4) != len)
		return (rd32(b + 4) > len) ? "cut short" : "longer than it says";

	n = (int)rd16(b + 20);
	missing = (int)(short)rd16(b + 22);
	lat_off = rd32(b + 24);
	gl_off  = rd32(b + 28);
	cov_off = rd32(b + 32);
	cov_len = rd32(b + 36);

	if(rd16(b + 8) == 0 || rd16(b + 8) > 255 || rd16(b + 10) > 255 ||
	   rd16(b + 12) > 255 || rd16(b + 14) == 0 || rd16(b + 14) > 512)
		return "metrics out of range";
	if(n < 1 || n > TFN_MAX_GLYPHS)
		return "glyph count out of range";
	if(missing < -1 || missing >= n)
		return "missing-glyph number out of range";
	if(memchr(b + 40, '\0', 24) == 0)
		return "name not terminated";

	/* The three blocks: inside the file, behind the header, and aligned
	*  for the types they are read as -- the buffer is malloc()'s, so an
	*  offset aligned in the file is aligned in memory. */
	if(lat_off < TFN_HEADER || (lat_off & 1) ||
	   !span_ok(lat_off, TFN_LATIN1_BYTES, len))
		return "Latin-1 index outside the file";
	if(gl_off < TFN_HEADER || (gl_off & 3) ||
	   !span_ok(gl_off, (unsigned long)n * sizeof(gfx_glyph), len))
		return "glyph records outside the file";
	if(cov_off < TFN_HEADER || !span_ok(cov_off, cov_len, len))
		return "coverage outside the file";

	/* Every glyph: its bitmap inside the coverage, and the codes strictly
	*  rising, which the binary search above Latin-1 relies on. */
	g = (const gfx_glyph *)(b + gl_off);
	for(i = 0; i < n; i++)
	{
		area = (unsigned long)g[i].w * g[i].h;
		if(!span_ok(g[i].offset, area, cov_len))
			return "a glyph's bitmap lies outside the coverage";
		if(i > 0 && g[i].code <= g[i - 1].code)
			return "glyphs not in code order";
	}

	/* And the index: nothing past the glyphs, and each entry the glyph of
	*  the code point it is filed under. */
	latin1 = (const short *)(b + lat_off);
	for(i = 0; i < 256; i++)
	{
		if(latin1[i] < -1 || latin1[i] >= n)
			return "Latin-1 index entry out of range";
		if(latin1[i] >= 0 && g[latin1[i]].code != i)
			return "Latin-1 index entry names the wrong glyph";
	}

	f->name        = (const char *)(b + 40);
	f->size        = (int)rd16(b + 8);
	f->ascent      = (int)rd16(b + 10);
	f->descent     = (int)rd16(b + 12);
	f->line_height = (int)rd16(b + 14);
	f->cap_height  = (int)rd16(b + 16);
	f->x_height    = (int)rd16(b + 18);
	f->nglyphs     = n;
	f->glyphs      = g;
	f->coverage    = b + cov_off;
	f->latin1      = latin1;
	f->missing     = missing;
	return 0;
}


/* ------------------------------------------------------------------ */
/* The fallback face                                                   */
/* ------------------------------------------------------------------ */

#define FB_FIRST    0x20
#define FB_COUNT    (0x7F - FB_FIRST)      /* printable ASCII              */
#define FB_SCALES   4

static gfx_font   fb_font[FB_SCALES];
static gfx_glyph  fb_glyphs[FB_SCALES][FB_COUNT];
static short      fb_latin1[FB_SCALES][256];

/* One cell at the largest scale, to draw a glyph into and read back. */
static unsigned int fb_cell[(GFX_FONT_WIDTH * FB_SCALES) *
                            (GFX_FONT_HEIGHT * FB_SCALES)];

/* 13 and 11 pixel faces get the 8x8 font as it is, 22 and 24 twice that,
*  30 and 36 three times, 48 four times. */
static int fb_scale(int face)
{
	int s = (face_files[face].size + 6) / 12;

	if(s < 1)
		s = 1;
	if(s > FB_SCALES)
		s = FB_SCALES;
	return s;
}

static const gfx_font *fallback_face(int face)
{
	int s = fb_scale(face);
	gfx_font *f = &fb_font[s - 1];
	gfx_glyph *g = fb_glyphs[s - 1];
	short *latin1 = fb_latin1[s - 1];
	gfx_surface cell;
	unsigned char *cov;
	int cw = GFX_FONT_WIDTH * s;
	int ch = GFX_FONT_HEIGHT * s;
	int i;
	int k;

	if(f->glyphs != 0)
		return f;

	/* A capital fills rows 0..6 of its cell and a descender reaches into
	*  row 7, so the baseline runs under row 6. If the coverage cannot be
	*  had, the glyphs are empty: nothing is drawn, but text keeps its
	*  width, and the program runs on. */
	cov = malloc((size_t)FB_COUNT * cw * ch);
	if(cov != 0 &&
	   gfx_surface_init(&cell, fb_cell, cw, ch, (unsigned long)cw * 4, 32,
	                    16, 8, 8, 8, 0, 8) == 0)
	{
		free(cov);
		cov = 0;
	}

	for(i = 0; i < 256; i++)
		latin1[i] = -1;
	for(i = 0; i < FB_COUNT; i++)
	{
		g[i].code    = (unsigned short)(FB_FIRST + i);
		g[i].w       = (unsigned char)(cov ? cw : 0);
		g[i].h       = (unsigned char)(cov ? ch : 0);
		g[i].left    = 0;
		g[i].top     = (signed char)(-7 * s);
		g[i].advance = (unsigned short)(cw * 64);
		g[i].offset  = (unsigned int)(i * cw * ch);
		latin1[FB_FIRST + i] = (short)i;
		if(cov == 0)
			continue;

		memset(fb_cell, 0, sizeof fb_cell);
		gfx_char(&cell, 0, 0, (char)(FB_FIRST + i), s, 0xFFFFFF);
		for(k = 0; k < cw * ch; k++)
			cov[i * cw * ch + k] = fb_cell[k] ? 255 : 0;
	}

	f->name        = "8x8";
	f->size        = ch;
	f->ascent      = 7 * s;
	f->descent     = 2 * s;
	f->line_height = 9 * s;
	f->cap_height  = 7 * s;
	f->x_height    = 5 * s;
	f->nglyphs     = FB_COUNT;
	f->coverage    = cov ? cov : (const unsigned char *)"";
	f->latin1      = latin1;
	f->missing     = '?' - FB_FIRST;
	f->glyphs      = g;
	return f;
}

int gfx_font_is_fallback(const gfx_font *f)
{
	return f >= &fb_font[0] && f < &fb_font[FB_SCALES];
}


/* ------------------------------------------------------------------ */
/* Faces                                                               */
/* ------------------------------------------------------------------ */

const gfx_font *gfx_font_load(const char *path, int face)
{
	loaded_font *lf;
	unsigned long len = 0;
	const char *why = 0;

	if(face < 0 || face >= GFX_FONT_COUNT)
		face = GFX_FONT_UI;

	lf = malloc(sizeof *lf);
	if(lf == 0)
		why = "out of memory";
	else
	{
		lf->data = read_whole(path, TFN_MAX_BYTES, &len, &why);
		if(lf->data != 0)
			why = tfn_parse(lf->data, len, &lf->font);
	}

	if(why == 0)
		return &lf->font;

	note(path, why, " -- drawing in the 8x8 face");
	if(lf != 0)
	{
		free(lf->data);
		free(lf);
	}
	return fallback_face(face);
}

void gfx_font_free(const gfx_font *f)
{
	loaded_font *lf;
	int i;

	if(f == 0 || gfx_font_is_fallback(f))
		return;
	for(i = 0; i < GFX_FONT_COUNT; i++)
		if(faces[i] == f)
			return;          /* gfx_font_get()'s: kept for good */

	lf = (loaded_font *)f;
	free(lf->data);
	free(lf);
}

const gfx_font *gfx_font_get(int face)
{
	char path[48];

	if(face < 0 || face >= GFX_FONT_COUNT)
		face = GFX_FONT_UI;

	if(faces[face] == 0)
	{
		snprintf(path, sizeof path, "%s%s", FONT_DIR, face_files[face].file);
		faces[face] = gfx_font_load(path, face);
	}
	return faces[face];
}

void gfx_load_stats(int *fonts, int *pictures)
{
	int n = 0;
	int i;

	for(i = 0; i < GFX_FONT_COUNT; i++)
		if(faces[i] != 0 && !gfx_font_is_fallback(faces[i]))
			n++;
	if(fonts)
		*fonts = n;
	if(pictures)
		*pictures = pictures_loaded;
}


/* ------------------------------------------------------------------ */
/* .BMP                                                                */
/* ------------------------------------------------------------------ */

/* Checks the headers in h -- len bytes from the start of a file of size
*  bytes -- and says where the pixels are and how they are laid out. */
static const char *bmp_parse(const unsigned char *h, unsigned long len,
                             unsigned long size, int *w, int *ht, int *bpp,
                             int *top_down, unsigned long *off,
                             unsigned long *stride)
{
	unsigned long info;
	unsigned long comp;
	unsigned long uw;
	unsigned long uh;

	if(len < BMP_FILE_HEADER + 40 || h[0] != 'B' || h[1] != 'M')
		return "not a BMP file";

	*off = rd32(h + 10);
	info = rd32(h + 14);
	if(info < 40 || info > BMP_MAX_INFO || len < BMP_FILE_HEADER + info)
		return "a BMP header this reader does not know";

	/* A negative height means the rows run top-down. */
	uw = rd32(h + 18);
	uh = rd32(h + 22);
	*top_down = (uh & 0x80000000UL) != 0;
	if(*top_down)
		uh = (~uh + 1) & 0xFFFFFFFFUL;
	if(uw < 1 || uw > BMP_MAX_SIDE || uh < 1 || uh > BMP_MAX_SIDE)
		return "larger than 2048 x 2048, or empty";
	*w = (int)uw;
	*ht = (int)uh;
	*bpp = (int)rd16(h + 28);
	comp = rd32(h + 30);

	if(rd16(h + 26) != 1)
		return "not one plane";
	if(*bpp == 24)
	{
		if(comp != 0)
			return "24 bits, but compressed";
	}
	else if(*bpp == 32)
	{
		/* Alpha needs the masks, and the masks need a V4 header: the 40
		*  byte one has room for three behind it and none for alpha. */
		if(comp != 3 || info < 108 ||
		   rd32(h + 54) != 0x00FF0000UL || rd32(h + 58) != 0x0000FF00UL ||
		   rd32(h + 62) != 0x000000FFUL || rd32(h + 66) != 0xFF000000UL)
			return "32 bits without A8R8G8B8 bit fields";
	}
	else
		return "neither 24 nor 32 bits per pixel";

	*stride = (uw * (unsigned long)*bpp / 8 + 3) & ~3UL;
	if(*off < BMP_FILE_HEADER + info)
		return "pixels inside the header";
	if(!span_ok(*off, *stride * uh, size))
		return "cut short";
	return 0;
}

gfx_image *gfx_image_load(const char *path)
{
	unsigned char head[BMP_FILE_HEADER + BMP_MAX_INFO];
	struct stat st;
	gfx_image *img = 0;
	unsigned char *row = 0;
	unsigned int *px = 0;
	unsigned int *out;
	const unsigned char *p;
	const char *why;
	unsigned long off = 0;
	unsigned long stride = 0;
	unsigned int a;
	long got = -1;
	int w = 0;
	int h = 0;
	int bpp = 0;
	int top_down = 0;
	int fd;
	int x;
	int y;

	fd = open(path, O_RDONLY);
	if(fd < 0)
	{
		note(path, open_error(), "");
		return 0;
	}

	if(fstat(fd, &st) == 0)
		got = (long)read(fd, head, sizeof head);
	why = (got < 0) ? "read error" :
	      bmp_parse(head, (unsigned long)got, (unsigned long)st.st_size,
	                &w, &h, &bpp, &top_down, &off, &stride);
	if(why == 0)
	{
		img = malloc(sizeof *img + (size_t)w * h * 4);
		row = malloc(stride);
		if(img == 0 || row == 0)
			why = "out of memory";
		else if(lseek(fd, (off_t)off, SEEK_SET) != (off_t)off)
			why = "read error";
		else
			px = (unsigned int *)(img + 1);
	}

	for(y = 0; why == 0 && y < h; y++)
	{
		if((unsigned long)read(fd, row, stride) != stride)
		{
			why = "cut short";
			break;
		}
		out = px + (size_t)(top_down ? y : h - 1 - y) * w;
		p = row;
		for(x = 0; x < w; x++, p += bpp / 8)
		{
			a = (bpp == 32) ? p[3] : 255;
			if(a == 0)
				out[x] = 0;
			else if(a == 255)
				out[x] = 0xFF000000u | ((unsigned int)p[2] << 16) |
				         ((unsigned int)p[1] << 8) | p[0];
			else
				out[x] = (a << 24) |
				         (((p[2] * a + 127) / 255) << 16) |
				         (((p[1] * a + 127) / 255) << 8) |
				         ((p[0] * a + 127) / 255);
		}
	}
	close(fd);
	free(row);

	if(why != 0)
	{
		note(path, why, "");
		free(img);
		return 0;
	}

	img->w = w;
	img->h = h;
	img->px = px;
	pictures_loaded++;
	return img;
}

void gfx_image_free(gfx_image *img)
{
	free(img);
}
