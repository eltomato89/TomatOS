/* TomatOS - SSH library: the packet ciphers
*  Desc: chacha20-poly1305@openssh.com and aes128-gcm@openssh.com /
*        aes256-gcm@openssh.com, the three AEAD ciphers OpenSSH offers
*        first, and nothing else.
*
*  Both kinds authenticate as they encrypt, so there is no separate MAC to
*  negotiate or get wrong, and both are what every OpenSSH since 6.5 (2014)
*  prefers. The older encrypt-and-MAC modes (aes-ctr with hmac-sha2) are left
*  out: they are only ever chosen against servers that have neither of
*  these, which OpenSSH-based servers never are.
*
*  ------------------------------------------------------------------------
*  chacha20-poly1305@openssh.com (OpenSSH's PROTOCOL.chacha20poly1305)
*  ------------------------------------------------------------------------
*  Not RFC 8439's AEAD, although it is made of the same two primitives, and
*  the differences are the whole difficulty:
*
*    - 64 bytes of key from the exchange make TWO keys. The first 32 bytes
*      are K_2, the main key; the second 32 are K_1, used for nothing but
*      the four byte packet length. (The names are backwards from the
*      order; that is how the document names them.)
*    - The nonce is the packet sequence number, 64 bits big-endian, with
*      the ORIGINAL ChaCha20's 64-bit nonce and 64-bit block counter -- not
*      the IETF 96/32 split.
*    - The length is encrypted with K_1 at block counter 0. The Poly1305 key
*      is the first 32 bytes of K_2's keystream at block counter 0, and the
*      packet after the length is encrypted with K_2 from block counter 1.
*    - The tag is Poly1305 over the encrypted length and the encrypted
*      packet, straight -- no padding to 16 and no lengths at the end, which
*      RFC 8439 has.
*
*  The reader has to decrypt the length before it can know where the packet
*  ends, and so before it can check the tag; the length is then checked
*  against the limits and nothing else is believed until the tag is.
*
*  This file takes both halves from Monocypher: crypto_chacha20_djb() is
*  exactly the original ChaCha20 with a 64-bit nonce and counter, and
*  crypto_poly1305() is the bare one-time authenticator. BearSSL has
*  ChaCha20 too, but its Poly1305 exists only inside br_poly1305_ctmul_run(),
*  which IS the RFC 8439 construction and cannot be made to compute
*  OpenSSH's tag. Both of Monocypher's are constant-time.
*
*  ------------------------------------------------------------------------
*  aes128-gcm / aes256-gcm (RFC 5647, as OpenSSH names them)
*  ------------------------------------------------------------------------
*  The packet length is sent in clear and is the additional authenticated
*  data; the rest is encrypted. The 12 byte nonce comes from the exchange
*  (the "IV") as a 4 byte fixed field and an 8 byte invocation counter that
*  goes up by one per packet. BearSSL's constant-time AES ("ct", bitsliced,
*  for 32-bit machines; there is no AES-NI here, BR_AES_X86NI=0) in CTR
*  mode under its GCM, with the constant-time 32-bit GHASH.
*/
#include <string.h>

#include "monocypher.h"
#include "ssh_int.h"

static const struct
{
	const char *name;
	int         alg;
} cipher_names[] =
{
	{ "chacha20-poly1305@openssh.com", SSH_CIPHER_CHACHA },
	{ "aes128-gcm@openssh.com",        SSH_CIPHER_AES128 },
	{ "aes256-gcm@openssh.com",        SSH_CIPHER_AES256 },
};

int cipher_by_name(const char *name, size_t len)
{
	size_t i;

	for(i = 0; i < sizeof(cipher_names) / sizeof(cipher_names[0]); i++)
		if(strlen(cipher_names[i].name) == len &&
		   memcmp(cipher_names[i].name, name, len) == 0)
			return cipher_names[i].alg;
	return -1;
}

const char *cipher_name(int alg)
{
	size_t i;

	for(i = 0; i < sizeof(cipher_names) / sizeof(cipher_names[0]); i++)
		if(cipher_names[i].alg == alg) return cipher_names[i].name;
	return "none";
}

size_t cipher_key_len(int alg)
{
	switch(alg)
	{
	case SSH_CIPHER_CHACHA: return 64;
	case SSH_CIPHER_AES128: return 16;
	case SSH_CIPHER_AES256: return 32;
	default:                return 0;
	}
}

size_t cipher_iv_len(int alg)
{
	return (alg == SSH_CIPHER_AES128 || alg == SSH_CIPHER_AES256) ? 12 : 0;
}

/* The padding rule: with no cipher (the first exchange) the whole packet,
*  length included, is a multiple of 8. With an AEAD cipher the length field
*  is left out of the sum -- it is not part of what is encrypted as blocks --
*  and the rest is a multiple of 8 (ChaCha20, a stream cipher, takes
*  OpenSSH's 8) or of AES's 16. transport.c applies that. */
size_t cipher_block(int alg)
{
	return (alg == SSH_CIPHER_AES128 || alg == SSH_CIPHER_AES256) ? 16 : 8;
}

