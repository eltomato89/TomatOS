"""Smoke steps for pipes, pseudo-terminals and process groups (v0.10).

ptytest is typed at the console like any command and prints "ptytest: OK"
when every check held: it drives a pty's master itself, so it needs no keys.
"""


def console(servers):
    return [
        ("ptytest", ["ptytest: pipe ok", "ptytest: pty ok", "ptytest: groups ok",
                     "ptytest: ctrl+c ok", "ptytest: hang-up ok",
                     "ptytest: OK"]),
    ]
