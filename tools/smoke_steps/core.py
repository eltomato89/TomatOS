"""Smoke steps for the v0.8 kernel skeleton: descriptors and clocks.

fdtest runs from /BIN and prints "fdtest: OK"
when every check held; any "fdtest: FAIL" line names the one that did not.
"""


def console(servers):
    return [("fdtest", ["fdtest: OK"])]
