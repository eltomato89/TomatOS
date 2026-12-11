/* TomatOS - SSH library: keys
*  Desc: Public keys of three types, Ed25519 private keys, signatures,
*        fingerprints, and the files keys live in: OpenSSH's private key
*        format, .pub lines, known_hosts.
*
*  ------------------------------------------------------------------------
*  What is understood
*  ------------------------------------------------------------------------
*  To VERIFY: ssh-ed25519 (Monocypher, RFC 8032), rsa-sha2-256 and
*  rsa-sha2-512 (RFC 8332; BearSSL's i31 RSA, PKCS#1 v1.5), and
*  ecdsa-sha2-nistp256 (RFC 5656; BearSSL's i31 ECDSA on its constant-time
*  P-256). Those are the host keys a server can have; a client that can
*  check all of them can talk to any server OpenSSH has set up since 2014.
*  The old "ssh-rsa" signature, RSA with SHA-1, is not accepted: OpenSSH
*  switched it off by default in 8.8, and SHA-1 is broken for this use.
*
*  To SIGN: Ed25519 only. The keys TomatOS makes are Ed25519, as are the
*  keys ssh-keygen makes by default; a 32 byte seed is the whole secret,
*  signing is deterministic (no per-signature random number to get wrong),
*  and the arithmetic is fast on a 32-bit machine.
*
*  ------------------------------------------------------------------------
*  The private key file (OpenSSH's PROTOCOL.key)
*  ------------------------------------------------------------------------
*      -----BEGIN OPENSSH PRIVATE KEY-----
*      base64 of:
*        "openssh-key-v1" and a zero byte
*        string ciphername "none"     string kdfname "none"
*        string kdfoptions ""         uint32 number of keys, 1
*        string public key blob
*        string private section:
*          uint32 check, uint32 check     -- the same random number twice
*          string "ssh-ed25519"  string public key (32)
*          string private key (64: seed, then public key)
*          string comment
*          padding 1, 2, 3 ... up to a multiple of 8
*      -----END OPENSSH PRIVATE KEY-----
*
*  A key with a passphrase has a cipher (aes256-ctr) and a kdf (bcrypt) in
*  place of the two "none"s. bcrypt_pbkdf is Blowfish-based, and neither
*  library here has Blowfish; such a key is refused with SSH_E_ENCRYPTED
*  rather than half supported, and docs/ssh.md says how to take the
*  passphrase off on another machine. The two check numbers are what tells
*  a wrong passphrase from a right one -- for an unencrypted key they only
*  catch a broken file.
*/
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "monocypher.h"
#include "optional/monocypher-ed25519.h"
#include "ssh_int.h"

/* ------------------------------------------------------------------ */
/* Algorithms                                                          */
/* ------------------------------------------------------------------ */

static const struct
{
	const char *name;
	int         alg;
	int         type;
} hkalgs[] =
{
	{ "ssh-ed25519",         SSH_HKALG_ED25519,    SSH_KEY_ED25519    },
	{ "ecdsa-sha2-nistp256", SSH_HKALG_ECDSA_P256, SSH_KEY_ECDSA_P256 },
	{ "rsa-sha2-512",        SSH_HKALG_RSA_SHA512, SSH_KEY_RSA        },
	{ "rsa-sha2-256",        SSH_HKALG_RSA_SHA256, SSH_KEY_RSA        },
};
#define HKALGS (sizeof(hkalgs) / sizeof(hkalgs[0]))

int hkalg_by_name(const char *name, size_t len)
{
	size_t i;

	for(i = 0; i < HKALGS; i++)
		if(strlen(hkalgs[i].name) == len && memcmp(hkalgs[i].name, name, len) == 0)
			return hkalgs[i].alg;
	return -1;
}

const char *hkalg_name(int alg)
{
	size_t i;

	for(i = 0; i < HKALGS; i++)
		if(hkalgs[i].alg == alg) return hkalgs[i].name;
	return "none";
}

