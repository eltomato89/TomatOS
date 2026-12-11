"""Smoke steps for pipes, pseudo-terminals, process groups, the shell and
the Terminal (v0.10).

ptytest is typed at the console like any command and prints "ptytest: OK"
when every check held: it drives a pty's master itself, so it needs no keys.

Then /BIN/SH.ELF at the console (console_session): a pipeline, redirections
into a file and back, $? and || after a command that is not there, a
builtin feeding a program ("export | cat") -- every word typed with
sendkey, the shell's own line editor echoing it -- and Tab after "ls."
(which used to end the shell). Then Ctrl+C on a job, a fetch from the
server that never answers: the console's foreground group is the job's,
so the kernel shell ends the job and not the shell (run_wait() and
tty_console_fg()), and the shell's prompt comes back. "exit" gives the
console back to the kernel shell.

In the Terminal (desktop): the up arrow brings the last line back -- a key
without a character, from the keyboard through the desktop to the window,
which sends ESC [ A down the pty to sh's line editor -- and Tab completes
"hell" to "hello". Then termtest draws its pattern, asks the Terminal where
the cursor is, and the window is photographed (termtest.png).

The words are spelt so that what the shell prints is not what was typed:
'to""ma""to' is echoed as typed and prints tomato, so the needle "tomato"
can only be the output.
"""

import os
import sys
import time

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
    # A builtin with a program to its right: it runs once cat is running
    # (it used to run first, writing into a pipe nobody read yet).
    ("export | cat", ["PATH=/BIN"]),
]


def console(servers):
    return [
        ("ptytest", ["ptytest: pipe ok", "ptytest: pty ok", "ptytest: groups ok",
                     "ptytest: vdisable ok", "ptytest: leader spared ok",
                     "ptytest: ctrl+c ok",
                     "ptytest: busy ctrl+c ok", "ptytest: hang-up ok",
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

    # Tab after "ls.": LS.ELF used to be offered as "ls", shorter than
    # the word, and the editor was asked to insert -1 characters, which
    # ended the shell. Now the whole name is the completion, and it runs.
    since = ctx.mark()
    for char in "ls.":
        ctx.monitor.command("sendkey " + _keys.key_for(char), settle=0.08)
    ctx.monitor.command("sendkey tab", settle=0.2)
    ctx.monitor.command("sendkey ret", settle=0.08)
    ctx.expect("ls run from \"ls.\" and Tab -- the completion is the "
               "whole file name", "entries", since)
    ctx.expect("sh's prompt after \"ls.\" and Tab", SH_PROMPT, since)
    ctx.report("sh tab", "ls. -> ls.elf")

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


def desktop(ctx):
    # The history, with the up arrow.
    since = _keys.run(ctx, "echo hi\"\"story", ["history"],
                      what="echo typed into sh in the Terminal")
    since = ctx.mark()
    ctx.monitor.command("sendkey up", settle=0.1)
    ctx.monitor.command("sendkey ret", settle=0.1)
    ctx.expect("the line the up arrow brought back to run again", "history",
               since)
    ctx.expect("sh's prompt after the line from the history", ctx.prompt,
               since)
    ctx.report("term up arrow", "the history")

    # Tab completion.
    since = ctx.mark()
    for key in ("h", "e", "l", "l", "tab", "ret"):
        ctx.monitor.command("sendkey " + key, settle=0.1)
    ctx.expect("\"hell\" and Tab to run hello", "Goodbye - exiting with "
               "status 42.", since)
    ctx.expect("sh's prompt after hello", ctx.prompt, since)
    ctx.report("term tab", "hell -> hello")

    # The picture.
    since = _keys.run(ctx, "termtest", ["termtest: cursor at 5,10",
                                        "termtest: OK"],
                      what="termtest in the Terminal")
    time.sleep(1.0)
    shot = os.path.join(ctx.outdir, "termtest.png")
    if ctx.monitor.screenshot_png(shot):
        ctx.report("termtest", shot)
    else:
        ctx.report("termtest", "drawn")
