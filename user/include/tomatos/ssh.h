/* TomatOS - SSH for programs
*  Desc: The SSH protocol (RFC 4251-4254 and OpenSSH's additions) over a TCP
*        socket, without waiting, for both ends of a connection.
*
*  The library is user/lib/ssh, built into libssh.a on BearSSL and
*  Monocypher (mk/ssh.mk); docs/ssh.md is the guide. It is written in the
*  shape of user/lib/tls: a connection is opaque, it owns a non-blocking
*  socket, and nothing here sleeps. Every call moves whatever the network
*  and the connection's buffers allow, does what can be done with that, and
*  returns SSH_AGAIN where a blocking library would have waited; in between
*  two calls ssh_wants() says what to poll() the socket for.
*
*  ONE LIBRARY, BOTH ROLES. The transport -- version exchange, binary
*  packets, key exchange, rekeying -- and the channels are the same code for
*  a client and a server, chosen by ssh_config.role. What only a client
*  does (ask for the user authentication service, authenticate, decide
*  about the server's host key) and what only a server does (sign the
*  exchange, decide about a user, accept channels) sit on top: the client's
*  half as calls, the server's half as requests the program answers
*  (ssh_request_next() and friends), because only the program knows who
*  may log in and what a channel may run.
*
*  CALLBACKS MAY BLOCK. Two decisions are the program's and are asked for
*  in the middle of the protocol: whether the server's host key is the one
*  expected (ssh_config.check_host_key), and the answers to a
*  keyboard-interactive prompt. Both are plain callbacks and may wait for a
*  person; the peer simply waits too (OpenSSH gives a login two minutes).
*
*  ERRORS are negative: -errno when the socket failed (-ECONNRESET, -EPIPE,
*  ...), SSH_E_* for what the protocol or the peer did, SSH_AGAIN for "not
*  yet". ssh_strerror() makes a sentence of every one of them. The SSH_E_*
*  numbers sit above 2000, far from every errno and from TLS's 1000s.
*
*  MEMORY: one malloc() per connection (about 110 KiB: the packet buffers,
*  sized for the largest packet SSH allows, 35000 bytes) and one per open
*  channel (64 KiB of receive buffer, which is also the flow control window
*  the peer is given). Nothing grows with what the peer sends.
*/
#ifndef TOMATOS_SSH_H
#define TOMATOS_SSH_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Errors                                                              */
/* ------------------------------------------------------------------ */

#define SSH_AGAIN          (-EAGAIN)

#define SSH_ERROR_BASE     2000
#define SSH_E_PROTOCOL     (-(SSH_ERROR_BASE + 1))  /* the peer broke the protocol    */
#define SSH_E_MAC          (-(SSH_ERROR_BASE + 2))  /* a packet failed its check      */
#define SSH_E_TOOBIG       (-(SSH_ERROR_BASE + 3))  /* a packet over the limit        */
#define SSH_E_NOALG        (-(SSH_ERROR_BASE + 4))  /* no algorithm in common         */
#define SSH_E_SIGNATURE    (-(SSH_ERROR_BASE + 5))  /* a signature did not verify     */
#define SSH_E_HOSTKEY      (-(SSH_ERROR_BASE + 6))  /* the host key was refused       */
#define SSH_E_DISCONNECT   (-(SSH_ERROR_BASE + 7))  /* the peer said goodbye          */
#define SSH_E_CLOSED       (-(SSH_ERROR_BASE + 8))  /* the TCP connection ended       */
#define SSH_E_NOMEM        (-(SSH_ERROR_BASE + 9))
#define SSH_E_ENTROPY      (-(SSH_ERROR_BASE + 10)) /* getentropy() failed            */
#define SSH_E_STATE        (-(SSH_ERROR_BASE + 11)) /* a call at the wrong moment     */
#define SSH_E_DENIED       (-(SSH_ERROR_BASE + 12)) /* authentication refused         */
#define SSH_E_KEY          (-(SSH_ERROR_BASE + 13)) /* not a key, or a broken one     */
#define SSH_E_KEYTYPE      (-(SSH_ERROR_BASE + 14)) /* a key type not supported here  */
#define SSH_E_ENCRYPTED    (-(SSH_ERROR_BASE + 15)) /* a key with a passphrase        */
#define SSH_E_VERSION      (-(SSH_ERROR_BASE + 16)) /* the peer does not speak SSH-2  */
#define SSH_E_REFUSED      (-(SSH_ERROR_BASE + 17)) /* a channel or request refused   */
#define SSH_E_CHANNELS     (-(SSH_ERROR_BASE + 18)) /* no free channel                */
#define SSH_E_EOF          (-(SSH_ERROR_BASE + 19)) /* writing after EOF or close     */
#define SSH_E_ARG          (-(SSH_ERROR_BASE + 20)) /* an argument out of range       */
#define SSH_IS_ERROR(e)    ((e) <= -(SSH_ERROR_BASE + 1) && (e) > -(SSH_ERROR_BASE + 100))

