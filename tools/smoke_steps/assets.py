"""Smoke steps for the faces, pictures and texts that are files (v0.9).

  1. The desktop's start line. gui asks for all eight faces and loads the
     wallpaper and the volume icon before its first frame, and says how many
     came from files: "gui: 8 fonts, N pictures" -- N is the wallpaper, the
     volume icon and the dock icons the desktop has loaded by then, one per
     "dock" entry in /ETC/DESKTOP.CFG (apps.c loads them before desk_init()
     prints the line). Any fewer means a face or
     a picture on the volume was missing or refused -- the desktop came up
     anyway, on its fallbacks, which is exactly why the line is checked
     rather than the screenshot.
  2. gfxtest at the console (user/gfxtest): every face and picture from its
     file, the dock icons and logos identical to the compiled copies, a
     missing, a truncated and a corrupted face falling back to the 8x8 font,
     a missing and a truncated BMP refused, and the GFXTEST texts in English
     and German. It writes its broken copies into the volume's root and
     deletes them, so the fsck at the end sees whether that went cleanly.

Both boot modes: in USB mode everything is read from ram0, the boot RAM
disk, which is the case that matters on real hardware.
"""

import os
import re
GUI_LINE = "gui: 8 fonts, "


def _wanted_pictures():
    """The wallpaper and the volume icon, and one icon per dock entry."""
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__)))), "sysroot", "ETC", "DESKTOP.CFG")
    dock = []
    try:
        with open(path, encoding="utf-8") as handle:
            for line in handle:
                key, _, value = line.partition("=")
                if key.strip().lower() == "dock":
                    dock = value.split()
    except OSError:
        pass
    return 2 + len(dock)


def console(servers):
    return [
        ("gfxtest", [
            "gfxtest: 8 faces from files ok",
            "gfxtest: missing font falls back ok",
            "gfxtest: truncated font falls back ok",
            "gfxtest: font with a bad glyph falls back ok",
            "gfxtest: 10 pictures from files ok",
            "gfxtest: truncated BMP refused ok",
            "gfxtest: strtab en ok",
            "gfxtest: strtab de ok",
            "gfxtest: strtab refuses other conversions ok",
            "gfxtest: all ",
        ]),
    ]


def console_session(ctx):
    # The first desktop of the boot printed it, long before this hook; the
    # whole log is searched.
    ctx.expect("the desktop's start line saying all eight faces "
               "came from files (desk_init(), gfx_load_stats())",
               GUI_LINE, 0)
    match = ctx.wait_line("the desktop's start line did not say how many "
                          "pictures came from files",
                          r"gui: 8 fonts, (\d+) pictures")
    wanted = _wanted_pictures()
    if int(match.group(1)) < wanted:
        raise ctx.failure("the desktop loaded %s pictures from files, it "
                          "should have at least %d: the wallpaper, the "
                          "volume and one icon per dock entry"
                          % (match.group(1), wanted))
    ctx.report("gui assets", "8 fonts, %s pictures" % match.group(1))
