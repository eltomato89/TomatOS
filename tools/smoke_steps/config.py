"""Smoke steps for the settings in /ETC/SYSTEM.CFG (v0.9).

  boot         the kernel read the shipped file: "Settings: /ETC/SYSTEM.CFG
               -- host tomatos, keyboard de, zone CET-...". prepare() adds
               two broken lines to it first, and each has to cost its line
               and nothing else: "config: line N: ..." for both, and every
               other setting as shipped.
  sysconf      shows what is in force and what the file says.
  sysconf -w   writes one setting into the file; once QEMU has quit (IDE
               only -- on the USB stick it went to the RAM disk), mtools
               reads the file back: the new line is there, and so are the
               comments and every other line. "sysconf -r" reads the file
               again, which has to bring the written value in.
  keyboard     "sysconf keyboard us", then the key QEMU calls "y" -- which
               is Z on a German keyboard -- has to type "y"; the shell says
               "Unknown command: y". Back to "de" (typed with the US
               layout's keys, so that only a switched layout types it
               right), and the same key types "z".
  date         shows CET or CEST, whichever Central Europe has now; after
               "sysconf timezone UTC0" it shows UTC, and after "sysconf -r"
               the zone of the file again.

Every change is undone before the steps end: later steps type with the
German layout, and the desktop shows the time in the shipped zone.
"""

import datetime
import importlib.util
import os
import shutil
import subprocess

_spec = importlib.util.spec_from_file_location(
    "smoke_steps__keys", os.path.join(os.path.dirname(__file__), "_keys.py"))
keys = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(keys)

CONFIG = "/ETC/SYSTEM.CFG"
WRITTEN_HOST = "smoke"


def _central_europe_now():
    """ "CEST" or "CET": European summer time runs from 01:00 UTC on the
    last Sunday of March to 01:00 UTC on the last Sunday of October -- the
    rule the shipped TZ string spells, worked out here without tzdata."""
    now = datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None)

    def last_sunday(month):
        day = datetime.datetime(now.year, month, 31, 1, 0)
        return day - datetime.timedelta(days=(day.weekday() + 1) % 7)

    return "CEST" if last_sunday(3) <= now < last_sunday(10) else "CET"


# Appended to the shipped file by prepare(): a key nobody knows, and a
# keyboard there is no layout for. The line numbers follow the shipped
# file's length, so they are worked out there.
BROKEN = ["colour = red", "keyboard = dvorak"]


def prepare(ctx):
    mtype, mcopy = shutil.which("mtype"), shutil.which("mcopy")
    if mtype is None or mcopy is None:
        raise ctx.failure("no mtype/mcopy on the PATH (mtools) -- the "
                          "settings file cannot be prepared")
    rc, text = _mtools(ctx, mtype, "::" + CONFIG)
    if rc != 0:
        raise ctx.failure("mtype %s failed:\n%s" % (CONFIG, text))
    lines = text.splitlines()
    ctx.config_broken_lines = [len(lines) + 1 + i for i in range(len(BROKEN))]
    path = os.path.join(ctx.outdir, "SYSTEM.CFG")
    with open(path, "w") as handle:
        handle.write("\n".join(lines + BROKEN) + "\n")
    rc, out = _mtools(ctx, mcopy, "-o", path, "::" + CONFIG)
    if rc != 0:
        raise ctx.failure("mcopy to %s failed:\n%s" % (CONFIG, out))
    print("  prepare : two broken lines at the end of " + CONFIG)


def console(servers):
    return [
        ("sysconf", ["hostname   = tomatos", "keyboard   = de",
                     "In " + CONFIG, "autostart  = gui"]),
        ("sysconf -w hostname " + WRITTEN_HOST,
         ["hostname = %s (written to %s)" % (WRITTEN_HOST, CONFIG)]),
        ("sysconf hostname tomatos",
         ["hostname = tomatos (until the reboot)"]),
        ("sysconf -r", ["read %s again" % CONFIG]),
        ("sysconf", ["hostname   = " + WRITTEN_HOST]),
        ("sysconf hostname tomatos",
         ["hostname = tomatos (until the reboot)"]),
    ]


