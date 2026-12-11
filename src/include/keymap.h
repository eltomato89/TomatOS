/* TomatOS - keyboard layouts
*  Desc: Which character a key makes, for both keyboards. keymap.c holds the
*        layouts and the one function that decides.
*
*  A key is named by its PS/2 scancode, set 1 -- the alphabet kb.c receives.
*  A USB keyboard reports HID usage IDs instead, and usbhid.c turns each one
*  into the scancode of the same key first (keymap_usage()), so that a layout
*  is written down once and both keyboards type the same thing.
*
*  The layout in use is chosen by "keyboard" in /ETC/SYSTEM.CFG (config.c)
*  and can be switched while the machine runs (kctl TOS_KC_KEYMAP).
*/
#ifndef __KEYMAP_H
#define __KEYMAP_H

/* Set on a code whose scancode came after an E0 prefix: right Ctrl, AltGr,
*  the arrow block, keypad Enter and '/'. The plain codes stay below 0x80. */
#define KEYMAP_E0       0x100

/* Makes the layout called name ("de", "us") the one in use. 0, or -1 when
*  there is none of that name (the layout is then unchanged). */
extern int keymap_select(const char *name);

/* The name of the layout in use. */
extern const char *keymap_name(void);

/* The character a key press makes under the modifiers held with it
*  (KB_SHIFT, KB_CTRL, KB_ALTGR from system.h), CP437, or 0 for none. code
*  is a set 1 make code, with KEYMAP_E0 for a prefixed one. */
extern unsigned char keymap_char(int flags, unsigned int code);

/* The TOS_KEY_* (abi.h) of a key that makes no character -- the arrows,
*  Home, End, Page Up and Down, Insert and Delete, all of them E0 keys, and
*  F1 to F12 -- or 0 for any other. code as for keymap_char(). For a window
*  only: the console's line discipline is never given these (kb.c). */
extern unsigned int keymap_special(unsigned int code);

/* The scancode of the key a HID usage ID (keyboard page) names, with
*  KEYMAP_E0 where the key's scancode has the prefix, or 0 for a usage that
*  is no key a layout knows. */
extern unsigned int keymap_usage(unsigned int usage);

#endif
