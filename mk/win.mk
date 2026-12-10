# Windows for programs (v0.8): the client library and its demonstration.
#
# twin.o is the layer over win_create() and friends (tomatos/twin.h). A
# plain object rather than an archive: it is one file, and every program
# that names it uses all of it.
#
# wdemo is a program with a window of its own, on the disk only -- see
# USER_DISK_PROGS in the Makefile -- and built against newlib like the
# desktop. It draws with libgfx.a, which mk/gfx.mk (read before this file)
# defines; the archive gives it gfxdraw.o and not the desktop's back
# buffer, because wdemo never calls gfx_open().

TWIN_OBJ := $(USER_OBJ_DIR)/lib/twin/twin.o

USER_MK_OBJS         += $(TWIN_OBJ)
USER_NEWLIB_LIB_OBJS += $(TWIN_OBJ)
USER_DISK_PROGS      += wdemo
USER_LIBS_wdemo      := $(TWIN_OBJ) $(LIBGFX_A)
USER_FLAVOR_wdemo    := newlib
