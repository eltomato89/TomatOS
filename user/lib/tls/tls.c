/* TomatOS - TLS for programs
*  Desc: BearSSL's client engine, driven over a TCP handle that never waits.
*
*  BearSSL does no I/O of its own. Its engine is a state machine with four
*  doors -- records to send, records wanted, application data to read, room
*  for application data to write -- and the caller moves bytes through them.
*  That is the property this file is built on: the doors are worked with
*  send() and recv() on a non-blocking socket, so every function here
*  returns as soon as neither the network nor the engine can move anything,
*  tls_wants() says which of the two the engine is waiting on, and a program
*  with an event loop (a browser, one day) can have a handshake in flight
*  without being stuck inside it.
*
*  ------------------------------------------------------------------------
*  What is offered, and what is left out
*  ------------------------------------------------------------------------
*  BearSSL's ready-made "full" client offers every suite it has, back to
*  3DES and RSA key exchange, and links all of them. This one is set up by
*  hand (tls_profile()) with what today's servers actually choose:
*
*    - TLS 1.2 only. BearSSL has no 1.3, and every server that speaks 1.3
*      still speaks 1.2. Nothing older: 1.0 and 1.1 are switched off nearly
*      everywhere, and supporting them would mean MD5 and the old PRF.
*    - ECDHE key exchange with RSA or ECDSA signatures: forward secrecy, and
*      the only exchange modern servers enable.
*    - ChaCha20-Poly1305 first, then AES-128-GCM and AES-256-GCM. ChaCha20
*      is fast in plain integer code; BearSSL's AES has to be the
*      constant-time version without AES-NI here (BR_AES_X86NI=0, see
*      third_party/bearssl/TOMATOS.txt) and is several times slower.
*    - The curves BearSSL brings: X25519, P-256, P-384, P-521.
*    - SHA-1 through SHA-512 for signatures, because certificate chains and
*      servers still mix them.
*
*  Left out on purpose: CBC suites (servers that offer nothing else are
*  rare and the MAC-then-encrypt code is large), static RSA key exchange (no
*  forward secrecy), and everything older. A server that insists on one of
*  those gets "no cipher in common", stated as such.
*
*  ------------------------------------------------------------------------
*  Trust
*  ------------------------------------------------------------------------
*  A certificate is checked by BearSSL's "minimal" X.509 engine: the chain
*  must end in one of the roots (see "The roots" below), every signature on
*  the way must verify,
*  every certificate must be inside its validity dates, and the first one
*  must be issued for the host name. Not checked: revocation. BearSSL has no
*  OCSP or CRL support, and nothing here adds it.
*
*  The validity dates need the time, in UTC, and time() is exactly that:
*  seconds since 1970, from the kernel's real-time clock. BearSSL could call
*  time() itself (BR_USE_UNIX_TIME), but it would believe whatever came
*  back, and a machine whose clock was never set starts at 1970 -- every
*  certificate would then be "not valid yet". So this file reads the clock
*  and hands it over, and a clock before the year 2000 is not guessed at:
*  the check fails with "the clock is not set", which is true.
*
*  TLS_INSECURE swaps the checker for one that takes the server's key from
*  the first certificate and checks nothing at all (insecure_*). It exists
*  for test servers with a self-made certificate and is labelled as what it
*  is wherever it is used.
*
*  ------------------------------------------------------------------------
*  Randomness
*  ------------------------------------------------------------------------
*  A TLS client needs 32 unpredictable bytes per connection: they become the
*  client random and seed BearSSL's own generator, which makes the ECDHE
*  secret. They come from getentropy(), which is the kernel's ChaCha20
*  generator (src/kernel/random.c). BearSSL's own system sources are
*  switched off at build time, so without those bytes the handshake would
*  refuse to start rather than run on something predictable.
*/
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bearssl.h"
#include <tomatos/tls.h>

/* The certificate "checker" of TLS_INSECURE: decodes the first certificate
*  of the chain for its public key, which the handshake needs to verify the
*  server's signature, and accepts the chain whatever it says. Laid out as
*  BearSSL wants an X.509 engine: the class pointer first, so a pointer to
*  the struct is a pointer to the vtable pointer. */
typedef struct
{
	const br_x509_class    *vtable;
	br_x509_decoder_context dec;
	int                     certs;   /* certificates seen in this chain   */
	int                     err;     /* BearSSL error of the first one, 0 */
} insecure_x509;

struct tls_conn
{
	br_ssl_client_context   sc;
	br_x509_minimal_context xc;
	insecure_x509           xi;
	int                     sock;    /* the socket, owned from tls_open()  */
	unsigned                flags;   /* TLS_*                              */
	int                     eof;     /* the TCP stream has ended           */
	int                     ready;   /* the handshake has completed        */
	int                     error;   /* sticky: once failed, always failed */
	int                     closed;  /* ended properly; nothing more moves  */
	unsigned long           raw_in;  /* bytes taken from the TCP stream     */

	/* Both directions' record buffers. Full-duplex, so a request can go out
	*  while a record is half in; BearSSL's own figure for that is
	*  BR_SSL_BUFSIZE_BIDI, about 33 KB. */
	unsigned char           iobuf[BR_SSL_BUFSIZE_BIDI];
};

/* ------------------------------------------------------------------ */
/* The TLS_INSECURE checker                                            */
/* ------------------------------------------------------------------ */

static insecure_x509 *insecure_of(const br_x509_class **ctx)
{
	return (insecure_x509 *)(void *)ctx;
}

