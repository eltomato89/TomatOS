/* TomatOS - drawing from ring 3
*  Desc: The primitives gfxlib.h promises -- surfaces, clipping, the
*        hard-edged shapes, the 8x8 text and the row copies -- on any surface
*        a program describes.
*
*  gfxlib.h says what this is for and how it differs from src/video/fbdraw.c.
*  Since v0.8 the library is two files, and this is the half that knows
*  nothing about the screen.
*
*  ------------------------------------------------------------------------
*  Why the screen lives in another file
*  ------------------------------------------------------------------------
*  gfxscreen.c holds what only the program that owns the framebuffer needs:
*  the back buffer -- 8.3 MB of .bss at the 1920x1080 ceiling -- the mapping
*  of the card, the blit and the damage list. Everything here draws into a
*  gfx_surface and does not care whose memory that is, which since v0.8 is
*  very often NOT the desktop's: a program with a window of its own draws
*  into the pixel buffer the kernel gave it (syswin.c, tomatos/twin.h) and
*  never touches the screen at all.
*
*  Both halves go into libgfx.a (mk/gfx.mk), and an archive is what makes the
*  split pay: the linker takes a member only when something on the line
*  refers to it. The desktop calls gfx_open() and gets both; a windowed
*  program calls gfx_surface_init() and gfx_fill_rect() and gets this one --
*  a few kilobytes rather than a memory image eight megabytes larger than
*  its own code.
*
*  ------------------------------------------------------------------------
*  Why rows are copied by hand
*  ------------------------------------------------------------------------
*  It was NOT WITH memcpy() when this was written: the legacy library's
*  memcpy() was a byte at a time loop and said so in as many words --
*  "nothing in a user program moves enough memory for it to matter" was true
*  of every program on this disk until the desktop. Eight million byte loads
*  and eight million byte stores per frame is four times the memory traffic
*  a dword copy needs and four times the loop overhead. gfx_copy_row() below
*  is that dword copy; gfx_copy(), gfx_copy_at() and gfxscreen.c's blit all
*  go through it.
*
*  The library is built against newlib now (mk/gfx.mk), whose memcpy() for
*  i386 is a "rep movsl" and would do the same work. The loop stays anyway:
*  it is what Activity's copy and paint figures were measured with, and a
*  change of C library is not the moment to change the hottest loop in the
*  desktop as well.
*
*  ------------------------------------------------------------------------
*  Where the glyphs come from
*  ------------------------------------------------------------------------
*  The C library has no font and there is no font file on the volume to load,
*  so the table below is a COPY of the first 128 glyphs of src/video/font8x8.c.
*  A copy and not a reference, because a program links against the C library
*  and nothing of the kernel's: reaching into src/ would make a ring 3 binary
*  depend on a kernel object it is not built with -- the line abi/tomatos/
*  abi.h draws, which shares the contract and nothing else.
*
*  src/video/font8x8.c REMAINS THE AUTHORITY. Each glyph there carries a picture of
*  itself in the comment above it and the picture is what to fix if a
*  character comes out wrong; this table is eight bytes per row with the code
*  spelled out beside it, and a change there has to be brought here by hand.
*  The layout is the same -- one byte per glyph row, top row first, most
*  significant bit leftmost, so 0x80 lights only the left edge -- which is
*  what makes a caption drawn by this program and one drawn by the kernel
*  console look identical, and that identity is the point of copying these
*  particular glyphs rather than inventing new ones.
*/
#include <string.h>
#include <tomatos/gfxlib.h>
#include "gfxpriv.h"


/* ------------------------------------------------------------------ */
/* The font                                                            */
/* ------------------------------------------------------------------ */