/* The error as a sentence without a full stop, for errno values too. */
const char *ssh_strerror(int err);

/* Erases a secret (a password, a key) in a way the compiler may not
*  optimise away, as it may a memset() of memory nobody reads again. */
void ssh_wipe(void *p, size_t len);

/* Makes text that came from the other side safe to print, in place:
*  every control character becomes '?' -- line ends and tabs too, unless
*  lines is set. The library does it to everything it hands out as text
*  (DISCONNECT reasons, the methods list, keyboard-interactive prompts,
*  banners); a program does it to what it takes out of the data itself,
*  such as SFTP file names, and a server to what it logs of a client's. */
char *ssh_printable(char *s, int lines);

/* ------------------------------------------------------------------ */
/* Keys                                                                */
/* ------------------------------------------------------------------ */

/* Public keys of three kinds are understood -- the host keys a server may
*  have -- and private keys of one: Ed25519, which is what TomatOS makes and
*  signs with. */
#define SSH_KEY_ED25519     1
#define SSH_KEY_RSA         2
#define SSH_KEY_ECDSA_P256  3

/* A public key in its wire form, "string type, then the type's numbers" --
*  the bytes a known_hosts line holds in base64 and a fingerprint hashes.
*  1100 bytes take an RSA key of 8192 bits; OpenSSH refuses fewer than 1024. */
#define SSH_KEYBLOB_MAX     1100
#define SSH_COMMENT_MAX     128

typedef struct ssh_pubkey
{
	int           type;               /* SSH_KEY_*                         */
	size_t        len;                /* bytes in blob                     */
	unsigned char blob[SSH_KEYBLOB_MAX];
} ssh_pubkey;

/* An Ed25519 private key: Monocypher's 64 byte form, seed then public half. */
typedef struct ssh_privkey
{
	ssh_pubkey    pub;
	unsigned char secret[64];
	char          comment[SSH_COMMENT_MAX];
} ssh_privkey;

/* A new Ed25519 key from getentropy(). 0 or SSH_E_ENTROPY. */
int  ssh_key_generate(ssh_privkey *k, const char *comment);

/* An OpenSSH private key file ("-----BEGIN OPENSSH PRIVATE KEY-----"),
*  unencrypted Ed25519 only: SSH_E_ENCRYPTED for one with a passphrase,
*  SSH_E_KEYTYPE for another type, SSH_E_KEY for something broken, -errno
*  when it cannot be read. ssh_key_save() writes the same format; the file
*  is replaced. Both wipe what they held of the secret on the way out. */
int  ssh_key_load(const char *path, ssh_privkey *k);
int  ssh_key_save(const char *path, const ssh_privkey *k);

/* The same, in memory. encode returns the length written (with a NUL
*  after it) or SSH_E_ARG when out is too small; 1024 bytes always do. */
int  ssh_key_decode(const char *text, size_t len, ssh_privkey *k);
int  ssh_key_encode(const ssh_privkey *k, char *out, size_t cap);

/* Erases a private key. */
void ssh_key_wipe(ssh_privkey *k);

/* A public key from its wire form, checked: the type is known and the
*  numbers are where the type puts them. */
int  ssh_pubkey_from_blob(ssh_pubkey *k, const unsigned char *blob, size_t len);

/* One line of a .pub file or of authorized_keys or known_hosts, from the
*  key type on: "ssh-ed25519 AAAA... comment". *rest, if not 0, is set to
*  what follows the base64 (the comment, leading blanks skipped). */
int  ssh_pubkey_parse(const char *line, ssh_pubkey *k, const char **rest);

