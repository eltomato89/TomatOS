/* TomatOS - keyboard layouts
*  Desc: The German and the US layout, the decision between their layers, and
*        the map from USB usage IDs to scancodes. keymap.h says who asks.
*
*  ------------------------------------------------------------------------
*  One alphabet
*  ------------------------------------------------------------------------
*  Until v0.9 the German layout existed twice: as two tables indexed by PS/2
*  scancode in kb.c, and as two more indexed by HID usage ID in usbhid.c,
*  kept in step by hand. A second layout would have made that four tables to
*  keep in step per layout. So the layouts are written down here once, in
*  scancodes, and a USB keyboard's usage ID is first turned into the
*  scancode of the same key (keymap_usage(), one table that knows nothing of
*  layouts: usage 0x1C is the key in the place where a US keyboard has Y,
*  and so is scancode 0x15). After that both keyboards are the same keyboard.
*
*  The characters are CP437, because that is what the VGA text mode renders
*  and what the desktop's Terminal draws: an umlaut is one byte like 0x81.
*
*  ------------------------------------------------------------------------
*  The layers, and the order they are decided in
*  ------------------------------------------------------------------------
*    - AltGr first. Under AltGr a key is its row in the layout's AltGr list
*      or nothing at all, with Shift ignored (the German layout puts nothing
*      CP437 has on Shift+AltGr) and Ctrl ignored as well. The second is a
*      decision, not a tie broken at random: Windows builds AltGr out of
*      Ctrl+Alt, and a virtual machine on a Windows host or a remote desktop
*      may hand the guest a left Ctrl along with every AltGr. Letting Ctrl
*      win would turn AltGr+Q into Ctrl+Q there and make '@' untypable. The
*      US layout has no AltGr layer: AltGr types nothing there.
*    - Then Ctrl, which turns A..Z into the control codes 1..26 -- Ctrl+C is
*      3 -- with or without Shift, and every other key into nothing. The
*      letter comes from the UNSHIFTED layer, so it is the one on the key
*      cap: Ctrl+Z is 26 on the key that says Z, in either layout. Ctrl+H,
*      Ctrl+I and Ctrl+J are the bytes Backspace, Tab and Enter deliver, and
*      nothing after this point can tell them apart; that is how a Unix
*      terminal has always done it.
*    - Then Shift, then neither.
*
*  Left Alt is not a modifier here and has no flag: a key pressed with it
*  delivers what it delivers without it. Caps Lock is ignored -- nothing
*  tracks it or lights it.
*
*  Of the E0-prefixed keys only two make characters, keypad Enter ('\n')
*  and keypad '/' ('/'), the same in every layout. The rest -- arrows, Home,
*  Insert, the Windows keys -- make nothing, and an E0 code never matches a
*  row of an AltGr list, which is about the unprefixed keys only (E0 10 is
*  a media key, 10 is Q).
*/
#include <system.h>
#include <string.h>
#include <keymap.h>
#include <tomatos/abi.h>

#define KEYMAP_CODES 128

typedef struct
{
	unsigned char scancode;  /* set 1 make code, never E0-prefixed */
	unsigned char ch;
} keymap_altgr;

typedef struct
{
	const char          *name;
	const unsigned char *plain;   /* KEYMAP_CODES entries by scancode */
	const unsigned char *shift;
	const keymap_altgr  *altgr;
	unsigned int         altgr_count;
} keymap;

/* The keypad and everything from F1 on, rows 0x3B..0x58, is the same in
*  both: '-' and '+' on the keypad have unprefixed codes of their own, its
*  digits share their codes with the arrow block and make nothing, and the
*  function keys make nothing. Written into each table all the same, so that
*  every table reads as the whole keyboard. */

/* --- German (QWERTZ) ------------------------------------------------------ */

static const unsigned char keymap_de_plain[KEYMAP_CODES] =
{
	/* 0x00 */ 0,    27,   '1',  '2',  '3',  '4',  '5',  '6',
	/* 0x08 */ '7',  '8',  '9',  '0',  0xE1 /* sharp s */, 0x27 /* the acute key; CP437 has no acute */,
	           '\b', '\t',
	/* 0x10 */ 'q',  'w',  'e',  'r',  't',  'z',  'u',  'i',
	/* 0x18 */ 'o',  'p',  0x81 /* u umlaut */, '+', '\n', 0 /* Ctrl */, 'a', 's',
	/* 0x20 */ 'd',  'f',  'g',  'h',  'j',  'k',  'l',  0x94 /* o umlaut */,
	/* 0x28 */ 0x84 /* a umlaut */, '^', 0 /* left Shift */, '#', 'y', 'x', 'c', 'v',
	/* 0x30 */ 'b',  'n',  'm',  ',',  '.',  '-',  0 /* right Shift */, '*',
	/* 0x38 */ 0 /* Alt */, ' ', 0 /* Caps Lock */, 0, 0, 0, 0, 0,
	/* 0x40 */ 0,    0,    0,    0,    0,    0,    0,    0,
	/* 0x48 */ 0,    0,    '-',  0,    0,    0,    '+',  0,
	/* 0x50 */ 0,    0,    0,    0,    0,    0,    '<' /* the 102nd key */, 0
};

