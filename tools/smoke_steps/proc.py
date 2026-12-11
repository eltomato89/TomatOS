"""Smoke steps for processes, the console's line discipline and sockets (v0.8).

proctest and socktest are typed at the console like any command and print
"<name>: OK" when every check held. socktest gets the port of the smoke
test's HTTP server and a port that is closed: one the host has just bound,
looked at and let go again, which nobody listens on a moment later.

ttytest needs keys while it runs, so it is driven from two hooks: once at
the console, where the keys come from the keyboard (console_session), and
once in the desktop's Terminal (desktop), where they come through the
window and a pseudo-terminal's line discipline -- the same checks against
a second kind of terminal (v0.10). It prints "ttytest: step N: ..." before each read; the keys for
that step are typed only once the line is there, because the console holds
a single key until somebody reads it.
"""

import socket


def _closed_port():
    """A TCP port on the host that nobody listens on."""
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]
    finally:
        probe.close()


def console(servers):
    return [
        ("proctest", ["proctest: OK"]),
        ("socktest %d %d" % (servers.http_port, _closed_port()),
         ["socktest: OK"]),
    ]


# (what ttytest prints, the keys for it, what it prints once it read them).
# sendkey names; the keymap is German, so no y or z here (see KEYMAP in
# smoke-test.py). Escape and Tab belong to the desktop and are not used.
TTY_STEPS = [
    ("ttytest: step 1:", ["a", "b", "d", "backspace", "c", "ret"],
     "ttytest: line [abc]"),
    ("ttytest: step 2:", ["x", "x", "ctrl-u", "o", "k", "ret"],
     "ttytest: line [ok]"),
    ("ttytest: step 3:", ["h", "e", "l", "l", "o", "ret"],
     "ttytest: pieces [hel] [lo]"),
    ("ttytest: step 4:", ["ctrl-d"],
     "ttytest: end of input"),
    ("ttytest: step 5:", ["q", "ctrl-c", "ret"],
     "ttytest: raw bytes 71 03 0d"),
    ("ttytest: step 6:", ["k"],
     "ttytest: poll saw k"),
]


def _after(text, needle, since):
    """Where needle ends in the log, the first time after since."""
    return text.index(needle, since) + len(needle)


def _ttytest(ctx, where):
    mark = ctx.mark()
    ctx.monitor.type_line("ttytest")
    for prompt, keys, answer in TTY_STEPS:
        text = ctx.expect("ttytest in the %s to print \"%s\"" % (where, prompt),
                          prompt, since=mark)
        mark = _after(text, prompt, mark)
        for key in keys:
            ctx.monitor.command("sendkey " + key, settle=0.08)
        text = ctx.expect("ttytest in the %s to print \"%s\" after the keys %s"
                          % (where, answer, " ".join(keys)), answer, since=mark)
        # Not ctx.mark(): the next step's line may already be in the log.
        mark = _after(text, answer, mark)
    ctx.expect("ttytest in the %s to finish" % where, "ttytest: OK",
               since=mark)
    ctx.expect("the prompt after ttytest in the %s" % where, ctx.prompt,
               since=mark)
    ctx.report("ttytest", where)


def console_session(ctx):
    _ttytest(ctx, "console")


def desktop(ctx):
    _ttytest(ctx, "Terminal")