/* "ssh-ed25519 AAAA... comment\n" into out. Returns the length, or SSH_E_ARG
*  when out is too small (1600 bytes always do). comment may be 0. */
int  ssh_pubkey_format(const ssh_pubkey *k, const char *comment,
                       char *out, size_t cap);

/* A .pub file: the first key line in it. comment receives the comment. */
int  ssh_pubkey_load(const char *path, ssh_pubkey *k, char *comment, size_t clen);
int  ssh_pubkey_save(const char *path, const ssh_pubkey *k, const char *comment);

/* "SHA256:" and the unpadded base64 of the SHA-256 of the blob, exactly as
*  OpenSSH prints it. 51 bytes, NUL included; out must hold that. */
#define SSH_FINGERPRINT_LEN 51
void ssh_pubkey_fingerprint(const ssh_pubkey *k, char *out, size_t cap);

/* "ssh-ed25519", "ssh-rsa", "ecdsa-sha2-nistp256"; and "ED25519", "RSA",
*  "ECDSA" for people. ssh_pubkey_bits() is 256 or the modulus size. */
const char *ssh_pubkey_type_name(const ssh_pubkey *k);
const char *ssh_pubkey_short_name(const ssh_pubkey *k);
int  ssh_pubkey_bits(const ssh_pubkey *k);

/* 1 if the two keys are the same key. */
int  ssh_pubkey_equal(const ssh_pubkey *a, const ssh_pubkey *b);

/* A signature in SSH's wire form (string algorithm, string signature) over
*  data. sign: Ed25519, returns the length or SSH_E_ARG; 83 bytes do.
*  verify: 0 if sig is a valid signature by k over data with an algorithm
*  allowed for k's type (ssh-ed25519; rsa-sha2-256, rsa-sha2-512;
*  ecdsa-sha2-nistp256 -- never SHA-1 "ssh-rsa"), SSH_E_SIGNATURE if not. */
int  ssh_key_sign(const ssh_privkey *k, const void *data, size_t len,
                  unsigned char *sig, size_t cap);
int  ssh_pubkey_verify(const ssh_pubkey *k, const unsigned char *sig,
                       size_t siglen, const void *data, size_t len);

/* ------------------------------------------------------------------ */
/* Passwords                                                           */
/* ------------------------------------------------------------------ */

/* A login password as sshd keeps it: Argon2i over the password and 16
*  random bytes of salt, written as a PHC string
*  ("$argon2i$v=19$m=1024,t=3,p=1$salt$hash", base64 without padding).
*  hash returns the length written (with a NUL after it) or SSH_E_ARG when
*  out is too small (SSH_PASSWORD_HASH_MAX always does), SSH_E_ENTROPY,
*  SSH_E_NOMEM. check computes the hash again with the salt and parameters
*  the string names (Argon2i or Argon2id, version 19, at most 16 MiB) and
*  compares in constant time: 0 for the right password, SSH_E_DENIED for a
*  wrong one, SSH_E_ARG for a string that is not such a hash. Both take a
*  quarter of a second or so and 1 MiB of memory (docs/ssh.md). */
#define SSH_PASSWORD_HASH_MAX 128
int  ssh_password_hash(const char *password, char *out, size_t cap);
int  ssh_password_check(const char *password, const char *hash);

/* ------------------------------------------------------------------ */
/* Known hosts                                                         */
/* ------------------------------------------------------------------ */

/* A file of lines "host keytype base64", OpenSSH's known_hosts: host is the
*  name as it was typed, or "[name]:port" for a port other than 22. Several
*  names may share a line, comma-separated. Hashed names (|1|...) and
*  markers (@revoked, @cert-authority) are skipped -- this file is written
*  by TomatOS's ssh, which writes neither.
*
*  ssh_known_host() answers for one host and key:
*    SSH_HOST_KNOWN     a line for the host holds this very key
*    SSH_HOST_UNKNOWN   no line for the host with a key of this type
*    SSH_HOST_CHANGED   a line for the host holds a different key of the
*                       same type: the warning case. *line is its number.
*    SSH_HOST_OTHER     no key of this type, but the host is known with a
*                       key of another type. *line is the first such line.
*  A missing file is UNKNOWN. OTHER is not CHANGED -- a server may have
*  keys of several types, and offer another one after an upgrade -- but
*  it is not a host never seen either: a man in the middle who has no
*  Ed25519 key of the server's can still offer an RSA key of his own, and
*  to a client that treated that as a new host the first warning would be
*  a question it is used to answering with yes. ssh asks with OpenSSH's
*  warning, and never adds such a key without asking (cli.c). */
#define SSH_HOST_KNOWN    0
#define SSH_HOST_UNKNOWN  1
#define SSH_HOST_CHANGED  2
#define SSH_HOST_OTHER    3
int  ssh_known_host(const char *path, const char *host, int port,
                    const ssh_pubkey *k, int *line);