def console_session(ctx):
    first, second = getattr(ctx, "config_broken_lines", (None, None))
    if first is not None:
        ctx.expect("the kernel to report the unknown key",
                   "config: line %d: unknown setting \"colour\", ignored"
                   % first)
        ctx.expect("the kernel to report the keyboard it has no layout for",
                   "config: line %d: \"dvorak\" is not a valid keyboard, "
                   "ignored" % second)
    ctx.expect("the kernel to say it read " + CONFIG,
               "Settings: %s -- host tomatos, keyboard de, zone "
               "CET-1CEST,M3.5.0,M10.5.0/3" % CONFIG)
    ctx.report("settings", "read at boot")

    # The keyboard. sendkey names US key positions, so "y" is the key that
    # types z on a German layout and y on a US one.
    keys.run(ctx, "sysconf keyboard us", ["keyboard = us (until the reboot)"])
    mark = ctx.mark()
    ctx.monitor.command("sendkey y", settle=0.1)
    ctx.monitor.command("sendkey ret", settle=0.1)
    ctx.expect("the y key to type y with the US layout",
               "Unknown command: y", since=mark)
    ctx.expect("the prompt after the y key", ctx.prompt, since=mark)
    keys.run(ctx, "sysconf keyboard de", ["keyboard = de (until the reboot)"],
             layout="us", what="the US layout to type \"sysconf keyboard de\"")
    mark = ctx.mark()
    ctx.monitor.command("sendkey y", settle=0.1)
    ctx.monitor.command("sendkey ret", settle=0.1)
    ctx.expect("the y key to type z with the German layout",
               "Unknown command: z", since=mark)
    ctx.expect("the prompt after the y key", ctx.prompt, since=mark)
    ctx.report("keyboard", "us types y, de types z")

    # The time zone.
    zone = _central_europe_now()
    keys.run(ctx, "date", [" %s 20" % zone])
    keys.run(ctx, "sysconf timezone UTC0", ["timezone = UTC0 (until the reboot)"])
    keys.run(ctx, "date", [" UTC 20"])
    keys.run(ctx, "sysconf -r", ["read %s again" % CONFIG])
    keys.run(ctx, "date", [" %s 20" % zone])
    # "sysconf -r" read the file again, and the file says the hostname
    # written above: put the running system's name back, as promised.
    keys.run(ctx, "sysconf hostname tomatos",
             ["hostname = tomatos (until the reboot)"])
    ctx.report("date", "%s, UTC after timezone UTC0, %s again" % (zone, zone))


# Reads back what sysconf -w wrote, which booted from the USB stick went to
# the RAM disk and is gone once QEMU quits.
AFTER_EXIT_MODES = ("ide",)


def _mtools(ctx, tool, *args):
    env = dict(os.environ)
    env["MTOOLS_SKIP_CHECK"] = "1"
    result = subprocess.run([tool, "-i", ctx.image] + list(args),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env=env)
    return result.returncode, result.stdout.decode("utf-8", "replace")


def after_exit(ctx):
    mtype = shutil.which("mtype")
    if mtype is None:
        print("  note    : no mtype on the PATH (mtools) -- what sysconf -w "
              "wrote was not read back")
        return

    rc, text = _mtools(ctx, mtype, "::" + CONFIG)
    lines = [line.rstrip("\r") for line in text.splitlines()]
    wanted = ["# TomatOS system settings", "hostname = " + WRITTEN_HOST,
              "keyboard = de", "network = dhcp", "# address = 10.0.2.15"]
    wanted += BROKEN
    missing = [w for w in wanted if w not in lines]
    if rc != 0 or missing:
        raise ctx.failure("%s after sysconf -w lacks %s (mtype exit %d):\n%s"
                          % (CONFIG, missing, rc, text))
    if "hostname = tomatos" in lines:
        raise ctx.failure("sysconf -w added a line rather than replacing "
                          "hostname = tomatos:\n" + text)

    rc, listing = _mtools(ctx, shutil.which("mdir") or "mdir", "-b", "::/ETC")
    if ".NEW" in listing.upper():
        raise ctx.failure("sysconf -w left its temporary file behind:\n"
                          + listing)
    ctx.report("sysconf -w", "the line replaced, the comments kept")
