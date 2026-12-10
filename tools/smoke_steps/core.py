"""Smoke steps for the v0.8 kernel skeleton: descriptors and clocks.

fdtest runs from /BIN (it is not a boot module) and prints "fdtest: OK"
when every check held; any "fdtest: FAIL" line names the one that did not.
"""


def console(servers):
    return [("fdtest", ["fdtest: OK"])]
