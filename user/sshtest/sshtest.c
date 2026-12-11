/* TomatOS - sshtest: the cryptography SSH rests on, against published vectors
*  Desc: Runs at the console (and in the smoke test, tools/smoke_steps/sshc.py)
*        and prints one line per check and "sshtest: OK" when all pass.
*
*  SSH on TomatOS (v0.10) is written here, on two vendored libraries:
*  BearSSL for the key exchange, AES-GCM, the hashes and the RSA and ECDSA
*  checks, Monocypher for Ed25519 and ChaCha20-Poly1305
*  (third_party/monocypher/TOMATOS.txt). Nothing about a connection to a
*  real server can tell a wrong signature from a wrong exchange hash from a
*  wrong cipher -- they all end in "connection closed" -- so each piece is
*  checked here first, on its own:
*
*    ed25519     RFC 8032 section 7.1, test 1: Monocypher's Ed25519 is the
*                SHA-512 one SSH speaks, not the main file's BLAKE2b one.
*    x25519      RFC 7748 section 6.1: both public keys and the shared
*                secret, through BearSSL's br_ec_c25519_m31.
*    chacha      one chacha20-poly1305@openssh.com packet, sealed and
*                opened by cipher.c, against bytes computed by an
*                independent implementation of PROTOCOL.chacha20poly1305
*                (Python, itself checked against RFC 8439's ChaCha20 block
*                and Poly1305 vectors). The construction's two keys, its
*                64-bit nonce and its bare Poly1305 are exactly what an
*                RFC 8439 vector would not catch.
*    gcm         NIST's GCM test cases 2 and 4 (McGrew and Viega's paper)
*                through BearSSL's constant-time AES and GHASH, then one
*                aes256-gcm@openssh.com packet -- the second of a
*                connection, so the nonce's counter has moved -- against an
*                independent AES-GCM.
*    hash        the exchange hash H of RFC 8731 over fixed inputs, with a
*                shared secret that loses a leading zero as an mpint and one
*                that gains one: the two ways mpint encoding goes wrong.
*    base64      RFC 4648 section 10, with and without padding.
*    keys        RFC 8032's key as an OpenSSH private key file (written by
*                hand from the format, and read by OpenSSH's ssh-keygen to
*                make sure): it is decoded, its fingerprint is the one
*                ssh-keygen -l prints, its .pub line, a fresh encode and
*                decode, a signature made and checked and an altered one
*                refused.
*
*  The vectors' provenance is in docs/ssh.md.
*/
#include <stdio.h>
#include <string.h>

#include "monocypher.h"
#include "optional/monocypher-ed25519.h"
#include "ssh_int.h"

static int failed;

static void check(int ok, const char *what)
{
	printf("sshtest: %s %s\n", what, ok ? "ok" : "FAILED");
	if(!ok)
		failed++;
}

static int unhex(const char *hex, unsigned char *out, int n)
{
	int i;
	unsigned int v;

	for(i = 0; i < n; i++)
	{
		if(sscanf(hex + 2 * i, "%2x", &v) != 1)
			return 0;
		out[i] = (unsigned char)v;
	}
	return 1;
}

/* RFC 8032, section 7.1, TEST 1. */
static const char ed_seed[] =
	"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";
static const char ed_pub[] =
	"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";

/* RFC 8032, section 7.1, TEST 1: the empty message. */
static void test_ed25519(void)
{
	unsigned char seed[32], pub_want[32], sig_want[64];
	unsigned char secret[64], pub[32], sig[64];

	unhex(ed_seed, seed, 32);
	unhex(ed_pub, pub_want, 32);
	unhex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
	      "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
	      sig_want, 64);

	/* key_pair() wipes the seed it is given, so it gets a copy. */
	{
		unsigned char s[32];

		memcpy(s, seed, sizeof s);
		crypto_ed25519_key_pair(secret, pub, s);
	}
	check(memcmp(pub, pub_want, 32) == 0, "ed25519 public key (RFC 8032 test 1)");

	crypto_ed25519_sign(sig, secret, (const unsigned char *)"", 0);
	check(memcmp(sig, sig_want, 64) == 0, "ed25519 signature (RFC 8032 test 1)");
	check(crypto_ed25519_check(sig, pub, (const unsigned char *)"", 0) == 0,
	      "ed25519 signature checks");

	sig[10] ^= 1;
	check(crypto_ed25519_check(sig, pub, (const unsigned char *)"", 0) != 0,
	      "ed25519 altered signature refused");

	crypto_wipe(secret, sizeof secret);
}

