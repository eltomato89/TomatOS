# Windows for programs

Until v0.8 the only program that could draw on the screen was the one that
held all of it, the desktop, and the only windows were the ones compiled
into it. Since v0.8 any program can have a window of its own on the
desktop. The desktop still decides where the window goes, what is in front
and who gets the keys, and no program can take the desktop down with it.

This file describes the model, the calls for a program with a window, the
calls only the desktop may make, and what happens when either side dies.
The kernel side is `src/kernel/syswin.c`. The desktop's side is
`user/gui/clients.c`. The small client library is `tomatos/twin.h` with
`user/lib/tomatos/twin.c`, and `user/wdemo/wdemo.c` is the example program.
Since v0.9 the desktop's own apps are such programs too; how they are
built, started and put in the dock is in [desktop.md](desktop.md).
The calls are numbers 96 to 101 in `abi/tomatos/abi.h`. Descriptors in
general and `poll()` are in [processes.md](processes.md), files in
[files.md](files.md), sockets in [sockets.md](sockets.md), and the C
library in [libc.md](libc.md).

## The model

A window is three things in the kernel:

- **The pixels** (`kbuf`): frames of memory, zeroed, in XRGB8888
  (`0x00RRGGBB`, one `uint32_t` per pixel) with a pitch of width × 4.
  They are mapped into two address spaces at once: the program draws into
  them, and the desktop copies out of them through a read-only mapping. The
  buffer is reference-counted, because either side may let go first.
- **The window** (`kwin`): its owner, its title, what the desktop has not
  heard about yet (notice bits and a damage rectangle), and a ring of
  events going the other way, from the desktop to the program.
- **The descriptor** (`KF_WINDOW`) the program holds. `read()` takes events
  out of the ring, `poll()` says whether there are any, and closing the
  last descriptor closes the window.

The program draws into its buffer whenever it likes, then says which
rectangle changed (`TOS_WIN_DAMAGE`). The desktop learns that from
`wm_poll()`, copies the rectangle out of its mapping of the same frames,
and posts `TOS_EV_FRAME` once that picture is on the screen. That is the
program's cue to draw the next one. Nothing is copied in the kernel. Only
notices and events cross, and the desktop keeps no copy of the picture:
the program's buffer is the picture, and the desktop repaints from it
whenever that part of the screen needs repainting.

**The one rule** (head of `src/kernel/syswin.c`): a task maps and unmaps
pages only in its **own** address space. Either side can die at any
moment, by a page fault, `kill()` or Ctrl+C, and the cleanup then runs in
another task, the reaper, in the kernel's address space. Editing a dead
task's page tables from there would write into a page directory the reaper
may free a moment later, and editing a live task's tables from outside is
something the kernel's checks of user pointers rely on never happening. So
every mapping is recorded with the task and address space it lives in, and
taking it down is decided case by case:

- the caller is that task, in that space: unmap the pages and drop the
  reference;
- that task has ended: drop the reference and leave the pages. They are
  mapped so that destroying the space does not free the frames, and the
  task never runs again to look through them;
- anything else: leave the mapping alone. That task, or whoever cleans up
  after it, drops it later.

The frames go back to the memory manager when the last reference goes,
whoever drops it.

Buffers are mapped from `PROC_WIN_BASE` (`0xB1000000`) upwards, in 4 MiB
granules, between the framebuffer window and the user stack. A
1920×1080 window is 7.9 MiB and takes two granules.

## A program's calls

| Call | What it does |
|---|---|
| `win_create(const tos_win_create *, tos_win_info *)` | Makes a window. Returns a descriptor and fills in where the buffer is. `tos_win_open()` in `<tomatos/sys.h>`. |
| `win_ctl(fd, TOS_WIN_DAMAGE, const tos_rect *)` | The rectangle changed. Clipped to the window and merged with damage not yet reported. An empty rectangle is ignored. |
| `win_ctl(fd, TOS_WIN_TITLE, const char *)` | A new title. Longer than 63 bytes is `ENAMETOOLONG`. |
| `win_ctl(fd, TOS_WIN_RESIZE, tos_win_info *)` | A new size: `w` and `h` in, the new buffer out. |
| `read(fd, events, len)` | Whole `tos_win_event` records (32 bytes each), as many as fit. |
| `poll()` | `POLLIN` when an event is waiting, `POLLHUP` once the window has closed. |
| `close(fd)` | Closes the window. |

