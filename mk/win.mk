# Windows for programs (v0.8): the demonstration.
#
# The client library, the layer over win_create() and friends
# (tomatos/twin.h), is user/lib/tomatos/twin.c: a member of libtomatos.a,
# which every newlib program links and which mk/newlib.mk builds from
# whatever is in that directory. It needs no line here.
#
# wdemo is a program with a window of its own, on the disk only -- see
# USER_DISK_PROGS in the Makefile -- and built against newlib like the
# desktop. It draws with libgfx.a, which mk/gfx.mk (read before this file)
# defines; the archive gives it gfxdraw.o and not the desktop's back
# buffer, because wdemo never calls gfx_open().

USER_DISK_PROGS   += wdemo
USER_LIBS_wdemo   := $(LIBGFX_A)
USER_FLAVOR_wdemo := newlib