static const unsigned char keymap_de_shift[KEYMAP_CODES] =
{
	/* 0x00 */ 0,    27,   '!',  '"',  0x15 /* section sign */, '$', '%', '&',
	/* 0x08 */ '/',  '(',  ')',  '=',  '?' /* Shift+sharp s; until v0.10 a
	                                         second sharp s, which left a
	                                         shell's $? untypable */, '`',
	           '\b', '\t',
	/* 0x10 */ 'Q',  'W',  'E',  'R',  'T',  'Z',  'U',  'I',
	/* 0x18 */ 'O',  'P',  0x9A /* U umlaut */, '*', '\n', 0, 'A', 'S',
	/* 0x20 */ 'D',  'F',  'G',  'H',  'J',  'K',  'L',  0x99 /* O umlaut */,
	/* 0x28 */ 0x8E /* A umlaut */, 0xF8 /* degree */, 0, 0x27, 'Y', 'X', 'C', 'V',
	/* 0x30 */ 'B',  'N',  'M',  ';',  ':',  '_',  0,    '*',
	/* 0x38 */ 0,    ' ',  0,    0,    0,    0,    0,    0,
	/* 0x40 */ 0,    0,    0,    0,    0,    0,    0,    0,
	/* 0x48 */ 0,    0,    '-',  0,    0,    0,    '+',  0,
	/* 0x50 */ 0,    0,    0,    0,    0,    0,    '>',  0
};

/* What a German key cap has printed on its lower right, minus the two that
*  CP437 cannot spell: the euro sign (AltGr+E) and the superscript three
*  (AltGr+3) -- 0xFD is a superscript two, but there is no three. */
static const keymap_altgr keymap_de_altgr[] =
{
	{ 0x10, '@'  },          /* Q                                          */
	{ 0x03, 0xFD },          /* 2, superscript two                         */
	{ 0x08, '{'  },          /* 7                                          */
	{ 0x09, '['  },          /* 8                                          */
	{ 0x0A, ']'  },          /* 9                                          */
	{ 0x0B, '}'  },          /* 0                                          */
	{ 0x0C, '\\' },          /* sharp s                                    */
	{ 0x1B, '~'  },          /* +                                          */
	{ 0x56, '|'  },          /* the 102nd key, < and >                     */
	{ 0x32, 0xE6 }           /* M, micro sign                              */
};

/* --- US (QWERTY) ------------------------------------------------------------ */

static const unsigned char keymap_us_plain[KEYMAP_CODES] =
{
	/* 0x00 */ 0,    27,   '1',  '2',  '3',  '4',  '5',  '6',
	/* 0x08 */ '7',  '8',  '9',  '0',  '-',  '=',  '\b', '\t',
	/* 0x10 */ 'q',  'w',  'e',  'r',  't',  'y',  'u',  'i',
	/* 0x18 */ 'o',  'p',  '[',  ']',  '\n', 0,    'a',  's',
	/* 0x20 */ 'd',  'f',  'g',  'h',  'j',  'k',  'l',  ';',
	/* 0x28 */ '\'', '`',  0,    '\\', 'z',  'x',  'c',  'v',
	/* 0x30 */ 'b',  'n',  'm',  ',',  '.',  '/',  0,    '*',
	/* 0x38 */ 0,    ' ',  0,    0,    0,    0,    0,    0,
	/* 0x40 */ 0,    0,    0,    0,    0,    0,    0,    0,
	/* 0x48 */ 0,    0,    '-',  0,    0,    0,    '+',  0,
	/* 0x50 */ 0,    0,    0,    0,    0,    0,    '\\' /* ISO keyboards */, 0
};