/* 128 glyphs, GFX_FONT_HEIGHT bytes each. Codes 0x00..0x1F are blank and
*  0x7F is a hollow box, so an attempt to draw an undrawable code is visible
*  rather than silent. Copied from src/video/font8x8.c -- see the header note. */
static const unsigned char gfx_font8x8[128][GFX_FONT_HEIGHT] = {
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 00   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 01   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 02   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 03   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 04   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 05   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 06   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 07   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 08   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 09   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 0A   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 0B   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 0C   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 0D   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 0E   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 0F   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 10   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 11   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 12   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 13   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 14   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 15   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 16   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 17   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 18   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 19   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 1A   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 1B   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 1C   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 1D   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 1E   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 1F   */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 20   */
	{ 0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x18, 0x00 },  /* 21 ! */
	{ 0x6C, 0x6C, 0x48, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 22 " */
	{ 0x6C, 0x6C, 0xFE, 0x6C, 0xFE, 0x6C, 0x6C, 0x00 },  /* 23 # */
	{ 0x18, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x18, 0x00 },  /* 24 $ */
	{ 0x62, 0x66, 0x0C, 0x18, 0x30, 0x66, 0x46, 0x00 },  /* 25 % */
	{ 0x38, 0x6C, 0x38, 0x76, 0xDC, 0xCC, 0x76, 0x00 },  /* 26 & */
	{ 0x18, 0x18, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 27 ' */
	{ 0x0C, 0x18, 0x30, 0x30, 0x30, 0x18, 0x0C, 0x00 },  /* 28 ( */
	{ 0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x18, 0x30, 0x00 },  /* 29 ) */
	{ 0x00, 0x66, 0x3C, 0xFF, 0x3C, 0x66, 0x00, 0x00 },  /* 2A * */
	{ 0x00, 0x18, 0x18, 0x7E, 0x18, 0x18, 0x00, 0x00 },  /* 2B + */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30 },  /* 2C , */
	{ 0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00 },  /* 2D - */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00 },  /* 2E . */
	{ 0x02, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x40, 0x00 },  /* 2F / */
	{ 0x3C, 0x66, 0x6E, 0x7E, 0x76, 0x66, 0x3C, 0x00 },  /* 30 0 */
	{ 0x18, 0x38, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00 },  /* 31 1 */
	{ 0x3C, 0x66, 0x06, 0x1C, 0x30, 0x60, 0x7E, 0x00 },  /* 32 2 */
	{ 0x3C, 0x66, 0x06, 0x1C, 0x06, 0x66, 0x3C, 0x00 },  /* 33 3 */
	{ 0x0C, 0x1C, 0x3C, 0x6C, 0x7E, 0x0C, 0x0C, 0x00 },  /* 34 4 */
	{ 0x7E, 0x60, 0x7C, 0x06, 0x06, 0x66, 0x3C, 0x00 },  /* 35 5 */
	{ 0x1C, 0x30, 0x60, 0x7C, 0x66, 0x66, 0x3C, 0x00 },  /* 36 6 */
	{ 0x7E, 0x06, 0x0C, 0x18, 0x30, 0x30, 0x30, 0x00 },  /* 37 7 */
	{ 0x3C, 0x66, 0x66, 0x3C, 0x66, 0x66, 0x3C, 0x00 },  /* 38 8 */
	{ 0x3C, 0x66, 0x66, 0x3E, 0x06, 0x0C, 0x38, 0x00 },  /* 39 9 */
	{ 0x00, 0x18, 0x18, 0x00, 0x00, 0x18, 0x18, 0x00 },  /* 3A : */
	{ 0x00, 0x18, 0x18, 0x00, 0x00, 0x18, 0x18, 0x30 },  /* 3B ; */
	{ 0x0C, 0x18, 0x30, 0x60, 0x30, 0x18, 0x0C, 0x00 },  /* 3C < */
	{ 0x00, 0x00, 0x7E, 0x00, 0x7E, 0x00, 0x00, 0x00 },  /* 3D = */
	{ 0x30, 0x18, 0x0C, 0x06, 0x0C, 0x18, 0x30, 0x00 },  /* 3E > */
	{ 0x3C, 0x66, 0x06, 0x0C, 0x18, 0x00, 0x18, 0x00 },  /* 3F ? */
	{ 0x3C, 0x66, 0x6E, 0x6E, 0x60, 0x62, 0x3C, 0x00 },  /* 40 @ */
	{ 0x3C, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x66, 0x00 },  /* 41 A */
	{ 0x7C, 0x66, 0x66, 0x7C, 0x66, 0x66, 0x7C, 0x00 },  /* 42 B */
	{ 0x3C, 0x66, 0x60, 0x60, 0x60, 0x66, 0x3C, 0x00 },  /* 43 C */
	{ 0x78, 0x6C, 0x66, 0x66, 0x66, 0x6C, 0x78, 0x00 },  /* 44 D */
	{ 0x7E, 0x60, 0x60, 0x7C, 0x60, 0x60, 0x7E, 0x00 },  /* 45 E */
	{ 0x7E, 0x60, 0x60, 0x7C, 0x60, 0x60, 0x60, 0x00 },  /* 46 F */
	{ 0x3C, 0x66, 0x60, 0x6E, 0x66, 0x66, 0x3C, 0x00 },  /* 47 G */
	{ 0x66, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x66, 0x00 },  /* 48 H */
	{ 0x7E, 0x18, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00 },  /* 49 I */
	{ 0x1E, 0x0C, 0x0C, 0x0C, 0x0C, 0x6C, 0x38, 0x00 },  /* 4A J */
	{ 0x66, 0x6C, 0x78, 0x70, 0x78, 0x6C, 0x66, 0x00 },  /* 4B K */
	{ 0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x7E, 0x00 },  /* 4C L */
	{ 0xC6, 0xEE, 0xFE, 0xD6, 0xC6, 0xC6, 0xC6, 0x00 },  /* 4D M */
	{ 0x66, 0x76, 0x7E, 0x7E, 0x6E, 0x66, 0x66, 0x00 },  /* 4E N */
	{ 0x3C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00 },  /* 4F O */
	{ 0x7C, 0x66, 0x66, 0x7C, 0x60, 0x60, 0x60, 0x00 },  /* 50 P */
	{ 0x3C, 0x66, 0x66, 0x66, 0x66, 0x6C, 0x36, 0x00 },  /* 51 Q */
	{ 0x7C, 0x66, 0x66, 0x7C, 0x78, 0x6C, 0x66, 0x00 },  /* 52 R */
	{ 0x3C, 0x66, 0x60, 0x3C, 0x06, 0x66, 0x3C, 0x00 },  /* 53 S */
	{ 0x7E, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00 },  /* 54 T */
	{ 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00 },  /* 55 U */
	{ 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00 },  /* 56 V */
	{ 0xC6, 0xC6, 0xC6, 0xD6, 0xFE, 0xEE, 0xC6, 0x00 },  /* 57 W */
	{ 0x66, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x66, 0x00 },  /* 58 X */
	{ 0x66, 0x66, 0x66, 0x3C, 0x18, 0x18, 0x18, 0x00 },  /* 59 Y */
	{ 0x7E, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x7E, 0x00 },  /* 5A Z */
	{ 0x3C, 0x30, 0x30, 0x30, 0x30, 0x30, 0x3C, 0x00 },  /* 5B [ */
	{ 0x40, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x02, 0x00 },  /* 5C \ */
	{ 0x3C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x3C, 0x00 },  /* 5D ] */
	{ 0x18, 0x3C, 0x66, 0x42, 0x00, 0x00, 0x00, 0x00 },  /* 5E ^ */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF },  /* 5F _ */
	{ 0x18, 0x18, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00 },  /* 60 ` */
	{ 0x00, 0x00, 0x3C, 0x06, 0x3E, 0x66, 0x3E, 0x00 },  /* 61 a */
	{ 0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x7C, 0x00 },  /* 62 b */
	{ 0x00, 0x00, 0x3C, 0x66, 0x60, 0x66, 0x3C, 0x00 },  /* 63 c */
	{ 0x06, 0x06, 0x3E, 0x66, 0x66, 0x66, 0x3E, 0x00 },  /* 64 d */
	{ 0x00, 0x00, 0x3C, 0x66, 0x7E, 0x60, 0x3C, 0x00 },  /* 65 e */
	{ 0x1C, 0x30, 0x30, 0x7C, 0x30, 0x30, 0x30, 0x00 },  /* 66 f */
	{ 0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x3C },  /* 67 g */
	{ 0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00 },  /* 68 h */
	{ 0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x3C, 0x00 },  /* 69 i */
	{ 0x0C, 0x00, 0x1C, 0x0C, 0x0C, 0x0C, 0x6C, 0x38 },  /* 6A j */
	{ 0x60, 0x60, 0x66, 0x6C, 0x78, 0x6C, 0x66, 0x00 },  /* 6B k */
	{ 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00 },  /* 6C l */
	{ 0x00, 0x00, 0xEC, 0xFE, 0xD6, 0xC6, 0xC6, 0x00 },  /* 6D m */
	{ 0x00, 0x00, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00 },  /* 6E n */
	{ 0x00, 0x00, 0x3C, 0x66, 0x66, 0x66, 0x3C, 0x00 },  /* 6F o */
	{ 0x00, 0x00, 0x7C, 0x66, 0x66, 0x7C, 0x60, 0x60 },  /* 70 p */
	{ 0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x06 },  /* 71 q */
	{ 0x00, 0x00, 0x6C, 0x76, 0x60, 0x60, 0x60, 0x00 },  /* 72 r */
	{ 0x00, 0x00, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x00 },  /* 73 s */
	{ 0x30, 0x30, 0x7C, 0x30, 0x30, 0x36, 0x1C, 0x00 },  /* 74 t */
	{ 0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x3E, 0x00 },  /* 75 u */
	{ 0x00, 0x00, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00 },  /* 76 v */
	{ 0x00, 0x00, 0xC6, 0xC6, 0xD6, 0xFE, 0x6C, 0x00 },  /* 77 w */
	{ 0x00, 0x00, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x00 },  /* 78 x */
	{ 0x00, 0x00, 0x66, 0x66, 0x66, 0x3E, 0x06, 0x3C },  /* 79 y */
	{ 0x00, 0x00, 0x7E, 0x0C, 0x18, 0x30, 0x7E, 0x00 },  /* 7A z */
	{ 0x0E, 0x18, 0x18, 0x70, 0x18, 0x18, 0x0E, 0x00 },  /* 7B { */
	{ 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18 },  /* 7C | */
	{ 0x70, 0x18, 0x18, 0x0E, 0x18, 0x18, 0x70, 0x00 },  /* 7D } */
	{ 0x00, 0x00, 0x32, 0x4C, 0x00, 0x00, 0x00, 0x00 },  /* 7E ~ */
	{ 0x00, 0x7E, 0x42, 0x42, 0x42, 0x42, 0x7E, 0x00 }   /* 7F   */
};