int hkalg_key_type(int alg)
{
	size_t i;

	for(i = 0; i < HKALGS; i++)
		if(hkalgs[i].alg == alg) return hkalgs[i].type;
	return 0;
}

static const char *key_type_names[] = { 0, "ssh-ed25519", "ssh-rsa",
                                        "ecdsa-sha2-nistp256" };

static int key_type_by_name(const char *name, size_t len)
{
	int t;

	for(t = 1; t <= 3; t++)
		if(strlen(key_type_names[t]) == len &&
		   memcmp(key_type_names[t], name, len) == 0)
			return t;
	return 0;
}

const char *ssh_pubkey_type_name(const ssh_pubkey *k)
{
	return (k->type >= 1 && k->type <= 3) ? key_type_names[k->type] : "unknown";
}

const char *ssh_pubkey_short_name(const ssh_pubkey *k)
{
	switch(k->type)
	{
	case SSH_KEY_ED25519:    return "ED25519";
	case SSH_KEY_RSA:        return "RSA";
	case SSH_KEY_ECDSA_P256: return "ECDSA";
	default:                 return "UNKNOWN";
	}
}

/* ------------------------------------------------------------------ */
/* Public keys                                                         */
/* ------------------------------------------------------------------ */

/* The numbers of an RSA key, pointing into its blob. */
static int rsa_parts(const ssh_pubkey *k, br_rsa_public_key *pk)
{
	ssh_rbuf r;
	size_t n;

	rb_init(&r, k->blob, k->len);
	rb_string(&r, &n);
	pk->e = (unsigned char *)rb_mpint(&r, &pk->elen);
	pk->n = (unsigned char *)rb_mpint(&r, &pk->nlen);
	return (r.err || r.len != 0) ? -1 : 0;
}

int ssh_pubkey_from_blob(ssh_pubkey *k, const unsigned char *blob, size_t len)
{
	ssh_rbuf r;
	const unsigned char *name, *p;
	size_t nlen, plen;
	int type;

	if(len > SSH_KEYBLOB_MAX) return SSH_E_KEYTYPE;
	rb_init(&r, blob, len);
	name = rb_string(&r, &nlen);
	type = key_type_by_name((const char *)name, nlen);
	if(r.err) return SSH_E_KEY;
	if(type == 0) return SSH_E_KEYTYPE;

	switch(type)
	{
	case SSH_KEY_ED25519:
		rb_string(&r, &plen);
		if(plen != 32) r.err = 1;
		break;

	case SSH_KEY_RSA:
		rb_mpint(&r, &plen);                  /* e */
		if(plen == 0 || plen > 8) r.err = 1;
		rb_mpint(&r, &plen);                  /* n */
		/* OpenSSH's floor is 1024 bits; BearSSL's i31 ceiling is 4096
		*  (BR_MAX_RSA_SIZE), and a larger key could never be checked. */
		if(plen < 128 || plen > 512) r.err = 1;
		break;

	case SSH_KEY_ECDSA_P256:
		p = rb_string(&r, &plen);
		if(plen != 8 || memcmp(p, "nistp256", 8) != 0) r.err = 1;
		p = rb_string(&r, &plen);
		if(plen != 65 || p[0] != 0x04) r.err = 1;
		break;
	}
	if(r.err || r.len != 0) return SSH_E_KEY;

	k->type = type;
	k->len  = len;
	memmove(k->blob, blob, len);
	return 0;
}

int ssh_pubkey_bits(const ssh_pubkey *k)
{
	br_rsa_public_key pk;
	int bits;
	unsigned char top;

	if(k->type != SSH_KEY_RSA) return 256;
	if(rsa_parts(k, &pk) != 0 || pk.nlen == 0) return 0;
	bits = (int)pk.nlen * 8;
	for(top = pk.n[0]; !(top & 0x80); top <<= 1) bits--;
	return bits;
}

