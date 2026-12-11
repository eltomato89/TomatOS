/* TomatOS - SSH library: the transport
*  Desc: The connection itself: version lines, binary packets, the key
*        exchange and rekeying, and the dispatcher that hands every other
*        message to the layer it belongs to (RFC 4253, RFC 8731, RFC 8308
*        and OpenSSH's PROTOCOL).
*
*  ------------------------------------------------------------------------
*  How bytes move
*  ------------------------------------------------------------------------
*  Two buffers and no waiting. Packets to send are built straight into the
*  output buffer, encrypted there, and sent from there as the socket takes
*  them (its send buffer is 4 KiB on TomatOS, so a packet usually takes
*  several turns). Received bytes go into the input buffer; once a whole
*  packet is there it is checked and decrypted in place and dispatched, and
*  the bytes after it move up. conn_pump() does both until neither moves.
*
*  Input is dispatched only while the output buffer has SSH_OBUF_RESERVE
*  bytes free. That is the whole flow control between the two: the
*  dispatcher's own replies always fit, and a peer that sends without ever
*  reading what we answer stops being read from rather than making us
*  buffer without end.
*
*  ------------------------------------------------------------------------
*  The key exchange
*  ------------------------------------------------------------------------
*  curve25519-sha256 (RFC 8731; "curve25519-sha256@libssh.org" is the same
*  method under the name it had first). Each side sends KEXINIT with its
*  lists of algorithms, and the first name of the client's list that the
*  server's list also has wins, per category. The client sends an X25519
*  public key (BearSSL's constant-time br_ec_c25519_m31), the server answers
*  with its own, its host key and its signature over H, the exchange hash:
*
*    H = SHA-256(V_C, V_S, I_C, I_S, K_S, Q_C, Q_S, K)
*
*  -- the two version lines, the two KEXINIT payloads, the host key, the two
*  X25519 public keys as strings, and the shared secret K as an mpint. The
*  client checks the signature with K_S, asks the program whether K_S is the
*  key it expects (ssh_config.check_host_key; known_hosts in ssh), and only
*  then sends NEWKEYS. Every key for the ciphers is derived from K and H
*  (RFC 4253 section 7.2), and the H of the first exchange is the session
*  identifier, which user authentication signs.
*
*  Strict key exchange (OpenSSH's kex-strict-*-v00@openssh.com, 2023, the
*  answer to the "Terrapin" attack): when both sides offer it, the first
*  exchange tolerates nothing that is not part of it -- not even IGNORE or
*  DEBUG, which an attacker in the middle could inject to shift sequence
*  numbers -- KEXINIT must be the very first packet, and after every
*  NEWKEYS, sent or received, that direction's sequence number starts at 0
*  again. OpenSSH since 9.6 offers it; older servers get the old behaviour.
*
*  ext-info-c (RFC 8308) tells the server that this client understands
*  EXT_INFO. The server answers with server-sig-algs, which matters to a
*  client signing with RSA; TomatOS signs with Ed25519 only and reads it only
*  to know it is well-formed. As a server this side sends server-sig-algs to
*  a client that asks.
*
*  Rekeying: after SSH_REKEY_BYTES in either direction or SSH_REKEY_SECONDS,
*  either side may start a new exchange with KEXINIT. From then until its
*  NEWKEYS, a side may send nothing but transport messages, so whatever the
*  connection layer produces meanwhile (a window adjustment, an answer to a
*  request) is held back in clear in a small buffer and sent under the new
*  keys; ssh_write() answers SSH_AGAIN.
*/
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "ssh_int.h"

#define SSH_IDENT  "SSH-2.0-TomatOS_0.10"

/* Algorithm lists, in order of preference. */
static const char kex_default[]    = "curve25519-sha256,curve25519-sha256@libssh.org";
static const char hk_client[]      = "ssh-ed25519,ecdsa-sha2-nistp256,rsa-sha2-512,rsa-sha2-256";
static const char hk_server[]      = "ssh-ed25519";
static const char cipher_default[] = "chacha20-poly1305@openssh.com,"
                                     "aes128-gcm@openssh.com,aes256-gcm@openssh.com";

#define KEX_CURVE25519  1

/* ------------------------------------------------------------------ */
/* The socket                                                          */
/* ------------------------------------------------------------------ */

/* send() and recv(), answering bytes or -errno. A connection may also be
*  made over something that is not a socket -- a pipe, in a test -- and is
*  then served by write() and read(); the first ENOTSOCK switches. */
static int net_send(ssh_conn *c, const void *buf, size_t len)
{
	ssize_t n;

	if(!c->use_rw)
	{
		n = send(c->sock, buf, len, MSG_NOSIGNAL);
		if(n >= 0) return (int)n;
		if(errno != ENOTSOCK) return -errno;
		c->use_rw = 1;
	}
	n = write(c->sock, buf, len);
	return n < 0 ? -errno : (int)n;
}

static int net_recv(ssh_conn *c, void *buf, size_t len)
{
	ssize_t n;

	if(!c->use_rw)
	{
		n = recv(c->sock, buf, len, 0);
		if(n >= 0) return (int)n;
		if(errno != ENOTSOCK) return -errno;
		c->use_rw = 1;
	}
	n = read(c->sock, buf, len);
	return n < 0 ? -errno : (int)n;
}

int conn_fail(ssh_conn *c, int err)
{
	if(c->error == 0) c->error = err;
	c->state = ST_DEAD;
	return c->error;
}

