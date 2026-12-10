"""Smoke steps for the faces, pictures and texts that are files (v0.9).

  1. The desktop's start line. gui asks for all eight faces and loads the
     wallpaper and the volume icon before its first frame, and says how many
     came from files: "gui: 8 fonts, 2 pictures". Any fewer means a face or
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

GUI_LINE = "gui: 8 fonts, 2 pictures"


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
    ctx.expect("the desktop's start line saying all eight faces and both "
               "pictures came from files (desk_init(), gfx_load_stats())",
               GUI_LINE, 0)
    ctx.report("gui assets", GUI_LINE[5:])