int ssh_pubkey_equal(const ssh_pubkey *a, const ssh_pubkey *b)
{
	return a->type == b->type && a->len == b->len &&
	       memcmp(a->blob, b->blob, a->len) == 0;
}

void ssh_pubkey_fingerprint(const ssh_pubkey *k, char *out, size_t cap)
{
	br_sha256_context h;
	unsigned char d[32];

	br_sha256_init(&h);
	br_sha256_update(&h, k->blob, k->len);
	br_sha256_out(&h, d);
	if(cap < SSH_FINGERPRINT_LEN)
	{
		if(cap) out[0] = 0;
		return;
	}
	memcpy(out, "SHA256:", 7);
	b64_encode(d, 32, out + 7, cap - 7, 0);
}

/* The Ed25519 public key inside a blob. */
static const unsigned char *ed25519_point(const ssh_pubkey *k)
{
	return k->blob + 4 + 11 + 4;
}

static void ed25519_blob(ssh_pubkey *k, const unsigned char pub[32])
{
	ssh_wbuf w;

	wb_init(&w, k->blob, sizeof(k->blob));
	wb_cstring(&w, "ssh-ed25519");
	wb_string(&w, pub, 32);
	k->type = SSH_KEY_ED25519;
	k->len  = w.len;
}

/* ------------------------------------------------------------------ */
/* Signatures                                                          */
/* ------------------------------------------------------------------ */

int ssh_key_sign(const ssh_privkey *k, const void *data, size_t len,
                 unsigned char *sig, size_t cap)
{
	unsigned char s[64];
	ssh_wbuf w;

	if(k->pub.type != SSH_KEY_ED25519) return SSH_E_KEYTYPE;
	crypto_ed25519_sign(s, k->secret, data, len);
	wb_init(&w, sig, cap);
	wb_cstring(&w, "ssh-ed25519");
	wb_string(&w, s, 64);
	return w.err ? SSH_E_ARG : (int)w.len;
}

/* RSA: the signature is the modulus' length (a shorter one is a number
*  that happens to have leading zeros, and OpenSSH accepts it padded); the
*  public operation recovers the hash inside the PKCS#1 v1.5 padding with
*  the hash's OID checked by BearSSL; the hash is compared here. */
static int verify_rsa(const ssh_pubkey *k, int sha512,
                      const unsigned char *s, size_t slen,
                      const void *data, size_t len)
{
	br_rsa_public_key pk;
	unsigned char x[512], want[64], got[64];
	size_t hlen = sha512 ? 64 : 32;

	if(rsa_parts(k, &pk) != 0 || slen > pk.nlen || pk.nlen > sizeof(x))
		return SSH_E_SIGNATURE;
	memset(x, 0, pk.nlen - slen);
	memcpy(x + pk.nlen - slen, s, slen);

	if(sha512)
	{
		br_sha512_context h;

		br_sha512_init(&h);
		br_sha512_update(&h, data, len);
		br_sha512_out(&h, want);
		if(!br_rsa_i31_pkcs1_vrfy(x, pk.nlen, BR_HASH_OID_SHA512, 64, &pk, got))
			return SSH_E_SIGNATURE;
	}
	else
	{
		br_sha256_context h;

		br_sha256_init(&h);
		br_sha256_update(&h, data, len);
		br_sha256_out(&h, want);
		if(!br_rsa_i31_pkcs1_vrfy(x, pk.nlen, BR_HASH_OID_SHA256, 32, &pk, got))
			return SSH_E_SIGNATURE;
	}
	return ct_differ(want, got, hlen) ? SSH_E_SIGNATURE : 0;
}