/* The table really is 128 glyphs of GFX_FONT_HEIGHT bytes. gfx_char() indexes
*  it with a character value and would run off the end of a short one, so this
*  is checked at compile time -- a negative array size is a hard error and
*  cannot be ignored the way a warning can. Same guard as src/video/font8x8.c's. */
typedef char gfx_font_size_check[
	(sizeof(gfx_font8x8) == 128 * GFX_FONT_HEIGHT) ? 1 : -1];


/* ------------------------------------------------------------------ */
/* Surfaces                                                            */
/* ------------------------------------------------------------------ */

int gfx_surface_init(gfx_surface *s, void *mem,
                     int w, int h, unsigned long pitch,
                     unsigned long bpp,
                     unsigned char red_pos, unsigned char red_size,
                     unsigned char green_pos, unsigned char green_size,
                     unsigned char blue_pos, unsigned char blue_size)
{
	int bytes;

	if(s == 0)
		return 0;

	s->mem = 0;               /* refused until proven otherwise */

	bytes = (int)((bpp + 7) / 8);

	if(mem == 0 || w <= 0 || h <= 0 || bytes < 1 || bytes > GFX_MAX_BYTES)
		return 0;

	/* The overflow argument the clipping rests on bounds the surface as
	*  well as the coordinates: sf_w and sf_h are multiplied and added as
	*  freely as anything a caller passes. */
	if(w > GFX_COORD_MAX || h > GFX_COORD_MAX)
		return 0;

	/* A pitch shorter than a row would put the right hand end of every row
	*  into the next one, and the last row past the end of the block. The
	*  product cannot overflow: w is at most 16384 and bytes at most 4. */
	if(pitch < (unsigned long)w * (unsigned long)bytes)
		return 0;

	/* Channel positions have to name bits of a pixel this wide. A position
	*  of 24 in a 16 bpp mode would shift the channel out of existence,
	*  which is not dangerous but is silently wrong, and a size of 0 would
	*  make gfx_rgb() shift by 8 and produce nothing. */
	if(red_size == 0 || green_size == 0 || blue_size == 0 ||
	   red_size > 8 || green_size > 8 || blue_size > 8)
		return 0;
	if((unsigned int)red_pos + red_size > 32 ||
	   (unsigned int)green_pos + green_size > 32 ||
	   (unsigned int)blue_pos + blue_size > 32)
		return 0;

	s->mem        = (unsigned char *)mem;
	s->w          = w;
	s->h          = h;
	s->pitch      = pitch;
	s->bytes      = bytes;
	s->bpp        = bpp;
	s->red_pos    = red_pos;
	s->red_size   = red_size;
	s->green_pos  = green_pos;
	s->green_size = green_size;
	s->blue_pos   = blue_pos;
	s->blue_size  = blue_size;

	gfx_clip_none(s);
	return 1;
}

gfx_color gfx_rgb(const gfx_surface *s,
                  unsigned char r, unsigned char g, unsigned char b)
{
	if(s == 0 || s->mem == 0)
		return 0;

	/* Truncate each channel from the top to the width the mode carries,
	*  then move it to where the mode keeps it. Identical arithmetic to
	*  src/video/fbcon.c's rgb_to_pixel(), on purpose: a colour named by the same
	*  triple has to come out the same on both sides of the gate. */
	return (((gfx_color)r >> (8 - s->red_size))   << s->red_pos)
	     | (((gfx_color)g >> (8 - s->green_size)) << s->green_pos)
	     | (((gfx_color)b >> (8 - s->blue_size))  << s->blue_pos);
}

void gfx_clip_none(gfx_surface *s)
{
	if(s == 0)
		return;

	s->clip.x = 0;
	s->clip.y = 0;
	s->clip.w = s->w;
	s->clip.h = s->h;
}

