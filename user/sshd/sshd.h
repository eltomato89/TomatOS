/* TomatOS - sshd: what its three files share
*  Desc: sshd.c is the program -- its modes, the settings, the host key, the
*        listener; session.c is one connection, from the key exchange to
*        the last channel; sftpd.c is the SFTP server a session runs inside
*        itself. docs/ssh.md is the guide.
*/
#ifndef SSHD_H
#define SSHD_H

#include <stddef.h>
#include <tomatos/ssh.h>

#define SSHD_DIR        "/ETC/SSH"
#define SSHD_HOSTKEY    "/ETC/SSH/HOSTKEY"
#define SSHD_HOSTPUB    "/ETC/SSH/HOSTKEY.PUB"
#define SSHD_CONFIG     "/ETC/SSH/SSHD.CFG"
#define SSHD_AUTHKEYS   "/ETC/SSH/AUTHKEYS"
#define SSHD_SHELL      "/BIN/SH.ELF"
#define SSHD_SELF       "/BIN/SSHD.ELF"

#define SSHD_USER_DEFAULT "tomatos"
#define SSHD_USER_MAX     32

/* What /ETC/SSH/SSHD.CFG says. */
typedef struct
{
	char user[SSHD_USER_MAX];
	int  port;
	char password[SSH_PASSWORD_HASH_MAX];   /* "" when there is none     */
} sshd_config;

extern int sshd_debug;                  /* -d: say more                   */

/* One line on the console (stderr), "sshd: " in front, written in one
*  go so that lines of several sessions do not mix. dbg only with -d. */
void sshd_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void sshd_dbg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Reads the settings; a missing file gives the defaults. 0, or -1 after
*  saying what is wrong. */
int  sshd_config_read(sshd_config *cfg);

/* session.c: serves the connection on descriptor 0 to its end. */
int  sshd_session(int debug);

/* sftpd.c: an SFTP version 3 server, fed and drained by the session. */
typedef struct sftpd sftpd;

sftpd *sftpd_new(void);
void   sftpd_free(sftpd *s);
/* Room for input, and the input itself (bytes from the channel). */
size_t sftpd_room(sftpd *s);
void   sftpd_input(sftpd *s, const void *p, size_t len);
/* Handles the requests that are in, as far as the output has room. 0,
*  or -1 when the client broke the protocol (the channel is then ended). */
int    sftpd_run(sftpd *s);
/* What is to be sent, and how much of it went. */
const unsigned char *sftpd_output(sftpd *s, size_t *len);
void   sftpd_sent(sftpd *s, size_t n);

#endif