/* Sends what is queued, as far as the socket takes it. */
static int flush_out(ssh_conn *c, int *moved)
{
	while(c->olen > c->ostart)
	{
		int n = net_send(c, c->obuf + c->ostart, c->olen - c->ostart);

		if(n == -EAGAIN || n == -EWOULDBLOCK || n == 0) break;
		if(n < 0) return n;
		c->ostart += (size_t)n;
		if(moved) *moved = 1;
	}
	if(c->ostart == c->olen) c->olen = c->ostart = 0;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Sending packets                                                     */
/* ------------------------------------------------------------------ */

/* Room for the packet header in front of the payload (length, padding
*  length) and for the padding and tag behind it. */
#define PKT_HEAD  5
#define PKT_TAIL  (16 + 3 + 16)

static void compact_out(ssh_conn *c)
{
	if(c->ostart == 0) return;
	memmove(c->obuf, c->obuf + c->ostart, c->olen - c->ostart);
	c->olen  -= c->ostart;
	c->ostart = 0;
}

size_t pkt_room(ssh_conn *c)
{
	size_t free = SSH_OBUF_SIZE - (c->olen - c->ostart);

	return free > PKT_HEAD + PKT_TAIL ? free - PKT_HEAD - PKT_TAIL : 0;
}

void pkt_begin(ssh_conn *c, ssh_wbuf *w)
{
	compact_out(c);
	wb_init(w, c->obuf + c->olen + PKT_HEAD, pkt_room(c));
}

/* What may be sent between our KEXINIT and our NEWKEYS (RFC 4253 7.1):
*  the generic transport messages except SERVICE_REQUEST and _ACCEPT (and
*  EXT_INFO, which belongs after NEWKEYS), and the key exchange's own. */
static int kex_allowed(int type)
{
	return (type >= 1 && type <= 4) || (type >= 20 && type <= 49);
}

/* Pads, encrypts and queues the payload sitting at obuf + olen + PKT_HEAD. */
static void seal(ssh_conn *c, size_t plen)
{
	unsigned char *pkt = c->obuf + c->olen;
	int    alg = c->out.cipher.alg;
	size_t blk = cipher_block(alg);
	size_t base = (alg == SSH_CIPHER_NONE ? 4 : 0) + 1 + plen;
	size_t pad = blk - base % blk;
	size_t len;

	if(pad < 4) pad += blk;
	len = 1 + plen + pad;

	put_u32(pkt, (uint32_t)len);
	pkt[4] = (unsigned char)pad;
	/* The padding is zeros. RFC 4253 asks for random bytes, which mattered
	*  for CBC; under an AEAD cipher the padding is encrypted and
	*  authenticated like everything else and its value is never seen, and
	*  in the first exchange there is nothing secret to pad. */
	memset(pkt + PKT_HEAD + plen, 0, pad);
	cipher_seal(&c->out.cipher, c->out.seq, pkt, len);

	len += 4 + cipher_tag(alg);
	c->olen += len;
	c->out.seq++;
	c->out.bytes += len;
}

int pkt_end(ssh_conn *c, ssh_wbuf *w)
{
	unsigned char *payload = c->obuf + c->olen + PKT_HEAD;

	if(c->error) return c->error;
	if(w->err || w->len == 0) return SSH_E_ARG;

	if(c->out_blocked && !kex_allowed(payload[0]))
	{
		if(c->held_len + 4 + w->len > SSH_HELD_SIZE ||
		   c->held_wire + w->len + PKT_HEAD + PKT_TAIL > SSH_HELD_WIRE_MAX)
			return conn_fail(c, SSH_E_TOOBIG);
		put_u32(c->held + c->held_len, (uint32_t)w->len);
		memcpy(c->held + c->held_len + 4, payload, w->len);
		c->held_len  += 4 + w->len;
		c->held_wire += w->len + PKT_HEAD + PKT_TAIL;
		return 0;
	}
	seal(c, w->len);
	return 0;
}

/* After our NEWKEYS: what was held back goes out, under the new keys.
*  SSH_HELD_WIRE_MAX says why it always fits; should it ever not, the
*  connection fails here -- a held message is a reply the peer waits for
*  (a channel request's answer, a window adjustment), and dropping one
*  silently would leave the peer waiting for ever on a connection that
*  looks alive. */
static int flush_held(ssh_conn *c)
{
	size_t at = 0;
	int rc = 0;

	while(at < c->held_len && rc == 0)
	{
		uint32_t n = get_u32(c->held + at);
		ssh_wbuf w;

		pkt_begin(c, &w);
		wb_bytes(&w, c->held + at + 4, n);
		if(w.err) rc = conn_fail(c, SSH_E_TOOBIG);
		else seal(c, w.len);
		at += 4 + n;
	}
	ssh_wipe(c->held, c->held_len);
	c->held_len  = 0;
	c->held_wire = 0;
	return rc;
}

int conn_kex_busy(ssh_conn *c)
{
	return c->out_blocked;
}

int conn_send_disconnect(ssh_conn *c, uint32_t reason, const char *text)
{
	ssh_wbuf w;

	if(c->state != ST_RUNNING || c->error) return 0;
	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_DISCONNECT);
	wb_u32(&w, reason);
	wb_cstring(&w, text);
	wb_cstring(&w, "");
	if(w.err) return 0;
	seal(c, w.len);
	return flush_out(c, 0);
}

/* Fails the connection, telling the peer why first if that can be done
*  without waiting. */
static int fail_with(ssh_conn *c, int err, uint32_t reason, const char *text)
{
	if(c->error == 0) conn_send_disconnect(c, reason, text);
	return conn_fail(c, err);
}

/* ------------------------------------------------------------------ */
/* The key exchange                                                    */
/* ------------------------------------------------------------------ */

