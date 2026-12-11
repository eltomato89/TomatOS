/* TomatOS - SSH library, the parts its files share
*  Desc: The connection's layout, the wire format helpers and the packet
*        ciphers' interface. Not for programs: they have tomatos/ssh.h.
*
*  The library is six files, one per layer, in the order the protocol
*  stacks them:
*
*    wire.c       reading and writing SSH's data types (RFC 4251 section 5),
*                 base64, the error sentences
*    cipher.c     the two packet ciphers, chacha20-poly1305@openssh.com and
*                 AES-GCM, and key derivation
*    key.c        keys, signatures, fingerprints and the files they live in
*    transport.c  the connection: version exchange, binary packets, key
*                 exchange and rekeying, the dispatcher
*    auth.c       user authentication, the client's calls and the server's
*                 answers
*    channel.c    channels, their windows and their requests
*/
#ifndef SSH_INT_H
#define SSH_INT_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "bearssl.h"
#include <tomatos/ssh.h>

/* ------------------------------------------------------------------ */
/* Limits                                                              */
/* ------------------------------------------------------------------ */

/* RFC 4253 section 6.1: an implementation must take packets of 35000 bytes
*  in all (length field, padding and MAC included) and may refuse anything
*  bigger. The receive buffer holds one such packet; the largest we send is
*  a channel data packet of SSH_CHAN_PACKET bytes of data plus headers. */
#define SSH_PACKET_MAX     35000
#define SSH_IBUF_SIZE      (SSH_PACKET_MAX + 64)
#define SSH_OBUF_SIZE      (64 * 1024)

/* What the output buffer must keep free for the replies the dispatcher
*  makes on its own (window adjustments, request answers, the key exchange):
*  input is only dispatched while this much is free, so a reply always fits.
*  The largest such packet is the server's key exchange reply, under 400
*  bytes; KEXINIT is under 1 KiB. */
#define SSH_OBUF_RESERVE   (8 * 1024)

/* Control messages produced while a key exchange is running are held back
*  in plain text until the new keys are in force (RFC 4253 section 7.1: no
*  other messages between KEXINIT and NEWKEYS). A peer that makes us answer
*  more than this during one exchange is disconnected. */
#define SSH_HELD_SIZE      4096
/* ... and what they will take in the output buffer once sealed: each one
*  grows by its header, padding and tag, up to 40 bytes, which for the
*  smallest of them (a 5-byte CHANNEL_SUCCESS) is four times its size. They
*  are sealed right after our NEWKEYS, inside the dispatch of a packet that
*  started with SSH_OBUF_RESERVE free and has used well under 1 KiB of it
*  (the server's ECDH reply, NEWKEYS, EXT_INFO), so half the reserve is
*  always there for them. Counted when a message is held, so that a peer
*  who makes us hold more is disconnected then, not silently short of a
*  reply later. */
#define SSH_HELD_WIRE_MAX  (SSH_OBUF_RESERVE / 2)

/* Our KEXINIT, kept for the exchange hash until the peer's arrives. */
#define SSH_KEXINIT_MAX    1024

/* A version line, RFC 4253 section 4.2: 255 bytes with CR LF. Lines before
*  it (a server may send some) are skipped, at most this many. */
#define SSH_VERSION_MAX    255
#define SSH_PRELINES_MAX   64

/* Channels. A channel's receive buffers are its window: the peer may have
*  at most SSH_CHAN_WINDOW bytes in flight, across both streams, and each
*  stream's ring holds that much, so whatever arrives fits. A packet's data
*  is at most SSH_CHAN_PACKET bytes either way. */
#define SSH_CHAN_WINDOW    (32 * 1024)
#define SSH_CHAN_PACKET    (16 * 1024)

/* Outstanding requests with want_reply per channel: their tickets are
*  numbered, and the answers come in order (RFC 4254 section 5.4). */
#define SSH_CHAN_TICKETS   32

/* Defaults for rekeying (OpenSSH's own are similar: RekeyLimit "default
*  none", which is 2^(blocksize*2) bytes, capped by time if asked). */
#define SSH_REKEY_BYTES    (1UL << 30)
#define SSH_REKEY_SECONDS  3600UL