void gfx_clip_set(gfx_surface *s, int x, int y, int w, int h)
{
	int x1, y1;

	if(s == 0)
		return;

	/* An out-of-range request becomes an empty window rather than a wide
	*  one. Refusing would leave the previous window in force, and a caller
	*  that then painted would paint outside the rectangle it asked for --
	*  the one failure mode a repaint loop must not have. */
	if(w <= 0 || h <= 0 ||
	   x > GFX_COORD_MAX || y > GFX_COORD_MAX ||
	   x < -GFX_COORD_MAX || y < -GFX_COORD_MAX ||
	   w > GFX_COORD_MAX || h > GFX_COORD_MAX)
	{
		s->clip.x = 0;
		s->clip.y = 0;
		s->clip.w = 0;
		s->clip.h = 0;
		return;
	}

	/* Everything here is inside +/-2 * GFX_COORD_MAX, so the sums are
	*  nowhere near overflowing. */
	x1 = x + w;
	y1 = y + h;

	if(x < 0)        x = 0;
	if(y < 0)        y = 0;
	if(x1 > s->w)    x1 = s->w;
	if(y1 > s->h)    y1 = s->h;

	if(x1 <= x || y1 <= y)
	{
		s->clip.x = 0;
		s->clip.y = 0;
		s->clip.w = 0;
		s->clip.h = 0;
		return;
	}

	s->clip.x = x;
	s->clip.y = y;
	s->clip.w = x1 - x;
	s->clip.h = y1 - y;
}


void gfx_clip_get(const gfx_surface *s, gfx_rect *out)
{
	if(out == 0)
		return;

	if(s == 0)
	{
		out->x = 0;
		out->y = 0;
		out->w = 0;
		out->h = 0;
		return;
	}

	*out = s->clip;
}

void gfx_clip_intersect(gfx_surface *s, int x, int y, int w, int h)
{
	int x0, y0, x1, y1;

	if(s == 0)
		return;

	/* An out-of-range request empties the window, exactly as
	*  gfx_clip_set() does, and for the same reason: leaving the previous
	*  window in force would let a caller paint outside the rectangle it
	*  asked for. */
	if(w <= 0 || h <= 0 ||
	   x > GFX_COORD_MAX || y > GFX_COORD_MAX ||
	   x < -GFX_COORD_MAX || y < -GFX_COORD_MAX ||
	   w > GFX_COORD_MAX || h > GFX_COORD_MAX)
	{
		s->clip.x = 0;
		s->clip.y = 0;
		s->clip.w = 0;
		s->clip.h = 0;
		return;
	}

	x0 = (x > s->clip.x) ? x : s->clip.x;
	y0 = (y > s->clip.y) ? y : s->clip.y;
	x1 = x + w;
	y1 = y + h;
	if(s->clip.x + s->clip.w < x1) x1 = s->clip.x + s->clip.w;
	if(s->clip.y + s->clip.h < y1) y1 = s->clip.y + s->clip.h;

	if(x1 <= x0 || y1 <= y0)
	{
		s->clip.x = 0;
		s->clip.y = 0;
		s->clip.w = 0;
		s->clip.h = 0;
		return;
	}

	s->clip.x = x0;
	s->clip.y = y0;
	s->clip.w = x1 - x0;
	s->clip.h = y1 - y0;
}


/* ------------------------------------------------------------------ */
/* Writing pixels                                                      */
/* ------------------------------------------------------------------ */

/* First byte of a row. The only place a row address is formed, so that "read
*  the pitch, never compute it" is a property of one function rather than a
*  rule a dozen call sites have to remember. */
static unsigned char *row_at(const gfx_surface *s, int y)
{
	return s->mem + (unsigned long)y * s->pitch;
}

/* The same, for gfxaa.c, which needs row addresses and must not grow a
*  second way of forming them. */
unsigned char *gfx_row(const gfx_surface *s, int y)
{
	return row_at(s, y);
}

/* One pixel, at a pointer the caller has already bounded. The four cases are
*  the four depths that can turn up, and 24 bpp is the awkward one: three
*  bytes is not a type the machine has and consecutive pixels are not aligned
*  to anything at all, so it has to be three byte stores, low byte first.
*  Writing it as a dword store of the low three bytes plus a fixup would
*  scribble over the first byte of the NEXT pixel; a masked read-modify-write
*  would read the framebuffer, which nothing here does. */
static void store_pixel(const gfx_surface *s, unsigned char *p, gfx_color pixel)
{
	switch(s->bytes)
	{
		case 4:
			*(unsigned int *)p = pixel;
			break;
		case 3:
			p[0] = (unsigned char)pixel;
			p[1] = (unsigned char)(pixel >> 8);
			p[2] = (unsigned char)(pixel >> 16);
			break;
		case 2:
			*(unsigned short *)p = (unsigned short)pixel;
			break;
		default:
			*p = (unsigned char)pixel;
			break;
	}
}

/* A run of pixels along one row, from a pointer and a length the caller has
*  already bounded. The workhorse: every fill, every horizontal line and every
*  row of a glyph ends up here.
*
*  The depth is decided ONCE, outside the loop. That is the whole reason this
*  is not a loop over store_pixel(): a branch per pixel on a 1024 pixel row is
*  1024 branches to answer a question whose answer cannot change during the
*  call. */
static void span_raw(const gfx_surface *s, unsigned char *dst, int len,
                     gfx_color pixel)
{
	int i;

	switch(s->bytes)
	{
		case 4:
		{
			unsigned int *p = (unsigned int *)dst;
			for(i = 0; i < len; i++)
				p[i] = pixel;
			break;
		}
		case 3:
		{
			unsigned char *p = dst;
			for(i = 0; i < len; i++)
			{
				p[0] = (unsigned char)pixel;
				p[1] = (unsigned char)(pixel >> 8);
				p[2] = (unsigned char)(pixel >> 16);
				p += 3;
			}
			break;
		}
		case 2:
		{
			unsigned short *p = (unsigned short *)dst;
			for(i = 0; i < len; i++)
				p[i] = (unsigned short)pixel;
			break;
		}
		default:
		{
			unsigned char *p = dst;
			for(i = 0; i < len; i++)
				p[i] = (unsigned char)pixel;
			break;
		}
	}
}