static int send_kexinit(ssh_conn *c)
{
	unsigned char cookie[16];
	char kex[sizeof(c->kex_list) + 64];
	ssh_wbuf w;

	if(getentropy(cookie, sizeof(cookie)) != 0) return conn_fail(c, SSH_E_ENTROPY);

	/* The pseudo-algorithms go only into the first KEXINIT: ext-info-c and
	*  the strict marker mean something there and nowhere else. */
	snprintf(kex, sizeof(kex), "%s%s", c->kex_list,
	         c->initial_done ? "" :
	         c->role == SSH_ROLE_CLIENT ? ",ext-info-c,kex-strict-c-v00@openssh.com"
	                                    : ",kex-strict-s-v00@openssh.com");

	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_KEXINIT);
	wb_bytes(&w, cookie, 16);
	wb_cstring(&w, kex);
	wb_cstring(&w, c->hk_list);
	wb_cstring(&w, c->cipher_list);
	wb_cstring(&w, c->cipher_list);
	/* MACs: every cipher offered is an AEAD and needs none, and OpenSSH
	*  skips the MAC negotiation once it has chosen one. A name is sent all
	*  the same, for peers that insist on a non-empty list; it can never be
	*  used, since no cipher is offered that would. */
	wb_cstring(&w, "hmac-sha2-256");
	wb_cstring(&w, "hmac-sha2-256");
	wb_cstring(&w, "none");
	wb_cstring(&w, "none");
	wb_cstring(&w, "");
	wb_cstring(&w, "");
	wb_u8(&w, 0);                            /* first_kex_packet_follows */
	wb_u32(&w, 0);
	if(w.err || w.len > sizeof(c->kexinit)) return conn_fail(c, SSH_E_STATE);

	memcpy(c->kexinit, w.p, w.len);
	c->kexinit_len = w.len;
	c->kex = KEX_SENT_INIT;
	c->out_blocked = 1;
	return pkt_end(c, &w);
}

static int kex_known(const char *name, size_t len);

/* The first name in the client's list that is in the server's too, and
*  that is an algorithm (known, if given, says which are).
*
*  The key exchange list carries names that are not algorithms but flags:
*  ext-info-c, ext-info-s and the kex-strict-*-v00@openssh.com markers, in
*  both directions. Both sides put their own markers into their own list,
*  so a peer that also puts ours into its list -- by mistake or on purpose
*  -- would have "agreed" on a flag, and the exchange would have gone on
*  as curve25519 regardless, with an algorithm the peer never named. Only
*  real methods are chosen; a peer that names none is told there is
*  nothing in common, as RFC 4253 7.1 says. */
static int choose(const unsigned char *clist, size_t clen,
                  const unsigned char *slist, size_t slen,
                  int (*known)(const char *, size_t),
                  const char **name, size_t *nlen)
{
	size_t i = 0;

	while(i < clen)
	{
		size_t j = i;
		char one[64];

		while(j < clen && clist[j] != ',') j++;
		if(j - i < sizeof(one))
		{
			memcpy(one, clist + i, j - i);
			one[j - i] = 0;
			if((known == 0 || known(one, j - i) >= 0) &&
			   namelist_has((const char *)slist, slen, one))
			{
				*name = (const char *)clist + i;
				*nlen = j - i;
				return 0;
			}
		}
		i = j + 1;
	}
	return -1;
}

static int first_name_is(const unsigned char *list, size_t len,
                         const char *name, size_t nlen)
{
	size_t j = 0;

	while(j < len && list[j] != ',') j++;
	return j == nlen && memcmp(list, name, nlen) == 0;
}