**Creating.** `tos_win_create` has `w`, `h`, `flags` and a
title of up to 63 bytes of UTF-8. Control characters in the title become
`?`. A size outside 16×16 to 1920×1080 (`TOS_WIN_MIN`, `TOS_WIN_MAX_W`,
`TOS_WIN_MAX_H`) is `EINVAL`. `tos_win_info` comes back with `addr`,
`size`, `w`, `h`, `pitch`, `format` (`TOS_PIXEL_XRGB8888`) and `id`, the
number the desktop knows the window by. The buffer starts black and is not
on the screen until the first damage.

**Flags** are wishes about the frame, passed to the desktop in
`tos_wm_notice.flags`; any other bit is `EINVAL`. `TOS_WIN_F_DARK` asks
for dark chrome (the Calculator), `TOS_WIN_F_ZOOM` for a working zoom
button, which the desktop answers with `TOS_EV_RESIZE` (Files), and
`TOS_WIN_F_NO_TITLE` for a title bar without the title text, and
`TOS_WIN_F_KEYS` (v0.10) for Tab: the window gets it, instead of the
desktop moving on to the next window (the Terminal). With twin,
`twin_open_flags()` takes them; `twin_open()` is the same with 0.

The descriptor is **close-on-exec**. The buffer is mapped into this
program's address space only, and a child that inherited the descriptor
would get the events of a window it cannot draw into.

**Resizing.** The window gets a **new** buffer, zeroed, at a new address
and with a new pitch. The old one leaves the program's address space at
once, so nothing may keep a pointer into it. The program redraws all of it
and damages all of it. Only the program that created the window may resize
it (`EPERM`). The desktop keeps showing the old buffer until it has mapped
the new one.

**Reading events.** A buffer shorter than one event is `EINVAL`. A blocking
`read()` waits for the first event. With `O_NONBLOCK` it fails with
`EAGAIN` instead. Once the window has closed and the ring is empty,
`read()` returns 0. `win_ctl()` on a closed window is `EPIPE`, and on a
descriptor that is not a window `EINVAL`.

**Limits.**

| Limit | Value | Error |
|---|---|---|
| Windows in the whole system | 16 (`SYSWIN_MAX`) | `ENFILE` |
| All pixel buffers together | 16 MiB (`SYSWIN_BYTES_MAX`) | `ENOMEM` |
| Memory left free for the kernel | 512 frames, 2 MiB (`SYSWIN_RESERVE`) | `ENOMEM` |
| Events waiting per window | 64 (`SYSWIN_EVENTS`) | the oldest are dropped |

16 MiB is two full-screen windows or a dozen ordinary ones, on a machine
that runs in 64 MB beside the desktop's own back buffer and wallpaper. A
program that does not read its events loses the **oldest** ones, not the
newest, because the newest say where things are now. Mouse moves with the
same buttons merge into one entry, so a moving pointer costs one slot.

## Events

| Event | Meaning |
|---|---|
| `TOS_EV_KEY` | A key, while the window has the focus. `key` is the character, as the console gives it, or (v0.10) a `TOS_KEY_*` for an arrow, Home, End, Page Up or Down, Insert, Delete, F1-F12 or Ctrl+Backspace (`TOS_KEY_BACKSPACE`); `a` has the `TOS_KMOD_*` held for those. Escape is the window's too (since v0.10); Ctrl+Shift+Backspace stays with the desktop, which it leaves, and so does Tab unless the window was made with `TOS_WIN_F_KEYS`. |
| `TOS_EV_MOUSE_DOWN`, `TOS_EV_MOUSE_UP` | A press or release. `x` and `y` are relative to the window's top left. `buttons`: bit 0 left, bit 1 right, bit 2 middle. |
| `TOS_EV_MOUSE_MOVE` | With no button down: the pointer over the window, each position once. With a button held after a press in the window: every move, wherever the pointer is, so coordinates can lie outside the window or be negative. |
| `TOS_EV_FOCUS_IN`, `TOS_EV_FOCUS_OUT` | The window got or lost the keyboard. |
| `TOS_EV_SHOWN`, `TOS_EV_HIDDEN` | The window was restored or minimised. |
| `TOS_EV_CLOSE_REQ` | The user clicked the close button or chose Close Window or Quit. Nothing is closed for the program: it decides. |
| `TOS_EV_FRAME` | The damage reported last is on the screen now. |
| `TOS_EV_RESIZE` | The desktop asks for a new size (`a` × `b`): sent when the user zooms or unzooms a window created with `TOS_WIN_F_ZOOM`. The program answers with `TOS_WIN_RESIZE` (`twin_resize()`) and new damage; until then the frame shows its old picture. |
| `TOS_EV_DESKTOP_GONE` | Nobody shows the window any more. |
| `TOS_EV_DESKTOP_BACK` | A desktop shows it again. |