/* ------------------------------------------------------------------ */
/* Clipping                                                            */
/* ------------------------------------------------------------------ */

/* A horizontal run, clipped to the clip window. This is where the contract
*  gfxlib.h states is honoured, and it is honoured edge for edge:
*
*    len <= 0        nothing is drawn, and a zero width fill is not an error
*    y outside       nothing is drawn
*    x past the      nothing is drawn
*      right edge
*    x left of the   the run is SHORTENED FROM THE LEFT and starts at the left
*      left edge     edge, so the part of it that is inside appears in the
*                    columns it belongs in -- it is not shifted, and it does
*                    not wrap into the previous row, which is the failure a
*                    picture hides and a guard pixel catches
*    too long        the run is cut off at the right edge, again without
*                    wrapping into the next row
*
*  x + len is NEVER formed. A caller may legitimately pass a length of a
*  million and the sum would overflow before the test could reject it.
*
*  The left cut is computed in UNSIGNED arithmetic, which is where this
*  differs from src/video/fbdraw.c's hspan(). fbdraw.c writes "len += x" with x
*  negative, which is right for every value it can actually be handed but
*  undefined for x near INT_MIN. clip.x - x has a true value between 1 and
*  2^31 + 16384 whenever this branch is taken, which does not fit an int but
*  does fit an unsigned int exactly, so the subtraction below is the correct
*  distance for every input rather than for the reasonable ones. It costs
*  nothing and it is one fewer thing a caller has to be careful about.
*
*  Callers must have a usable surface: this reads the clip window and checks
*  nothing else, which is what lets a fill of 768 rows validate once instead
*  of 768 times. */
static void hspan(const gfx_surface *s, int x, int y, int len, gfx_color pixel)
{
	unsigned int cut;

	if(len <= 0)
		return;
	if(y < s->clip.y || y >= s->clip.y + s->clip.h)
		return;
	if(x >= s->clip.x + s->clip.w)
		return;

	if(x < s->clip.x)
	{
		cut = (unsigned int)s->clip.x - (unsigned int)x;
		if(cut >= (unsigned int)len)
			return;         /* entirely left of the clip window */
		len -= (int)cut;
		x = s->clip.x;
	}

	if(len > s->clip.x + s->clip.w - x)
		len = s->clip.x + s->clip.w - x;

	span_raw(s, row_at(s, y) + (unsigned long)x * s->bytes, len, pixel);
}

/* The vertical counterpart, clipped the same way against the top and bottom.
*  Consecutive pixels of a column are a whole pitch apart, so there is no run
*  to hand to span_raw() -- but the depth still leaves the loop, for the same
*  reason it does there. */
static void vspan(const gfx_surface *s, int x, int y, int len, gfx_color pixel)
{
	unsigned char *p;
	unsigned int cut;
	int i;

	if(len <= 0)
		return;
	if(x < s->clip.x || x >= s->clip.x + s->clip.w)
		return;
	if(y >= s->clip.y + s->clip.h)
		return;

	if(y < s->clip.y)
	{
		cut = (unsigned int)s->clip.y - (unsigned int)y;
		if(cut >= (unsigned int)len)
			return;
		len -= (int)cut;
		y = s->clip.y;
	}

	if(len > s->clip.y + s->clip.h - y)
		len = s->clip.y + s->clip.h - y;

	p = row_at(s, y) + (unsigned long)x * s->bytes;

	switch(s->bytes)
	{
		case 4:
			for(i = 0; i < len; i++)
			{
				*(unsigned int *)p = pixel;
				p += s->pitch;
			}
			break;
		case 3:
			for(i = 0; i < len; i++)
			{
				p[0] = (unsigned char)pixel;
				p[1] = (unsigned char)(pixel >> 8);
				p[2] = (unsigned char)(pixel >> 16);
				p += s->pitch;
			}
			break;
		case 2:
			for(i = 0; i < len; i++)
			{
				*(unsigned short *)p = (unsigned short)pixel;
				p += s->pitch;
			}
			break;
		default:
			for(i = 0; i < len; i++)
			{
				*p = (unsigned char)pixel;
				p += s->pitch;
			}
			break;
	}
}

/* One pixel, clipped. Anything outside the clip window is dropped, which is
*  what lets Bresenham step without bounding anything. */
static void point(const gfx_surface *s, int x, int y, gfx_color pixel)
{
	if(x < s->clip.x || x >= s->clip.x + s->clip.w)
		return;
	if(y < s->clip.y || y >= s->clip.y + s->clip.h)
		return;

	store_pixel(s, row_at(s, y) + (unsigned long)x * s->bytes, pixel);
}

/* Non-zero when the surface can be drawn on at all and the clip window is not
*  empty. Every public primitive starts here, so a surface that
*  gfx_surface_init() refused, or one clipped to nothing, silently draws
*  nothing instead of faulting. */
static int usable(const gfx_surface *s)
{
	return (s != 0 && s->mem != 0 && s->clip.w > 0 && s->clip.h > 0);
}


/* ------------------------------------------------------------------ */
/* The shapes                                                          */
/* ------------------------------------------------------------------ */

void gfx_clear(gfx_surface *s, gfx_color colour)
{
	unsigned char *dst;
	int y;

	if(!usable(s))
		return;

	/* Row by row rather than one flat run across the whole block: the rows
	*  of a padded surface are not contiguous, and a span that crossed the
	*  padding would write into it -- which on the last row is outside the
	*  surface. And it is the clip window that is cleared, not the surface,
	*  which is what makes this usable as the first step of a repaint of one
	*  damage rectangle. */
	dst = row_at(s, s->clip.y) + (unsigned long)s->clip.x * s->bytes;

	for(y = 0; y < s->clip.h; y++)
	{
		span_raw(s, dst, s->clip.w, colour);
		dst += s->pitch;
	}
}

void gfx_pixel(gfx_surface *s, int x, int y, gfx_color colour)
{
	if(!usable(s))
		return;

	point(s, x, y, colour);
}

