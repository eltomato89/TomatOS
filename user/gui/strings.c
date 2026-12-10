/* TomatOS - gui: every word on the desktop
*  Desc: The string table, English and German, and the few things that are
*        written differently per language: dates, sizes, decimal points.
*
*  ------------------------------------------------------------------------
*  Why a table from the first day
*  ------------------------------------------------------------------------
*  A user interface written with its English inline is an afternoon's work,
*  and translating it afterwards is a week's: every string has to be found,
*  half of them are built by concatenation in an order that only works in
*  English, and the layout turns out to have assumed that "File" is four
*  letters wide. So nothing in the desktop names a word. It names an STR_
*  constant, S() turns that into the text for the current language, and
*  everything that places text measures it first.
*
*  German is here as the second column partly for its own sake and partly as
*  the test that keeps the first one honest: its words are longer ("Fenster
*  schließen" against "Close Window"), its dates put the day first and end
*  their abbreviations in a full stop, and its numbers swap the comma and the
*  point. A layout that survives German survives most of what would come
*  after it. "gui -l de" selects it.
*
*  Strings with a value in them are printf formats, and the value is always
*  a whole phrase's argument ("Quit %s" / "%s beenden"), never a word glued
*  onto another, so a language can put it where its grammar wants it.
*
*  The text is UTF-8, which is what gfx_font_text() reads; the faces cover
*  Latin-1 and a handful of punctuation (tools/gen-assets.py, EXTRAS).
*/
#include "ui.h"

