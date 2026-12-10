"""The C library: a program built against newlib, run at the console prompt.

nltest (user/nltest, the "newlib" flavour of mk/newlib.mk) goes through the
whole stack a ported C program stands on -- crt0, newlib's printf with
floating point, its malloc on the kernel's break, localtime() with the TZ
rule crt0 provides, constructors and atexit handlers -- and checks each part
against a known answer. Two lines are waited for:

  "nltest: pi=3.141593"   the first line that needs libm, the float
                          formatter and stdout together; if it is missing,
                          the program did not start or printf is broken.
  "nltest: OK"            printed from the atexit handler registered first,
                          so it runs last: everything passed, exit() ran the
                          handlers in order, and stdio was flushed after
                          them. On a failure nltest prints "nltest: FAIL"
                          lines naming the check and "nltest: FAILED (n)"
                          instead, and the log shows which.
"""


def console(servers):
    return [("nltest", ["nltest: pi=3.141593", "nltest: OK"])]