`time_ms` is the uptime when the event happened.

The current desktop passes only the left button into a program's window.

**`TOS_EV_FRAME` paces drawing.** The desktop posts it once the frame that
repaints a window's damage is on the screen. A program that draws its next
picture only when `TOS_EV_FRAME` arrives never draws faster than the
desktop can show, and a busy desktop slows it down instead of queueing
pictures nobody will see. A program should not wait for `TOS_EV_FRAME`
indefinitely: while there is no desktop, or while the window is minimised,
damage is not painted. `wdemo` gives up after a second and draws anyway.

**`TOS_EV_CLOSE_REQ` is a request.** A program with unsaved work may ask
first. A program that ignores the event keeps its window. Since the
Terminal returns to its prompt as soon as a program has a window (see
below), such a program is ended with the Terminal's `taskmgr -k`.

## A program with a window: twin

`tomatos/twin.h` is a small layer over these calls: open a window, say
what changed, wait for the next event. It is plain C with no heap and no
`errno`. Every call returns 0 or more, or `-TOS_Exxx`.

| Function | |
|---|---|
| `twin_open(&win, w, h, title)` | Fills `win.fd`, `win.id`, `win.pixels`, `win.w`, `win.h`, `win.pitch`. Sets the descriptor non-blocking. |
| `twin_damage(&win, x, y, w, h)` | The rectangle changed. |
| `twin_title(&win, title)` | A new title. |
| `twin_resize(&win, w, h)` | A new size. `win` describes the new buffer afterwards. |
| `twin_next_event(&win, &ev, timeout_ms)` | 1 with an event, 0 when the time ran out, `-TOS_EPIPE` once the window has closed. 0 does not wait, a negative timeout waits for ever. |
| `twin_close(&win)` | Closes the window. Do not touch `pixels` afterwards. |
| `twin_now_ms()` | Milliseconds since boot, from `CLOCK_MONOTONIC`. |

`twin_next_event()` waits with `poll()` on the descriptor, so the program
sleeps in the kernel until an event is queued, the window closes or the
time runs out.

twin is part of libtomatos (`user/lib/tomatos/twin.c`), which every
program links, so a program with a window needs nothing in the build but
its name:

```make
# mk/paint.mk
USER_PROGS += paint
```

A program that draws with the shapes and text of `<tomatos/gfxlib.h>` adds
`USER_LIBS_paint = $(LIBGFX_A)`, as `mk/win.mk` does for `wdemo`. The
fragments in `mk/` are read in sorted order, so use `=` rather than `:=`
if the fragment sorts before `gfx.mk`.

A minimal program: a window that changes colour on a click and closes on
`q` or on the close button.

```c
#include <stdio.h>
#include <tomatos/twin.h>

static void fill(twin_window *win, uint32_t color)
{
    int x, y;

    for (y = 0; y < win->h; y++) {
        uint32_t *row = win->pixels + y * (win->pitch / 4);
        for (x = 0; x < win->w; x++)
            row[x] = color;
    }
    twin_damage(win, 0, 0, win->w, win->h);
}

int main(void)
{
    twin_window win;
    tos_win_event ev;
    uint32_t color = 0x00336699;
    int rc;

    rc = twin_open(&win, 320, 200, "Colours");
    if (rc < 0) {
        printf("no window: error %d\n", -rc);
        return 1;
    }
    fill(&win, color);

    for (;;) {
        rc = twin_next_event(&win, &ev, -1);
        if (rc < 0)                         /* -TOS_EPIPE: closed */
            break;
        if (ev.type == TOS_EV_CLOSE_REQ)
            break;
        if (ev.type == TOS_EV_KEY && ev.key == 'q')
            break;
        if (ev.type == TOS_EV_MOUSE_DOWN) {
            color ^= 0x00FFFFFF;
            fill(&win, color);
        }
    }
    twin_close(&win);
    return 0;
}
```

