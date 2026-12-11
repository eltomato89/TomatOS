"""Smoke steps for the desktop's apps as programs (v0.9).

Run while the desktop is up with the Terminal in front ("gui -t"). Each
app is typed into the Terminal, the way a person starts any program from
the shell:

  1. The app says its window is up ("calc: window up (window N, ...)"),
     the desktop says it mapped that window ("gui: window N opened"), and
     the shell gives the prompt back, because a program with a window runs
     beside it. A screenshot (app-<name>.png) shows the window.
  2. The Calculator gets keys: 7 - 2 Enter, which it answers on the
     console with "calc: = 5". The keys went keyboard -> desktop ->
     kernel -> program.
  3. Tab brings the Terminal to the front again for the next app. Tab
     raises the window at the bottom, and the Terminal sits just below the
     newest app with every earlier one beneath it, so after the k-th app
     (counting from 0) it takes k + 1 presses.
  4. Ctrl+Shift+Backspace ends the desktop, and every app ends with it, saying
     "<app>: desktop gone". The desktop then comes back with the Terminal
     ("gui -t"), the state the steps after this one expect.

The window numbers in the two lines are the kernel's slot, so "opened" is
matched to this app's window and not to some other.
"""

import os
import re
import time


# (name, what is typed). Files gets a folder, the way the desktop's "Open
# Startup Disk" starts it with "/".
APPS = (
    ("files", "files /share"),
    ("calc", "calc"),
    ("clock", "clock"),
    ("activity", "activity"),
    ("about", "about"),
    ("welcome", "welcome"),
)

DESKTOP_UP = "gui: desktop up"


def _start(ctx, name, command):
    since = ctx.mark()
    ctx.monitor.type_line(command)
    ctx.expect("%s to put up its window -- a program started in the "
               "Terminal" % name, "%s: window up (window " % name,
               since)
    # The number at the end of the line may still be on its way.
    number = ctx.wait_line("%s said its window was up but not which one"
                           % name,
                           r"%s: window up \(window (\d+)," % name,
                           since).group(1)
    ctx.expect("the desktop to show %s's window (wm_poll(), wm_map())"
               % name, "gui: window %s opened" % number, since)
    ctx.expect("the prompt to come back in the Terminal after \"%s\""
               % command, ctx.prompt, since)
    return number


def desktop(ctx):
    for k, (name, command) in enumerate(APPS):
        number = _start(ctx, name, command)

        # The first picture: the app's damage, the desktop's frame.
        time.sleep(1.0)

        if name == "calc":
            since = ctx.mark()
            for key in ("7", "slash", "2", "ret"):
                ctx.monitor.command("sendkey %s" % key, settle=0.1)
            ctx.expect("the Calculator to work out 7 - 2 from keys sent to "
                       "its window", "calc: = 5", since)
            time.sleep(0.5)

        shot = os.path.join(ctx.outdir, "app-%s.png" % name)
        detail = "window %s" % number
        if ctx.monitor.screenshot_png(shot):
            detail += ", " + shot
        ctx.report(name, detail)

        for _ in range(k + 1):
            ctx.monitor.command("sendkey tab", settle=0.1)
        time.sleep(0.3)

    # Ctrl+Shift+Backspace: the desktop goes, and every app with it.
    since = ctx.mark()
    ctx.monitor.command("sendkey ctrl-shift-backspace", settle=0.1)
    ctx.expect("the shell prompt on the console after Ctrl+Shift+Backspace "
               "closed the "
               "desktop with the apps open", ctx.prompt, since)
    for name, _ in APPS:
        ctx.expect("%s to end when the desktop went (TOS_EV_DESKTOP_GONE)"
                   % name, "%s: desktop gone" % name, since)
    ctx.report("apps ended", "with the desktop")

    # And the desktop again, as the harness left it for these steps.
    since = ctx.mark()
    ctx.monitor.type_line("gui -t")
    ctx.expect("the desktop to come up again after the apps' run",
               DESKTOP_UP, since)
    ctx.expect_terminal(since)
    time.sleep(1.0)
    ctx.report("gui -t", "again")
