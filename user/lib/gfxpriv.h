/* TomatOS - what the two halves of the drawing library share
*  Desc: Not part of gfxlib.h's promise to programs; only gfxdraw.c and
*        gfxscreen.c include it.
*
*  The library was one file until v0.8, and these were static helpers in
*  it. They are shared now because the blit in gfxscreen.c needs the same
*  row copy and the same coordinate test the copies in gfxdraw.c use, and a
*  second copy of either would be a second place to get them wrong.
*/
#ifndef __USER_GFXPRIV_H
#define __USER_GFXPRIV_H

#include <tomatos/gfxlib.h>

/* n bytes from src to dst, dwords first and the tail in bytes; neither
*  pointer needs to be aligned. gfxdraw.c says why it is not memcpy(). */
extern void gfx_copy_row(unsigned char *dst, const unsigned char *src,
                         unsigned long n);

/* A coordinate or a size small enough that sums of two of them cannot
*  overflow an int -- see GFX_COORD_MAX in gfxlib.h. */
static __inline__ int gfx_coord_sane(int v)
{
	return (v > -GFX_COORD_MAX && v < GFX_COORD_MAX);
}

#endif