/* ------------------------------------------------------------------ */
/* Message numbers (RFC 4250 section 4.1)                              */
/* ------------------------------------------------------------------ */

enum
{
	SSH_MSG_DISCONNECT = 1, SSH_MSG_IGNORE = 2, SSH_MSG_UNIMPLEMENTED = 3,
	SSH_MSG_DEBUG = 4, SSH_MSG_SERVICE_REQUEST = 5, SSH_MSG_SERVICE_ACCEPT = 6,
	SSH_MSG_EXT_INFO = 7,
	SSH_MSG_KEXINIT = 20, SSH_MSG_NEWKEYS = 21,
	SSH_MSG_KEX_ECDH_INIT = 30, SSH_MSG_KEX_ECDH_REPLY = 31,
	SSH_MSG_USERAUTH_REQUEST = 50, SSH_MSG_USERAUTH_FAILURE = 51,
	SSH_MSG_USERAUTH_SUCCESS = 52, SSH_MSG_USERAUTH_BANNER = 53,
	SSH_MSG_USERAUTH_60 = 60,          /* PK_OK, PASSWD_CHANGEREQ, INFO_REQUEST */
	SSH_MSG_USERAUTH_INFO_RESPONSE = 61,
	SSH_MSG_GLOBAL_REQUEST = 80, SSH_MSG_REQUEST_SUCCESS = 81,
	SSH_MSG_REQUEST_FAILURE = 82,
	SSH_MSG_CHANNEL_OPEN = 90, SSH_MSG_CHANNEL_OPEN_CONFIRMATION = 91,
	SSH_MSG_CHANNEL_OPEN_FAILURE = 92, SSH_MSG_CHANNEL_WINDOW_ADJUST = 93,
	SSH_MSG_CHANNEL_DATA = 94, SSH_MSG_CHANNEL_EXTENDED_DATA = 95,
	SSH_MSG_CHANNEL_EOF = 96, SSH_MSG_CHANNEL_CLOSE = 97,
	SSH_MSG_CHANNEL_REQUEST = 98, SSH_MSG_CHANNEL_SUCCESS = 99,
	SSH_MSG_CHANNEL_FAILURE = 100
};

/* DISCONNECT reason codes (RFC 4250 section 4.2.2). */
#define SSH_DISC_PROTOCOL_ERROR        2
#define SSH_DISC_KEY_EXCHANGE_FAILED   3
#define SSH_DISC_MAC_ERROR             5
#define SSH_DISC_SERVICE_NOT_AVAILABLE 7
#define SSH_DISC_HOST_KEY_NOT_VERIFIABLE 9
#define SSH_DISC_BY_APPLICATION        11
#define SSH_DISC_NO_MORE_AUTH_METHODS  14

/* ------------------------------------------------------------------ */
/* Reading and writing the wire format (wire.c)                        */
/* ------------------------------------------------------------------ */

/* A message being read. Every getter checks the length and sets err
*  instead of reading past the end; a parser reads everything and tests
*  err once, the way BearSSL's decoders do. */
typedef struct
{
	const unsigned char *p;
	size_t               len;
	int                  err;
} ssh_rbuf;

/* A message being written, into a buffer of cap bytes. Running out of
*  room sets err, and nothing more is written. */
typedef struct
{
	unsigned char *p;
	size_t         len;
	size_t         cap;
	int            err;
} ssh_wbuf;

void     rb_init(ssh_rbuf *r, const void *p, size_t len);
uint8_t  rb_u8(ssh_rbuf *r);
uint32_t rb_u32(ssh_rbuf *r);
int      rb_bool(ssh_rbuf *r);
/* A string: a pointer into the message and its length. */
const unsigned char *rb_string(ssh_rbuf *r, size_t *len);
/* A string copied as text: at most cap - 1 bytes and a NUL; a string with
*  a NUL in it, or longer than that, is an error. */
void     rb_cstring(ssh_rbuf *r, char *out, size_t cap);
/* An mpint, positive, as big-endian bytes without leading zeros. */
const unsigned char *rb_mpint(ssh_rbuf *r, size_t *len);