static const char *const str_en[STR_COUNT] =
{
	/* STR_DESKTOP          */ "Desktop",
	/* STR_APP_FILES        */ "Files",
	/* STR_APP_CALC         */ "Calculator",
	/* STR_APP_CLOCK        */ "Clock",
	/* STR_APP_ACTIVITY     */ "Activity",
	/* STR_APP_HELP         */ "Help",
	/* STR_APP_ABOUT        */ "About TomatOS",
	/* STR_APP_TERM         */ "Terminal",
	/* STR_WELCOME          */ "Welcome to TomatOS",

	/* STR_M_FILE           */ "File",
	/* STR_M_EDIT           */ "Edit",
	/* STR_M_WINDOW         */ "Window",
	/* STR_M_HELP           */ "Help",
	/* STR_MI_ABOUT_TOMATOS */ "About TomatOS",
	/* STR_MI_CONSOLE       */ "Return to Console",
	/* STR_MI_TERM          */ "Terminal",
	/* STR_MI_ABOUT_APP     */ "About %s",
	/* STR_MI_QUIT_APP      */ "Quit %s",
	/* STR_MI_OPEN_DISK     */ "Open Startup Disk",
	/* STR_MI_CLOSE         */ "Close Window",
	/* STR_MI_UNDO          */ "Undo",
	/* STR_MI_REDO          */ "Redo",
	/* STR_MI_CUT           */ "Cut",
	/* STR_MI_COPY          */ "Copy",
	/* STR_MI_PASTE         */ "Paste",
	/* STR_MI_SELECT_ALL    */ "Select All",
	/* STR_MI_MINIMIZE      */ "Minimize",
	/* STR_MI_ZOOM          */ "Zoom",
	/* STR_MI_FRONT         */ "Bring All to Front",
	/* STR_MI_HELP          */ "TomatOS Help",
	/* STR_MI_KEYBOARD      */ "Keyboard Layout",
	/* STR_MI_GERMAN        */ "German",
	/* STR_MI_NEW_DEMO      */ "New Demo Window",

	/* STR_NET              */ "Network",
	/* STR_NET_CARD         */ "Card: %s",
	/* STR_NET_NO_CARD      */ "No network card",
	/* STR_NET_ADDRESS      */ "Address: %s",
	/* STR_NET_NO_ADDRESS   */ "No address",
	/* STR_NET_ROUTER       */ "Router: %s",
	/* STR_NET_DNS          */ "DNS: %s",
	/* STR_NET_DHCP         */ "Configured using DHCP",
	/* STR_NET_MANUAL       */ "Configured manually",
	/* STR_NET_DOWN         */ "Not configured",

	/* STR_F_NAME           */ "Name",
	/* STR_F_SIZE           */ "Size",
	/* STR_F_KIND           */ "Kind",
	/* STR_F_FOLDER         */ "Folder",
	/* STR_F_PROGRAM        */ "Program",
	/* STR_F_TEXT           */ "Plain Text",
	/* STR_F_DOCUMENT       */ "Document",
	/* STR_F_ITEMS          */ "%d items, %s available",
	/* STR_F_ITEM           */ "1 item, %s available",
	/* STR_F_LOCATIONS      */ "Locations",
	/* STR_F_EMPTY          */ "This folder is empty.",
	/* STR_F_UNREADABLE     */ "This folder could not be read.",
	/* STR_F_NO_VOLUME      */ "No volume is mounted.",
	/* STR_F_ZERO           */ "Zero bytes",
	/* STR_F_BYTES          */ "%lu bytes",

	/* STR_C_ERROR          */ "Error",

	/* STR_CL_CET           */ "Central European Time",
	/* STR_CL_CEST          */ "Central European Summer Time",
	/* STR_CL_NO_TIME       */ "The real-time clock holds no valid time.",
	/* STR_CL_UPTIME        */ "Running for %s",

	/* STR_A_MEMORY         */ "Memory",
	/* STR_A_MEM_FMT        */ "%s of %s in use",
	/* STR_A_HEAP           */ "Kernel heap",
	/* STR_A_TASKS          */ "Tasks",
	/* STR_A_TASKS_FMT      */ "%lu, %lu of them waiting",
	/* STR_A_UPTIME         */ "Uptime",
	/* STR_A_SYSCALLS       */ "System calls",
	/* STR_A_FRAMES         */ "Frames drawn",
	/* STR_A_FRAMES_FMT     */ "%lu, the smallest %s",
	/* STR_A_BENCH          */ "Whole screen",
	/* STR_A_BENCH_FMT      */ "copy %s ms, paint %s ms",
	/* STR_A_POINTER        */ "Pointer",

	/* STR_AB_VERSION       */ "Version %s",
	/* STR_AB_TAGLINE       */ "A small operating system, written from scratch.",
	/* STR_AB_CPU           */ "Processor",
	/* STR_AB_MEMORY        */ "Memory",
	/* STR_AB_GRAPHICS      */ "Graphics",
	/* STR_AB_GRAPHICS_FMT  */ "%lu \xC3\x97 %lu, %lu-bit colour",
	/* STR_AB_DISK          */ "Startup disk",
	/* STR_AB_NETWORK       */ "Network",
	/* STR_AB_NONE          */ "None",

	/* STR_H_INTRO          */ "TomatOS is a small operating system written from "
	                           "scratch. This desktop is an ordinary program "
	                           "running on it: it draws into a buffer of its own "
	                           "and copies only what changed onto the screen.",
	/* STR_H_HEAD_DOCK      */ "The Dock",
	/* STR_H_DOCK           */ "Click an icon at the bottom of the screen to "
	                           "open its app. A dot below an icon means the app "
	                           "has a window, even a minimised one, and clicking "
	                           "brings it back. The icon on the far right is the "
	                           "Terminal: the console's shell in a window, with "
	                           "every command it knows and every program on the "
	                           "disk. Ctrl+C stops what it is running.",
	/* STR_H_HEAD_WINDOWS   */ "Windows",
	/* STR_H_WINDOWS        */ "Drag a window by its title bar. The three buttons "
	                           "in its corner close, minimise and zoom it. "
	                           "Clicking a window brings it to the front.",
	/* STR_H_HEAD_MENUS     */ "Menus",
	/* STR_H_MENUS          */ "The menu bar belongs to the frontmost app. The "
	                           "tomato menu holds About TomatOS, the Terminal and "
	                           "the way back to the console. On the right are the "
	                           "keyboard layout, the network and the clock.",
	/* STR_H_HEAD_KEYS      */ "Keyboard",
	/* STR_H_KEYS           */ "Escape closes an open menu and otherwise returns "
	                           "to the console. Tab brings the next window to the "
	                           "front. The Calculator takes digits and "
	                           "+ - * / = straight from the keyboard.",

	/* STR_DEC_SEP          */ ".",
	/* STR_GROUP_SEP        */ ",",
};