/* The key type the file knows for the host first, or 0 -- so a client can
*  ask for that host key algorithm first. */
int  ssh_known_host_type(const char *path, const char *host, int port);
/* Appends a line for host and k. 0 or -errno. */
int  ssh_known_host_add(const char *path, const char *host, int port,
                        const ssh_pubkey *k);

/* ------------------------------------------------------------------ */
/* Connections                                                         */
/* ------------------------------------------------------------------ */

#define SSH_ROLE_CLIENT  0
#define SSH_ROLE_SERVER  1

typedef struct ssh_conn ssh_conn;

typedef struct ssh_config
{
	int  role;                       /* SSH_ROLE_*                          */

	/* Server: the host key the exchange is signed with. Must stay valid
	*  for the connection's life (rekeying signs again). */
	const ssh_privkey *host_key;

	/* Client: decides about the server's host key once its signature over
	*  the exchange has checked out. 0 accepts, anything else ends the
	*  connection with SSH_E_HOSTKEY. Required for a client: a connection
	*  that believes every key is not secure. May block (see above). */
	int  (*check_host_key)(void *arg, const ssh_pubkey *key);

	/* Client: a USERAUTH_BANNER's text, which OpenSSH says should be shown
	*  before the password prompt. 0 ignores banners. */
	void (*banner)(void *arg, const char *text);

	void *arg;                       /* handed to both                      */

	/* Comma-separated preference lists replacing the defaults, or 0. Each
	*  may only name algorithms this library has (docs/ssh.md); an unknown
	*  name makes ssh_open() fail with SSH_E_ARG. */
	const char *ciphers;             /* chacha20-poly1305@openssh.com, ...  */
	const char *host_key_algs;       /* ssh-ed25519, ...                    */
	const char *kex_algs;            /* curve25519-sha256, ...              */

	/* Rekey after this many bytes in either direction or seconds since the
	*  last exchange; 0 means the defaults, 1 GiB and one hour. */
	unsigned long rekey_bytes;
	unsigned long rekey_seconds;
} ssh_config;

/* Starts a connection over a connected, non-blocking socket: sends the
*  version line and the first KEXINIT. The connection owns the socket from
*  here on; ssh_close() closes both. 0 with *err set on failure. */
ssh_conn *ssh_open(int sock, const ssh_config *cfg, int *err);

/* Moves the initial key exchange along: 0 once it is complete (and, for a
*  client, the host key accepted), SSH_AGAIN, or an error. */
int  ssh_handshake(ssh_conn *c);

/* Moves bytes and handles whatever packets arrived, without waiting: what
*  a program's event loop calls when poll() said the socket is ready. Every
*  other call does this first, too. 0 or an error. */
int  ssh_step(ssh_conn *c);

/* poll() events for the socket: POLLOUT while packets wait to go out,
*  POLLIN while more input is wanted, 0 when only the program can move
*  things (a request waits for its answer, a channel buffer is full). */
int  ssh_wants(ssh_conn *c);

/* Ends the connection: a DISCONNECT if it can go out without waiting,
*  then the socket is closed, every secret wiped and the memory freed. */
void ssh_close(ssh_conn *c);

/* Says goodbye with a reason ("Too many authentication failures"), as far
*  as that goes out without waiting, and ends the connection: every call
*  answers SSH_E_CLOSED from here on. ssh_close() is still due. */
void ssh_disconnect(ssh_conn *c, const char *text);

/* The socket, for poll(). */
int  ssh_socket(ssh_conn *c);

/* The peer's version line, "SSH-2.0-OpenSSH_9.6p1 Ubuntu-3", once it came. */
const char *ssh_peer_version(ssh_conn *c);

