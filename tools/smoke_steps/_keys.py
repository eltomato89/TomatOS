"""Typing at the guest with either keyboard layout, for the step files.

smoke-test.py's own type_line() knows the German layout and the handful of
characters the built-in commands need: lower case, digits, space, '.', '-',
'/' and ':'. The settings steps need more than that -- upper case for a TZ
string ("UTC0") and for "fetch -A", a comma -- and the keyboard step needs
to type while the guest uses the US layout. QEMU's sendkey names keys by
their place on a US keyboard, so what a key name produces depends on the
layout the guest has selected; LAYOUTS below says, per layout, which key
makes which character. Upper case is the same key with shift held.

The file starts with "_", so smoke-test.py does not take it for a step
file; config.py and net.py load it by path.
"""

LAYOUTS = {
    # QWERTZ: y and z swap, and the punctuation sits elsewhere.
    "de": {" ": "spc", ".": "dot", ",": "comma", "-": "slash",
           "/": "shift-7", ":": "shift-dot", "=": "shift-0",
           "y": "z", "z": "y",
           # The shell's punctuation (term.py): < > and | share the 102nd
           # key, which QEMU calls "less"; | is AltGr on it, and AltGr is
           # the right Alt.
           "<": "less", ">": "shift-less", "|": "alt_r-less",
           "$": "shift-4", "\"": "shift-2", "&": "shift-6",
           ";": "shift-comma", "'": "shift-backslash", "!": "shift-1",
           "?": "shift-minus"},
    "us": {" ": "spc", ".": "dot", ",": "comma", "-": "minus",
           "/": "slash", ":": "shift-semicolon", "=": "equal"},
}


def key_for(char, layout="de"):
    """The sendkey name that types char under layout."""
    table = LAYOUTS[layout]
    if char in table:
        return table[char]
    if char.isdigit():
        return char
    if char.isascii() and char.isalpha():
        name = table.get(char.lower(), char.lower())
        return ("shift-" + name) if char.isupper() else name
    raise RuntimeError("cannot type %r with sendkey" % char)


def type_line(ctx, text, layout="de"):
    """Type text and Return, a key at a time, as smoke-test.py does."""
    for char in text:
        ctx.monitor.command("sendkey " + key_for(char, layout), settle=0.08)
    ctx.monitor.command("sendkey ret", settle=0.08)


def run(ctx, text, needles, layout="de", what=None):
    """Type a command, wait for each needle in order after it, then for the
    prompt. Returns the mark the needles were matched after."""
    mark = ctx.mark()
    type_line(ctx, text, layout)
    for needle in needles:
        ctx.expect(what or "the output of \"%s\"" % text, needle, since=mark)
    ctx.expect("the prompt to come back after \"%s\"" % text, ctx.prompt,
               since=mark)
    return mark