static const char *const str_de[STR_COUNT] =
{
	/* STR_DESKTOP          */ "Schreibtisch",
	/* STR_APP_FILES        */ "Dateien",
	/* STR_APP_CALC         */ "Rechner",
	/* STR_APP_CLOCK        */ "Uhr",
	/* STR_APP_ACTIVITY     */ "Aktivität",
	/* STR_APP_HELP         */ "Hilfe",
	/* STR_APP_ABOUT        */ "Über TomatOS",
	/* STR_APP_TERM         */ "Terminal",
	/* STR_WELCOME          */ "Willkommen bei TomatOS",

	/* STR_M_FILE           */ "Ablage",
	/* STR_M_EDIT           */ "Bearbeiten",
	/* STR_M_WINDOW         */ "Fenster",
	/* STR_M_HELP           */ "Hilfe",
	/* STR_MI_ABOUT_TOMATOS */ "Über TomatOS",
	/* STR_MI_CONSOLE       */ "Zurück zur Konsole",
	/* STR_MI_TERM          */ "Terminal",
	/* STR_MI_ABOUT_APP     */ "Über %s",
	/* STR_MI_QUIT_APP      */ "%s beenden",
	/* STR_MI_OPEN_DISK     */ "Startvolume öffnen",
	/* STR_MI_CLOSE         */ "Fenster schließen",
	/* STR_MI_UNDO          */ "Widerrufen",
	/* STR_MI_REDO          */ "Wiederholen",
	/* STR_MI_CUT           */ "Ausschneiden",
	/* STR_MI_COPY          */ "Kopieren",
	/* STR_MI_PASTE         */ "Einsetzen",
	/* STR_MI_SELECT_ALL    */ "Alles auswählen",
	/* STR_MI_MINIMIZE      */ "Im Dock ablegen",
	/* STR_MI_ZOOM          */ "Zoomen",
	/* STR_MI_FRONT         */ "Alle nach vorne bringen",
	/* STR_MI_HELP          */ "TomatOS-Hilfe",
	/* STR_MI_KEYBOARD      */ "Tastaturbelegung",
	/* STR_MI_GERMAN        */ "Deutsch",
	/* STR_MI_NEW_DEMO      */ "Neues Demo-Fenster",

	/* STR_NET              */ "Netzwerk",
	/* STR_NET_CARD         */ "Karte: %s",
	/* STR_NET_NO_CARD      */ "Keine Netzwerkkarte",
	/* STR_NET_ADDRESS      */ "Adresse: %s",
	/* STR_NET_NO_ADDRESS   */ "Keine Adresse",
	/* STR_NET_ROUTER       */ "Router: %s",
	/* STR_NET_DNS          */ "DNS: %s",
	/* STR_NET_DHCP         */ "Über DHCP konfiguriert",
	/* STR_NET_MANUAL       */ "Manuell konfiguriert",
	/* STR_NET_DOWN         */ "Nicht konfiguriert",

	/* STR_F_NAME           */ "Name",
	/* STR_F_SIZE           */ "Größe",
	/* STR_F_KIND           */ "Art",
	/* STR_F_FOLDER         */ "Ordner",
	/* STR_F_PROGRAM        */ "Programm",
	/* STR_F_TEXT           */ "Reiner Text",
	/* STR_F_DOCUMENT       */ "Dokument",
	/* STR_F_ITEMS          */ "%d Objekte, %s verfügbar",
	/* STR_F_ITEM           */ "1 Objekt, %s verfügbar",
	/* STR_F_LOCATIONS      */ "Orte",
	/* STR_F_EMPTY          */ "Dieser Ordner ist leer.",
	/* STR_F_UNREADABLE     */ "Dieser Ordner konnte nicht gelesen werden.",
	/* STR_F_NO_VOLUME      */ "Es ist kein Volume aktiviert.",
	/* STR_F_ZERO           */ "Null Byte",
	/* STR_F_BYTES          */ "%lu Byte",

	/* STR_C_ERROR          */ "Fehler",

	/* STR_CL_CET           */ "Mitteleuropäische Normalzeit",
	/* STR_CL_CEST          */ "Mitteleuropäische Sommerzeit",
	/* STR_CL_NO_TIME       */ "Die Echtzeituhr enthält keine gültige Zeit.",
	/* STR_CL_UPTIME        */ "Läuft seit %s",

	/* STR_A_MEMORY         */ "Speicher",
	/* STR_A_MEM_FMT        */ "%s von %s belegt",
	/* STR_A_HEAP           */ "Kernel-Heap",
	/* STR_A_TASKS          */ "Tasks",
	/* STR_A_TASKS_FMT      */ "%lu, davon %lu wartend",
	/* STR_A_UPTIME         */ "Laufzeit",
	/* STR_A_SYSCALLS       */ "Systemaufrufe",
	/* STR_A_FRAMES         */ "Gezeichnete Bilder",
	/* STR_A_FRAMES_FMT     */ "%lu, das kleinste %s",
	/* STR_A_BENCH          */ "Ganzer Bildschirm",
	/* STR_A_BENCH_FMT      */ "kopieren %s ms, zeichnen %s ms",
	/* STR_A_POINTER        */ "Zeiger",

	/* STR_AB_VERSION       */ "Version %s",
	/* STR_AB_TAGLINE       */ "Ein kleines, von Grund auf geschriebenes Betriebssystem.",
	/* STR_AB_CPU           */ "Prozessor",
	/* STR_AB_MEMORY        */ "Speicher",
	/* STR_AB_GRAPHICS      */ "Grafik",
	/* STR_AB_GRAPHICS_FMT  */ "%lu \xC3\x97 %lu, %lu Bit Farbtiefe",
	/* STR_AB_DISK          */ "Startvolume",
	/* STR_AB_NETWORK       */ "Netzwerk",
	/* STR_AB_NONE          */ "Keines",

	/* STR_H_INTRO          */ "TomatOS ist ein kleines, von Grund auf selbst "
	                           "geschriebenes Betriebssystem. Dieser Schreibtisch "
	                           "ist ein gewöhnliches Programm darauf: Er zeichnet "
	                           "in einen eigenen Puffer und kopiert nur, was sich "
	                           "geändert hat, auf den Bildschirm.",
	/* STR_H_HEAD_DOCK      */ "Das Dock",
	/* STR_H_DOCK           */ "Ein Klick auf ein Symbol am unteren Bildschirmrand "
	                           "öffnet die App. Ein Punkt darunter zeigt, dass sie "
	                           "ein Fenster hat, auch ein im Dock abgelegtes; ein "
	                           "Klick holt es zurück. Das Symbol ganz rechts ist "
	                           "das Terminal: die Shell der Konsole in einem "
	                           "Fenster, mit allen ihren Befehlen und allen "
	                           "Programmen auf der Platte. Strg+C bricht ab, was "
	                           "sie gerade ausführt.",
	/* STR_H_HEAD_WINDOWS   */ "Fenster",
	/* STR_H_WINDOWS        */ "Fenster lassen sich an der Titelleiste "
	                           "verschieben. Die drei Knöpfe in der Ecke "
	                           "schließen das Fenster, legen es im Dock ab oder "
	                           "zoomen es. Ein Klick auf ein Fenster holt es nach "
	                           "vorne.",
	/* STR_H_HEAD_MENUS     */ "Menüs",
	/* STR_H_MENUS          */ "Die Menüleiste gehört der vordersten App. Im "
	                           "Tomatenmenü stehen \xE2\x80\x9E\xC3\x9C" "ber "
	                           "TomatOS\xE2\x80\x9C, das Terminal und der Weg "
	                           "zurück zur Konsole. Rechts zeigt sie "
	                           "Tastaturbelegung, Netzwerk und Uhr.",
	/* STR_H_HEAD_KEYS      */ "Tastatur",
	/* STR_H_KEYS           */ "Escape schließt ein offenes Menü und führt sonst "
	                           "zurück zur Konsole. Tab holt das nächste Fenster "
	                           "nach vorne. Der Rechner nimmt Ziffern und "
	                           "+ - * / = direkt von der Tastatur.",

	/* STR_DEC_SEP          */ ",",
	/* STR_GROUP_SEP        */ ".",
};