size_t cipher_tag(int alg)
{
	return alg == SSH_CIPHER_NONE ? 0 : 16;
}

void cipher_init(ssh_cipher *c, int alg, const unsigned char *key,
                 const unsigned char *iv)
{
	ssh_wipe(c, sizeof(*c));
	c->alg = alg;
	memcpy(c->key, key, cipher_key_len(alg));
	if(cipher_iv_len(alg)) memcpy(c->iv, iv, 12);
	if(alg == SSH_CIPHER_AES128 || alg == SSH_CIPHER_AES256)
	{
		/* The GCM context keeps a pointer to the AES context: both live
		*  in this struct, which stays where it is for the connection's
		*  life. */
		br_aes_ct_ctr_init(&c->aes, c->key, cipher_key_len(alg));
		br_gcm_init(&c->gcm, &c->aes.vtable, br_ghash_ctmul32);
	}
}

void cipher_wipe(ssh_cipher *c)
{
	ssh_wipe(c, sizeof(*c));
}

/* The 64-bit nonce of chacha20-poly1305@openssh.com: the sequence number,
*  big-endian, in 8 bytes. */
static void chacha_nonce(unsigned char n[8], uint32_t seq)
{
	memset(n, 0, 4);
	put_u32(n + 4, seq);
}

/* The one-time Poly1305 key: K_2's keystream block 0. */
static void chacha_polykey(const ssh_cipher *c, const unsigned char n[8],
                           unsigned char pk[32])
{
	static const unsigned char zero[32];

	crypto_chacha20_djb(pk, zero, 32, c->key, n, 0);
}

/* AES-GCM's invocation counter: the last 8 bytes of the nonce, big-endian,
*  plus one after every packet (RFC 5647 section 7.1). */
static void gcm_next(ssh_cipher *c)
{
	int i;

	for(i = 11; i >= 4; i--)
		if(++c->iv[i] != 0) break;
}

void cipher_seal(ssh_cipher *c, uint32_t seq, unsigned char *pkt, size_t len)
{
	unsigned char n[8], pk[32];

	switch(c->alg)
	{
	case SSH_CIPHER_CHACHA:
		chacha_nonce(n, seq);
		crypto_chacha20_djb(pkt, pkt, 4, c->key + 32, n, 0);
		crypto_chacha20_djb(pkt + 4, pkt + 4, len, c->key, n, 1);
		chacha_polykey(c, n, pk);
		crypto_poly1305(pkt + 4 + len, pkt, 4 + len, pk);
		ssh_wipe(pk, sizeof(pk));
		break;

	case SSH_CIPHER_AES128:
	case SSH_CIPHER_AES256:
		br_gcm_reset(&c->gcm, c->iv, 12);
		br_gcm_aad_inject(&c->gcm, pkt, 4);
		br_gcm_flip(&c->gcm);
		br_gcm_run(&c->gcm, 1, pkt + 4, len);
		br_gcm_get_tag(&c->gcm, pkt + 4 + len);
		gcm_next(c);
		break;

	default:
		break;
	}
}

uint32_t cipher_length(ssh_cipher *c, uint32_t seq, const unsigned char *pkt)
{
	unsigned char n[8], b[4];

	if(c->alg != SSH_CIPHER_CHACHA) return get_u32(pkt);
	chacha_nonce(n, seq);
	crypto_chacha20_djb(b, pkt, 4, c->key + 32, n, 0);
	return get_u32(b);
}

int cipher_open(ssh_cipher *c, uint32_t seq, unsigned char *pkt, size_t len)
{
	unsigned char n[8], pk[32], tag[16];
	int bad;

	switch(c->alg)
	{
	case SSH_CIPHER_CHACHA:
		chacha_nonce(n, seq);
		chacha_polykey(c, n, pk);
		crypto_poly1305(tag, pkt, 4 + len, pk);
		ssh_wipe(pk, sizeof(pk));
		bad = crypto_verify16(tag, pkt + 4 + len);
		if(bad) return -1;
		crypto_chacha20_djb(pkt, pkt, 4, c->key + 32, n, 0);
		crypto_chacha20_djb(pkt + 4, pkt + 4, len, c->key, n, 1);
		return 0;

	case SSH_CIPHER_AES128:
	case SSH_CIPHER_AES256:
		/* GCM checks the tag over the ciphertext, so decrypting first and
		*  checking after is the order BearSSL's interface has; nothing of
		*  the plaintext is used when the check fails. */
		br_gcm_reset(&c->gcm, c->iv, 12);
		br_gcm_aad_inject(&c->gcm, pkt, 4);
		br_gcm_flip(&c->gcm);
		br_gcm_run(&c->gcm, 0, pkt + 4, len);
		if(!br_gcm_check_tag(&c->gcm, pkt + 4 + len))
		{
			ssh_wipe(pkt + 4, len);
			return -1;
		}
		gcm_next(c);
		return 0;

	default:
		return 0;
	}
}
