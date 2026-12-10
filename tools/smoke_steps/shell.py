"""Smoke steps for how the kernel shell finds a program (v0.8).

A word the shell does not know names a program in /BIN, and since v0.8 the
name may be a VFAT long name of any length: run_path() in src/kernel/main.c
used to build an 8.3 path and refuse anything longer than eight characters.
No program the build puts into /BIN has a long name, so cp makes one -- a
copy of hello under a name far too long for 8.3, which the shell then runs
by that name, typed in lower case and without the extension -- and rm takes
it away again, so that fsck (zz_fsck.py) sees the volume as the build left
it. A word with a slash in it is a path, so in between hello runs by its
full path, which the shell used to refuse as well.

hello prints its argv[0], which is the last component of the path it was
loaded from -- so that line says which file ran: the module hello would
call itself "hello", the copy "HELLO-FROM-A-LONG-NAME.ELF" (the shell
spells a name in /BIN the way the Makefile does) and the path "hello.elf",
as typed.
"""

# Lower case only: the smoke test types with sendkey, which has no shift
# for letters (KEYMAP in smoke-test.py).
LONG_NAME = "hello-from-a-long-name"


def _hello(argv0):
    """What hello prints, in order, when it was loaded as argv0."""
    return ["Hello from user space!",
            "argv[0]   : %s" % argv0,
            "Goodbye - exiting with status 42."]


def console(servers):
    return [
        ("cp /bin/hello.elf /bin/%s.elf" % LONG_NAME, ["cp: copied"]),
        (LONG_NAME, _hello(LONG_NAME.upper() + ".ELF")),
        ("/bin/hello.elf", _hello("hello.elf")),
        ("rm /bin/%s.elf" % LONG_NAME, ["rm: removed"]),
    ]
