"""Smoke steps for files, directories and long names (v0.8).

fstest runs from /BIN and prints "fstest: OK" when
every check held; any "fstest: FAIL" line names the one that did not. It
leaves four files in /fstest on purpose:

  Notizen.txt          the commands ls, cat, cp and rm work on it next, the
                       way a person would at the prompt: a long name in a
                       subdirectory, typed in lower case and reached in any
                       case; cp makes a copy of it under a name too long for
                       8.3, which ls then lists by that long name
  Ein langer Name.txt  read back here on the host once QEMU has quit, with
                       mtools, which knows nothing of TomatOS: a long name the
                       kernel wrote has to be a long name to everybody else
  ~$Report.docx        two names whose 8.3 basis has a '~' of its own; the
  ~$Reports.docx       kernel once gave both the same 8.3 name, ~$REPO~1.DOC

Once QEMU has quit, mdir also lists the whole volume, and no directory may
hold one 8.3 name twice. fsck.fat (zz_fsck.py) then checks the volume, long
name entries included.
"""

import os
import shutil
import subprocess

LONG_NAME = "Ein langer Name.txt"
LONG_TEXT = "Ein langer Name, von fstest geschrieben.\n"
NOTES_TEXT = "fstest was here"
LOCK_NAMES = ("~$Report.docx", "~$Reports.docx")

# Lower case only: the smoke test types with sendkey, which has no shift
# for letters (KEYMAP in smoke-test.py). Too long for 8.3, so cp creates it
# with a long name, and ls has to list it by that name: the legacy ls saw
# sixteen bytes of a name and showed the 8.3 alias the kernel generated
# instead, and that would now be a regression.
COPY_NAME = "eine-kopie-davon.txt"


def console(servers):
    return [
        ("fstest", ["fstest: OK"]),
        ("ls /fstest", ["Notizen.txt"]),
        ("cat /fstest/notizen.txt", [NOTES_TEXT]),
        ("cp /fstest/notizen.txt /fstest/" + COPY_NAME,
         ["cp: copied 16 bytes"]),
        ("ls /fstest", [COPY_NAME]),
        ("cat /fstest/" + COPY_NAME, [NOTES_TEXT]),
        ("rm /fstest/" + COPY_NAME, ["rm: removed"]),
    ]


def _mtools(ctx, tool, *args):
    env = dict(os.environ)
    env["MTOOLS_SKIP_CHECK"] = "1"
    # mtools prints a long name in the locale's character set; UTF-8 keeps
    # whatever the guest wrote readable, ASCII is all this step compares.
    env.setdefault("LC_ALL", "C.UTF-8")
    result = subprocess.run([tool, "-i", ctx.image] + list(args),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env=env)
    return result.returncode, result.stdout.decode("utf-8", "replace")


def _duplicate_short_names(listing):
    """The 8.3 names that a directory of an "mdir -/ -a" listing holds more
    than once, as (directory, name) pairs.

    An entry line starts with its 8.3 name in the first twelve columns,
    "NAME     EXT". The volume header and the totals start with a blank;
    "Directory for" and "Total files listed" are told by their words."""
    seen = {}
    dups = []
    where = None
    for line in listing.splitlines():
        if line.startswith("Directory for "):
            where = line[len("Directory for "):].strip()
            seen = {}
            continue
        if where is None or not line or line[0] == " ":
            continue
        if line.startswith("Total files listed"):
            where = None
            continue
        name = line[:12]
        if name in seen:
            dups.append((where, name))
        seen[name] = True
    return dups


# Reads back what the guest wrote, which booted from the USB stick went to the
# RAM disk and is gone once QEMU quits.
AFTER_EXIT_MODES = ("ide",)


def after_exit(ctx):
    mdir = shutil.which("mdir")
    mtype = shutil.which("mtype")
    if mdir is None or mtype is None:
        print("  note    : no mdir/mtype on the PATH (mtools) -- the long "
              "name fstest left behind was not read back")
        return

    rc, listing = _mtools(ctx, mdir, "::/fstest")
    if rc != 0 or LONG_NAME not in listing:
        print(listing)
        raise ctx.failure("mdir does not list \"%s\" in /fstest -- its "
                          "output is above" % LONG_NAME)
    if COPY_NAME in listing:
        print(listing)
        raise ctx.failure("mdir still lists %s, which rm removed"
                          % COPY_NAME)

    rc, text = _mtools(ctx, mtype, "::/fstest/" + LONG_NAME)
    if rc != 0 or text != LONG_TEXT:
        raise ctx.failure("mtype of \"%s\" gave %r, not %r"
                          % (LONG_NAME, text, LONG_TEXT))

    ctx.report("long names", "mtools reads \"%s\"" % LONG_NAME)

    for name in LOCK_NAMES:
        if name not in listing:
            print(listing)
            raise ctx.failure("mdir does not list \"%s\" in /fstest -- its "
                              "output is above" % name)

    rc, everything = _mtools(ctx, mdir, "-/", "-a", "::/")
    if rc != 0:
        print(everything)
        raise ctx.failure("mdir could not list the whole volume -- its "
                          "output is above")
    dups = _duplicate_short_names(everything)
    if dups:
        print(everything)
        raise ctx.failure("the volume holds one 8.3 name twice: %s"
                          % ", ".join("%s in %s" % (n.rstrip(), d)
                                      for d, n in dups))

    ctx.report("8.3 names", "no directory holds one twice")
