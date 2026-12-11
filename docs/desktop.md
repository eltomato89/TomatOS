# The desktop and its apps

Until v0.8 Files, the Calculator, the Clock, Activity, About and the help
window were compiled into the desktop, `/BIN/GUI.ELF`. Since v0.9 each of
them is a program of its own in `/BIN`, with a window like any other
program's ([windows.md](windows.md)). The desktop keeps the menu bar, the
dock, the desktop icons and one window of its own, the Console, which
shows what the kernel's console prints. Since v0.10 the Terminal is an app
too, `/BIN/TERM.ELF` with a shell on a pseudo-terminal
([terminal.md](terminal.md)). An app that crashes takes only its own
window with it, an app can be started from the Terminal like any command,
and a new app needs no change to the desktop.

This file describes what an app is made of, how the desktop finds and
starts it, and libtk, the small library the apps share. The desktop's
side is `user/gui/apps.c` (the app files, starting), `user/gui/dock.c` and
`user/gui/clients.c` (the windows). The apps are in `user/<app>/`, libtk in
`user/lib/tk/` with `tomatos/tk.h`, and their build in `mk/apps.mk`.

## An app

An app is three kinds of file:

| File | What it is |
|---|---|
| `/BIN/<ID>.ELF` | The program. |
| `/SHARE/APPS/<ID>.APP` | What the desktop knows about it: how to start it, its name, its icon. |
| `/SHARE/LANG/<LL>/<ID>.TXT` | Its words, one file per language (`tos_strtab`). |

and, optionally, its dock icon in `/SHARE/IMAGES`. The id is the file's
name in lower case, at most eight characters: `calc` is `CALC.ELF`,
`CALC.APP` and `CALC.TXT`.

The `.APP` file is in the settings format (`tomatos/conf.h`):

```
exec    = /BIN/CALC.ELF
icon    = CALC.BMP
name    = Calculator
name.de = Rechner
place   = 780, 200
```

| Key | Meaning | When it is missing |
|---|---|---|
| `exec` | The program to start. | `/BIN/<ID>.ELF` |
| `icon` | The dock icon: a name in `/SHARE/IMAGES`, or an absolute path. Exactly 56×56. | A tile with the first letter of the name. |
| `name` | What the dock's tooltip and the menu bar call the app. | The id, capitalised. |
| `name.<ll>` | The name in language `ll` (the first two letters of `$LANG`). | `name` |
| `place` | Where the window opens: across and down the free space of the screen, in thousandths. | A little above the middle. |

Every key may be missing, and so may the whole file: the desktop then
says so in one line on the console and uses the defaults. A missing or
broken file never stops the desktop or the dock.

## The dock

`/ETC/DESKTOP.CFG` holds the desktop's settings:

```
dock     = files calc clock activity welcome
terminal = no
```

`dock` lists the apps in the dock, left to right, by id. The Terminal
(`/SHARE/APPS/TERM.APP`) is always last, past the separator. Without the
file the dock is the list above. `terminal = yes` opens a Terminal when the
desktop starts, the way `gui -t` does once; otherwise the desktop opens
Welcome. That Terminal is started with `-l`, which also copies what its
shell prints to the console. **New Terminal Window** in the tomato menu
opens another, and **Console Messages** shows the console. `/ETC` is the
user's: an update replaces `/BIN` and `/SHARE`, never `/ETC`.

A click on an icon brings the app's window to the front, restoring it if it
was minimised, or starts the app if it has no window. While an app is
starting its icon is dimmed and further clicks on it do nothing, for at
most ten seconds. A dot below an icon means the app has a window.

**Which window is whose.** The kernel tells the desktop each new window's
owner pid. An app the desktop started is known by that pid. An app started
from the Terminal is known by its task's name (`kinfo(TOS_KI_TASK)`,
which is the program's file name, `CALC.ELF`). A kernel that cannot answer
`kinfo` leaves such a window without an app: it still works and is listed
in the Window menu, and its dock icon then starts a second copy.

**Starting.** The desktop starts an app with `posix_spawn()`. The app gets
the desktop's console as its standard input and output, and its
environment, `LANG` and `TZ` included. `gui -l de` sets `LANG` for every
app the desktop starts.

