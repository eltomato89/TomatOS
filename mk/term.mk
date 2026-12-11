# The shell and the terminal (v0.10).
#
# /BIN/SH.ELF (user/sh) is a shell of its own in ring 3: a line editor,
# pipelines, redirections and a process group per job, on any terminal --
# the console, a pty behind the Terminal window or an SSH login. It needs
# nothing but newlib and libtomatos.
USER_PROGS += sh
