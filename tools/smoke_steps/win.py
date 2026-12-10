"""Smoke steps for windows for programs (v0.8): wdemo on the desktop.

Run from the desktop's Terminal, while the desktop is up:

  1. "wdemo" puts up a window of its own. The program says so on the console
     ("wdemo: window up (window N, ...)"), the desktop says it mapped it
     ("gui: window N opened"), and the shell gives the prompt back at once,
     because run_wait() lets a program with a window run beside it. A
     screenshot (wdemo.png) shows the window on the desktop.
  2. "h" goes to the window in front -- wdemo's -- and the program echoes it:
     "wdemo: key h". The key went keyboard -> desktop -> kernel -> program,
     which is the whole event path.
  3. "r" makes wdemo ask for a bigger buffer (win_ctl(TOS_WIN_RESIZE)); the
     program reports the new size, and so does the desktop once it has
     mapped the new buffer and fitted the frame to it ("gui: window N
     resized to 520x320"). A screenshot (wdemo-resized.png) shows it.
  4. "c" makes wdemo write through a null pointer. The kernel aborts it
     ("Task ... aborted"), its window closes, and the desktop notices and
     takes it off the screen: "gui: window N closed". The desktop itself
     must not notice anything else.
  5. "hello" typed afterwards still runs, in the Terminal, which has the
     focus again: the desktop and the shell both survived the crash.

The numbers in the two programs' lines are the kernel's window slot, so the
"opened" and "closed" lines are matched to this window and not to some other.
"""

import os
import re
import time


PROMPT_WAIT = "the prompt to come back in the Terminal after \"%s\""


def _window_number(ctx, since):
    ctx.expect("wdemo to put up its window -- win_create() from a "
               "program started in the Terminal",
               "wdemo: window up (window ", since)
    # expect() returns as soon as the needle is in the log, which can be
    # before the rest of the line is: COM1 is written a character at a
    # time. So the number is waited for, briefly, rather than read at once.
    deadline = time.time() + 5.0
    while True:
        text = read_log_text(ctx)
        match = re.search(r"wdemo: window up \(window (\d+),", text[since:])
        if match is not None:
            return match.group(1)
        if time.time() >= deadline:
            raise ctx.failure("wdemo said its window was up but not which one")
        time.sleep(0.1)


def read_log_text(ctx):
    """The log as the harness's read_log() gives it -- CRs taken out, so
    that offsets from ctx.mark() mean the same here."""
    with open(ctx.log_path, "rb") as handle:
        return handle.read().decode("utf-8", errors="replace").replace("\r", "")


def desktop(ctx):
    # 1. The window.
    since = ctx.mark()
    ctx.monitor.type_line("wdemo")
    number = _window_number(ctx, since)
    ctx.expect("the desktop to show wdemo's window (wm_poll(), wm_map())",
               "gui: window %s opened" % number, since)
    ctx.expect(PROMPT_WAIT % "wdemo" + " -- run_wait() returns once a "
               "program has a window", ctx.prompt, since)
    ctx.report("wdemo", "window %s on the desktop" % number)

    # A moment for the first picture: the damage, the desktop's frame, the
    # blit. The screenshot is the evidence that the pixels arrived.
    time.sleep(1.5)
    shot = os.path.join(ctx.outdir, "wdemo.png")
    if ctx.monitor.screenshot_png(shot):
        ctx.report("screenshot", shot)

    # 2. A key for the window in front.
    since = ctx.mark()
    ctx.monitor.command("sendkey h", settle=0.1)
    ctx.expect("wdemo to get the key h through the desktop (wm_post(), "
               "read() on the window)", "wdemo: key h", since)
    ctx.report("wdemo key", "h")

    # 3. A new size.
    since = ctx.mark()
    ctx.monitor.command("sendkey r", settle=0.1)
    ctx.expect("wdemo to get a new buffer (win_ctl(TOS_WIN_RESIZE))",
               "wdemo: resized to 520x320", since)
    ctx.expect("the desktop to follow the resize (TOS_WM_RESIZED)",
               "gui: window %s resized to 520x320" % number, since)
    ctx.report("wdemo resize", "520x320")

    time.sleep(1.0)
    shot = os.path.join(ctx.outdir, "wdemo-resized.png")
    if ctx.monitor.screenshot_png(shot):
        ctx.report("screenshot", shot)

    # 4. The crash.
    since = ctx.mark()
    ctx.monitor.command("sendkey c", settle=0.1)
    ctx.expect("the kernel to abort wdemo after its null pointer write",
               "aborted", since)
    ctx.expect("the desktop to close the window of the program that crashed",
               "gui: window %s closed" % number, since)
    ctx.report("wdemo crash", "window %s closed, desktop alive" % number)

    # 5. Life goes on.
    time.sleep(0.5)
    since = ctx.mark()
    ctx.monitor.type_line("hello")
    ctx.expect("\"hello\" typed into the Terminal after wdemo crashed",
               "Goodbye - exiting with status 42.", since)
    ctx.expect(PROMPT_WAIT % "hello", ctx.prompt, since)
    ctx.report("term \"hello\"", "after the crash")