void     wb_init(ssh_wbuf *w, void *p, size_t cap);
void     wb_u8(ssh_wbuf *w, uint8_t v);
void     wb_u32(ssh_wbuf *w, uint32_t v);
void     wb_bytes(ssh_wbuf *w, const void *p, size_t len);
void     wb_string(ssh_wbuf *w, const void *p, size_t len);
void     wb_cstring(ssh_wbuf *w, const char *s);
/* Unsigned big-endian bytes as an mpint: leading zeros dropped, a zero byte
*  put in front when the top bit is set. */
void     wb_mpint(ssh_wbuf *w, const unsigned char *p, size_t len);

void     put_u32(unsigned char *p, uint32_t v);
uint32_t get_u32(const unsigned char *p);

/* Hashing a string or an mpint the way the wire would carry it. */
void     hash_string(br_sha256_context *h, const void *p, size_t len);
void     hash_mpint(br_sha256_context *h, const unsigned char *p, size_t len);

/* Base64 (RFC 4648), the standard alphabet. encode writes padding when pad
*  is set (OpenSSH's fingerprints have none) and a NUL; returns the length
*  or -1 when out is too small. decode ignores blanks and line ends, stops
*  at the first '=' and returns the length or -1. */
int      b64_encode(const unsigned char *in, size_t len, char *out, size_t cap,
                    int pad);
int      b64_decode(const char *in, size_t len, unsigned char *out, size_t cap);

/* A name in a comma-separated list. */
int      namelist_has(const char *list, size_t list_len, const char *name);

/* Comparing secrets: 0 when equal, in time that does not depend on where
*  they differ. */
int      ct_differ(const void *a, const void *b, size_t len);

/* ssh_wipe() is in tomatos/ssh.h: programs wipe their secrets with it. */

/* ------------------------------------------------------------------ */
/* Packet ciphers (cipher.c)                                           */
/* ------------------------------------------------------------------ */

#define SSH_CIPHER_NONE     0
#define SSH_CIPHER_CHACHA   1
#define SSH_CIPHER_AES128   2
#define SSH_CIPHER_AES256   3

typedef struct
{
	int                alg;
	unsigned char      key[64];       /* chacha: K_2 then K_1; AES: the key */
	unsigned char      iv[12];        /* AES-GCM: fixed field, counter      */
	br_aes_ct_ctr_keys aes;
	br_gcm_context     gcm;
} ssh_cipher;

/* The algorithm by name and back. -1 for a name not supported. */
int          cipher_by_name(const char *name, size_t len);
const char  *cipher_name(int alg);
/* Key and IV lengths the exchange has to derive. */
size_t       cipher_key_len(int alg);
size_t       cipher_iv_len(int alg);
/* Padding alignment, and the tag after each packet. */
size_t       cipher_block(int alg);
size_t       cipher_tag(int alg);

/* Starts a cipher with keys from the exchange. */
void         cipher_init(ssh_cipher *c, int alg, const unsigned char *key,
                         const unsigned char *iv);
void         cipher_wipe(ssh_cipher *c);

/* pkt points at a whole packet, length field first, len bytes of it after
*  the length field, room for the tag behind. Encrypts it and writes the
*  tag. */
void         cipher_seal(ssh_cipher *c, uint32_t seq, unsigned char *pkt,
                         size_t len);
/* The packet length from the first four bytes, without changing them. */
uint32_t     cipher_length(ssh_cipher *c, uint32_t seq, const unsigned char *pkt);
/* Checks the tag and decrypts in place (the length field too). 0, or -1 if
*  the packet is not authentic. */
int          cipher_open(ssh_cipher *c, uint32_t seq, unsigned char *pkt,
                         size_t len);

/* ------------------------------------------------------------------ */
/* Keys (key.c)                                                        */
/* ------------------------------------------------------------------ */

/* Host key algorithm names and what they verify with. */
#define SSH_HKALG_ED25519      1
#define SSH_HKALG_ECDSA_P256   2
#define SSH_HKALG_RSA_SHA512   3
#define SSH_HKALG_RSA_SHA256   4