static const char *const *const str_tables[LANG_COUNT] = { str_en, str_de };
static const char *const lang_names[LANG_COUNT] = { "en", "de" };

static const char *const day_short_en[7] =
	{ "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const day_long_en[7] =
	{ "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday",
	  "Saturday" };
static const char *const mon_short_en[12] =
	{ "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct",
	  "Nov", "Dec" };
static const char *const mon_long_en[12] =
	{ "January", "February", "March", "April", "May", "June", "July",
	  "August", "September", "October", "November", "December" };

static const char *const day_short_de[7] =
	{ "So.", "Mo.", "Di.", "Mi.", "Do.", "Fr.", "Sa." };
static const char *const day_long_de[7] =
	{ "Sonntag", "Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag",
	  "Samstag" };
static const char *const mon_short_de[12] =
	{ "Jan.", "Feb.", "März", "Apr.", "Mai", "Juni", "Juli", "Aug.", "Sept.",
	  "Okt.", "Nov.", "Dez." };
static const char *const mon_long_de[12] =
	{ "Januar", "Februar", "März", "April", "Mai", "Juni", "Juli", "August",
	  "September", "Oktober", "November", "Dezember" };

static int cur_lang = LANG_EN;

void strings_set_lang(int lang)
{
	if(lang >= 0 && lang < LANG_COUNT)
		cur_lang = lang;
}

int strings_lang(void)
{
	return cur_lang;
}

int strings_lang_by_name(const char *name)
{
	int i;

	for(i = 0; i < LANG_COUNT; i++)
		if(strcmp(name, lang_names[i]) == 0)
			return i;
	return -1;
}

/* A missing entry falls back to English rather than to nothing: a
*  half-translated table should look half-translated, not broken. The
*  compile-time size of both tables is STR_COUNT, so "missing" means an
*  initialiser list that ran short, which leaves trailing zeros. */
const char *S(int id)
{
	const char *t;

	if(id < 0 || id >= STR_COUNT)
		return "?";
	t = str_tables[cur_lang][id];
	if(t == 0)
		t = str_en[id];
	return t ? t : "?";
}

/* The names are this table's and not strftime()'s: the C library knows
*  the "C" locale only, which is English, and German needs its own words
*  and its own order. The numbers come straight out of struct tm. */
static int wd(const struct tm *t)
{
	return (t->tm_wday >= 0 && t->tm_wday <= 6) ? t->tm_wday : 0;
}

static int mo(const struct tm *t)
{
	return (t->tm_mon >= 0 && t->tm_mon <= 11) ? t->tm_mon : 0;
}

void fmt_clock(char *buf, int size, const struct tm *t)
{
	if(cur_lang == LANG_DE)
		snprintf(buf, size, "%s %d. %s %02d:%02d", day_short_de[wd(t)],
		         t->tm_mday, mon_short_de[mo(t)], t->tm_hour, t->tm_min);
	else
		snprintf(buf, size, "%s %d %s %02d:%02d", day_short_en[wd(t)],
		         t->tm_mday, mon_short_en[mo(t)], t->tm_hour, t->tm_min);
}

void fmt_date_long(char *buf, int size, const struct tm *t)
{
	if(cur_lang == LANG_DE)
		snprintf(buf, size, "%s, %d. %s %d", day_long_de[wd(t)], t->tm_mday,
		         mon_long_de[mo(t)], t->tm_year + 1900);
	else
		snprintf(buf, size, "%s, %d %s %d", day_long_en[wd(t)], t->tm_mday,
		         mon_long_en[mo(t)], t->tm_year + 1900);
}

void fmt_duration(char *buf, int size, unsigned long s)
{
	unsigned long d = s / 86400;
	unsigned long h = (s / 3600) % 24;
	unsigned long m = (s / 60) % 60;

	if(d > 0)
		snprintf(buf, size, "%lu d %lu h %02lu min", d, h, m);
	else if(h > 0)
		snprintf(buf, size, "%lu h %02lu min", h, m);
	else if(m > 0)
		snprintf(buf, size, "%lu min %02lu s", m, s % 60);
	else
		snprintf(buf, size, "%lu s", s % 60);
}

void fmt_tenths(char *buf, int size, unsigned long tenths)
{
	snprintf(buf, size, "%lu%s%lu", tenths / 10, S(STR_DEC_SEP), tenths % 10);
}

/* Finder's rules: decimal units, one decimal place below 10 of a unit and
*  none above, "Zero bytes" for nothing and exact bytes below a kilobyte. */
/* Sizes the way a Mac writes them: storage in decimal units, as Finder
*  does (a 32 MB volume is 32,000,000 bytes), and memory in binary ones, as
*  About This Mac and Activity Monitor do (64 MB of RAM is 64 MiB) -- with
*  the same "KB/MB/GB" on both, which is a Mac convention too. */
static void size_in(char *buf, int size, unsigned long long bytes,
                    unsigned long base)
{
	static const char *const unit[] = { "KB", "MB", "GB", "TB" };
	unsigned long long div = base;
	unsigned long tenths;
	char num[24];
	int u = 0;

	if(bytes == 0)
	{
		snprintf(buf, size, "%s", S(STR_F_ZERO));
		return;
	}
	if(bytes < base)
	{
		snprintf(buf, size, S(STR_F_BYTES), (unsigned long)bytes);
		return;
	}

	while(u < 3 && bytes >= div * base - div / 20)
	{
		div *= base;
		u++;
	}

	/* Rounded to tenths of the unit. */
	tenths = (unsigned long)((bytes * 10 + div / 2) / div);
	if(tenths >= 100)
	{
		snprintf(num, sizeof num, "%lu", (tenths + 5) / 10);
	}
	else
	{
		fmt_tenths(num, sizeof num, tenths);
	}
	snprintf(buf, size, "%s %s", num, unit[u]);
}

void fmt_size(char *buf, int size, unsigned long long bytes)
{
	size_in(buf, size, bytes, 1000);
}

void fmt_mem(char *buf, int size, unsigned long long bytes)
{
	size_in(buf, size, bytes, 1024);
}
