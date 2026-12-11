"""Smoke steps for pipes, pseudo-terminals, process groups and the shell (v0.10).

ptytest is typed at the console like any command and prints "ptytest: OK"
when every check held: it drives a pty's master itself, so it needs no keys.

Then /BIN/SH.ELF at the console (console_session): a pipeline, redirections
into a file and back, $? and || after a command that is not there -- every
word typed with sendkey, the shell's own line editor echoing it -- and
Ctrl+C on a job, a fetch from the server that never answers: the console's
foreground group is the job's, so the kernel shell ends the job and not
the shell (run_wait() and tty_console_fg()), and the shell's prompt comes
back. "exit" gives the console back to the kernel shell.

The words are spelt so that what the shell prints is not what was typed:
'to""ma""to' is echoed as typed and prints tomato, so the needle "tomato"
can only be the output.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import _keys  # noqa: E402


# What sh prints for a prompt in /: the directory, then the text every
# shell on TomatOS ends its prompt with.
SH_PROMPT = "/ @TomatOS> "

# (typed into sh, what its output must contain, in order).
SH_LINES = [
    ("ls /BIN | cat", ["SH.ELF", "entries"]),
    ("echo to\"\"ma\"\"to >/T.TXT; echo sa\"\"lad >>/T.TXT; cat </T.TXT | cat",
     ["tomato", "salad"]),
    ("hello >/H.TXT; echo st$?us; cat /H.TXT", ["st42us", "Goodbye"]),
    ("nosuch || echo o\"\"k$?", ["nosuch: command not found", "ok127"]),
    ("hello && echo n\"\"o || echo y\"\"es", ["yes"]),
]


def console(servers):
    return [
        ("ptytest", ["ptytest: pipe ok", "ptytest: pty ok", "ptytest: groups ok",
                     "ptytest: ctrl+c ok", "ptytest: hang-up ok",
                     "ptytest: OK"]),
    ]


def console_session(ctx):
    since = ctx.mark()
    _keys.type_line(ctx, "sh")
    ctx.expect("sh's prompt at the console", SH_PROMPT, since)
    ctx.report("sh", "at the console")

    for line, needles in SH_LINES:
        since = ctx.mark()
        _keys.type_line(ctx, line)
        for needle in needles:
            ctx.expect("the output of \"%s\" in sh" % line, needle, since)
        ctx.expect("sh's prompt after \"%s\"" % line, SH_PROMPT, since)
        ctx.report("sh", line)

    # Ctrl+C on a job: fetch from the server that takes the request and
    # never answers.
    since = ctx.mark()
    _keys.type_line(ctx, "fetch 10.0.2.2 / %d" % ctx.servers.silent_port)
    ctx.expect("fetch in sh to connect to the server that never answers",
               "fetch: connected", since)
    since = ctx.mark()
    ctx.monitor.command("sendkey ctrl-c", settle=0.1)
    ctx.expect("^C from sh after Ctrl+C ended its job", "^C", since)
    ctx.expect("sh's prompt after Ctrl+C ended its job -- the console's "
               "foreground group was the job's, not the shell's",
               SH_PROMPT, since)
    ctx.report("sh ctrl+c", "the job ended, the shell did not")

    since = ctx.mark()
    _keys.type_line(ctx, "exit")
    ctx.expect("the kernel shell's prompt after sh exited", ctx.prompt, since)
    ctx.report("sh exit", "back to the kernel shell")