void gfx_hline(gfx_surface *s, int x, int y, int len, gfx_color colour)
{
	if(!usable(s))
		return;

	hspan(s, x, y, len, colour);
}

void gfx_vline(gfx_surface *s, int x, int y, int len, gfx_color colour)
{
	if(!usable(s))
		return;

	vspan(s, x, y, len, colour);
}

/* Outcode bits for the line clipper (Cohen-Sutherland). */
#define CLIP_LEFT    1
#define CLIP_RIGHT   2
#define CLIP_ABOVE   4
#define CLIP_BELOW   8

/* Which edges of the clip window a point lies beyond, or 0 for one inside. */
static int outcode(const gfx_surface *s, int x, int y)
{
	int code = 0;

	if(x < s->clip.x)
		code |= CLIP_LEFT;
	else if(x > s->clip.x + s->clip.w - 1)
		code |= CLIP_RIGHT;

	if(y < s->clip.y)
		code |= CLIP_ABOVE;
	else if(y > s->clip.y + s->clip.h - 1)
		code |= CLIP_BELOW;

	return code;
}

/* Integer division rounded to nearest rather than truncated towards zero. The
*  clipper picks a pixel to stand for a point that really lies between two of
*  them, and truncation always errs the same way; rounding halves the error
*  and stops it leaning consistently in one direction. */
static int div_round(int num, int den)
{
	if(den < 0)
	{
		num = -num;
		den = -den;
	}

	if(num >= 0)
		return (num + den / 2) / den;

	return -((-num + den / 2) / den);
}

/* Cohen-Sutherland, as in src/video/fbdraw.c and for the same reasons: it trims the
*  segment before rastering, so a line from (-9000,-9000) to (9000,9000) costs
*  the pixels it actually draws and not eighteen thousand clipped-away steps.
*
*  Every intersection is computed from the ORIGINAL endpoints, never from one
*  a previous pass has already moved and rounded; clipping the second end
*  against an already-rounded first end tilts the whole segment, and the tilt
*  shows as a visible bend at the far end. The pass count is capped because a
*  rounded point can land one pixel outside the edge it was meant to sit on,
*  which the next pass clips again -- harmless, but the one way this loop
*  could cycle.
*
*  Neither divisor can be zero: gfx_line() sends the purely horizontal and
*  purely vertical cases to hspan()/vspan() before this is reached. */
static int clip_line(const gfx_surface *s, int *px0, int *py0,
                     int *px1, int *py1)
{
	int ox0 = *px0, oy0 = *py0, ox1 = *px1, oy1 = *py1;
	int dx = ox1 - ox0, dy = oy1 - oy0;
	int x0 = ox0, y0 = oy0, x1 = ox1, y1 = oy1;
	int c0 = outcode(s, x0, y0);
	int c1 = outcode(s, x1, y1);
	int c, x, y, pass;

	for(pass = 0; pass < 8; pass++)
	{
		if((c0 | c1) == 0)
		{
			*px0 = x0; *py0 = y0;
			*px1 = x1; *py1 = y1;
			return 1;
		}

		if((c0 & c1) != 0)
			return 0;       /* both ends beyond the same edge */

		c = (c0 != 0) ? c0 : c1;

		if((c & CLIP_ABOVE) != 0)
		{
			y = s->clip.y;
			x = ox0 + div_round(dx * (y - oy0), dy);
		}
		else if((c & CLIP_BELOW) != 0)
		{
			y = s->clip.y + s->clip.h - 1;
			x = ox0 + div_round(dx * (y - oy0), dy);
		}
		else if((c & CLIP_LEFT) != 0)
		{
			x = s->clip.x;
			y = oy0 + div_round(dy * (x - ox0), dx);
		}
		else
		{
			x = s->clip.x + s->clip.w - 1;
			y = oy0 + div_round(dy * (x - ox0), dx);
		}

		if(c == c0)
		{
			x0 = x;
			y0 = y;
			c0 = outcode(s, x0, y0);
		}
		else
		{
			x1 = x;
			y1 = y;
			c1 = outcode(s, x1, y1);
		}
	}

	return 0;
}

/* Bresenham, all eight octants.
*
*  The two degenerate cases go to hspan()/vspan() first: a horizontal run
*  becomes one span write instead of hundreds of conditional steps, and a
*  vertical one skips the error term entirely.
*
*  After clipping both endpoints are inside the clip window and Bresenham
*  never leaves the bounding box of its endpoints, so every pixel is inside.
*  The bounds test in point() is therefore redundant -- and stays, because it
*  costs two compares against values already in registers and it is the
*  difference between a clipper bug being a cosmetic glitch and a clipper bug
*  being a write into somebody else's page. */
void gfx_line(gfx_surface *s, int x0, int y0, int x1, int y1, gfx_color colour)
{
	int dx, dy, sx, sy, err, e2;

	if(!usable(s))
		return;
	if(!gfx_coord_sane(x0) || !gfx_coord_sane(y0) || !gfx_coord_sane(x1) || !gfx_coord_sane(y1))
		return;

	if(y0 == y1)
	{
		if(x0 <= x1)
			hspan(s, x0, y0, x1 - x0 + 1, colour);
		else
			hspan(s, x1, y0, x0 - x1 + 1, colour);
		return;
	}

	if(x0 == x1)
	{
		if(y0 <= y1)
			vspan(s, x0, y0, y1 - y0 + 1, colour);
		else
			vspan(s, x0, y1, y0 - y1 + 1, colour);
		return;
	}

	if(!clip_line(s, &x0, &y0, &x1, &y1))
		return;

	dx = x1 - x0;
	if(dx < 0)
		dx = -dx;
	dy = y1 - y0;
	if(dy < 0)
		dy = -dy;

	sx = (x0 < x1) ? 1 : -1;
	sy = (y0 < y1) ? 1 : -1;
	err = dx - dy;

	for(;;)
	{
		point(s, x0, y0, colour);

		if(x0 == x1 && y0 == y1)
			break;

		/* One test decides the x step and one the y step; a diagonal step
		*  is both firing on the same pass, which is what covers the
		*  octants around 45 degrees without a special case. */
		e2 = err + err;
		if(e2 > -dy)
		{
			err -= dy;
			x0 += sx;
		}
		if(e2 < dx)
		{
			err += dx;
			y0 += sy;
		}
	}
}

