# Processes, the console's line discipline and sockets (v0.8): their test
# programs. On the disk only -- see USER_DISK_PROGS in the Makefile. They
# print with newlib's printf and talk to the kernel through <tomatos/sys.h>.
USER_DISK_PROGS += proctest ttytest socktest