int          hkalg_by_name(const char *name, size_t len);
const char  *hkalg_name(int alg);
int          hkalg_key_type(int alg);

/* Like ssh_pubkey_verify(), with the algorithm the signature must use. */
int          key_verify_alg(const ssh_pubkey *k, int hkalg,
                            const unsigned char *sig, size_t siglen,
                            const void *data, size_t len);

/* ------------------------------------------------------------------ */
/* The connection                                                      */
/* ------------------------------------------------------------------ */

/* One direction of the transport. */
typedef struct
{
	ssh_cipher    cipher;
	uint32_t      seq;              /* the packet sequence number          */
	unsigned long bytes;            /* since the last key exchange         */
} ssh_dir;

/* Keys an exchange has made for one direction, waiting for NEWKEYS. */
typedef struct
{
	int           alg;
	unsigned char key[64];
	unsigned char iv[12];
} ssh_newkey;

/* A ring of received channel data. */
typedef struct
{
	unsigned char *buf;
	size_t         head;            /* where the next byte is read         */
	size_t         len;             /* bytes in it                         */
} ssh_ring;

typedef struct
{
	int       state;                /* CH_* below                          */
	uint32_t  remote_id;
	uint32_t  remote_window;        /* what we may still send              */
	uint32_t  remote_packet;        /* the peer's largest data packet      */
	uint32_t  local_window;         /* what the peer may still send        */
	int       sent_eof, sent_close;
	int       got_eof, got_close;
	int       app_closed;           /* ssh_channel_close() was called      */
	int       exited;               /* an exit-status or exit-signal came  */
	int       exit_status;          /* -1 for a signal                     */
	char      exit_signal[16];
	/* Requests with want_reply: tickets handed out, answers received, and
	*  the answers of the last SSH_CHAN_TICKETS (bit set = refused). */
	uint32_t  tickets_sent;
	uint32_t  tickets_done;
	uint32_t  refused;
	ssh_ring  in[2];                /* data, extended data                 */
	unsigned char *mem;             /* both rings, one malloc()            */
} ssh_channel;

#define CH_FREE     0
#define CH_OPENING  1              /* we asked, the peer has not answered  */
#define CH_OPEN     2
#define CH_FAILED   3              /* the peer refused our open            */

/* Where the connection is in its life. */
#define ST_VERSION   0             /* waiting for the peer's version line  */
#define ST_RUNNING   1
#define ST_DEAD      2             /* failed or closed; error says which   */

/* Key exchange states, from KEXINIT to NEWKEYS. */
#define KEX_IDLE        0
#define KEX_SENT_INIT   1          /* our KEXINIT out, the peer's awaited  */
#define KEX_WAIT_ECDH   2          /* both KEXINITs; ECDH message awaited  */
#define KEX_WAIT_NEWKEYS 3         /* our NEWKEYS out, the peer's awaited  */

/* Client authentication. */
#define AUTH_SVC_NONE      0
#define AUTH_SVC_ASKED     1
#define AUTH_SVC_ACCEPTED  2

#define AUTH_IDLE     0
#define AUTH_WAITING  1            /* a request is out                     */
#define AUTH_SUCCESS  2
#define AUTH_FAILURE  3

#define AUTH_M_NONE     0
#define AUTH_M_PUBKEY   1
#define AUTH_M_PASSWORD 2
#define AUTH_M_KBDINT   3

struct ssh_conn
{
	int           sock;
	int           role;
	int           state;
	int           error;           /* sticky once set                     */
	int           eof;             /* the TCP stream ended                 */
	int           use_rw;          /* not a socket: read() and write()     */
	ssh_config    cfg;

	/* Algorithm preferences, as offered in KEXINIT. */
	char          kex_list[160];
	char          hk_list[160];
	char          cipher_list[160];

	char          v_mine[64];
	char          v_peer[SSH_VERSION_MAX + 1];
	int           prelines;
	char          peer_msg[256];  /* DISCONNECT text, refusal reasons     */