static const unsigned char keymap_us_shift[KEYMAP_CODES] =
{
	/* 0x00 */ 0,    27,   '!',  '@',  '#',  '$',  '%',  '^',
	/* 0x08 */ '&',  '*',  '(',  ')',  '_',  '+',  '\b', '\t',
	/* 0x10 */ 'Q',  'W',  'E',  'R',  'T',  'Y',  'U',  'I',
	/* 0x18 */ 'O',  'P',  '{',  '}',  '\n', 0,    'A',  'S',
	/* 0x20 */ 'D',  'F',  'G',  'H',  'J',  'K',  'L',  ':',
	/* 0x28 */ '"',  '~',  0,    '|',  'Z',  'X',  'C',  'V',
	/* 0x30 */ 'B',  'N',  'M',  '<',  '>',  '?',  0,    '*',
	/* 0x38 */ 0,    ' ',  0,    0,    0,    0,    0,    0,
	/* 0x40 */ 0,    0,    0,    0,    0,    0,    0,    0,
	/* 0x48 */ 0,    0,    '-',  0,    0,    0,    '+',  0,
	/* 0x50 */ 0,    0,    0,    0,    0,    0,    '|',  0
};

#define KEYMAP_COUNT(a) ((unsigned int)(sizeof(a) / sizeof((a)[0])))

static const keymap keymaps[] =
{
	{ "de", keymap_de_plain, keymap_de_shift,
	  keymap_de_altgr, KEYMAP_COUNT(keymap_de_altgr) },
	{ "us", keymap_us_plain, keymap_us_shift, 0, 0 }
};

/* German until /ETC/SYSTEM.CFG says otherwise: what the machine always had.
*  A pointer is one store, so a key that arrives while it changes sees one
*  layout or the other, never half of each. */
static const keymap *volatile keymap_now = &keymaps[0];

int keymap_select(const char *name)
{
	unsigned int i;

	if(name == 0) return -1;
	for(i = 0; i < KEYMAP_COUNT(keymaps); i++)
	{
		if(strcmp(keymaps[i].name, name) == 0)
		{
			keymap_now = &keymaps[i];
			return 0;
		}
	}
	return -1;
}

const char *keymap_name(void)
{
	return keymap_now->name;
}

unsigned char keymap_char(int flags, unsigned int code)
{
	const keymap *k = keymap_now;
	unsigned char plain, shifted;
	unsigned int i;
	int extended = (code & KEYMAP_E0) != 0;

	code &= 0xFF;
	if(extended)
	{
		if(code == 0x1C)
			plain = '\n';
		else if(code == 0x35)
			plain = '/';
		else
			return 0;
		shifted = plain;
	}
	else
	{
		if(code >= KEYMAP_CODES) return 0;
		plain   = k->plain[code];
		shifted = k->shift[code];
	}

	if(flags & KB_ALTGR)
	{
		if(extended) return 0;
		for(i = 0; i < k->altgr_count; i++)
			if(k->altgr[i].scancode == code)
				return k->altgr[i].ch;
		return 0;
	}

	if(flags & KB_CTRL)
	{
		if(plain >= 'a' && plain <= 'z')
			return (unsigned char)(plain - 'a' + 1);
		return 0;
	}

	if(flags & KB_SHIFT)
		return shifted;

	return plain;
}

/* --- Keys without a character ------------------------------------------------
*
*  The arrow block is six E0 keys and the arrows four more; on a keyboard
*  without the block, the keypad makes the same codes without the prefix
*  when Num Lock is off -- which keymap_char() takes for the digits, as
*  this console always has, so only the prefixed ones are arrows here. The
*  function keys have no prefix: F1-F10 are 3B-44, F11 and F12 came later
*  and sit at 57 and 58.
*
*  Backspace (0E) is asked about here only when it made no character, which
*  is with Ctrl or AltGr held: keymap_char() gives Ctrl a character for the
*  letters alone. Ctrl+Shift+Backspace is how the desktop is left (gui.c),
*  and Ctrl+Backspace is ^H in the Terminal, as in xterm. */
unsigned int keymap_special(unsigned int code)
{
	if(code & KEYMAP_E0)
	{
		switch(code & 0xFF)
		{
			case 0x48: return TOS_KEY_UP;
			case 0x50: return TOS_KEY_DOWN;
			case 0x4B: return TOS_KEY_LEFT;
			case 0x4D: return TOS_KEY_RIGHT;
			case 0x47: return TOS_KEY_HOME;
			case 0x4F: return TOS_KEY_END;
			case 0x49: return TOS_KEY_PGUP;
			case 0x51: return TOS_KEY_PGDN;
			case 0x52: return TOS_KEY_INS;
			case 0x53: return TOS_KEY_DEL;
			default:   return 0;
		}
	}

	if(code >= 0x3B && code <= 0x44) return TOS_KEY_F1 + (code - 0x3B);
	if(code == 0x57) return TOS_KEY_F1 + 10;
	if(code == 0x58) return TOS_KEY_F1 + 11;
	if(code == 0x0E) return TOS_KEY_BACKSPACE;
	return 0;
}