/* ECDSA: the signature blob holds r and s as mpints (RFC 5656 3.1.2);
*  BearSSL's raw format is the two as 32 byte big-endian numbers. */
static int verify_ecdsa(const ssh_pubkey *k, const unsigned char *s,
                        size_t slen, const void *data, size_t len)
{
	ssh_rbuf r;
	const unsigned char *a, *b, *q;
	size_t alen, blen, qlen;
	unsigned char raw[64], hash[32];
	br_sha256_context h;
	br_ec_public_key pk;

	rb_init(&r, s, slen);
	a = rb_mpint(&r, &alen);
	b = rb_mpint(&r, &blen);
	if(r.err || r.len != 0 || alen > 32 || blen > 32) return SSH_E_SIGNATURE;
	memset(raw, 0, sizeof(raw));
	memcpy(raw + 32 - alen, a, alen);
	memcpy(raw + 64 - blen, b, blen);

	/* The point: the last string of the blob. */
	rb_init(&r, k->blob, k->len);
	rb_string(&r, &qlen);
	rb_string(&r, &qlen);
	q = rb_string(&r, &qlen);
	if(r.err) return SSH_E_SIGNATURE;

	br_sha256_init(&h);
	br_sha256_update(&h, data, len);
	br_sha256_out(&h, hash);

	pk.curve = BR_EC_secp256r1;
	pk.q     = (unsigned char *)q;
	pk.qlen  = qlen;
	return br_ecdsa_i31_vrfy_raw(&br_ec_p256_m31, hash, 32, &pk, raw, 64)
	       ? 0 : SSH_E_SIGNATURE;
}

int key_verify_alg(const ssh_pubkey *k, int hkalg,
                   const unsigned char *sig, size_t siglen,
                   const void *data, size_t len)
{
	ssh_rbuf r;
	const unsigned char *name, *s;
	size_t nlen, slen;

	rb_init(&r, sig, siglen);
	name = rb_string(&r, &nlen);
	s    = rb_string(&r, &slen);
	if(r.err || r.len != 0) return SSH_E_SIGNATURE;
	if(hkalg_by_name((const char *)name, nlen) != hkalg) return SSH_E_SIGNATURE;
	if(hkalg_key_type(hkalg) != k->type) return SSH_E_SIGNATURE;

	switch(hkalg)
	{
	case SSH_HKALG_ED25519:
		if(slen != 64) return SSH_E_SIGNATURE;
		return crypto_ed25519_check(s, ed25519_point(k), data, len) == 0
		       ? 0 : SSH_E_SIGNATURE;
	case SSH_HKALG_RSA_SHA256:
		return verify_rsa(k, 0, s, slen, data, len);
	case SSH_HKALG_RSA_SHA512:
		return verify_rsa(k, 1, s, slen, data, len);
	case SSH_HKALG_ECDSA_P256:
		return verify_ecdsa(k, s, slen, data, len);
	default:
		return SSH_E_SIGNATURE;
	}
}

int ssh_pubkey_verify(const ssh_pubkey *k, const unsigned char *sig,
                      size_t siglen, const void *data, size_t len)
{
	ssh_rbuf r;
	const unsigned char *name;
	size_t nlen;
	int alg;

	rb_init(&r, sig, siglen);
	name = rb_string(&r, &nlen);
	if(r.err) return SSH_E_SIGNATURE;
	alg = hkalg_by_name((const char *)name, nlen);
	if(alg < 0) return SSH_E_SIGNATURE;
	return key_verify_alg(k, alg, sig, siglen, data, len);
}

/* ------------------------------------------------------------------ */
/* Private keys                                                        */
/* ------------------------------------------------------------------ */

void ssh_key_wipe(ssh_privkey *k)
{
	ssh_wipe(k, sizeof(*k));
}

int ssh_key_generate(ssh_privkey *k, const char *comment)
{
	unsigned char seed[32], pub[32];

	memset(k, 0, sizeof(*k));
	if(getentropy(seed, sizeof(seed)) != 0) return SSH_E_ENTROPY;
	crypto_ed25519_key_pair(k->secret, pub, seed);   /* wipes seed */
	ed25519_blob(&k->pub, pub);
	if(comment)
	{
		strncpy(k->comment, comment, sizeof(k->comment) - 1);
		k->comment[sizeof(k->comment) - 1] = 0;
	}
	return 0;
}