static int on_kexinit(ssh_conn *c, const unsigned char *payload, size_t plen,
                      uint32_t seq)
{
	ssh_rbuf r;
	const unsigned char *l[10];
	size_t n[10];
	const unsigned char *mine[10], *theirs;
	size_t mlen[10];
	const unsigned char *cl, *sl;
	size_t cll, sll, nlen;
	const char *name;
	int i, follows, rc, client = c->role == SSH_ROLE_CLIENT;
	ssh_rbuf m;

	if(c->peer_kexinit) return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
	                                     "second KEXINIT");

	rb_init(&r, payload + 1, plen - 1);
	if(r.len < 16) r.err = 1; else { r.p += 16; r.len -= 16; }
	for(i = 0; i < 10; i++) l[i] = rb_string(&r, &n[i]);
	follows = rb_bool(&r);
	rb_u32(&r);
	if(r.err) return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
	                           "malformed KEXINIT");
	c->peer_kexinit = 1;

	if(!c->initial_done)
	{
		/* Strict mode is on when the peer's first KEXINIT says so, and then
		*  that KEXINIT must have been the first packet: sequence number 0. */
		c->strict = namelist_has((const char *)l[0], n[0],
		                         client ? "kex-strict-s-v00@openssh.com"
		                                : "kex-strict-c-v00@openssh.com");
		if(c->strict && seq != 0)
			return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
			                 "strict KEX: KEXINIT was not the first packet");
		if(!client)
			c->peer_ext_info = namelist_has((const char *)l[0], n[0], "ext-info-c");
	}

	/* A KEXINIT the peer started: ours answers it. */
	if(c->kex == KEX_IDLE)
	{
		rc = send_kexinit(c);
		if(rc < 0) return rc;
	}

	/* Our own lists, read back from the KEXINIT we sent. */
	rb_init(&m, c->kexinit + 17, c->kexinit_len - 17);
	for(i = 0; i < 10; i++) mine[i] = rb_string(&m, &mlen[i]);

	/* kex, host key, cipher c2s, cipher s2c, compression c2s, s2c. */
	{
		static const int cats[] = { 0, 1, 2, 3, 6, 7 };
		int k;

		for(k = 0; k < 6; k++)
		{
			i  = cats[k];
			cl = client ? mine[i] : l[i];  cll = client ? mlen[i] : n[i];
			sl = client ? l[i] : mine[i];  sll = client ? n[i] : mlen[i];
			if(choose(cl, cll, sl, sll, i == 0 ? kex_known : 0, &name, &nlen) != 0)
			{
				static const char *what[] = { "key exchange", "host key",
				                              "cipher", "cipher",
				                              "compression", "compression" };

				snprintf(c->peer_msg, sizeof(c->peer_msg),
				         "no %s algorithm in common", what[k]);
				return fail_with(c, SSH_E_NOALG, SSH_DISC_KEY_EXCHANGE_FAILED,
				                 c->peer_msg);
			}
			switch(i)
			{
			case 0:
				c->alg_kex = KEX_CURVE25519;
				c->alg_kex_libssh = nlen > 17;    /* the @libssh.org name */
				if(follows && !first_name_is(l[0], n[0], name, nlen))
					c->ignore_guess = 1;
				break;
			case 1:
				c->alg_hk = hkalg_by_name(name, nlen);
				if(follows && !first_name_is(l[1], n[1], name, nlen))
					c->ignore_guess = 1;
				break;
			case 2: c->alg_c2s = cipher_by_name(name, nlen); break;
			case 3: c->alg_s2c = cipher_by_name(name, nlen); break;
			default: break;                        /* "none" */
			}
		}
	}

	/* H starts with what is known now. */
	theirs = payload;
	br_sha256_init(&c->xhash);
	if(client)
	{
		hash_string(&c->xhash, c->v_mine, strlen(c->v_mine));
		hash_string(&c->xhash, c->v_peer, strlen(c->v_peer));
		hash_string(&c->xhash, c->kexinit, c->kexinit_len);
		hash_string(&c->xhash, theirs, plen);
	}
	else
	{
		hash_string(&c->xhash, c->v_peer, strlen(c->v_peer));
		hash_string(&c->xhash, c->v_mine, strlen(c->v_mine));
		hash_string(&c->xhash, theirs, plen);
		hash_string(&c->xhash, c->kexinit, c->kexinit_len);
	}
	c->kex = KEX_WAIT_ECDH;

	/* Our half of X25519. */
	if(getentropy(c->x_secret, 32) != 0) return conn_fail(c, SSH_E_ENTROPY);
	br_ec_c25519_m31.mulgen(c->x_public, c->x_secret, 32, BR_EC_curve25519);

	if(client)
	{
		ssh_wbuf w;

		pkt_begin(c, &w);
		wb_u8(&w, SSH_MSG_KEX_ECDH_INIT);
		wb_string(&w, c->x_public, 32);
		return pkt_end(c, &w);
	}
	return 0;
}

/* K from our secret and the peer's public key. 0, or -1 for a public key
*  that makes K zero (a point of small order: RFC 7748 section 6.1 says to
*  check, RFC 8731 section 3 that SSH must). */
static int x25519_shared(ssh_conn *c, const unsigned char *peer,
                         unsigned char k[32])
{
	unsigned char zero = 0;
	int i;

	memcpy(k, peer, 32);
	if(!br_ec_c25519_m31.mul(k, 32, c->x_secret, 32, BR_EC_curve25519))
		return -1;
	for(i = 0; i < 32; i++) zero |= k[i];
	return zero ? 0 : -1;
}

/* One key of RFC 4253 7.2: HASH(K || H || letter || session_id), extended
*  by HASH(K || H || what there is so far) while more is needed. */
static void derive(ssh_conn *c, const unsigned char k[32],
                   const unsigned char h[32], char letter,
                   unsigned char *out, size_t need)
{
	br_sha256_context s;
	unsigned char d[32];
	size_t have = 0;

	while(have < need)
	{
		size_t take;

		br_sha256_init(&s);
		hash_mpint(&s, k, 32);
		br_sha256_update(&s, h, 32);
		if(have == 0)
		{
			br_sha256_update(&s, &letter, 1);
			br_sha256_update(&s, c->session_id, 32);
		}
		else
			br_sha256_update(&s, out, have);
		br_sha256_out(&s, d);
		take = need - have < 32 ? need - have : 32;
		memcpy(out + have, d, take);
		have += take;
	}
	ssh_wipe(d, sizeof(d));
	ssh_wipe(&s, sizeof(s));
}

static void derive_all(ssh_conn *c, const unsigned char k[32],
                       const unsigned char h[32])
{
	int client = c->role == SSH_ROLE_CLIENT;
	ssh_newkey *c2s = client ? &c->next_out : &c->next_in;
	ssh_newkey *s2c = client ? &c->next_in : &c->next_out;

	c2s->alg = c->alg_c2s;
	s2c->alg = c->alg_s2c;
	derive(c, k, h, 'A', c2s->iv, cipher_iv_len(c2s->alg));
	derive(c, k, h, 'B', s2c->iv, cipher_iv_len(s2c->alg));
	derive(c, k, h, 'C', c2s->key, cipher_key_len(c2s->alg));
	derive(c, k, h, 'D', s2c->key, cipher_key_len(s2c->alg));
}

/* Our NEWKEYS, and from the next packet on the new keys. */
static int send_newkeys(ssh_conn *c)
{
	ssh_wbuf w;

	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_NEWKEYS);
	if(w.err) return conn_fail(c, SSH_E_STATE);
	seal(c, w.len);

	cipher_init(&c->out.cipher, c->next_out.alg, c->next_out.key, c->next_out.iv);
	ssh_wipe(&c->next_out, sizeof(c->next_out));
	if(c->strict) c->out.seq = 0;
	c->out.bytes = 0;
	c->out_blocked = 0;
	c->kex = KEX_WAIT_NEWKEYS;

	/* The server's EXT_INFO is its first packet under the first keys
	*  (RFC 8308 section 2.4). */
	if(c->role == SSH_ROLE_SERVER && !c->initial_done && c->peer_ext_info)
	{
		pkt_begin(c, &w);
		wb_u8(&w, SSH_MSG_EXT_INFO);
		wb_u32(&w, 1);
		wb_cstring(&w, "server-sig-algs");
		wb_cstring(&w, hk_client);
		if(!w.err) seal(c, w.len);
	}
	return flush_held(c);
}