/* RFC 7748, section 6.1. */
static void test_x25519(void)
{
	unsigned char a[32], b[32], apub[32], bpub[32], want[32], k[32];

	unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", a, 32);
	unhex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", b, 32);

	br_ec_c25519_m31.mulgen(apub, a, 32, BR_EC_curve25519);
	unhex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", want, 32);
	check(memcmp(apub, want, 32) == 0, "x25519 public key A (RFC 7748)");

	br_ec_c25519_m31.mulgen(bpub, b, 32, BR_EC_curve25519);
	unhex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", want, 32);
	check(memcmp(bpub, want, 32) == 0, "x25519 public key B (RFC 7748)");

	unhex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", want, 32);
	memcpy(k, bpub, 32);
	br_ec_c25519_m31.mul(k, 32, a, 32, BR_EC_curve25519);
	check(memcmp(k, want, 32) == 0, "x25519 shared secret A (RFC 7748)");
	memcpy(k, apub, 32);
	br_ec_c25519_m31.mul(k, 32, b, 32, BR_EC_curve25519);
	check(memcmp(k, want, 32) == 0, "x25519 shared secret B (RFC 7748)");
}

/* One packet of chacha20-poly1305@openssh.com: key bytes 0..63, sequence
*  number 7, payload "\x5eopenssh chacha vector" with 9 bytes of padding. */
static void test_chacha(void)
{
	static ssh_cipher seal, open;
	unsigned char key[64], plain[36], want[52], pkt[52];
	int i;

	for(i = 0; i < 64; i++) key[i] = (unsigned char)i;
	unhex("00000020095e6f70656e7373682063686163686120766563746f72000000000000000000",
	      plain, 36);
	unhex("a39afc8a21187a332bed592d044dd898b6ecbb4d14c455550a8c4f83406a1bdf"
	      "805303549411480cd621d4fc0f57a52f30a54d89", want, 52);

	cipher_init(&seal, SSH_CIPHER_CHACHA, key, 0);
	cipher_init(&open, SSH_CIPHER_CHACHA, key, 0);
	memcpy(pkt, plain, 36);
	cipher_seal(&seal, 7, pkt, 32);
	check(memcmp(pkt, want, 52) == 0, "chacha20-poly1305@openssh.com packet");
	check(cipher_length(&open, 7, pkt) == 32, "chacha20-poly1305 length decrypts");
	check(cipher_open(&open, 7, pkt, 32) == 0 && memcmp(pkt, plain, 36) == 0,
	      "chacha20-poly1305 packet opens");

	memcpy(pkt, want, 52);
	pkt[20] ^= 0x01;
	check(cipher_open(&open, 7, pkt, 32) != 0, "chacha20-poly1305 altered packet refused");
	memcpy(pkt, want, 52);
	check(cipher_open(&open, 8, pkt, 32) != 0, "chacha20-poly1305 wrong sequence refused");
}

/* GCM through BearSSL, as cipher.c sets it up. */
static void gcm_once(const char *khex, size_t klen, const char *ivhex,
                     const char *phex, size_t plen, const char *ahex,
                     size_t alen, const char *chex, const char *thex,
                     const char *what)
{
	static br_aes_ct_ctr_keys aes;
	static br_gcm_context gcm;
	unsigned char k[32], iv[12], p[64], a[32], c[64], t[16], tag[16];

	unhex(khex, k, (int)klen);
	unhex(ivhex, iv, 12);
	unhex(phex, p, (int)plen);
	unhex(ahex, a, (int)alen);
	unhex(chex, c, (int)plen);
	unhex(thex, t, 16);

	br_aes_ct_ctr_init(&aes, k, klen);
	br_gcm_init(&gcm, &aes.vtable, br_ghash_ctmul32);
	br_gcm_reset(&gcm, iv, 12);
	br_gcm_aad_inject(&gcm, a, alen);
	br_gcm_flip(&gcm);
	br_gcm_run(&gcm, 1, p, plen);
	br_gcm_get_tag(&gcm, tag);
	check(memcmp(p, c, plen) == 0 && memcmp(tag, t, 16) == 0, what);
}