## The menus

The menu bar names the app in front. Its only item is "Quit <name>",
which sends the window `TOS_EV_CLOSE_REQ`; the app decides what to do.
About TomatOS, Help and Open Startup Disk start or bring forward `about`,
`welcome` and `files /`. Clicking the clock in the menu bar does the same
for `clock`. Ctrl+Shift+Backspace ends the desktop, and with it every app, which gets
`TOS_EV_DESKTOP_GONE` and exits.

## The apps

| Id | Window | Notes |
|---|---|---|
| `files [folder]` | 760×468, zoom | Opens the folder given, or `/`. Not a folder: `/`, with one line on the console. |
| `calc` | 276×426, dark, no title | Takes digits and `+ - * / = Enter` from the keyboard; prints `calc: = <result>`. |
| `clock` | 400×190 | Local time and the time zone from `TZ`. |
| `activity` | 470 wide | Memory, tasks, uptime (`sysinfo`), the pointer and the programs using the most memory (`kinfo`). What the kernel cannot tell is shown as "—". |
| `about` | 340×326 | Version, processor, memory, graphics, startup disk, network. |
| `welcome` | 500 wide | The introduction the desktop opens at the start. |

Each says `<id>: window up (window N, W×H)` on the console when its first
picture is on the way, and `<id>: desktop gone` when it ends because the
desktop did. Started without a desktop, it says so and exits with
status 1.

## libtk

The apps share `libtk.a` (`tomatos/tk.h`), linked ahead of libgfx; the
desktop links it too. It holds:

- **The theme**: the colours (`COL_*`) and the drawing helpers the desktop
  and the apps share (`text_centre`, `text_right`, `text_wrap`,
  `clip_hits`, `tk_image`, `tk_draw_tomato`).
- **Language**: `tk_lang_init()` reads `$LANG`, `tk_lang()` gives its two
  letters, and `fmt_clock`, `fmt_date_long`, `fmt_duration`, `fmt_size`,
  `fmt_mem` and `fmt_tenths` format the way `/SHARE/LANG/<LL>/TK.TXT`
  says (decimal separator, day and month names).
- **The app loop**: an app fills in a `tk_app` and calls `tk_run()`.

```c
static const tk_app app =
{
	"clock", 400, 190, 0, 250,          /* name, size, TOS_WIN_F_*, tick */
	paint, 0, 0, 0, 0, tick, 0          /* paint press drag release key tick resize */
};

int main(void)
{
	return tk_run(&app, "Clock");
}
```

`tk_run()` opens the window and calls back: `paint` for the part that
needs it (with `active` false when the window is in the background),
`press` with a click count for double clicks, `drag`, `release`, `key`
(return 1 if the key was used), `tick` every `tick_ms`, and `resize` when
the desktop zooms the window. `tk_redraw()` and `tk_redraw_rect()` ask for
a new picture, which is painted once the previous one is on the screen
(`TOS_EV_FRAME`), so an app never draws faster than the desktop shows.
`tk_set_title()` changes the title and `tk_quit()` ends the loop. The loop
ends by itself on `TOS_EV_CLOSE_REQ` and `TOS_EV_DESKTOP_GONE`.

## A new app

1. `user/<app>/<app>.c` with a `tk_app` and `main()` as above, and
   `$(eval $(call tk_app,<app>,<ID>))` in `mk/apps.mk`.
2. `sysroot/SHARE/LANG/EN/<ID>.TXT` and `DE/<ID>.TXT` for its words, used
   through the generated `strings_<ID>.h`.
3. `sysroot/SHARE/APPS/<ID>.APP`, and the id in the `dock` line of
   `sysroot/ETC/DESKTOP.CFG` if it belongs in the dock.

## Limits

- At most 16 apps known to the desktop, 12 of them in the dock.
- One window per app as far as the dock is concerned: a second copy
  started from the Terminal has its own window, and the dock brings the
  first one it finds to the front.
- Dock icons are not scaled: an icon that is not 56×56 is replaced by a
  letter.