/* Client: the server's KEX_ECDH_REPLY. */
static int on_ecdh_reply(ssh_conn *c, ssh_rbuf *r)
{
	const unsigned char *ks, *qs, *sig;
	size_t kslen, qslen, siglen;
	unsigned char k[32], h[32];
	ssh_pubkey hk;
	int rc;

	ks  = rb_string(r, &kslen);
	qs  = rb_string(r, &qslen);
	sig = rb_string(r, &siglen);
	if(r->err || r->len != 0 || qslen != 32)
		return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
		                 "malformed KEX_ECDH_REPLY");
	rc = ssh_pubkey_from_blob(&hk, ks, kslen);
	if(rc != 0 || hk.type != hkalg_key_type(c->alg_hk))
		return fail_with(c, rc ? rc : SSH_E_PROTOCOL,
		                 SSH_DISC_KEY_EXCHANGE_FAILED,
		                 "host key does not match the negotiated algorithm");

	if(x25519_shared(c, qs, k) != 0)
		return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_KEY_EXCHANGE_FAILED,
		                 "invalid X25519 public key");
	hash_string(&c->xhash, ks, kslen);
	hash_string(&c->xhash, c->x_public, 32);
	hash_string(&c->xhash, qs, 32);
	hash_mpint(&c->xhash, k, 32);
	br_sha256_out(&c->xhash, h);

	rc = key_verify_alg(&hk, c->alg_hk, sig, siglen, h, 32);
	if(rc != 0)
	{
		ssh_wipe(k, sizeof(k));
		return fail_with(c, SSH_E_SIGNATURE, SSH_DISC_KEY_EXCHANGE_FAILED,
		                 "host key signature does not verify");
	}

	if(!c->initial_done)
	{
		memcpy(c->session_id, h, 32);
		/* The program decides about the key: known_hosts, or a person. */
		if(c->cfg.check_host_key(c->cfg.arg, &hk) != 0)
		{
			ssh_wipe(k, sizeof(k));
			return fail_with(c, SSH_E_HOSTKEY, SSH_DISC_HOST_KEY_NOT_VERIFIABLE,
			                 "host key rejected");
		}
		c->host_key = hk;
	}
	else if(!ssh_pubkey_equal(&hk, &c->host_key))
	{
		/* The key that was accepted at the start has to sign every later
		*  exchange too; anything else is somebody else. */
		ssh_wipe(k, sizeof(k));
		return fail_with(c, SSH_E_HOSTKEY, SSH_DISC_HOST_KEY_NOT_VERIFIABLE,
		                 "host key changed during rekeying");
	}

	derive_all(c, k, h);
	ssh_wipe(k, sizeof(k));
	ssh_wipe(c->x_secret, sizeof(c->x_secret));
	return send_newkeys(c);
}

/* Server: the client's KEX_ECDH_INIT. */
static int on_ecdh_init(ssh_conn *c, ssh_rbuf *r)
{
	const unsigned char *qc;
	size_t qclen;
	unsigned char k[32], h[32], sig[128];
	const ssh_pubkey *hk = &c->cfg.host_key->pub;
	ssh_wbuf w;
	int siglen;

	qc = rb_string(r, &qclen);
	if(r->err || r->len != 0 || qclen != 32)
		return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
		                 "malformed KEX_ECDH_INIT");
	if(x25519_shared(c, qc, k) != 0)
		return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_KEY_EXCHANGE_FAILED,
		                 "invalid X25519 public key");
	hash_string(&c->xhash, hk->blob, hk->len);
	hash_string(&c->xhash, qc, 32);
	hash_string(&c->xhash, c->x_public, 32);
	hash_mpint(&c->xhash, k, 32);
	br_sha256_out(&c->xhash, h);
	if(!c->initial_done) memcpy(c->session_id, h, 32);

	siglen = ssh_key_sign(c->cfg.host_key, h, 32, sig, sizeof(sig));
	if(siglen < 0)
	{
		ssh_wipe(k, sizeof(k));
		return conn_fail(c, siglen);
	}

	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_KEX_ECDH_REPLY);
	wb_string(&w, hk->blob, hk->len);
	wb_string(&w, c->x_public, 32);
	wb_string(&w, sig, (size_t)siglen);
	if(pkt_end(c, &w) < 0)
	{
		ssh_wipe(k, sizeof(k));
		return conn_fail(c, SSH_E_STATE);
	}

	derive_all(c, k, h);
	ssh_wipe(k, sizeof(k));
	ssh_wipe(c->x_secret, sizeof(c->x_secret));
	return send_newkeys(c);
}

static int on_newkeys(ssh_conn *c)
{
	if(c->kex != KEX_WAIT_NEWKEYS)
		return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
		                 "unexpected NEWKEYS");
	cipher_init(&c->in.cipher, c->next_in.alg, c->next_in.key, c->next_in.iv);
	ssh_wipe(&c->next_in, sizeof(c->next_in));
	if(c->strict) c->in.seq = 0;
	c->in.bytes = 0;
	c->peer_kexinit = 0;
	c->kex = KEX_IDLE;
	c->kex_time = time(0);
	c->initial_done = 1;
	c->kex_count++;
	return 0;
}