static void insecure_start_chain(const br_x509_class **ctx, const char *name)
{
	insecure_x509 *x = insecure_of(ctx);

	(void)name;
	x->certs = 0;
	x->err   = BR_ERR_X509_EMPTY_CHAIN;
}

static void insecure_start_cert(const br_x509_class **ctx, uint32_t length)
{
	insecure_x509 *x = insecure_of(ctx);

	(void)length;
	if(x->certs == 0) br_x509_decoder_init(&x->dec, 0, 0);
}

static void insecure_append(const br_x509_class **ctx,
                            const unsigned char *buf, size_t len)
{
	insecure_x509 *x = insecure_of(ctx);

	if(x->certs == 0) br_x509_decoder_push(&x->dec, buf, len);
}

static void insecure_end_cert(const br_x509_class **ctx)
{
	insecure_x509 *x = insecure_of(ctx);

	if(x->certs == 0) x->err = br_x509_decoder_last_error(&x->dec);
	x->certs++;
}

static unsigned insecure_end_chain(const br_x509_class **ctx)
{
	return (unsigned)insecure_of(ctx)->err;
}

static const br_x509_pkey *insecure_get_pkey(const br_x509_class *const *ctx,
                                             unsigned *usages)
{
	insecure_x509 *x = (insecure_x509 *)(void *)ctx;

	if(x->err != 0) return 0;

	/* Whatever the certificate says it may be used for: nothing about it is
	*  being believed anyway. */
	if(usages != 0) *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
	return br_x509_decoder_get_pkey(&x->dec);
}

static const br_x509_class insecure_vtable =
{
	sizeof(insecure_x509),
	insecure_start_chain,
	insecure_start_cert,
	insecure_append,
	insecure_end_cert,
	insecure_end_chain,
	insecure_get_pkey
};

/* ------------------------------------------------------------------ */
/* The roots                                                           */
/* ------------------------------------------------------------------ */

/* The certificates a chain may end in are files, PEM like everybody's:
*
*    /SHARE/TLS/CACERTS.PEM   Mozilla's list as curl publishes it, shipped
*                             with the system and replaced by an update
*                             (tools/gen-trust-anchors.py fetches it);
*    /ETC/TLS/CACERTS.PEM     the user's own additions -- a company's root,
*                             a test server's certificate -- if there is
*                             one. /ETC is never touched by an update.
*
*  Both are read, the second added to the first. tls_use_roots() replaces
*  both with one file of the caller's choice ("fetch -A FILE").
*
*  WHEN. Not before the first connection that checks a certificate: a
*  program that never opens one, or opens it with TLS_INSECURE, never reads
*  the 190 KB. And only once per process -- the files are decoded into
*  BearSSL's trust anchors (a name and a public key each) on the first
*  checked tls_open(), and every later connection reuses them.
*
*  HOW. As BearSSL's own brssl does it (third_party/bearssl/tools/certs.c
*  and files.c): each "BEGIN CERTIFICATE" block is turned back into DER
*  (in C here, see "The PEM armour"), BearSSL's X.509 decoder takes the
*  subject's name and the public key out of that, and the name and key bytes are copied into one block per
*  root, since the decoders' buffers are reused. Nothing about a root is
*  checked here -- not its dates, not its signature: a root is trusted
*  because it is in the file, which is the whole meaning of the file.
*
*  WHAT CAN GO WRONG. A file that is missing or cannot be read costs its
*  roots and one line on stderr (the user's file only when it exists but
*  cannot be read). Blocks that do not decode as certificates cost those
*  blocks and one line. With no roots at all every checked connection ends
*  in "not signed by any authority this machine trusts", which is then the
*  truth. */

#define TLS_ROOTS_SHARE   "/SHARE/TLS/CACERTS.PEM"
#define TLS_ROOTS_ETC     "/ETC/TLS/CACERTS.PEM"

/* A PEM file larger than this is not read. Mozilla's list is about 220 KB. */
#define TLS_ROOTS_MAX     (2L * 1024 * 1024)

static br_x509_trust_anchor *tls_roots;
static size_t                tls_roots_count;
static size_t                tls_roots_room;
static int                   tls_roots_loaded;
static const char           *tls_roots_only;     /* tls_use_roots()      */

/* A growing byte buffer, for the DER of one certificate and for the name
*  the X.509 decoder hands out in pieces. */
typedef struct
{
	unsigned char *buf;
	size_t         len;
	size_t         room;
	int            failed;
} tls_bytes;

static void bytes_add(void *ctx, const void *data, size_t len)
{
	tls_bytes *b = (tls_bytes *)ctx;
	unsigned char *more;
	size_t room;

	if(b->failed) return;
	if(b->len + len > b->room)
	{
		room = b->room ? b->room : 1024;
		while(room < b->len + len) room *= 2;
		more = (unsigned char *)realloc(b->buf, room);
		if(more == 0) { b->failed = 1; return; }
		b->buf  = more;
		b->room = room;
	}
	memcpy(b->buf + b->len, data, len);
	b->len += len;
}

