"""Smoke steps for the kernel's own ring 3 code: the shell's "user" command.

"user" starts a demo task that runs a copy of the kernel's .usertext in
ring 3 and reaches the kernel through int 0x80 alone; "user -t" makes the
same calls from ring 0 and checks what they answer, the argument guards
included; "user -i" starts two such tasks that write to one address and
proves each reads back only its own value. None of it is a program on the
disk, so nothing else in the smoke test runs it -- and since v0.8 retired
every call below 40, it is the kernel's one user of the call numbers that
does not go through libtomatos: these lines are what notice if it still
asks for a number that is gone. A retired number answers -1, which the
demo would not even report; its output simply would not appear.
"""


def console(servers):
    return [
        ("user", ["[ring 3] Hello from user mode!",
                  "[ring 3] getpid() says",
                  "[ring 3] uptime moved on by",
                  "ms, now exit(0).",
                  "Back in the shell"]),
        ("user -t", ["Result: 8 of 8 checks passed"]),
        ("user -i", ["own values throughout",
                     "own values throughout",
                     "Proven: two ring 3 tasks"]),
    ]
