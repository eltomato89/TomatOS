# The desktop's apps (v0.9): libtk, and the six programs built on it.
#
# libtk.a (user/lib/tk, tomatos/tk.h) is what the desktop and its apps
# share: the theme, the text helpers, the formats of the language, and the
# loop of a program with one window. An archive, so the desktop -- which
# never runs that loop -- carries only the helpers. Its objects are
# compiled by the Makefile's user rule and go on USER_MK_OBJS like any
# fragment's library, so their dependency files are read and newlib's stamp
# rebuilds them.
#
# Every app links libtk.a and then libgfx.a (mk/gfx.mk), in that order,
# because libtk calls into libgfx. USER_LIBS_<app> is a recursive variable
# ("="): this file is read before mk/gfx.mk, and LIBGFX_A is only known
# once that one has been. The desktop's own link line is here too, for
# the same reason: it links libtk ahead of libgfx as well.
#
# THE WORDS. Each app's texts are /SHARE/LANG/<L>/<APP>.TXT, libtk's own
# TK.TXT and the desktop's DESKTOP.TXT, and the English file of each is
# compiled in as the fallback (tools/gen-strings.awk, the rule next to
# STRINGS_DIR in the Makefile). The objects that include a generated
# header depend on it, so it exists before they are compiled. The
# directory is spelled out rather than taken from STRINGS_DIR, which the
# Makefile defines after the fragments are read.

LIBTK_SRCS := $(sort $(wildcard $(USER_LIB_DIR)/tk/*.c))
LIBTK_OBJS := $(patsubst $(USER_DIR)/%.c,$(USER_OBJ_DIR)/%.o,$(LIBTK_SRCS))
LIBTK_A    := $(USER_OBJ_DIR)/libtk.a

USER_MK_OBJS += $(LIBTK_OBJS)

$(LIBTK_A): $(LIBTK_OBJS)
	@echo "  AR/U    $@"
	@rm -f $@
	@$(AR) rcs $@ $^

APPS_STRINGS := $(BUILD_DIR)/strings

$(USER_OBJ_DIR)/lib/tk/tkfmt.o: $(APPS_STRINGS)/strings_TK.h

# One line per app: the program, its libraries, and the header of its
# words for every object in its directory.
#   $(1) = the program, $(2) = its text file's name
define tk_app
USER_PROGS += $(1)
USER_LIBS_$(1) = $$(LIBTK_A) $$(LIBGFX_A)
$$(patsubst $(USER_DIR)/%.c,$(USER_OBJ_DIR)/%.o,$$(wildcard $(USER_DIR)/$(1)/*.c)): \
	$(APPS_STRINGS)/strings_$(2).h
endef

$(eval $(call tk_app,files,FILES))
$(eval $(call tk_app,calc,CALC))
$(eval $(call tk_app,clock,CLOCK))
$(eval $(call tk_app,activity,ACTIVITY))
$(eval $(call tk_app,about,ABOUT))
$(eval $(call tk_app,welcome,WELCOME))

# The desktop: libtk for the theme, the helpers and the formats, its words
# in DESKTOP.TXT for every object in user/gui.
USER_LIBS_gui = $(LIBTK_A) $(LIBGFX_A)
$(patsubst $(USER_DIR)/%.c,$(USER_OBJ_DIR)/%.o,$(wildcard $(USER_DIR)/gui/*.c)): \
	$(APPS_STRINGS)/strings_DESKTOP.h