static const char pk_begin[] = "-----BEGIN OPENSSH PRIVATE KEY-----";
static const char pk_end[]   = "-----END OPENSSH PRIVATE KEY-----";
static const char pk_magic[] = "openssh-key-v1";      /* and its NUL */

/* The binary form, before base64: at most 15 + 3 * 8 + 4 + 55 + the
*  private section (8 + 15 + 36 + 68 + 4 + comment + 7). */
#define PK_BIN_MAX   (400 + SSH_COMMENT_MAX)

int ssh_key_encode(const ssh_privkey *k, char *out, size_t cap)
{
	unsigned char bin[PK_BIN_MAX], sec[300 + SSH_COMMENT_MAX];
	char b64[(PK_BIN_MAX + 2) / 3 * 4 + 1];
	ssh_wbuf w, s;
	uint32_t check;
	size_t o, i;
	int n, rc = SSH_E_ARG;

	if(k->pub.type != SSH_KEY_ED25519) return SSH_E_KEYTYPE;
	if(getentropy(&check, sizeof(check)) != 0) return SSH_E_ENTROPY;

	wb_init(&s, sec, sizeof(sec));
	wb_u32(&s, check);
	wb_u32(&s, check);
	wb_cstring(&s, "ssh-ed25519");
	wb_string(&s, ed25519_point(&k->pub), 32);
	wb_string(&s, k->secret, 64);
	wb_cstring(&s, k->comment);
	for(i = 1; s.len % 8 != 0; i++) wb_u8(&s, (uint8_t)i);

	wb_init(&w, bin, sizeof(bin));
	wb_bytes(&w, pk_magic, sizeof(pk_magic));
	wb_cstring(&w, "none");
	wb_cstring(&w, "none");
	wb_cstring(&w, "");
	wb_u32(&w, 1);
	wb_string(&w, k->pub.blob, k->pub.len);
	wb_string(&w, sec, s.len);
	if(w.err || s.err) goto out;

	n = b64_encode(bin, w.len, b64, sizeof(b64), 1);
	if(n < 0) goto out;

	/* 70 characters a line, as ssh-keygen writes it. */
	o = 0;
	if(strlen(pk_begin) + 1 + (size_t)n + (size_t)n / 70 + 1 + strlen(pk_end) + 2 > cap)
		goto out;
	o += (size_t)sprintf(out + o, "%s\n", pk_begin);
	for(i = 0; i < (size_t)n; i += 70)
	{
		size_t m = (size_t)n - i < 70 ? (size_t)n - i : 70;

		memcpy(out + o, b64 + i, m);
		o += m;
		out[o++] = '\n';
	}
	o += (size_t)sprintf(out + o, "%s\n", pk_end);
	rc = (int)o;

out:
	ssh_wipe(bin, sizeof(bin));
	ssh_wipe(sec, sizeof(sec));
	ssh_wipe(b64, sizeof(b64));
	return rc;
}

/* memmem(), which newlib only declares for _GNU_SOURCE. */
static const char *find(const char *hay, size_t len, const char *needle)
{
	size_t n = strlen(needle), i;

	for(i = 0; i + n <= len; i++)
		if(memcmp(hay + i, needle, n) == 0) return hay + i;
	return 0;
}