/* One certificate's DER into a trust anchor. 0, or -1 when it does not
*  decode or has a key BearSSL cannot use. */
static int root_add(const unsigned char *der, size_t len)
{
	br_x509_decoder_context dc;
	br_x509_trust_anchor *ta;
	const br_x509_pkey *pk;
	tls_bytes dn;
	unsigned char *block;
	size_t keylen, need;

	memset(&dn, 0, sizeof dn);
	br_x509_decoder_init(&dc, bytes_add, &dn);
	br_x509_decoder_push(&dc, der, len);
	pk = br_x509_decoder_get_pkey(&dc);
	if(pk == 0 || dn.failed ||
	   (pk->key_type != BR_KEYTYPE_RSA && pk->key_type != BR_KEYTYPE_EC))
	{
		free(dn.buf);
		return -1;
	}

	if(tls_roots_count == tls_roots_room)
	{
		size_t room = tls_roots_room ? tls_roots_room * 2 : 64;
		br_x509_trust_anchor *more = (br_x509_trust_anchor *)
			realloc(tls_roots, room * sizeof(*more));
		if(more == 0) { free(dn.buf); return -1; }
		tls_roots      = more;
		tls_roots_room = room;
	}

	/* The name and the key's bytes in one block, which the anchor points
	*  into and which lives as long as the process. */
	keylen = (pk->key_type == BR_KEYTYPE_RSA)
	       ? pk->key.rsa.nlen + pk->key.rsa.elen : pk->key.ec.qlen;
	need = dn.len + keylen;
	block = (unsigned char *)malloc(need ? need : 1);
	if(block == 0) { free(dn.buf); return -1; }

	ta = &tls_roots[tls_roots_count];
	memset(ta, 0, sizeof(*ta));
	memcpy(block, dn.buf, dn.len);
	ta->dn.data = block;
	ta->dn.len  = dn.len;
	ta->flags   = br_x509_decoder_isCA(&dc) ? BR_X509_TA_CA : 0;
	free(dn.buf);

	block += dn.len;
	ta->pkey.key_type = pk->key_type;
	if(pk->key_type == BR_KEYTYPE_RSA)
	{
		memcpy(block, pk->key.rsa.n, pk->key.rsa.nlen);
		ta->pkey.key.rsa.n    = block;
		ta->pkey.key.rsa.nlen = pk->key.rsa.nlen;
		block += pk->key.rsa.nlen;
		memcpy(block, pk->key.rsa.e, pk->key.rsa.elen);
		ta->pkey.key.rsa.e    = block;
		ta->pkey.key.rsa.elen = pk->key.rsa.elen;
	}
	else
	{
		memcpy(block, pk->key.ec.q, pk->key.ec.qlen);
		ta->pkey.key.ec.curve = pk->key.ec.curve;
		ta->pkey.key.ec.q     = block;
		ta->pkey.key.ec.qlen  = pk->key.ec.qlen;
	}

	tls_roots_count++;
	return 0;
}

/* The whole file, or 0 with errno set. One read() for all of it: through
*  stdio the 190 KB would arrive a buffer of 1 KiB at a time, each one a
*  system call and a trip through the FAT driver. */
static unsigned char *read_file(const char *path, size_t *len)
{
	unsigned char *buf;
	struct stat st;
	size_t got = 0;
	ssize_t n;
	int fd;

	fd = open(path, O_RDONLY);
	if(fd < 0) return 0;
	if(fstat(fd, &st) != 0)
	{
		close(fd);
		return 0;
	}
	if(st.st_size > TLS_ROOTS_MAX)
	{
		close(fd);
		errno = EFBIG;
		return 0;
	}

	buf = (unsigned char *)malloc((size_t)st.st_size + 1);
	if(buf == 0)
	{
		close(fd);
		errno = ENOMEM;
		return 0;
	}
	while(got < (size_t)st.st_size)
	{
		n = read(fd, buf + got, (size_t)st.st_size - got);
		if(n < 0)
		{
			close(fd);
			free(buf);
			return 0;
		}
		if(n == 0) break;
		got += (size_t)n;
	}
	close(fd);
	buf[got] = '\0';
	*len = got;
	return buf;
}

/* The PEM armour, taken off in C.
*
*  BearSSL's PEM decoder (br_pem_decoder_*) is what brssl uses, and it was
*  what this file used first. It is written in T0, BearSSL's interpreted
*  stack language, and goes through the text one byte at a time: for
*  Mozilla's 190 KB that was four fifths of the time it took to read the
*  roots -- 1.2 s per https fetch under QEMU's emulation, where the whole
*  handshake takes 0.1 s. With the table below the roots cost about 0.25 s
*  there: 0.1 s to read the file, 0.13 s in the X.509 decoder. PEM is base64 between two
*  marker lines, which a table does at the speed of a copy, so that part is
*  done here. The certificate inside is still read by BearSSL's own X.509
*  decoder (root_add()), which is the part that has to be exactly right. */

static const char pem_begin[] = "-----BEGIN ";
static const char pem_end[]   = "-----END ";

/* 0..63 for a base64 digit, 64 for '=', 65 for what is skipped (white
*  space), 66 for anything else. */
static unsigned char b64_value(unsigned char c)
{
	if(c >= 'A' && c <= 'Z') return (unsigned char)(c - 'A');
	if(c >= 'a' && c <= 'z') return (unsigned char)(c - 'a' + 26);
	if(c >= '0' && c <= '9') return (unsigned char)(c - '0' + 52);
	if(c == '+') return 62;
	if(c == '/') return 63;
	if(c == '=') return 64;
	if(c == ' ' || c == '\t' || c == '\r' || c == '\n') return 65;
	return 66;
}