/* Outlined rectangle. Every one of the four sides clips itself, which is what
*  makes a rectangle straddling two edges come out right -- the two visible
*  sides are drawn clipped and the two invisible ones are dropped by the
*  length tests inside hspan()/vspan(). The vertical sides skip the rows the
*  horizontal ones already covered, so no corner pixel is written twice. */
void gfx_draw_rect(gfx_surface *s, int x, int y, int w, int h, gfx_color colour)
{
	if(w <= 0 || h <= 0)
		return;
	if(!gfx_coord_sane(x) || !gfx_coord_sane(y) || !gfx_coord_sane(w) || !gfx_coord_sane(h))
		return;
	if(!usable(s))
		return;

	hspan(s, x, y, w, colour);
	if(h > 1)
		hspan(s, x, y + h - 1, w, colour);

	if(h > 2)
	{
		vspan(s, x, y + 1, h - 2, colour);
		if(w > 1)
			vspan(s, x + w - 1, y + 1, h - 2, colour);
	}
}

/* Filled rectangle.
*
*  The vertical extent is clipped here so that a height of ten thousand does
*  not mean ten thousand span calls that each decide they have nothing to do;
*  the horizontal extent is settled once and then reused, because the
*  horizontal answer is the same for every row of a rectangle and there is no
*  sense recomputing it h times. */
void gfx_fill_rect(gfx_surface *s, int x, int y, int w, int h, gfx_color colour)
{
	unsigned char *dst;
	int i;

	if(w <= 0 || h <= 0)
		return;
	if(!gfx_coord_sane(x) || !gfx_coord_sane(y) || !gfx_coord_sane(w) || !gfx_coord_sane(h))
		return;
	if(!usable(s))
		return;

	if(y < s->clip.y)
	{
		h -= s->clip.y - y;
		y = s->clip.y;
		if(h <= 0)
			return;
	}
	if(y >= s->clip.y + s->clip.h)
		return;
	if(h > s->clip.y + s->clip.h - y)
		h = s->clip.y + s->clip.h - y;

	if(x >= s->clip.x + s->clip.w)
		return;
	if(x < s->clip.x)
	{
		w -= s->clip.x - x;
		x = s->clip.x;
		if(w <= 0)
			return;
	}
	if(w > s->clip.x + s->clip.w - x)
		w = s->clip.x + s->clip.w - x;

	dst = row_at(s, y) + (unsigned long)x * s->bytes;

	for(i = 0; i < h; i++)
	{
		span_raw(s, dst, w, colour);
		dst += s->pitch;
	}
}

/* One glyph at (x,y), which is its top left corner, every pixel of it blown
*  up into a scale x scale block.
*
*  The background is always left alone: there is no bg parameter and so no
*  choice to make, which is both the cheaper option and the one that lets a
*  caption sit on top of something without a box around it.
*
*  The font covers 0..127. A character with the high bit set -- a byte of a
*  UTF-8 sequence, or a code page character out of a file -- has no glyph, so
*  it is drawn as '?'. Substituting rather than skipping keeps the fact that
*  something was lost visible, and keeps a run of them from looking like an
*  unexplained gap.
*
*  Set bits are coalesced into runs before being drawn, so the crossbar of an
*  'E' is one span of five blocks rather than five separate ones. At scale 1
*  that saves the call overhead; at scale 3, where a run is 15 pixels wide and
*  3 rows deep, it is the difference between 15 span calls and 3. */
void gfx_char(gfx_surface *s, int x, int y, char c, int scale, gfx_color colour)
{
	const unsigned char *glyph;
	unsigned int bits;
	int index, row, col, run, i, py;

	if(scale < 1 || scale > GFX_MAX_SCALE)
		return;
	if(!gfx_coord_sane(x) || !gfx_coord_sane(y))
		return;
	if(!usable(s))
		return;

	/* Whole cell outside the clip window: nothing to do. Tested before the
	*  glyph is looked up, because this is the common case in a string that
	*  runs off an edge and it should cost as little as possible. */
	if(x >= s->clip.x + s->clip.w || y >= s->clip.y + s->clip.h)
		return;
	if(x + GFX_FONT_WIDTH * scale <= s->clip.x ||
	   y + GFX_FONT_HEIGHT * scale <= s->clip.y)
		return;

	index = (int)(unsigned char)c;
	if(index > 127)
		index = '?';
	glyph = gfx_font8x8[index];

	for(row = 0; row < GFX_FONT_HEIGHT; row++)
	{
		bits = glyph[row];
		if(bits == 0)
			continue;       /* an empty glyph row is most of a font */

		py = y + row * scale;
		col = 0;

		while(col < GFX_FONT_WIDTH)
		{
			/* One byte per row, most significant bit leftmost. */
			if((bits & (0x80u >> col)) == 0)
			{
				col++;
				continue;
			}

			run = 1;
			while(col + run < GFX_FONT_WIDTH &&
			      (bits & (0x80u >> (col + run))) != 0)
				run++;

			/* The block, scale rows deep. hspan() clips each row on
			*  its own, so a glyph hanging over any edge -- or over
			*  two of them -- needs no case of its own here. */
			for(i = 0; i < scale; i++)
				hspan(s, x + col * scale, py + i,
				      run * scale, colour);

			col += run;
		}
	}
}

void gfx_text(gfx_surface *s, int x, int y, const char *text, int scale,
              gfx_color colour)
{
	if(text == 0)
		return;
	if(scale < 1 || scale > GFX_MAX_SCALE)
		return;
	if(!gfx_coord_sane(x) || !gfx_coord_sane(y))
		return;
	if(!usable(s))
		return;
	if(y >= s->clip.y + s->clip.h ||
	   y + GFX_FONT_HEIGHT * scale <= s->clip.y)
		return;

	while(*text != '\0')
	{
		if(x >= s->clip.x + s->clip.w)
			break;          /* right edge reached, no wrap */

		gfx_char(s, x, y, *text, scale, colour);
		x += GFX_FONT_WIDTH * scale;

		/* A string long enough to walk past the coordinate limit would
		*  break the overflow argument the clipping rests on. It cannot
		*  produce a visible pixel from here on either, since x only
		*  grows. */
		if(!gfx_coord_sane(x))
			break;

		text++;
	}
}