int ssh_key_decode(const char *text, size_t len, ssh_privkey *k)
{
	unsigned char bin[2048];
	const char *b, *e;
	ssh_rbuf r, s;
	const unsigned char *p, *sec, *pub, *priv, *cname, *kname;
	size_t plen, slen, publen, privlen, clen, klen, i;
	uint32_t c1, c2;
	int n, rc = SSH_E_KEY;

	memset(k, 0, sizeof(*k));

	b = find(text, len, pk_begin);
	if(b == 0) return SSH_E_KEY;
	b += strlen(pk_begin);
	e = find(b, len - (size_t)(b - text), pk_end);
	if(e == 0) return SSH_E_KEY;

	n = b64_decode(b, (size_t)(e - b), bin, sizeof(bin));
	if(n < (int)sizeof(pk_magic) || memcmp(bin, pk_magic, sizeof(pk_magic)) != 0)
		goto out;

	rb_init(&r, bin + sizeof(pk_magic), (size_t)n - sizeof(pk_magic));
	cname = rb_string(&r, &clen);          /* cipher */
	kname = rb_string(&r, &klen);          /* kdf */
	rb_string(&r, &plen);                  /* kdf options */
	if(rb_u32(&r) != 1) r.err = 1;
	p   = rb_string(&r, &plen);            /* public key */
	sec = rb_string(&r, &slen);            /* private section */
	if(r.err) goto out;
	if(clen != 4 || memcmp(cname, "none", 4) != 0 ||
	   klen != 4 || memcmp(kname, "none", 4) != 0)
	{
		rc = SSH_E_ENCRYPTED;
		goto out;
	}
	rc = ssh_pubkey_from_blob(&k->pub, p, plen);
	if(rc != 0) goto out;
	rc = SSH_E_KEY;
	if(k->pub.type != SSH_KEY_ED25519)
	{
		rc = SSH_E_KEYTYPE;
		goto out;
	}

	rb_init(&s, sec, slen);
	c1 = rb_u32(&s);
	c2 = rb_u32(&s);
	kname = rb_string(&s, &klen);
	pub   = rb_string(&s, &publen);
	priv  = rb_string(&s, &privlen);
	rb_cstring(&s, k->comment, sizeof(k->comment));
	if(s.err || c1 != c2) goto out;
	if(klen != 11 || memcmp(kname, "ssh-ed25519", 11) != 0 ||
	   publen != 32 || privlen != 64) goto out;
	/* The public key three times over: in the blob, in the section, and as
	*  the second half of the private key. They must agree. */
	if(memcmp(pub, ed25519_point(&k->pub), 32) != 0 ||
	   memcmp(priv + 32, pub, 32) != 0) goto out;
	for(i = 0; i < s.len; i++)
		if(s.p[i] != (unsigned char)(i + 1)) goto out;
	memcpy(k->secret, priv, 64);
	rc = 0;

out:
	ssh_wipe(bin, sizeof(bin));
	if(rc != 0) ssh_key_wipe(k);
	return rc;
}

/* A whole small file into a buffer. Returns the length or -errno. */
static int read_file(const char *path, char *buf, size_t cap)
{
	FILE *f = fopen(path, "rb");
	size_t n;

	if(f == 0) return -errno;
	n = fread(buf, 1, cap - 1, f);
	if(ferror(f))
	{
		int e = errno;

		fclose(f);
		return -(e ? e : EIO);
	}
	fclose(f);
	buf[n] = 0;
	return (int)n;
}

static int write_file(const char *path, const char *buf, size_t len)
{
	FILE *f = fopen(path, "wb");
	int e = 0;

	if(f == 0) return -errno;
	if(fwrite(buf, 1, len, f) != len) e = errno ? errno : EIO;
	if(fclose(f) != 0 && e == 0) e = errno ? errno : EIO;
	return -e;
}

int ssh_key_load(const char *path, ssh_privkey *k)
{
	char text[4096];
	int n, rc;

	n = read_file(path, text, sizeof(text));
	if(n < 0) return n;
	rc = ssh_key_decode(text, (size_t)n, k);
	ssh_wipe(text, sizeof(text));
	return rc;
}

int ssh_key_save(const char *path, const ssh_privkey *k)
{
	char text[1024];
	int n, rc;

	n = ssh_key_encode(k, text, sizeof(text));
	if(n < 0) return n;
	rc = write_file(path, text, (size_t)n);
	ssh_wipe(text, sizeof(text));
	return rc;
}

/* ------------------------------------------------------------------ */
/* Public key lines                                                    */
/* ------------------------------------------------------------------ */

static const char *skip_blank(const char *p)
{
	while(*p == ' ' || *p == '\t') p++;
	return p;
}