static void test_gcm(void)
{
	static ssh_cipher seal, open;
	unsigned char key[32], iv[12], plain[36], want[52], pkt[52];
	int i;

	gcm_once("00000000000000000000000000000000", 16, "000000000000000000000000",
	         "00000000000000000000000000000000", 16, "", 0,
	         "0388dace60b6a392f328c2b971b2fe78", "ab6e47d42cec13bdf53a67b21257bddf",
	         "aes-gcm NIST test case 2");
	gcm_once("feffe9928665731c6d6a8f9467308308", 16, "cafebabefacedbaddecaf888",
	         "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
	         "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39", 60,
	         "feedfacedeadbeeffeedfacedeadbeefabaddad2", 20,
	         "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
	         "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091",
	         "5bc94fbc3221a5db94fae95ae7121a47", "aes-gcm NIST test case 4");

	/* aes256-gcm@openssh.com: key 0..31, IV 0x40..0x4b, the second packet. */
	for(i = 0; i < 32; i++) key[i] = (unsigned char)i;
	for(i = 0; i < 12; i++) iv[i] = (unsigned char)(0x40 + i);
	unhex("00000020085e6f70656e737368206165732d67636d20766563746f720000000000000000",
	      plain, 36);
	unhex("000000204abfffed3b54b46cbda2bd625401d71d363f419ab0d7ad32c8ae23f1"
	      "5f507a95de96b8a89ba7ee28ab5da91f0175d5c8", want, 52);
	cipher_init(&seal, SSH_CIPHER_AES256, key, iv);
	cipher_init(&open, SSH_CIPHER_AES256, key, iv);

	memcpy(pkt, plain, 36);
	cipher_seal(&seal, 0, pkt, 32);              /* the first packet */
	check(cipher_open(&open, 0, pkt, 32) == 0 && memcmp(pkt, plain, 36) == 0,
	      "aes256-gcm@openssh.com first packet round trip");
	memcpy(pkt, plain, 36);
	cipher_seal(&seal, 1, pkt, 32);
	check(memcmp(pkt, want, 52) == 0, "aes256-gcm@openssh.com second packet");
	pkt[3] ^= 0x10;                              /* the length is authenticated */
	check(cipher_open(&open, 1, pkt, 32) != 0, "aes256-gcm altered length refused");
}

/* H = SHA-256(V_C, V_S, I_C, I_S, K_S, Q_C, Q_S, K), as transport.c feeds it. */
static void test_hash(void)
{
	static const char *kx[] = {
		"007f111111111111111111111111111111111111111111111111111111111111",
		"8022222222222222222222222222222222222222222222222222222222222222" };
	static const char *hx[] = {
		"4591e46aedb2f70692717eba6fd072246073c6a757f2f512692567652d258cce",
		"186438d7c7db3f98bcdc5eb8f3bc78c9758eb3e3103f7a80a654286b66865f7e" };
	static const char *what[] = { "exchange hash, K with a leading zero",
	                              "exchange hash, K with the top bit set" };
	unsigned char ks[51], q[64], k[32], h[32], want[32], pub[32];
	br_sha256_context s;
	ssh_wbuf w;
	int i, t;

	unhex(ed_pub, pub, 32);
	wb_init(&w, ks, sizeof(ks));
	wb_cstring(&w, "ssh-ed25519");
	wb_string(&w, pub, 32);
	for(i = 0; i < 64; i++) q[i] = (unsigned char)i;

	for(t = 0; t < 2; t++)
	{
		unhex(kx[t], k, 32);
		unhex(hx[t], want, 32);
		br_sha256_init(&s);
		hash_string(&s, "SSH-2.0-TomatOS_0.10", 20);
		hash_string(&s, "SSH-2.0-OpenSSH_9.6", 19);
		hash_string(&s, "\x14" "client kexinit", 15);
		hash_string(&s, "\x14" "server kexinit", 15);
		hash_string(&s, ks, w.len);
		hash_string(&s, q, 32);
		hash_string(&s, q + 32, 32);
		hash_mpint(&s, k, 32);
		br_sha256_out(&s, h);
		check(memcmp(h, want, 32) == 0, what[t]);
	}
}

