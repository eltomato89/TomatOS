/* TomatOS - settings files
*  Desc: Reading "key = value" files: /ETC/SYSTEM.CFG, /ETC/DESKTOP.CFG and
*        the .APP descriptions in /SHARE/APPS.
*
*  THE FORMAT, the same as the text files of tomatos/strtab.h: one setting
*  per line, "key = value", "#" starts a comment line, blank lines are
*  ignored, and spaces around the key and the value do not count. Keys are
*  letters, digits, "_", "-" and "." ("name.de") and compared without
*  regard to case. A value runs to the end of the line. A key given twice
*  takes the last value, as a person editing the file by hand would expect.
*
*  A line that is not a setting is not fatal: it is counted, its number is
*  kept for the message, and the rest of the file is read. What a bad file
*  costs is that one line, never the program that reads it.
*/
#ifndef TOMATOS_CONF_H
#define TOMATOS_CONF_H

/* Largest file read; a longer one is refused whole (EFBIG) rather than
*  read in part, since a cut-off setting is worse than a missing one. */
#define TOS_CONF_MAX_BYTES  16384

typedef struct
{
	char        *buf;        /* the file, keys and values cut out of it */
	int          count;      /* settings found                          */
	const char **key;
	const char **value;
	int         *line;       /* line number of each, for messages       */
	int          bad;        /* lines that were not settings            */
	int          bad_line;   /* the first of them, 0 if none            */
} tos_conf;

/* Reads path into c, replacing whatever c held. 0 on success; -1 with
*  errno set when the file cannot be read, and c is then empty -- every
*  tos_conf_get() answers with its default, which is usually all a caller
*  needs to do about a missing file. */
extern int tos_conf_load(tos_conf *c, const char *path);

/* The value of key, or dflt when the file does not set it. */
extern const char *tos_conf_get(const tos_conf *c, const char *key,
                                const char *dflt);

/* The value of key as a number, or dflt when it is not set or not a
*  whole number. */
extern long tos_conf_long(const tos_conf *c, const char *key, long dflt);

/* The value of key as yes/no: "yes", "true", "on", "1" and their opposites;
*  anything else is dflt. */
extern int tos_conf_bool(const tos_conf *c, const char *key, int dflt);

/* Gives back what tos_conf_load() took. c is empty afterwards. */
extern void tos_conf_free(tos_conf *c);

/* Sets key to value in the file at path and keeps everything else as it
*  was -- comments, blank lines, the order and spelling of the other
*  settings. The last line that sets key (the one tos_conf_get() would
*  answer with) becomes "key = value"; when no line does, that line is
*  added at the end. A file that does not exist is created with just that
*  line.
*
*  The new text is written to path with ".new" appended and then renamed
*  over path, so that a write that fails half way leaves the old file
*  whole. 0, or -1 with errno set: EINVAL for a key that is not a key or a
*  value with a line break in it, EFBIG when the result would be larger
*  than TOS_CONF_MAX_BYTES. */
extern int tos_conf_write(const char *path, const char *key,
                          const char *value);

#endif