/* Decodes [p, end) into out (room for (end - p) * 3 / 4 bytes). Returns the
*  length, or -1 for a character that has no business there. */
static long b64_decode(const unsigned char *p, const unsigned char *end,
                       unsigned char *out)
{
	static unsigned char table[256];
	static int ready;
	unsigned long acc = 0;
	long n = 0;
	int bits = 0, pad = 0, i;
	unsigned char v;

	if(!ready)
	{
		for(i = 0; i < 256; i++) table[i] = b64_value((unsigned char)i);
		ready = 1;
	}

	for(; p < end; p++)
	{
		v = table[*p];
		if(v == 65) continue;
		if(v == 66 || (pad && v != 64)) return -1;
		if(v == 64) { pad++; continue; }
		acc = (acc << 6) | v;
		bits += 6;
		if(bits >= 8)
		{
			bits -= 8;
			out[n++] = (unsigned char)(acc >> bits);
		}
	}
	return n;
}

/* The next line starting with prefix at or after p, or 0. */
static const unsigned char *find_line(const unsigned char *p,
                                      const unsigned char *end,
                                      const char *prefix)
{
	size_t n = strlen(prefix);

	while(p + n <= end)
	{
		if(memcmp(p, prefix, n) == 0) return p;
		p = memchr(p, '\n', (size_t)(end - p));
		if(p == 0) return 0;
		p++;
	}
	return 0;
}

/* Every certificate in one PEM file. Returns how many were added; -1 with
*  errno set when the file could not be read. Blocks of another kind (a
*  key, a CRL) are passed over. */
static int roots_from_file(const char *path)
{
	const unsigned char *p, *end, *body, *stop, *label;
	unsigned char *text, *der = 0;
	size_t len, room = 0;
	long n;
	int added = 0, bad = 0;

	text = read_file(path, &len);
	if(text == 0) return -1;

	p = text;
	end = text + len;
	while((p = find_line(p, end, pem_begin)) != 0)
	{
		label = p + sizeof(pem_begin) - 1;
		body = memchr(p, '\n', (size_t)(end - p));
		if(body == 0) break;
		body++;
		stop = find_line(body, end, pem_end);
		if(stop == 0)
		{
			bad++;
			break;
		}
		p = stop + sizeof(pem_end) - 1;

		if(memcmp(label, "CERTIFICATE-----", 16) != 0 &&
		   memcmp(label, "X509 CERTIFICATE-----", 21) != 0)
			continue;

		if((size_t)(stop - body) > room)
		{
			free(der);
			room = (size_t)(stop - body);
			der = (unsigned char *)malloc(room);
			if(der == 0)
			{
				room = 0;
				bad++;
				continue;
			}
		}

		n = b64_decode(body, stop, der);
		if(n > 0 && root_add(der, (size_t)n) == 0)
			added++;
		else
			bad++;
	}

	free(der);
	free(text);

	if(bad > 0)
		fprintf(stderr, "tls: %s: %d certificate%s that could not be "
		        "used, left out\n", path, bad, bad == 1 ? "" : "s");
	return added;
}

int tls_use_roots(const char *path)
{
	if(tls_roots_loaded || path == 0 || path[0] == '\0') return -1;
	tls_roots_only = path;
	return 0;
}

/* Reads the roots the first time a connection needs them. */
static void roots_load(void)
{
	if(tls_roots_loaded) return;
	tls_roots_loaded = 1;

	if(tls_roots_only != 0)
	{
		if(roots_from_file(tls_roots_only) < 0)
			fprintf(stderr, "tls: %s: %s -- no authority is trusted\n",
			        tls_roots_only, strerror(errno));
		return;
	}

	if(roots_from_file(TLS_ROOTS_SHARE) < 0)
		fprintf(stderr, "tls: %s: %s -- only %s is trusted\n",
		        TLS_ROOTS_SHARE, strerror(errno), TLS_ROOTS_ETC);

	/* Optional: most machines have none. */
	if(roots_from_file(TLS_ROOTS_ETC) < 0 && errno != ENOENT)
		fprintf(stderr, "tls: %s: %s -- left out\n",
		        TLS_ROOTS_ETC, strerror(errno));
}

/* ------------------------------------------------------------------ */
/* Setting up                                                          */
/* ------------------------------------------------------------------ */