`user/wdemo/wdemo.c` is the fuller example. It draws with the graphics
library, waits for `TOS_EV_FRAME` before damaging again, resizes on `r`,
crashes on purpose on `c` to show what happens to a window whose program
dies, and handles the desktop going and coming back. Start it from the
Terminal with `wdemo`, or from the desktop's File menu with "New Demo
Window".

## The desktop's calls

These four are for the program that holds the framebuffer and nobody else.
Any other caller gets `EPERM`. The desktop is **adopted** on its first such
call.

| Call | What it does |
|---|---|
| `wm_poll(tos_wm_notice *out, max)` | What changed about each window since the last call: `TOS_WM_NEW`, `TOS_WM_DAMAGE` (with the union of the damage), `TOS_WM_TITLE`, `TOS_WM_RESIZED`, `TOS_WM_CLOSED`, with the owner's pid, size and title. A notice is cleared as it is reported, so what did not fit comes next time. Never waits: the desktop waits in its input call, which the kernel also wakes for every notice. |
| `wm_map(id, tos_wm_map *)` | Maps the window's buffer into the desktop's space, read-only. `ENOENT` for an unknown id, `EPIPE` for a closed window, `EBUSY` if it is already mapped. |
| `wm_unmap(id)` | Takes the mapping down. After `TOS_WM_RESIZED` the desktop unmaps and maps again to get the new buffer. |
| `wm_post(id, const tos_win_event *)` | Puts an event into the window's ring. Types `TOS_EV_KEY` to `TOS_EV_HIDDEN` only. `DESKTOP_GONE` and `DESKTOP_BACK` are the kernel's. A `time_ms` of 0 means now. |

Window ids are `generation << 8 | slot`. The kernel's window structures are
never freed, so a stale id from the desktop names nothing and is answered
with `ENOENT`, never with somebody else's window.

## When a program dies

However a program ends (exit, `close()`, a fault, `kill()`, Ctrl+C), its
windows close. The kernel closes every window the program owns when it
releases the program, and the desktop's next `wm_poll()` reports
`TOS_WM_CLOSED`. The program's mapping and buffer reference go as far as
the one rule allows from the task doing the cleanup. The desktop's own
mapping stays valid until the desktop unmaps it, so the desktop never
points into freed memory. The desktop's state never pointed into the
program at all, only at the kernel's mapping of the frames, so the desktop
cannot tell a crash from a quit and does not need to. The slot is reused
once nothing refers to it any more.

## When the desktop dies

When the desktop ends or gives the screen back, the kernel drops its
mappings and posts `TOS_EV_DESKTOP_GONE` to every window. The windows live
on, and their programs keep running. When the next desktop makes its first
window call and is adopted, it is told about every live window afresh (`TOS_WM_NEW`, with the whole
window as damage), and every program that heard `DESKTOP_GONE` hears
`TOS_EV_DESKTOP_BACK`. A window created while there is no desktop starts
with `TOS_EV_DESKTOP_GONE` in its ring, so a program always knows whether
anybody shows it.

## The Terminal and windowed programs

The Terminal's shell (`/BIN/SH.ELF`, [terminal.md](terminal.md)) and the
kernel shell at the console both wait for the program they started until
the program ends, takes the screen, or **has a window**. A program with a
window runs beside the shell: the prompt comes back as soon as the window
exists, and Ctrl+C no longer reaches that program. Typing
`wdemo` twice gives two windows. `ps` lists such programs, and
`taskmgr -k` ends them.

## Limits

- 16 windows in the system, and 16 MiB of pixel buffers together.
- The desktop shows at most 16 program windows at a time (`APP_CLIENTS` in
  `user/gui/ui.h`). A further window waits, and the oldest waiting window
  appears as soon as a shown one closes (`user/gui/clients.c`). Until then
  its program gets no `TOS_EV_FRAME`.
- One pixel format, XRGB8888. No alpha, no transparency.
- Zoom only for a window that asks for it (`TOS_WIN_F_ZOOM`). There is no
  resizing by dragging an edge.
- A dock icon only for an app with an entry in `/ETC/DESKTOP.CFG` (see
  [desktop.md](desktop.md)). Every program window is listed in the Window
  menu.
- Only the left mouse button reaches a program's window.
- The title is at most 63 bytes.
- No clipboard, no drag and drop, no cursor shapes.
