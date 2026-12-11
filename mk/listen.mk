# TomatOS - listening sockets (v0.10): bind(), listen(), accept()
#
# Included by the Makefile, like the other mk/*.mk fragments.
#
# listentest is the server half of the sockets' test: it listens on the
# port the smoke test forwards from the host for it (7; sshd holds 22),
# echoes one connection and holds a backlog for the host to overfill
# (user/listentest, tools/smoke_steps/listen.py). Nothing beyond
# libtomatos and newlib.
USER_PROGS += listentest