/* What was agreed, for a person: "curve25519-sha256, ssh-ed25519,
*  chacha20-poly1305@openssh.com / chacha20-poly1305@openssh.com, strict". */
void ssh_describe(ssh_conn *c, char *buf, size_t len);

/* The text of the peer's DISCONNECT after SSH_E_DISCONNECT, or "". */
const char *ssh_peer_message(ssh_conn *c);

/* The session identifier, H of the first exchange (32 bytes). */
const unsigned char *ssh_session_id(ssh_conn *c, size_t *len);

/* ------------------------------------------------------------------ */
/* Client: user authentication (RFC 4252, 4256)                        */
/* ------------------------------------------------------------------ */

/* Each starts one attempt and is then called again, with the same
*  arguments, until it answers: 0 for success, SSH_E_DENIED for a refusal
*  (ssh_auth_methods() then says what the server would accept), SSH_AGAIN
*  meanwhile, or an error. The user authentication service is asked for
*  first, by whichever comes first. Public key authentication signs right
*  away rather than asking whether the key would do -- one round trip less,
*  and the server's answer is the same. */
int  ssh_auth_none(ssh_conn *c, const char *user);
int  ssh_auth_publickey(ssh_conn *c, const char *user, const ssh_privkey *k);
int  ssh_auth_password(ssh_conn *c, const char *user, const char *password);

/* A keyboard-interactive prompt: answer into answer (cap bytes, NUL
*  terminated); echo says whether what is typed may be shown. name and
*  instruction come with the first prompt of a round and may be empty.
*  Returns 0, or nonzero to give up (the attempt then fails). May block. */
typedef int (*ssh_prompt_fn)(void *arg, const char *name,
                             const char *instruction, const char *prompt,
                             int echo, char *answer, size_t cap);
int  ssh_auth_kbdint(ssh_conn *c, const char *user, ssh_prompt_fn fn, void *arg);

/* The methods "that can continue" from the last refusal, "publickey,password". */
const char *ssh_auth_methods(ssh_conn *c);

/* 1 once a user is authenticated (either role). */
int  ssh_authenticated(ssh_conn *c);

/* ------------------------------------------------------------------ */
/* Channels (RFC 4254)                                                 */
/* ------------------------------------------------------------------ */

/* At most this many channels per connection. */
#define SSH_MAX_CHANNELS 4

/* Opens a "session" channel (or another type, with type-specific data in
*  extra). Returns the channel number at once; ssh_channel_ready() says when
*  the peer has answered. */
int  ssh_channel_open(ssh_conn *c, const char *type,
                      const void *extra, size_t extra_len);

/* 0 once the channel is open, SSH_AGAIN while the peer has not answered,
*  SSH_E_REFUSED if it refused (ssh_peer_message() says why). */
int  ssh_channel_ready(ssh_conn *c, int ch);

/* A channel request (RFC 4254 6.x): type, then data already in wire form.
*  With want_reply, returns a ticket for ssh_channel_result(); without, 0.
*  The helpers below build the common ones. */
int  ssh_channel_request(ssh_conn *c, int ch, const char *type, int want_reply,
                         const void *data, size_t len);
/* For a ticket: 0 if the peer agreed, SSH_E_REFUSED if not, SSH_AGAIN. */
int  ssh_channel_result(ssh_conn *c, int ch, int ticket);

/* pty-req: the terminal type, its size, and the character this side's
*  Backspace sends (erase, sent as the pty's VERASE so the remote line
*  editor takes it), or -1 to leave the remote default. */
int  ssh_channel_pty(ssh_conn *c, int ch, const char *term, int cols, int rows,
                     int erase);
int  ssh_channel_exec(ssh_conn *c, int ch, const char *command);
int  ssh_channel_shell(ssh_conn *c, int ch);
int  ssh_channel_subsystem(ssh_conn *c, int ch, const char *name);
int  ssh_channel_env(ssh_conn *c, int ch, const char *name, const char *value);
int  ssh_channel_window_change(ssh_conn *c, int ch, int cols, int rows);
/* Server: the command's end, sent before EOF and close. */
int  ssh_channel_exit_status(ssh_conn *c, int ch, uint32_t status);

