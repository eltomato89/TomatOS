# Processes, the console's line discipline and sockets (v0.8): their test
# programs. In /BIN, like every program. They
# print with newlib's printf and talk to the kernel through <tomatos/sys.h>.
USER_PROGS += proctest ttytest socktest

# Pipes, pseudo-terminals and process groups (v0.10).
USER_PROGS += ptytest
