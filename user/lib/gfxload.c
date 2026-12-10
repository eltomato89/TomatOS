/* TomatOS - faces and pictures from files
*  Desc: gfx_font_get() and gfx_image_load(), as gfxlib.h describes them.
*
*  THE STUB. Phase 0 of v0.9 put every use of a face behind gfx_font_get()
*  and every picture that is to become a file behind gfx_image_load(), so
*  that the programs no longer name compiled data. For now the faces are
*  still the compiled ones (user/lib/fonts/) and no picture is ever loaded:
*  every caller draws the compiled one it falls back to. Stream B turns the
*  faces into .TFN files in /SHARE/FONTS and the pictures into .BMP files
*  in /SHARE/IMAGES;
*  nothing outside this file changes when it does.
*/
#include <tomatos/gfxlib.h>
#include <tomatos/gfxfonts.h>

static const gfx_font *const gfx_faces[GFX_FONT_COUNT] =
{
	&font_ui,
	&font_ui_bold,
	&font_small,
	&font_large,
	&font_button,
	&font_op,
	&font_display,
	&font_display_s
};

const gfx_font *gfx_font_get(int face)
{
	if (face < 0 || face >= GFX_FONT_COUNT) face = GFX_FONT_UI;

	return gfx_faces[face];
}

gfx_image *gfx_image_load(const char *path)
{
	(void)path;
	return 0;
}

void gfx_image_free(gfx_image *img)
{
	(void)img;
}