/* EXT_INFO from the server (RFC 8308): extensions as name-value pairs.
*  Nothing in them changes what this side does; they are checked for form
*  so that a malformed one is noticed. */
static int on_ext_info(ssh_conn *c, ssh_rbuf *r)
{
	uint32_t n = rb_u32(r), i;
	size_t len;

	for(i = 0; i < n && !r->err; i++)
	{
		rb_string(r, &len);
		rb_string(r, &len);
	}
	if(r->err) return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
	                            "malformed EXT_INFO");
	return 0;
}

/* ------------------------------------------------------------------ */
/* Receiving packets                                                   */
/* ------------------------------------------------------------------ */

/* 1 when a whole packet is decrypted at the front of the input buffer,
*  0 when more bytes are needed, or an error. */
static int read_packet(ssh_conn *c)
{
	int    alg = c->in.cipher.alg;
	size_t blk = cipher_block(alg), tag = cipher_tag(alg);
	uint32_t len;
	size_t need, pad;

	if(c->ilen < 4) return 0;
	len = cipher_length(&c->in.cipher, c->in.seq, c->ibuf);
	if(len < 8 || (size_t)len + 4 + tag > SSH_PACKET_MAX)
		return fail_with(c, len < 8 ? SSH_E_PROTOCOL : SSH_E_TOOBIG,
		                 SSH_DISC_PROTOCOL_ERROR, "bad packet length");
	if((alg == SSH_CIPHER_NONE ? len + 4 : len) % blk != 0)
		return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
		                 "packet length not a multiple of the block size");
	need = 4 + (size_t)len + tag;
	if(c->ilen < need) return 0;

	if(cipher_open(&c->in.cipher, c->in.seq, c->ibuf, len) != 0)
		return fail_with(c, SSH_E_MAC, SSH_DISC_MAC_ERROR, "corrupted MAC on input");
	put_u32(c->ibuf, len);
	pad = c->ibuf[4];
	if(pad < 4 || pad + 1 >= len)
		return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR, "bad padding");

	c->ipkt         = need;
	c->ipkt_seq     = c->in.seq;
	c->ipkt_payload = PKT_HEAD;
	c->ipkt_plen    = len - 1 - pad;
	c->in.seq++;
	c->in.bytes += need;
	return 1;
}

static void consume_packet(ssh_conn *c)
{
	ssh_wipe(c->ibuf, c->ipkt);
	memmove(c->ibuf, c->ibuf + c->ipkt, c->ilen - c->ipkt);
	c->ilen -= c->ipkt;
	c->ipkt  = 0;
}

/* Called by the request answers (auth.c, channel.c): the packet that was
*  handed to the program is done with. */
void conn_request_done(ssh_conn *c)
{
	c->req_pending = 0;
	consume_packet(c);
}

static int send_unimplemented(ssh_conn *c, uint32_t seq)
{
	ssh_wbuf w;

	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_UNIMPLEMENTED);
	wb_u32(&w, seq);
	return pkt_end(c, &w);
}

static int dispatch(ssh_conn *c)
{
	const unsigned char *p = c->ibuf + c->ipkt_payload;
	size_t plen = c->ipkt_plen;
	int type = p[0];
	ssh_rbuf r;

	rb_init(&r, p + 1, plen - 1);

	/* A guessed key exchange packet that guessed wrong is skipped. */
	if(c->ignore_guess && type >= 30 && type <= 49)
	{
		c->ignore_guess = 0;
		return 0;
	}

	/* Between the peer's KEXINIT and its NEWKEYS only transport messages
	*  may come; in the first exchange nothing may come before KEXINIT but
	*  DEBUG and IGNORE, and with strict KEX not even those. */
	if(!c->initial_done || c->peer_kexinit)
	{
		int ok = kex_allowed(type);

		if(!c->initial_done && !c->peer_kexinit && type != SSH_MSG_KEXINIT &&
		   type != SSH_MSG_IGNORE && type != SSH_MSG_DEBUG && type != SSH_MSG_DISCONNECT)
			ok = 0;
		if(!c->initial_done && c->strict && type != SSH_MSG_DISCONNECT &&
		   (type < 20 || type > 49))
			ok = 0;
		if(!ok)
			return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
			                 "unexpected message during key exchange");
	}

	switch(type)
	{
	case SSH_MSG_DISCONNECT:
		rb_u32(&r);
		rb_cstring(&r, c->peer_msg, sizeof(c->peer_msg));
		ssh_printable(c->peer_msg, 0);
		return conn_fail(c, SSH_E_DISCONNECT);

	case SSH_MSG_IGNORE:
	case SSH_MSG_DEBUG:
	case SSH_MSG_UNIMPLEMENTED:
		return 0;

	case SSH_MSG_KEXINIT:
		return on_kexinit(c, p, plen, c->ipkt_seq);

	case SSH_MSG_KEX_ECDH_INIT:
		if(c->role != SSH_ROLE_SERVER || c->kex != KEX_WAIT_ECDH) break;
		return on_ecdh_init(c, &r);

	case SSH_MSG_KEX_ECDH_REPLY:
		if(c->role != SSH_ROLE_CLIENT || c->kex != KEX_WAIT_ECDH) break;
		return on_ecdh_reply(c, &r);

	case SSH_MSG_NEWKEYS:
		return on_newkeys(c);

	case SSH_MSG_EXT_INFO:
		if(c->role != SSH_ROLE_CLIENT) break;
		return on_ext_info(c, &r);

	case SSH_MSG_SERVICE_REQUEST:
	case SSH_MSG_SERVICE_ACCEPT:
	default:
		if(type == SSH_MSG_SERVICE_REQUEST || type == SSH_MSG_SERVICE_ACCEPT ||
		   (type >= 50 && type <= 79))
			return c->role == SSH_ROLE_CLIENT ? auth_dispatch(c, type, &r)
			                                  : auth_server_dispatch(c, type, &r);
		if(type >= 80 && type <= 127)
		{
			if(!c->authed) break;
			return chan_dispatch(c, type, &r);
		}
		/* Unknown to us: RFC 4253 11.4 says to answer UNIMPLEMENTED. */
		return send_unimplemented(c, c->ipkt_seq);
	}
	return fail_with(c, SSH_E_PROTOCOL, SSH_DISC_PROTOCOL_ERROR,
	                 "unexpected message");
}