/* --- USB ---------------------------------------------------------------------
*
*  USAGE IDS ARE NOT SCANCODES. A USB keyboard reports HID usage IDs, which
*  are numbered along the rows of a US keyboard and carry no layout at all:
*  usage 0x1C is "the key where a US keyboard has Y", which on a German one
*  says Z. This table names, for every usage up to 0x67, the set 1 scancode
*  of the key in the same place, so that keymap_char() can be asked about it
*  like a PS/2 key. Two usages share one scancode: 0x31 (US backslash) and
*  0x32 (the non-US '#' key next to Enter) are the same key position, 0x2B.
*
*  Everything from usage 0x68 up -- F13 and above, the international and
*  media keys, and the modifiers at 0xE0..0xE7, which arrive in the report's
*  modifier byte rather than in a key slot -- is no key here. */
#define KEYMAP_USAGES 0x68
#define E0(c) (KEYMAP_E0 | (c))

static const unsigned short keymap_usages[KEYMAP_USAGES] =
{
	/* 0x00 */ 0,      0,      0,      0,        /* none, and the errors    */
	/* 0x04 */ 0x1E,   0x30,   0x2E,   0x20,     /* A B C D                 */
	/* 0x08 */ 0x12,   0x21,   0x22,   0x23,     /* E F G H                 */
	/* 0x0C */ 0x17,   0x24,   0x25,   0x26,     /* I J K L                 */
	/* 0x10 */ 0x32,   0x31,   0x18,   0x19,     /* M N O P                 */
	/* 0x14 */ 0x10,   0x13,   0x1F,   0x14,     /* Q R S T                 */
	/* 0x18 */ 0x16,   0x2F,   0x11,   0x2D,     /* U V W X                 */
	/* 0x1C */ 0x15,   0x2C,                     /* Y Z                     */
	/* 0x1E */ 0x02,   0x03,   0x04,   0x05,     /* 1 2 3 4                 */
	/* 0x22 */ 0x06,   0x07,   0x08,   0x09,     /* 5 6 7 8                 */
	/* 0x26 */ 0x0A,   0x0B,                     /* 9 0                     */
	/* 0x28 */ 0x1C,   0x01,   0x0E,   0x0F,     /* Enter Esc Bksp Tab      */
	/* 0x2C */ 0x39,   0x0C,   0x0D,   0x1A,     /* Space - = [             */
	/* 0x30 */ 0x1B,   0x2B,   0x2B,   0x27,     /* ] \ non-US-# ;          */
	/* 0x34 */ 0x28,   0x29,   0x33,   0x34,     /* ' ` , .                 */
	/* 0x38 */ 0x35,   0x3A,                     /* / CapsLock              */
	/* 0x3A */ 0x3B,   0x3C,   0x3D,   0x3E,     /* F1..F4                  */
	/* 0x3E */ 0x3F,   0x40,   0x41,   0x42,     /* F5..F8                  */
	/* 0x42 */ 0x43,   0x44,   0x57,   0x58,     /* F9..F12                 */
	/* 0x46 */ E0(0x37), 0x46, 0,                /* PrintScr Scroll Pause   */
	/* 0x49 */ E0(0x52), E0(0x47), E0(0x49),     /* Insert Home PageUp      */
	/* 0x4C */ E0(0x53), E0(0x4F), E0(0x51),     /* Delete End PageDown     */
	/* 0x4F */ E0(0x4D), E0(0x4B), E0(0x50), E0(0x48), /* Right Left Down Up */
	/* 0x53 */ 0x45,                             /* Num Lock                */
	/* 0x54 */ E0(0x35), 0x37,   0x4A,   0x4E,   /* keypad / * - +          */
	/* 0x58 */ E0(0x1C),                         /* keypad Enter            */
	/* 0x59 */ 0x4F,   0x50,   0x51,   0x4B,     /* keypad 1 2 3 4          */
	/* 0x5D */ 0x4C,   0x4D,   0x47,   0x48,     /* keypad 5 6 7 8          */
	/* 0x61 */ 0x49,   0x52,   0x53,             /* keypad 9 0 .            */
	/* 0x64 */ 0x56,                             /* the 102nd key           */
	/* 0x65 */ E0(0x5D), 0,     0                /* Application Power kp=   */
};

unsigned int keymap_usage(unsigned int usage)
{
	if(usage >= KEYMAP_USAGES) return 0;
	return keymap_usages[usage];
}