static void test_base64(void)
{
	static const char *in[]  = { "", "f", "fo", "foo", "foob", "fooba", "foobar" };
	static const char *pad[] = { "", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy" };
	static const char *raw[] = { "", "Zg", "Zm8", "Zm9v", "Zm9vYg", "Zm9vYmE", "Zm9vYmFy" };
	char out[16];
	unsigned char back[16];
	int i, ok = 1, n;

	for(i = 0; i < 7; i++)
	{
		size_t len = strlen(in[i]);

		if(b64_encode((const unsigned char *)in[i], len, out, sizeof(out), 1) < 0 ||
		   strcmp(out, pad[i]) != 0) ok = 0;
		if(b64_encode((const unsigned char *)in[i], len, out, sizeof(out), 0) < 0 ||
		   strcmp(out, raw[i]) != 0) ok = 0;
		n = b64_decode(pad[i], strlen(pad[i]), back, sizeof(back));
		if(n != (int)len || memcmp(back, in[i], len) != 0) ok = 0;
	}
	check(ok, "base64 (RFC 4648 section 10)");
}

/* RFC 8032's test 1 key as ssh-keygen would have written it, comment
*  "sshtest", check number 0x01020304. */
static const char rfc_key[] =
	"-----BEGIN OPENSSH PRIVATE KEY-----\n"
	"b3BlbnNzaC1rZXktdjEAAAAABG5vbmUAAAAEbm9uZQAAAAAAAAABAAAAMwAAAAtzc2gtZW\n"
	"QyNTUxOQAAACDXWpgBgrEKt9VL/tPJZAc6DuFy89qmIyWvAhpo9wdRGgAAAJABAgMEAQID\n"
	"BAAAAAtzc2gtZWQyNTUxOQAAACDXWpgBgrEKt9VL/tPJZAc6DuFy89qmIyWvAhpo9wdRGg\n"
	"AAAECdYbGd7/1aYLqESvSS7CzEREnFaXsyaRlwO6wDHK5/YNdamAGCsQq31Uv+08lkBzoO\n"
	"4XLz2qYjJa8CGmj3B1EaAAAAB3NzaHRlc3QBAgMEBQY=\n"
	"-----END OPENSSH PRIVATE KEY-----\n";

static const char rfc_publine[] =
	"ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAINdamAGCsQq31Uv+08lkBzoO4XLz2qYjJa8CGmj3B1Ea sshtest\n";

static void test_keys(void)
{
	static ssh_privkey k, k2;
	static ssh_pubkey p;
	char fp[SSH_FINGERPRINT_LEN], line[200], text[1024];
	unsigned char seed[32], sig[96];
	const char *rest;
	int n;

	check(ssh_key_decode(rfc_key, sizeof(rfc_key) - 1, &k) == 0,
	      "OpenSSH private key decodes");
	unhex(ed_seed, seed, 32);
	check(memcmp(k.secret, seed, 32) == 0 && strcmp(k.comment, "sshtest") == 0,
	      "private key holds RFC 8032's seed");

	ssh_pubkey_fingerprint(&k.pub, fp, sizeof(fp));
	check(strcmp(fp, "SHA256:bbXpuKG6zhzdmnxq256TlqzFBzRl2f6OOg722cYNbU8") == 0,
	      "fingerprint as ssh-keygen -l prints it");

	n = ssh_pubkey_format(&k.pub, k.comment, line, sizeof(line));
	check(n > 0 && strcmp(line, rfc_publine) == 0, "public key line");
	check(ssh_pubkey_parse(rfc_publine, &p, &rest) == 0 &&
	      ssh_pubkey_equal(&p, &k.pub) && strncmp(rest, "sshtest", 7) == 0,
	      "public key line parses");
	check(ssh_pubkey_parse("no-pty,from=\"a b\" ssh-ed25519 "
	                       "AAAAC3NzaC1lZDI1NTE5AAAAINdamAGCsQq31Uv+08lkBzoO4XLz2qYjJa8CGmj3B1Ea",
	                       &p, 0) == 0 && ssh_pubkey_equal(&p, &k.pub),
	      "authorized_keys line with options parses");

	n = ssh_key_encode(&k, text, sizeof(text));
	check(n > 0 && ssh_key_decode(text, (size_t)n, &k2) == 0 &&
	      memcmp(k2.secret, k.secret, 64) == 0 && ssh_pubkey_equal(&k2.pub, &k.pub),
	      "private key encodes and decodes again");

	n = ssh_key_sign(&k, "data", 4, sig, sizeof(sig));
	check(n == 83 && ssh_pubkey_verify(&k.pub, sig, (size_t)n, "data", 4) == 0,
	      "ssh-ed25519 signature made and checked");
	check(ssh_pubkey_verify(&k.pub, sig, (size_t)n, "date", 4) != 0,
	      "signature over other data refused");

	{
		static const char broken[] = "-----BEGIN OPENSSH PRIVATE KEY-----\nAAAA\n"
		                             "-----END OPENSSH PRIVATE KEY-----\n";

		check(ssh_key_decode(broken, sizeof(broken) - 1, &k2) == SSH_E_KEY,
		      "broken private key refused");
	}
	ssh_key_wipe(&k);
	ssh_key_wipe(&k2);
}

int main(void)
{
	test_ed25519();
	test_x25519();
	test_chacha();
	test_gcm();
	test_hash();
	test_base64();
	test_keys();

	if(failed)
	{
		printf("sshtest: %d checks failed\n", failed);
		return 1;
	}
	printf("sshtest: OK\n");
	return 0;
}
