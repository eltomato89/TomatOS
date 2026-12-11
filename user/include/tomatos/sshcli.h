/* TomatOS - what SSH's client programs share
*  Desc: Connecting, the host key against known_hosts, and logging in, the
*        way ssh does them -- for ssh and sftp alike.
*
*  The library (tomatos/ssh.h) leaves every decision to the program: which
*  host keys to believe, which key to offer, whom to ask for a password.
*  Two programs make those decisions the same way, ssh and sftp, and a
*  person should not meet two different questions about the same host key
*  or two different password prompts depending on which one they typed. So
*  the decisions live here once, in libssh.a beside the protocol (in
*  user/lib/ssh/cli.c), and both programs call them:
*
*    sshcli_init()      the defaults: port 22, /ETC/SSH/ID_ED25519,
*                       /ETC/SSH/KNOWNHST, StrictHostKeyChecking=ask
*    sshcli_option()    one -o option=value, OpenSSH's names
*    sshcli_connect()   resolves and connects (30 seconds at most), runs the
*                       key exchange with the known_hosts policy, and logs
*                       in: the key first, then keyboard-interactive or
*                       password, three times at most, asked at the console
*                       without echo
*
*  Everything is said on stderr, each line led by the program's name (or
*  in OpenSSH's own words where people and scripts know them: "Host key
*  verification failed.", "Permission denied (publickey)."). Unlike the
*  library this code may wait and may ask a person; it never exits the
*  program, except when a wait passes the deadline (sshcli_wait()).
*/
#ifndef TOMATOS_SSHCLI_H
#define TOMATOS_SSHCLI_H

#include <time.h>
#include <tomatos/ssh.h>

#define SSHCLI_KEY_DEFAULT    "/ETC/SSH/ID_ED25519"
#define SSHCLI_KNOWN_DEFAULT  "/ETC/SSH/KNOWNHST"

#define SSHCLI_STRICT_ASK     0     /* ask about an unknown host key       */
#define SSHCLI_STRICT_YES     1     /* refuse it                           */
#define SSHCLI_STRICT_NEW     2     /* add it without asking               */

/* How long the steps before a session may take, in seconds. */
#define SSHCLI_CONNECT_SECONDS 30
#define SSHCLI_LOGIN_SECONDS   120

typedef struct sshcli
{
	const char   *prog;             /* "ssh", "sftp": leads every message  */
	const char   *host;
	int           port;
	const char   *user;
	const char   *identity;
	int           identity_given;   /* -i: a missing key is an error       */
	const char   *known_hosts;
	int           strict;           /* SSHCLI_STRICT_*                     */
	int           batch;            /* BatchMode=yes: never ask            */
	int           verbose;
	const char   *ciphers;
	const char   *hostkey_algs;
	const char   *kex_algs;
	unsigned long rekey_bytes;
	unsigned long rekey_seconds;
	/* When sshcli_wait() gives up; set by sshcli_connect() for each step,
	*  and by the program for its own. */
	time_t        deadline;
	/* Called before sshcli_wait() exits the program -- ssh puts the
	*  console back out of raw mode there. May be 0. */
	void        (*cleanup)(void);
} sshcli;

void sshcli_init(sshcli *o, const char *prog);

/* One "-o key=value" (or "key value"): StrictHostKeyChecking,
*  UserKnownHostsFile, BatchMode, Ciphers, HostKeyAlgorithms,
*  KexAlgorithms, RekeyLimit, Port, User, IdentityFile. 0, or -1 after
*  saying what is wrong with it. */
int  sshcli_option(sshcli *o, const char *opt);

/* "user@host" or "host" into o->host and, if not set yet, o->user; the
*  user is then $USER or root. host is changed (the '@' becomes a NUL). */
void sshcli_target(sshcli *o, char *arg);

/* A connected, authenticated connection, or 0 after the reason has been
*  said. */
ssh_conn *sshcli_connect(sshcli *o);

/* Waits for the connection's socket as ssh_wants() says, at most a
*  second; past o->deadline says "timed out WHAT", runs o->cleanup and
*  exits with 255. The loop it is made for:
*      while((rc = call) == SSH_AGAIN) sshcli_wait(o, c, "...");  */
void sshcli_wait(sshcli *o, ssh_conn *c, const char *what);

/* A line from the console (fd 0), without echo when secret: the
*  length, or -1 at the end of input. */
int  sshcli_ask(const char *prompt, char *buf, size_t cap, int secret);

#endif
