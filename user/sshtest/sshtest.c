/* TomatOS - sshtest: the cryptography SSH rests on, against published vectors
*  Desc: Runs at the console (and in the smoke test, tools/smoke_steps/sshc.py)
*        and prints one line per check and "sshtest: OK" when all pass.
*
*  SSH on TomatOS (v0.10) is written here, on two vendored libraries:
*  BearSSL for the key exchange, the ciphers and the hashes, Monocypher for
*  Ed25519 and Argon2 (third_party/monocypher/TOMATOS.txt). Nothing about a
*  connection to a real server can tell a wrong signature from a wrong
*  exchange hash from a wrong cipher -- they all end in "connection closed"
*  -- so each piece is checked here first, on its own, against the numbers
*  its RFC publishes.
*
*  This first version checks what the build has to get right before
*  anything else can: that Monocypher compiles and links for TomatOS, and
*  that its Ed25519 is RFC 8032's, with SHA-512 -- the one SSH speaks --
*  rather than the main file's BLAKE2b variant. The SSH library adds its own
*  checks as it grows (key exchange, packet ciphers, the exchange hash).
*/
#include <stdio.h>
#include <string.h>

#include "monocypher.h"
#include "optional/monocypher-ed25519.h"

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

/* RFC 8032, section 7.1, TEST 1: the empty message. */
static void test_ed25519(void)
{
	unsigned char seed[32], pub_want[32], sig_want[64];
	unsigned char secret[64], pub[32], sig[64];

	unhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
	      seed, 32);
	unhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
	      pub_want, 32);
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

int main(void)
{
	test_ed25519();

	if(failed)
	{
		printf("sshtest: %d checks failed\n", failed);
		return 1;
	}
	printf("sshtest: OK\n");
	return 0;
}