static size_t token_len(const char *p)
{
	size_t n = 0;

	while(p[n] && p[n] != ' ' && p[n] != '\t' && p[n] != '\r' && p[n] != '\n')
		n++;
	return n;
}

/* "type base64", the base64 checked against the type. */
static int parse_key_at(const char *p, ssh_pubkey *k, const char **rest)
{
	unsigned char blob[SSH_KEYBLOB_MAX];
	size_t tlen, blen;
	int type, n, rc;

	p = skip_blank(p);
	tlen = token_len(p);
	type = key_type_by_name(p, tlen);
	if(type == 0) return SSH_E_KEYTYPE;
	p = skip_blank(p + tlen);
	blen = token_len(p);
	n = b64_decode(p, blen, blob, sizeof(blob));
	if(n < 0) return SSH_E_KEY;
	rc = ssh_pubkey_from_blob(k, blob, (size_t)n);
	if(rc != 0) return rc;
	if(k->type != type) return SSH_E_KEY;
	if(rest) *rest = skip_blank(p + blen);
	return 0;
}

/* An authorized_keys line may start with options -- 'from="x,y",no-pty' --
*  which are one token as long as blanks inside double quotes are counted
*  as part of it. Tried when the line does not start with a key type. */
int ssh_pubkey_parse(const char *line, ssh_pubkey *k, const char **rest)
{
	const char *p = skip_blank(line);
	int rc, quoted = 0;

	rc = parse_key_at(p, k, rest);
	if(rc != SSH_E_KEYTYPE) return rc;

	for(; *p; p++)
	{
		if(*p == '\\' && p[1]) { p++; continue; }
		if(*p == '"') quoted = !quoted;
		else if(!quoted && (*p == ' ' || *p == '\t')) break;
	}
	if(*p == 0) return SSH_E_KEYTYPE;
	return parse_key_at(p, k, rest);
}

int ssh_pubkey_format(const ssh_pubkey *k, const char *comment,
                      char *out, size_t cap)
{
	const char *name = ssh_pubkey_type_name(k);
	size_t o = strlen(name);
	int n;

	if(o + 2 > cap) return SSH_E_ARG;
	memcpy(out, name, o);
	out[o++] = ' ';
	n = b64_encode(k->blob, k->len, out + o, cap - o, 1);
	if(n < 0) return SSH_E_ARG;
	o += (size_t)n;
	if(comment && comment[0])
	{
		size_t c = strlen(comment);

		if(o + 1 + c + 2 > cap) return SSH_E_ARG;
		out[o++] = ' ';
		memcpy(out + o, comment, c);
		o += c;
	}
	if(o + 2 > cap) return SSH_E_ARG;
	out[o++] = '\n';
	out[o] = 0;
	return (int)o;
}

int ssh_pubkey_load(const char *path, ssh_pubkey *k, char *comment, size_t clen)
{
	char text[2048];
	const char *rest, *line;
	int n, rc = SSH_E_KEY;

	n = read_file(path, text, sizeof(text));
	if(n < 0) return n;
	for(line = text; *line; )
	{
		const char *end = strchr(line, '\n');

		if(end == 0) end = line + strlen(line);
		line = skip_blank(line);
		if(*line != '#' && line < end)
		{
			char save = *end;

			*(char *)end = 0;
			rc = ssh_pubkey_parse(line, k, &rest);
			if(rc == 0 && comment && clen)
			{
				size_t c = strcspn(rest, "\r\n");

				if(c >= clen) c = clen - 1;
				memcpy(comment, rest, c);
				comment[c] = 0;
			}
			*(char *)end = save;
			if(rc == 0) return 0;
		}
		line = *end ? end + 1 : end;
	}
	return rc;
}

int ssh_pubkey_save(const char *path, const ssh_pubkey *k, const char *comment)
{
	char text[1600];
	int n = ssh_pubkey_format(k, comment, text, sizeof(text));

	if(n < 0) return n;
	return write_file(path, text, (size_t)n);
}