/* The client: see "What is offered" at the top. The order of the suites is
*  this side's preference; most servers apply their own. */
static void tls_profile(tls_conn *t)
{
	static const uint16_t suites[] =
	{
		BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
		BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
		BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
		BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
		BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
		BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384
	};

	static const struct
	{
		int                  id;
		const br_hash_class *impl;
	} hashes[] =
	{
		{ br_sha1_ID,   &br_sha1_vtable   },
		{ br_sha224_ID, &br_sha224_vtable },
		{ br_sha256_ID, &br_sha256_vtable },
		{ br_sha384_ID, &br_sha384_vtable },
		{ br_sha512_ID, &br_sha512_vtable }
	};

	br_ssl_engine_context *eng = &t->sc.eng;
	unsigned i;

	br_ssl_client_zero(&t->sc);
	br_ssl_engine_set_versions(eng, BR_TLS12, BR_TLS12);
	br_ssl_engine_set_suites(eng, suites, sizeof(suites) / sizeof(suites[0]));

	/* Signature checking, shared by the handshake (the server signs its
	*  ECDHE share) and the certificate checker. */
	br_ssl_engine_set_default_rsavrfy(eng);
	br_ssl_engine_set_default_ecdsa(eng);

	/* With TLS_INSECURE the minimal engine is set up all the same but
	*  never asked, and the roots are not read for it. */
	if(!(t->flags & TLS_INSECURE)) roots_load();
	br_x509_minimal_init(&t->xc, &br_sha256_vtable,
	                     tls_roots, tls_roots_count);
	br_x509_minimal_set_rsa(&t->xc, br_ssl_engine_get_rsavrfy(eng));
	br_x509_minimal_set_ecdsa(&t->xc, br_ssl_engine_get_ec(eng),
	                          br_ssl_engine_get_ecdsa(eng));

	for(i = 0; i < sizeof(hashes) / sizeof(hashes[0]); i++)
	{
		br_ssl_engine_set_hash(eng, hashes[i].id, hashes[i].impl);
		br_x509_minimal_set_hash(&t->xc, hashes[i].id, hashes[i].impl);
	}

	br_ssl_engine_set_prf_sha256(eng, &br_tls12_sha256_prf);
	br_ssl_engine_set_prf_sha384(eng, &br_tls12_sha384_prf);
	br_ssl_engine_set_default_aes_gcm(eng);
	br_ssl_engine_set_default_chapol(eng);

	if(t->flags & TLS_INSECURE)
	{
		t->xi.vtable = &insecure_vtable;
		br_ssl_engine_set_x509(eng, &t->xi.vtable);
	} else {
		br_ssl_engine_set_x509(eng, &t->xc.vtable);
	}

	br_ssl_engine_set_buffer(eng, t->iobuf, sizeof(t->iobuf), 1);
}

/* 1 January 2000, in seconds since 1970. A clock that reads earlier than
*  this has not been set: the kernel's real-time clock starts at 1970 when
*  the RTC holds no date (src/kernel/timer.c), and no certificate in use
*  today was issued before it. */
#define CLOCK_PLAUSIBLE  946684800L

/* Days from 1 January of year 0 to 1 January 1970 in the proleptic
*  Gregorian calendar, which is how BearSSL counts days -- the number its
*  own BR_USE_UNIX_TIME code adds. */
#define DAYS_TO_1970     719528UL

/* Tells the certificate checker what time it is, in UTC. Returns 0, or -1
*  when the clock is not set -- the checker then fails with "time unknown",
*  which is the honest answer. */
static int set_clock(tls_conn *t)
{
	time_t now = time(0);

	if(now == (time_t)-1 || now < CLOCK_PLAUSIBLE) return -1;

	br_x509_minimal_set_time(&t->xc,
	                         (uint32_t)(now / 86400 + DAYS_TO_1970),
	                         (uint32_t)(now % 86400));
	return 0;
}

/* Is the name a dotted quad? Such a host gets no SNI when certificates are
*  not checked: RFC 6066 forbids an address there, and a strict server can
*  refuse it. When they ARE checked the address is passed on all the same --
*  BearSSL uses the one name for both, and checking against it is what makes
*  a certificate for some other name fail, as it must. */
static int is_address(const char *s)
{
	int dots = 0;

	for(; *s != '\0'; s++)
	{
		if(*s == '.') dots++;
		else if(*s < '0' || *s > '9') return 0;
	}

	return dots == 3;
}

/* The connection holds the engine's keys once the generator is seeded, so it
*  is wiped on the way out, as tls_close() does.
*
*  explicit_bzero(), not memset(): this code is compiled against a hosted C
*  library now, and the compiler knows that nothing can read a block after
*  free() -- a memset() right before it is a store it may leave out, and at
*  -O1 GCC does. explicit_bzero() is the one it must keep. */
static void drop(tls_conn *t)
{
	explicit_bzero(t, sizeof(*t));
	free(t);
}

tls_conn *tls_open(int sock, const char *host, unsigned flags, int *err)
{
	unsigned char seed[32];
	const char *sni;
	tls_conn *t;

	/* BearSSL reads an empty name as "do not check the name at all", so an
	*  empty host would quietly accept a certificate for ANY name a trusted
	*  authority signed. Only TLS_INSECURE, which checks nothing anyway, may
	*  come without one. */
	if(host == 0) host = "";
	if(host[0] == '\0' && !(flags & TLS_INSECURE))
	{
		*err = TLS_ERROR(BR_ERR_BAD_PARAM);
		return 0;
	}

	t = (tls_conn *)malloc(sizeof(*t));
	if(t == 0)
	{
		*err = TLS_ENOMEM;
		return 0;
	}

	memset(t, 0, sizeof(*t));
	t->sock  = sock;
	t->flags = flags;

	tls_profile(t);

	/* Without the clock the strict checker fails with TIME_UNKNOWN at the
	*  first certificate, which is the right outcome and the right message.
	*  Nothing to do here. */
	if(!(flags & TLS_INSECURE)) (void)set_clock(t);

	if(getentropy(seed, sizeof(seed)) != 0)
	{
		drop(t);
		*err = TLS_ERROR(BR_ERR_NO_RANDOM);
		return 0;
	}

	br_ssl_engine_inject_entropy(&t->sc.eng, seed, sizeof(seed));
	explicit_bzero(seed, sizeof(seed));

	sni = host;
	if((flags & TLS_INSECURE) && (host[0] == '\0' || is_address(host))) sni = 0;

	if(!br_ssl_client_reset(&t->sc, sni, 0))
	{
		*err = TLS_ERROR(br_ssl_engine_last_error(&t->sc.eng));
		drop(t);
		return 0;
	}

	*err = 0;
	return t;
}

/* ------------------------------------------------------------------ */
/* Moving records                                                      */
/* ------------------------------------------------------------------ */