/* The peer's version line, and before it (from a server) anything else. */
static int read_version(ssh_conn *c)
{
	unsigned char *nl = memchr(c->ibuf, '\n', c->ilen);
	size_t len, used;

	if(nl == 0)
	{
		if(c->ilen > SSH_VERSION_MAX)
			return conn_fail(c, SSH_E_VERSION);
		return 0;
	}
	used = (size_t)(nl - c->ibuf) + 1;
	len  = used - 1;
	if(len > 0 && c->ibuf[len - 1] == '\r') len--;

	if(len >= 4 && memcmp(c->ibuf, "SSH-", 4) == 0)
	{
		size_t i;

		/* RFC 4253 4.2: printable US-ASCII and spaces. The line is part
		*  of the exchange hash, so it cannot be cleaned up for showing
		*  (ssh -v, sshd -d print it); one with control characters in it
		*  -- an escape sequence for the person's terminal -- is refused
		*  instead, as no real implementation sends one. */
		for(i = 0; i < len; i++)
			if(c->ibuf[i] < 32 || c->ibuf[i] == 127)
				return conn_fail(c, SSH_E_VERSION);
		if(len > SSH_VERSION_MAX ||
		   !((len >= 8 && memcmp(c->ibuf, "SSH-2.0-", 8) == 0) ||
		     (len >= 9 && memcmp(c->ibuf, "SSH-1.99-", 9) == 0)) ||
		   memchr(c->ibuf, 0, len) != 0)
			return conn_fail(c, SSH_E_VERSION);
		memcpy(c->v_peer, c->ibuf, len);
		c->v_peer[len] = 0;
		c->state = ST_RUNNING;
	}
	else if(c->role == SSH_ROLE_CLIENT && ++c->prelines <= SSH_PRELINES_MAX)
		;                                    /* a server's greeting: skipped */
	else
		return conn_fail(c, SSH_E_VERSION);

	memmove(c->ibuf, c->ibuf + used, c->ilen - used);
	c->ilen -= used;
	return 1;
}

/* Handles what is in the input buffer, as far as it goes. 1 if anything
*  happened, 0 if not, or an error. */
static int process(ssh_conn *c)
{
	int did = 0, rc;

	while(c->state != ST_DEAD && !c->req_pending)
	{
		if(c->state == ST_VERSION)
		{
			rc = read_version(c);
			if(rc <= 0) return rc < 0 ? rc : did;
			did = 1;
			continue;
		}
		if(SSH_OBUF_SIZE - (c->olen - c->ostart) < SSH_OBUF_RESERVE) break;

		rc = read_packet(c);
		if(rc <= 0) return rc < 0 ? rc : did;
		rc = dispatch(c);
		if(rc < 0) return conn_fail(c, rc);
		if(!c->req_pending) consume_packet(c);
		did = 1;
	}
	return c->error ? c->error : did;
}

/* Whether this side should start a new exchange. */
static int rekey_due(ssh_conn *c)
{
	if(!c->initial_done || c->kex != KEX_IDLE || c->state != ST_RUNNING)
		return 0;
	if(c->in.bytes >= c->rekey_bytes || c->out.bytes >= c->rekey_bytes)
		return 1;
	return (unsigned long)(time(0) - c->kex_time) >= c->rekey_seconds;
}

int conn_pump(ssh_conn *c)
{
	int rounds, moved, rc, n;

	if(c->error) return c->error;

	for(rounds = 0; rounds < 64; rounds++)
	{
		moved = 0;

		rc = flush_out(c, &moved);
		if(rc < 0) return conn_fail(c, rc);

		/* Window adjustments that were due while the output buffer was
		*  full go as soon as there is room (channel.c, maybe_adjust()).
		*  One that is sent counts as movement, so it is flushed below. */
		if(c->authed && c->state == ST_RUNNING)
		{
			uint32_t before = c->out.seq;

			chan_adjust_all(c);
			if(c->out.seq != before) moved = 1;
		}

		if(!c->eof && c->ilen < SSH_IBUF_SIZE)
		{
			n = net_recv(c, c->ibuf + c->ilen, SSH_IBUF_SIZE - c->ilen);
			if(n > 0)
			{
				c->ilen += (size_t)n;
				moved = 1;
			}
			else if(n == 0)
				c->eof = 1;
			else if(n != -EAGAIN && n != -EWOULDBLOCK)
				return conn_fail(c, n);
		}

		rc = process(c);
		if(rc < 0) return rc;
		if(rc > 0) moved = 1;

		if(rekey_due(c))
		{
			rc = send_kexinit(c);
			if(rc < 0) return rc;
			moved = 1;
		}
		if(!moved) break;
	}

	/* The stream has ended and nothing left in the buffer makes a packet:
	*  the connection is over. What was received before stays readable from
	*  the channels. */
	if(c->eof && !c->req_pending && c->state != ST_DEAD)
		return conn_fail(c, SSH_E_CLOSED);
	return c->error;
}

/* ------------------------------------------------------------------ */
/* The calls                                                           */
/* ------------------------------------------------------------------ */