	/* The transport. */
	ssh_dir       in, out;
	ssh_newkey    next_in, next_out;
	int           initial_done;    /* the first exchange is complete       */
	unsigned long kex_count;       /* exchanges completed                  */
	int           strict;          /* kex-strict-*-v00@openssh.com         */
	int           peer_ext_info;   /* the client sent ext-info-c           */
	time_t        kex_time;
	unsigned long rekey_bytes;
	unsigned long rekey_seconds;

	/* The key exchange in progress. */
	int           kex;             /* KEX_*                               */
	int           out_blocked;     /* our KEXINIT is out, our NEWKEYS not  */
	int           peer_kexinit;    /* the peer's KEXINIT came              */
	int           ignore_guess;    /* a wrong first_kex_packet_follows     */
	int           alg_kex, alg_hk, alg_c2s, alg_s2c;
	int           alg_kex_libssh;  /* the @libssh.org name was chosen      */
	unsigned char x_secret[32];    /* our X25519 secret                    */
	unsigned char x_public[32];
	br_sha256_context xhash;       /* H, fed as the parts become known     */
	unsigned char session_id[32];
	ssh_pubkey    host_key;        /* the server's, once checked           */
	unsigned char kexinit[SSH_KEXINIT_MAX];
	size_t        kexinit_len;

	/* The receive buffer: ilen bytes, of which the first ipkt are a packet
	*  already decrypted and handed out (a server request waiting for its
	*  answer). */
	unsigned char ibuf[SSH_IBUF_SIZE];
	size_t        ilen;
	size_t        ipkt;
	uint32_t      ipkt_seq;
	size_t        ipkt_payload;    /* where its payload starts             */
	size_t        ipkt_plen;       /* and its length                       */

	/* The send buffer: packets ready, ostart bytes of them already sent. */
	unsigned char obuf[SSH_OBUF_SIZE];
	size_t        olen;
	size_t        ostart;

	/* Messages held back during a key exchange: each a 4 byte length and
	*  the payload. */
	unsigned char held[SSH_HELD_SIZE];
	size_t        held_len;
	size_t        held_wire;       /* their size once sealed, at most      */

	/* Client authentication. */
	int           svc;
	int           auth;
	int           auth_method;
	int           authed;
	char          auth_methods[128];
	ssh_prompt_fn kbd_fn;          /* keyboard-interactive, while running  */
	void         *kbd_arg;

	/* A server request waiting for the program's answer. */
	int           req_pending;
	ssh_request   req;
	uint32_t      req_sender;      /* CHANNEL_OPEN: the peer's number,     */
	uint32_t      req_window;      /* window and packet size               */
	uint32_t      req_packet;

	ssh_channel   ch[SSH_MAX_CHANNELS];
};

/* transport.c */
int  conn_fail(ssh_conn *c, int err);
int  conn_pump(ssh_conn *c);
/* A payload is built in the output buffer: pkt_begin() hands out a writer
*  for it, pkt_end() makes the packet (or holds it back during an exchange).
*  pkt_room() is how much payload would fit right now. */
void pkt_begin(ssh_conn *c, ssh_wbuf *w);
int  pkt_end(ssh_conn *c, ssh_wbuf *w);
size_t pkt_room(ssh_conn *c);
/* 1 while a key exchange keeps new data off the wire. */
int  conn_kex_busy(ssh_conn *c);
int  conn_send_disconnect(ssh_conn *c, uint32_t reason, const char *text);
/* The request handed to the program has been answered: its packet goes. */
void conn_request_done(ssh_conn *c);

/* auth.c */
int  auth_dispatch(ssh_conn *c, int type, ssh_rbuf *r);
int  auth_server_dispatch(ssh_conn *c, int type, ssh_rbuf *r);

/* channel.c */
int  chan_dispatch(ssh_conn *c, int type, ssh_rbuf *r);
void chan_free_all(ssh_conn *c);
/* Sends the WINDOW_ADJUST of every channel that is due one and has room
*  for it now (conn_pump() calls it every round). */
void chan_adjust_all(ssh_conn *c);
int  chan_accept(ssh_conn *c, uint32_t remote_id, uint32_t window,
                 uint32_t packet);

#endif
