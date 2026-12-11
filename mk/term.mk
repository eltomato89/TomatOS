# The shell and the terminal (v0.10).
#
# /BIN/SH.ELF (user/sh) is a shell of its own in ring 3: a line editor,
# pipelines, redirections and a process group per job, on any terminal --
# the console, a pty behind the Terminal window or an SSH login. It needs
# nothing but newlib and libtomatos.
USER_PROGS += sh

# /BIN/TERM.ELF (user/term) is the desktop's Terminal: a libtk app with a
# pty and a shell on it, and an xterm-compatible screen. Its dock entry
# and name are /SHARE/APPS/TERM.APP; it has no words of its own to
# translate, so it is not a tk_app with a text file -- just a program that
# links libtk and libgfx.
USER_PROGS += term
USER_LIBS_term = $(LIBTK_A) $(LIBGFX_A)

# termtest draws a test pattern with escape sequences and asks the
# Terminal where its cursor is (tools/smoke_steps/term.py photographs it).
USER_PROGS += termtest