/* send() and recv() as this file counts: bytes, or -errno -- -EAGAIN being
*  "not now", which is TLS_AGAIN. MSG_NOSIGNAL because a server that went
*  away is an error to report, not a signal to die of; TomatOS sends no
*  SIGPIPE anyway, the flag says what this code expects. */
static int net_send(int sock, const void *buf, size_t len)
{
	ssize_t n = send(sock, buf, len, MSG_NOSIGNAL);

	return n < 0 ? -errno : (int)n;
}

static int net_recv(int sock, void *buf, size_t len)
{
	ssize_t n = recv(sock, buf, len, 0);

	return n < 0 ? -errno : (int)n;
}

/* The engine has stopped: a clean close if it says "no error", a failure
*  otherwise. Kept, so every later call answers the same. */
static int engine_closed(tls_conn *t)
{
	int e = br_ssl_engine_last_error(&t->sc.eng);

	if(e != BR_ERR_OK && t->error == 0) t->error = TLS_ERROR(e);
	return t->error;
}

/* How much one pump() takes from the network before it hands control back,
*  even if more is there. Records the engine swallows itself -- warning
*  alerts, which BearSSL skips -- never come out as data, and without a bound
*  a server that keeps sending them would keep the caller in here, away from
*  its key checks and its timers. 64 KiB is four full records. */
#define PUMP_BUDGET  (64UL * 1024UL)

/* Moves records between the engine and the socket until neither side can
*  take or give anything more right now, or PUMP_BUDGET bytes came in.
*  Returns 0, or a negative error (which is then also t->error).
*
*  send() takes what fits into the connection's send buffer (4 KiB) and
*  recv() hands over what has arrived, and a record is up to 16 KiB, so a
*  record takes several turns of the loop; that is what the loop is for, not
*  a sign of trouble. */
static int pump(tls_conn *t)
{
	br_ssl_engine_context *eng = &t->sc.eng;
	unsigned long got = 0;
	unsigned char *buf;
	unsigned state;
	size_t len;
	int moved;
	int n;

	if(t->error != 0) return t->error;
	if(t->closed) return 0;

	do
	{
		moved = 0;
		state = br_ssl_engine_current_state(eng);

		if(state & BR_SSL_CLOSED) return engine_closed(t);
		if(state & (BR_SSL_SENDAPP | BR_SSL_RECVAPP)) t->ready = 1;

		if(state & BR_SSL_SENDREC)
		{
			buf = br_ssl_engine_sendrec_buf(eng, &len);
			n = net_send(t->sock, buf, len);

			if(n > 0)
			{
				br_ssl_engine_sendrec_ack(eng, (size_t)n);
				moved = 1;
			}
			else if(n < 0 && n != -EAGAIN)
			{
				/* The server's close_notify is in, and this is our answer
				*  to it. RFC 5246 lets a server close without waiting for
				*  that answer, and one that resets instead has still ended
				*  the stream properly: everything it sent was read. So
				*  this is the end, not a failure -- BearSSL's own
				*  ssl_io.c decides the same. */
				if(eng->shutdown_recv)
				{
					t->closed = 1;
					return 0;
				}

				t->error = n;
				return n;
			}
		}

		if((state & BR_SSL_RECVREC) && !t->eof)
		{
			buf = br_ssl_engine_recvrec_buf(eng, &len);
			n = net_recv(t->sock, buf, len);

			if(n > 0)
			{
				br_ssl_engine_recvrec_ack(eng, (size_t)n);
				t->raw_in += (unsigned long)n;
				got += (unsigned long)n;
				moved = 1;
			}
			else if(n == 0)
			{
				/* TCP ended. Not an error by itself -- a server may close
				*  without a close_notify -- but nothing more will come, so
				*  the callers decide what an end here means. */
				t->eof = 1;
			}
			else if(n != -EAGAIN)
			{
				t->error = n;
				return n;
			}
		}
	} while(moved && got < PUMP_BUDGET);

	return 0;
}

/* The engine closed before the handshake completed. A close_notify there --
*  which, before the keys exist, anyone on the way can forge -- is a clean
*  close as far as BearSSL is concerned, but no conversation took place: a
*  caller waiting for the handshake must hear that it is over. */
static int closed_early(tls_conn *t)
{
	int rc = engine_closed(t);

	if(rc == 0 && !t->ready) t->error = rc = TLS_ERROR(BR_ERR_IO);
	return rc;
}

int tls_handshake(tls_conn *t)
{
	unsigned state;
	int rc;

	rc = pump(t);
	if(rc != 0) return rc;

	state = br_ssl_engine_current_state(&t->sc.eng);
	if(state & (BR_SSL_SENDAPP | BR_SSL_RECVAPP)) t->ready = 1;
	if(t->ready) return 0;

	if((state & BR_SSL_CLOSED) || t->closed) return closed_early(t);

	/* The server hung up in the middle. BearSSL has not failed -- it is
	*  still waiting for the next handshake message -- so the end of the
	*  stream is the error, and an I/O one: the conversation was cut, not
	*  refused. */
	if(t->eof)
	{
		t->error = TLS_ERROR(BR_ERR_IO);
		return t->error;
	}

	return TLS_AGAIN;
}