int gfx_text_width(const char *text, int scale)
{
	if(text == 0 || scale < 1)
		return 0;

	return (int)strlen(text) * GFX_FONT_WIDTH * scale;
}

/* ------------------------------------------------------------------ */
/* Rows and copies                                                     */
/* ------------------------------------------------------------------ */

/* One row of a copy: gfxpriv.h's promise, for this file and gfxscreen.c.
*
*  Dwords first, then whatever is left over. Four bytes at a time is four
*  times fewer loop iterations and four times fewer bus transactions than the
*  byte loop the legacy library's memcpy() was, and on a full screen that is
*  the difference between a frame and a slideshow.
*
*  The dword accesses are NOT guaranteed to be aligned. Two surfaces have
*  different pitches and a copy starts at an arbitrary column, so either
*  pointer can land on any byte. On x86 an unaligned dword access is legal and
*  merely slower -- and this file is x86 only by construction, since it is
*  compiled -m32 for a kernel that has no other port -- so the alternative,
*  branching on alignment and falling back to bytes, would cost more on the
*  common aligned case than it saves on the rare unaligned one.
*
*  The tail is bytes because a length that is not a multiple of four occurs
*  for 24 bpp and for 16 bpp with an odd column count, and reading a whole
*  dword to write three bytes of it would read past the end of the row. */
void gfx_copy_row(unsigned char *dst, const unsigned char *src,
                  unsigned long n)
{
	unsigned long words;
	unsigned long i;
	unsigned int *d;
	const unsigned int *sw;

	words = n / 4;
	d = (unsigned int *)dst;
	sw = (const unsigned int *)src;

	for(i = 0; i < words; i++)
		d[i] = sw[i];

	for(i = words * 4; i < n; i++)
		dst[i] = src[i];
}

/* gfxlib.h: same pixel width on both sides, clipped to dst's clip window and
*  to src, copied row by row with copy_row(). */
void gfx_copy(gfx_surface *dst, const gfx_surface *src,
              int x, int y, int w, int h)
{
	int x1;
	int y1;
	int i;
	unsigned long n;

	if(dst == 0 || src == 0 || dst->mem == 0 || src->mem == 0)
		return;
	if(dst->bytes != src->bytes)
		return;
	if(!gfx_coord_sane(x) || !gfx_coord_sane(y) || !gfx_coord_sane(w) || !gfx_coord_sane(h))
		return;

	x1 = x + w;
	y1 = y + h;
	if(x < dst->clip.x)                     x = dst->clip.x;
	if(y < dst->clip.y)                     y = dst->clip.y;
	if(x1 > dst->clip.x + dst->clip.w)      x1 = dst->clip.x + dst->clip.w;
	if(y1 > dst->clip.y + dst->clip.h)      y1 = dst->clip.y + dst->clip.h;
	if(x1 > src->w)                         x1 = src->w;
	if(y1 > src->h)                         y1 = src->h;
	if(x1 <= x || y1 <= y)
		return;

	n = (unsigned long)(x1 - x) * (unsigned long)dst->bytes;
	for(i = y; i < y1; i++)
		gfx_copy_row(row_at(dst, i) + (unsigned long)x * dst->bytes,
		         row_at(src, i) + (unsigned long)x * src->bytes, n);
}

/* gfxlib.h: the rectangle (sx, sy, w, h) of src onto (dx, dy) of dst.
*
*  Clipped twice, and both cuts move BOTH corners. Against src first: a
*  rectangle that starts left of or above the source is shortened from that
*  side, and the destination corner moves by the same amount, so what is
*  copied lands where it would have if nothing had been cut -- the contract
*  every primitive here keeps, "drawn in place as far as it reaches, never
*  shifted". Then against dst's clip window, the same way round.
*
*  This is how the desktop puts a program's window on the screen: src is the
*  program's buffer, mapped read-only into the desktop's space, dst is the
*  canvas, and the clip window is whatever part of the window is not covered
*  by another. All arithmetic stays inside +-GFX_COORD_MAX * 2 once the
*  arguments have passed the sanity test, so nothing here can overflow. */
void gfx_copy_at(gfx_surface *dst, int dx, int dy,
                 const gfx_surface *src, int sx, int sy, int w, int h)
{
	unsigned long n;
	int cut;
	int i;

	if(dst == 0 || src == 0 || dst->mem == 0 || src->mem == 0)
		return;
	if(dst->bytes != src->bytes)
		return;
	if(!gfx_coord_sane(dx) || !gfx_coord_sane(dy) ||
	   !gfx_coord_sane(sx) || !gfx_coord_sane(sy) ||
	   !gfx_coord_sane(w) || !gfx_coord_sane(h) || w <= 0 || h <= 0)
		return;

	/* The source. */
	if(sx < 0) { w += sx; dx -= sx; sx = 0; }
	if(sy < 0) { h += sy; dy -= sy; sy = 0; }
	if(w > src->w - sx) w = src->w - sx;
	if(h > src->h - sy) h = src->h - sy;

	/* The destination's clip window. */
	if(dx < dst->clip.x)
	{
		cut = dst->clip.x - dx;
		w -= cut;
		sx += cut;
		dx = dst->clip.x;
	}
	if(dy < dst->clip.y)
	{
		cut = dst->clip.y - dy;
		h -= cut;
		sy += cut;
		dy = dst->clip.y;
	}
	if(w > dst->clip.x + dst->clip.w - dx) w = dst->clip.x + dst->clip.w - dx;
	if(h > dst->clip.y + dst->clip.h - dy) h = dst->clip.y + dst->clip.h - dy;

	if(w <= 0 || h <= 0)
		return;

	n = (unsigned long)w * (unsigned long)dst->bytes;
	for(i = 0; i < h; i++)
		gfx_copy_row(row_at(dst, dy + i) + (unsigned long)dx * dst->bytes,
		             row_at(src, sy + i) + (unsigned long)sx * src->bytes, n);
}
