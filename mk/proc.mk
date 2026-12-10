# Processes, the console's line discipline and sockets (v0.8): their test
# programs. On the disk only -- see USER_DISK_PROGS in the Makefile. Built
# against newlib for printf; they talk to the kernel through <tomatos/sys.h>.
USER_DISK_PROGS += proctest ttytest socktest
USER_FLAVOR_proctest := newlib
USER_FLAVOR_ttytest  := newlib
USER_FLAVOR_socktest := newlib