int tls_read(tls_conn *t, void *buf, unsigned long len)
{
	br_ssl_engine_context *eng = &t->sc.eng;
	unsigned char *app;
	unsigned state;
	size_t have;
	int rc;

	/* 0 is the end of the stream; a read of nothing must not look like it. */
	if(len == 0) return TLS_ERROR(BR_ERR_BAD_PARAM);

	rc = pump(t);
	if(rc != 0) return rc;

	state = br_ssl_engine_current_state(eng);

	if(state & BR_SSL_RECVAPP)
	{
		app = br_ssl_engine_recvapp_buf(eng, &have);
		if(have > len) have = len;

		memcpy(buf, app, have);
		br_ssl_engine_recvapp_ack(eng, have);

		/* The engine can take the next record now; get it moving. */
		(void)pump(t);
		return (int)have;
	}

	if((state & BR_SSL_CLOSED) || t->closed) return closed_early(t);

	/* No more records can come. During the handshake that is a cut
	*  conversation; after it, the end of the stream. */
	if(t->eof)
	{
		if(!t->ready)
		{
			t->error = TLS_ERROR(BR_ERR_IO);
			return t->error;
		}
		return 0;
	}

	return TLS_AGAIN;
}

int tls_write(tls_conn *t, const void *buf, unsigned long len)
{
	br_ssl_engine_context *eng = &t->sc.eng;
	unsigned char *app;
	unsigned state;
	size_t room;
	int rc;

	if(len == 0) return 0;

	rc = pump(t);
	if(rc != 0) return rc;

	state = br_ssl_engine_current_state(eng);

	/* Closed, cleanly or not: either way nothing more can be sent, and a
	*  clean close is still an error for a caller who wanted to write. */
	if((state & BR_SSL_CLOSED) || t->closed)
	{
		rc = engine_closed(t);
		return rc != 0 ? rc : TLS_ERROR(BR_ERR_IO);
	}

	if(!(state & BR_SSL_SENDAPP)) return t->eof ? TLS_ERROR(BR_ERR_IO) : TLS_AGAIN;

	app = br_ssl_engine_sendapp_buf(eng, &room);
	if(room > len) room = len;

	memcpy(app, buf, room);
	br_ssl_engine_sendapp_ack(eng, room);

	/* Seal the record now instead of waiting for the buffer to fill: a
	*  request is small and the other side is waiting for it. */
	br_ssl_engine_flush(eng, 0);
	rc = pump(t);
	if(rc != 0) return rc;

	return (int)room;
}

void tls_close(tls_conn *t)
{
	if(t == 0) return;

	/* close_notify, if it can go out right now. Nobody waits for it: the
	*  data that mattered has been read, and a server that misses the
	*  goodbye sees the TCP close a moment later.
	*
	*  Sending only, never pump(): once closing, BearSSL reads and discards
	*  every record until the server's own close_notify, so receiving here
	*  would pull the rest of a large page down the wire to throw it away --
	*  exactly what stopping a fetch with a key is meant to avoid. The loop
	*  ends when the alert is out, or the socket takes no more. */
	if(t->error == 0 && !t->closed)
	{
		br_ssl_engine_context *eng = &t->sc.eng;
		unsigned char *buf;
		size_t len;
		int n;

		br_ssl_engine_close(eng);

		while(br_ssl_engine_current_state(eng) & BR_SSL_SENDREC)
		{
			buf = br_ssl_engine_sendrec_buf(eng, &len);
			n = net_send(t->sock, buf, len);
			if(n <= 0) break;
			br_ssl_engine_sendrec_ack(eng, (size_t)n);
		}
	}

	close(t->sock);

	/* The record buffers held keys and plaintext. */
	drop(t);
}

/* After pump(), a record still waiting to go out means the socket took
*  all it could: wait until it takes more. A record wanted means the engine
*  has nothing to work on until the server sends. Both can be true at once
*  -- BearSSL is full-duplex -- and then either is worth waking up for. */
int tls_wants(tls_conn *t)
{
	unsigned state;
	int events = 0;

	if(t->error != 0 || t->closed) return 0;

	state = br_ssl_engine_current_state(&t->sc.eng);
	if(state & BR_SSL_CLOSED) return 0;

	if(state & BR_SSL_SENDREC) events |= POLLOUT;
	if((state & BR_SSL_RECVREC) && !t->eof) events |= POLLIN;
	return events;
}

unsigned long tls_received(tls_conn *t)
{
	return t->raw_in;
}

/* ------------------------------------------------------------------ */
/* Saying what happened                                                */
/* ------------------------------------------------------------------ */

void tls_describe(tls_conn *t, char *buf, size_t len)
{
	const char *kx;
	const char *cipher;
	const char *curve;

	/* Only the suite, read in place: the whole parameter block would bring
	*  the master secret along onto the stack. */
	switch(t->sc.eng.session.cipher_suite)
	{
	case BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256:
		kx = "ECDHE-ECDSA"; cipher = "ChaCha20-Poly1305"; break;
	case BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256:
		kx = "ECDHE-RSA";   cipher = "ChaCha20-Poly1305"; break;
	case BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256:
		kx = "ECDHE-ECDSA"; cipher = "AES-128-GCM"; break;
	case BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256:
		kx = "ECDHE-RSA";   cipher = "AES-128-GCM"; break;
	case BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384:
		kx = "ECDHE-ECDSA"; cipher = "AES-256-GCM"; break;
	case BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384:
		kx = "ECDHE-RSA";   cipher = "AES-256-GCM"; break;
	default:
		kx = "?"; cipher = "?"; break;
	}

	switch(br_ssl_engine_get_ecdhe_curve(&t->sc.eng))
	{
	case BR_EC_curve25519: curve = "X25519"; break;
	case BR_EC_secp256r1:  curve = "P-256";  break;
	case BR_EC_secp384r1:  curve = "P-384";  break;
	case BR_EC_secp521r1:  curve = "P-521";  break;
	default:               curve = "?";      break;
	}

	snprintf(buf, len, "TLS 1.2, %s, %s, %s", kx, cipher, curve);
}