/* Bytes from the channel: stream 0 is the data, 1 the extended data
*  (stderr). Returns how many, 0 at the end of that stream (the peer sent
*  EOF or closed), SSH_AGAIN when nothing is there yet. */
int  ssh_read(ssh_conn *c, int ch, void *buf, size_t len, int stream);

/* Queues up to len bytes for the peer (stream 1: as stderr, server side).
*  Returns how many were taken -- as many as the peer's window and the
*  output buffer allow -- or SSH_AGAIN when none could be. */
int  ssh_write(ssh_conn *c, int ch, const void *buf, size_t len, int stream);

/* The end of what this side sends (EOF), and closing the channel. After
*  ssh_channel_close() the number is free again once the peer has closed
*  too; buffered input is gone. */
int  ssh_channel_eof(ssh_conn *c, int ch);
int  ssh_channel_close(ssh_conn *c, int ch);

/* What happened to a channel, as flags. */
#define SSH_CH_OPEN       0x01   /* open, nothing ended                   */
#define SSH_CH_PEER_EOF   0x02   /* the peer sent EOF                     */
#define SSH_CH_PEER_CLOSE 0x04   /* the peer closed it                    */
#define SSH_CH_EXITED     0x08   /* an exit-status or exit-signal came    */
#define SSH_CH_WRITABLE   0x10   /* ssh_write() would take something now  */
int  ssh_channel_state(ssh_conn *c, int ch);

/* The remote command's end: its status, or -1 if it was killed by a signal,
*  whose name ("TERM", "KILL" ...) then goes into sig. */
int  ssh_channel_exit(ssh_conn *c, int ch, char *sig, size_t siglen);

/* ------------------------------------------------------------------ */
/* Server: what the client asks for                                    */
/* ------------------------------------------------------------------ */

/* A message only the program can answer. While one is outstanding the
*  connection reads nothing further, so the answer must come -- it is the
*  next call, or soon after. data points into the connection's buffer and
*  is valid until the answer. */
#define SSH_REQ_AUTH          1   /* USERAUTH_REQUEST: user, service, name = method    */
#define SSH_REQ_CHANNEL_OPEN  2   /* CHANNEL_OPEN: name = channel type                */
#define SSH_REQ_CHANNEL       3   /* CHANNEL_REQUEST: channel, name = request type    */
#define SSH_REQ_GLOBAL        4   /* GLOBAL_REQUEST: name                             */

typedef struct ssh_request
{
	int                  kind;
	int                  channel;      /* SSH_REQ_CHANNEL                    */
	int                  want_reply;
	char                 name[64];
	char                 user[64];     /* SSH_REQ_AUTH                       */
	char                 service[32];  /* SSH_REQ_AUTH                       */
	const unsigned char *data;         /* the rest of the message            */
	size_t               len;
} ssh_request;

/* 1 with *r filled when a request waits, SSH_AGAIN when none does, or an
*  error. The same request is handed out again until it is answered. */
int  ssh_request_next(ssh_conn *c, ssh_request *r);

/* Answers a CHANNEL_OPEN, CHANNEL or GLOBAL request: ok or not. For a
*  CHANNEL_OPEN that is accepted, returns the new channel's number. */
int  ssh_request_reply(ssh_conn *c, int ok);

/* Answers an AUTH request. SSH_AUTH_OK logs the user in; SSH_AUTH_FAIL
*  refuses with methods ("publickey,password") as what may continue;
*  SSH_AUTH_PK_OK tells a publickey query without a signature that this
*  key would be accepted. */
#define SSH_AUTH_OK    0
#define SSH_AUTH_FAIL  1
#define SSH_AUTH_PK_OK 2
int  ssh_auth_reply(ssh_conn *c, int result, const char *methods);

/* For an AUTH request with method "publickey": the key into *key, and
*  whether a signature came (*has_sig). With one, the signature is checked
*  against the session: 0 if it is valid, SSH_E_SIGNATURE if not. Without,
*  0: the client asks whether the key would do. */
int  ssh_request_publickey(ssh_conn *c, const ssh_request *r,
                           ssh_pubkey *key, int *has_sig);

/* For an AUTH request with method "password": the password (NUL
*  terminated, truncated to cap), 0 or SSH_E_PROTOCOL. A password change
*  request is reported as SSH_E_REFUSED. */
int  ssh_request_password(ssh_conn *c, const ssh_request *r,
                          char *out, size_t cap);

#endif