/* ------------------------------------------------------------------ */
/* Known hosts                                                         */
/* ------------------------------------------------------------------ */

/* How a host is written in known_hosts: the name, or "[name]:port". */
static void host_pattern(char *out, size_t cap, const char *host, int port)
{
	if(port == 22 || port <= 0)
		snprintf(out, cap, "%s", host);
	else
		snprintf(out, cap, "[%s]:%d", host, port);
}

/* Whether the comma-separated names of a line include want. Host names
*  are compared without regard to case, as DNS does. */
static int names_match(const char *names, size_t len, const char *want)
{
	size_t n = strlen(want), i = 0;

	while(i < len)
	{
		size_t j = i;

		while(j < len && names[j] != ',') j++;
		if(j - i == n && strncasecmp(names + i, want, n) == 0) return 1;
		i = j + 1;
	}
	return 0;
}

/* A line of known_hosts, if it is for host: its key into *k, 1. 0 for a
*  line about something else, a comment, or one that cannot be read. */
static int known_line(const char *line, const char *pattern, ssh_pubkey *k)
{
	const char *p = skip_blank(line);
	size_t n;

	if(*p == '#' || *p == '@' || *p == '|' || *p == 0 || *p == '\n') return 0;
	n = token_len(p);
	if(!names_match(p, n, pattern)) return 0;
	return parse_key_at(p + n, k, 0) == 0;
}

/* The lines can be long (an RSA key of 4096 bits is 720 characters); one
*  buffer of the size of the longest key line there can be, static rather
*  than on the stack. */
static char kh_line[2048];
static ssh_pubkey kh_key;

int ssh_known_host(const char *path, const char *host, int port,
                   const ssh_pubkey *k, int *line)
{
	char pattern[300];
	FILE *f;
	int no = 0, other = 0, result = SSH_HOST_UNKNOWN;

	host_pattern(pattern, sizeof(pattern), host, port);
	f = fopen(path, "r");
	if(f == 0) return SSH_HOST_UNKNOWN;
	while(fgets(kh_line, sizeof(kh_line), f))
	{
		no++;
		if(!known_line(kh_line, pattern, &kh_key)) continue;
		if(kh_key.type != k->type)
		{
			if(other == 0) other = no;
			continue;
		}
		if(ssh_pubkey_equal(&kh_key, k))
		{
			result = SSH_HOST_KNOWN;
			break;
		}
		/* A different key of the same type: unless a later line has the
		*  right one (a key that was replaced and appended), this is the
		*  warning. */
		if(result == SSH_HOST_UNKNOWN)
		{
			result = SSH_HOST_CHANGED;
			if(line) *line = no;
		}
	}
	fclose(f);
	if(result == SSH_HOST_UNKNOWN && other)
	{
		result = SSH_HOST_OTHER;
		if(line) *line = other;
	}
	return result;
}

int ssh_known_host_type(const char *path, const char *host, int port)
{
	char pattern[300];
	FILE *f;
	int type = 0;

	host_pattern(pattern, sizeof(pattern), host, port);
	f = fopen(path, "r");
	if(f == 0) return 0;
	while(fgets(kh_line, sizeof(kh_line), f))
		if(known_line(kh_line, pattern, &kh_key))
		{
			type = kh_key.type;
			break;
		}
	fclose(f);
	return type;
}

int ssh_known_host_add(const char *path, const char *host, int port,
                       const ssh_pubkey *k)
{
	char pattern[300];
	FILE *f;
	int n, e = 0;

	host_pattern(pattern, sizeof(pattern), host, port);
	n = ssh_pubkey_format(k, 0, kh_line, sizeof(kh_line));
	if(n < 0) return n;
	f = fopen(path, "a");
	if(f == 0) return -errno;
	if(fprintf(f, "%s %s", pattern, kh_line) < 0) e = errno ? errno : EIO;
	if(fclose(f) != 0 && e == 0) e = errno ? errno : EIO;
	return -e;
}