/* A TLS alert the server sent, by number (RFC 5246, 7.2). Only the ones a
*  client actually meets are named. */
static const char *alert_text(int alert)
{
	switch(alert)
	{
	case 40:  return "the server found nothing in common with this client "
	                 "(handshake failure: no shared cipher, curve or version)";
	case 42:
	case 43:
	case 44:
	case 45:
	case 46:  return "the server rejected something about the certificates";
	case 47:  return "the server rejected a value in the handshake "
	                 "(illegal parameter)";
	case 48:  return "the server does not trust what it was shown "
	                 "(unknown CA)";
	case 70:  return "the server does not speak TLS 1.2 "
	                 "(protocol version)";
	case 71:  return "the server wants stronger security than this client "
	                 "offers (insufficient security)";
	case 80:  return "the server failed internally (internal error)";
	case 112: return "the server does not know the name it was asked for "
	                 "(unrecognized name)";
	default:  return 0;
	}
}

const char *tls_strerror(int err)
{
	static char other[96];
	const char *s;
	int e;

	if(err == TLS_ENOMEM) return "there is no memory left for a TLS connection";
	if(!TLS_IS_ERROR(err)) return 0;

	e = -err - TLS_ERROR_BASE;

	if(e >= BR_ERR_RECV_FATAL_ALERT && e < BR_ERR_SEND_FATAL_ALERT)
	{
		s = alert_text(e - BR_ERR_RECV_FATAL_ALERT);
		if(s != 0) return s;

		snprintf(other, sizeof(other),
		         "the server broke off the connection (TLS alert %d)",
		         e - BR_ERR_RECV_FATAL_ALERT);
		return other;
	}

	if(e >= BR_ERR_SEND_FATAL_ALERT)
	{
		snprintf(other, sizeof(other),
		         "this side broke off the connection (TLS alert %d)",
		         e - BR_ERR_SEND_FATAL_ALERT);
		return other;
	}

	switch(e)
	{
	/* --- the certificate ------------------------------------------- */
	case BR_ERR_X509_NOT_TRUSTED:
		return "the certificate is not signed by any authority this "
		       "machine trusts (unknown issuer, or self-signed)";
	case BR_ERR_X509_EXPIRED:
		return "the certificate has expired, or is not valid yet -- or "
		       "this machine's clock is wrong";
	case BR_ERR_X509_BAD_SERVER_NAME:
		return "the certificate was issued for a different name "
		       "(host name mismatch)";
	case BR_ERR_X509_TIME_UNKNOWN:
		return "the clock is not set, so the certificate's dates cannot "
		       "be checked";
	case BR_ERR_X509_BAD_SIGNATURE:
		return "a signature in the certificate chain does not verify";
	case BR_ERR_X509_NOT_CA:
		return "a certificate in the chain signs others without being "
		       "allowed to (not a CA)";
	case BR_ERR_X509_FORBIDDEN_KEY_USAGE:
		return "the certificate's key is not allowed to be used for this";
	case BR_ERR_X509_WEAK_PUBLIC_KEY:
		return "the certificate's key is too short to be trusted";
	case BR_ERR_X509_CRITICAL_EXTENSION:
		return "the certificate has a critical extension this client "
		       "does not understand";
	case BR_ERR_X509_DN_MISMATCH:
		return "the certificate chain is out of order or incomplete";
	case BR_ERR_X509_EMPTY_CHAIN:
		return "the server sent no certificate";
	case BR_ERR_X509_UNSUPPORTED:
	case BR_ERR_X509_WRONG_KEY_TYPE:
		return "the certificate uses an algorithm this client does not have";
	case BR_ERR_X509_LIMIT_EXCEEDED:
		return "the certificate chain is too long";

	/* --- the handshake ---------------------------------------------- */
	case BR_ERR_UNSUPPORTED_VERSION:
	case BR_ERR_BAD_VERSION:
		return "the server chose a TLS version other than 1.2";
	case BR_ERR_BAD_CIPHER_SUITE:
		return "the server chose a cipher this client did not offer";
	case BR_ERR_INVALID_ALGORITHM:
		return "the server signed with an algorithm this client does not "
		       "have";
	case BR_ERR_BAD_SIGNATURE:
		return "the server's signature on the handshake does not verify";
	case BR_ERR_WRONG_KEY_USAGE:
		return "the server's key is not allowed to be used this way";
	case BR_ERR_NO_RANDOM:
		return "no random numbers to start the handshake with";
	case BR_ERR_BAD_MAC:
		return "a record failed its integrity check -- the data was "
		       "changed on the way";
	case BR_ERR_IO:
		return "the connection ended in the middle of the conversation";
	case BR_ERR_BAD_PARAM:
		return "there is no host name to check the certificate against";
	default:
		break;
	}

	if(e >= BR_ERR_X509_INVALID_VALUE && e <= BR_ERR_X509_BAD_TIME)
		return "the certificate could not be read (malformed)";

	snprintf(other, sizeof(other),
	         "the TLS conversation failed (BearSSL error %d)", e);
	return other;
}