/* A preference list from the configuration: every name must be one the
*  library has. */
static int take_list(char *out, size_t cap, const char *given,
                     const char *dflt, int (*known)(const char *, size_t))
{
	const char *s = given ? given : dflt;
	size_t i = 0, len = strlen(s);

	if(len == 0 || len >= cap) return SSH_E_ARG;
	while(i < len)
	{
		size_t j = i;

		while(j < len && s[j] != ',') j++;
		if(known(s + i, j - i) < 0) return SSH_E_ARG;
		i = j + 1;
	}
	memcpy(out, s, len + 1);
	return 0;
}

static int kex_known(const char *name, size_t len)
{
	return (len == 17 && memcmp(name, "curve25519-sha256", 17) == 0) ||
	       (len == 28 && memcmp(name, "curve25519-sha256@libssh.org", 28) == 0)
	       ? 1 : -1;
}

ssh_conn *ssh_open(int sock, const ssh_config *cfg, int *err)
{
	ssh_conn *c;
	int rc;

	*err = SSH_E_ARG;
	if(cfg->role == SSH_ROLE_CLIENT && cfg->check_host_key == 0) return 0;
	if(cfg->role == SSH_ROLE_SERVER &&
	   (cfg->host_key == 0 || cfg->host_key->pub.type != SSH_KEY_ED25519))
		return 0;

	c = calloc(1, sizeof(*c));
	if(c == 0)
	{
		*err = SSH_E_NOMEM;
		return 0;
	}
	c->sock = sock;
	c->role = cfg->role;
	c->cfg  = *cfg;
	c->rekey_bytes   = cfg->rekey_bytes ? cfg->rekey_bytes : SSH_REKEY_BYTES;
	c->rekey_seconds = cfg->rekey_seconds ? cfg->rekey_seconds : SSH_REKEY_SECONDS;

	if((rc = take_list(c->kex_list, sizeof(c->kex_list), cfg->kex_algs,
	                   kex_default, kex_known)) != 0 ||
	   (rc = take_list(c->hk_list, sizeof(c->hk_list), cfg->host_key_algs,
	                   c->role == SSH_ROLE_CLIENT ? hk_client : hk_server,
	                   hkalg_by_name)) != 0 ||
	   (rc = take_list(c->cipher_list, sizeof(c->cipher_list), cfg->ciphers,
	                   cipher_default, cipher_by_name)) != 0)
	{
		free(c);
		*err = rc;
		return 0;
	}
	/* A server signs with an Ed25519 key and nothing else. */
	if(c->role == SSH_ROLE_SERVER && strcmp(c->hk_list, "ssh-ed25519") != 0)
	{
		free(c);
		return 0;
	}

	snprintf(c->v_mine, sizeof(c->v_mine), "%s", SSH_IDENT);
	memcpy(c->obuf, c->v_mine, strlen(c->v_mine));
	memcpy(c->obuf + strlen(c->v_mine), "\r\n", 2);
	c->olen  = strlen(c->v_mine) + 2;
	c->state = ST_VERSION;

	rc = send_kexinit(c);
	if(rc < 0)
	{
		free(c);
		*err = rc;
		return 0;
	}
	conn_pump(c);
	*err = 0;
	return c;
}

int ssh_handshake(ssh_conn *c)
{
	int rc = conn_pump(c);

	if(rc < 0) return rc;
	return c->initial_done ? 0 : SSH_AGAIN;
}

int ssh_step(ssh_conn *c)
{
	return conn_pump(c);
}

int ssh_wants(ssh_conn *c)
{
	int ev = 0;

	if(c->error) return 0;
	if(c->olen > c->ostart) ev |= POLLOUT;
	if(!c->eof && !c->req_pending && c->ilen < SSH_IBUF_SIZE &&
	   SSH_OBUF_SIZE - (c->olen - c->ostart) >= SSH_OBUF_RESERVE)
		ev |= POLLIN;
	return ev;
}

int ssh_socket(ssh_conn *c)
{
	return c->sock;
}

void ssh_close(ssh_conn *c)
{
	if(c == 0) return;
	if(c->state == ST_RUNNING && c->initial_done && !c->out_blocked)
		conn_send_disconnect(c, SSH_DISC_BY_APPLICATION, "disconnected by user");
	close(c->sock);
	chan_free_all(c);
	ssh_wipe(c, sizeof(*c));
	free(c);
}

void ssh_disconnect(ssh_conn *c, const char *text)
{
	/* A DISCONNECT may go out at any moment, a key exchange included
	*  (RFC 4253 section 7.1 allows the transport's generic messages). */
	if(c->error == 0)
		conn_send_disconnect(c, SSH_DISC_BY_APPLICATION, text);
	conn_fail(c, SSH_E_CLOSED);
}

const char *ssh_peer_version(ssh_conn *c)
{
	return c->v_peer;
}

const char *ssh_peer_message(ssh_conn *c)
{
	return c->peer_msg;
}

const unsigned char *ssh_session_id(ssh_conn *c, size_t *len)
{
	*len = c->initial_done ? 32 : 0;
	return c->session_id;
}

void ssh_describe(ssh_conn *c, char *buf, size_t len)
{
	const char *in  = cipher_name(c->in.cipher.alg);
	const char *out = cipher_name(c->out.cipher.alg);

	char rekeys[48] = "";

	if(c->kex_count > 1)
		snprintf(rekeys, sizeof(rekeys), ", rekeyed %lu times", c->kex_count - 1);
	snprintf(buf, len, "%s, %s, %s%s%s%s%s",
	         c->alg_kex_libssh ? "curve25519-sha256@libssh.org" : "curve25519-sha256",
	         hkalg_name(c->alg_hk), out,
	         strcmp(in, out) ? " / " : "", strcmp(in, out) ? in : "",
	         c->strict ? ", strict kex" : "", rekeys);
}
