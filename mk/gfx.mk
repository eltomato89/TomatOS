# The drawing library, libgfx.a, and the desktop's link line.
#
# Five members, and the reason the library is an archive is that a
# program takes only the ones it refers to:
#
#   gfxdraw.o    surfaces, clipping, the hard-edged shapes, 8x8 text, row
#                copies. Small; anything that draws into a buffer needs it.
#   gfxscreen.o  the back buffer and the screen: gfx_open(), the blit, the
#                damage list. Its back buffer is 8.3 MB of .bss at the
#                1920x1080 ceiling, and the loader allocates a frame per page
#                of memsz -- real RAM at every start, not a number on disk --
#                so only a program that calls gfx_open() may pull it in. The
#                desktop does; a program with a window of its own (wdemo,
#                mk/win.mk) draws into the buffer the kernel gave it and
#                does not.
#   gfxaa.o      blending, rounded rectangles, shadows, pictures and
#                proportional text.
#   gfxload.o    the faces and the larger pictures, read from .TFN and .BMP
#                files in /SHARE/FONTS and /SHARE/IMAGES at run time, with a
#                fallback face drawn from the 8x8 font (gfxdraw.o). Since
#                v0.9 no program carries a typeface: a program reaches a face
#                only through gfx_font_get(), and the files are written by
#                tools/gen-assets.py ("make assets") and committed under
#                sysroot/. docs/graphics.md has the formats.
#   gfxassets.o  what must draw with no volume at all -- the pointer, the
#                masks, the 16 px file icons -- generated the same way; in
#                the library rather than in the desktop so that the desktop's
#                apps draw the same icons.
#
# None of it is in libtomatos.a, which every program links: only the
# programs that draw -- the desktop and its apps in mk/apps.mk, which link
# libtk ahead of it, gfxtest here, and wdemo in mk/win.mk -- name it in
# USER_LIBS_<name>. Its objects are compiled by the Makefile's user rule,
# with the programs' own flags, and go on USER_MK_OBJS like any fragment's,
# so that their dependency files are read and newlib's stamp rebuilds them.

LIBGFX_OBJS := $(USER_OBJ_DIR)/lib/gfxdraw.o $(USER_OBJ_DIR)/lib/gfxscreen.o \
               $(USER_OBJ_DIR)/lib/gfxaa.o $(USER_OBJ_DIR)/lib/gfxload.o \
               $(USER_OBJ_DIR)/lib/gfxassets.o
LIBGFX_A    := $(USER_OBJ_DIR)/libgfx.a

USER_MK_OBJS  += $(LIBGFX_OBJS)

$(LIBGFX_A): $(LIBGFX_OBJS)
	@echo "  AR/U    $@"
	@rm -f $@
	$(AR) rcs $@ $^

# gfxtest: loads every face and every picture the volume ships, refuses a
# truncated font and a truncated BMP, and reads its own words in English and
# German (tomatos/strtab.h) -- tools/smoke_steps/assets.py runs it. Its texts
# are a domain of their own, GFXTEST, in sysroot/SHARE/LANG/{EN,DE}. The
# header's directory is spelled out: this file is read before the Makefile
# defines STRINGS_DIR, and a prerequisite is expanded as it is read.
USER_PROGS += gfxtest
USER_LIBS_gfxtest := $(LIBGFX_A)
$(USER_OBJ_DIR)/gfxtest/gfxtest.o: $(BUILD_DIR)/strings/strings_GFXTEST.h
