/* TomatOS - SSH library: password hashes
*  Desc: A login password as sshd keeps it -- Argon2 (RFC 9106) in the PHC
*        string format -- and the check of a password against it.
*
*  WHY A HASH AT ALL. Everything on TomatOS runs as root and every file can
*  be read by every program, so the hash in /ETC/SSH/SSHD.CFG protects
*  nothing on this machine. It protects the password itself: the same
*  password is likely in use elsewhere, a FAT volume is read by any machine
*  it is plugged into, and an image is copied around. What is in the file
*  should not give the password back, and should make guessing it costly.
*
*  WHY ARGON2. It is the hash the Password Hashing Competition chose and
*  RFC 9106 describes, Monocypher has it (third_party/monocypher), and it is
*  "memory-hard": every guess needs the whole work area, which is what makes
*  guessing on graphics cards expensive. The variant is Argon2i, whose
*  memory accesses do not depend on the password -- a program on the same
*  machine watching the cache learns nothing -- at the price of needing
*  more passes (RFC 9106 asks for at least 3 with Argon2i). Argon2id hashes
*  are checked too, for a file written elsewhere.
*
*  THE PARAMETERS are chosen for the machine: 1 MiB of memory and 3 passes,
*  one lane. That is far below what RFC 9106 recommends for a server (2 GiB,
*  or 64 MiB as its "low memory" choice) -- a TomatOS session has a few MiB
*  to spend, in a 64 MiB machine, and a check runs inside the login it
*  holds up. It still means 3072 compressions of 1 KiB blocks per guess,
*  about a quarter of a second under QEMU's emulation, where an unsalted
*  SHA-256 would be a few microseconds. The parameters travel in the
*  string, so stronger ones written by another tool are honoured, up to
*  ARGON2_MAX_KIB.
*
*  THE FORMAT is the PHC string format, as the reference implementation and
*  libraries such as Python's argon2-cffi write it:
*
*    $argon2i$v=19$m=1024,t=3,p=1$<salt>$<hash>
*
*  salt and hash in base64 without padding: 16 random bytes of salt from
*  getentropy(), 32 bytes of hash. Any tool that reads PHC strings can check
*  a password against the file, and a hash made by one can be pasted in.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "monocypher.h"
#include "ssh_int.h"

#define ARGON2_KIB        1024     /* memory, in 1 KiB blocks              */
#define ARGON2_PASSES     3
#define ARGON2_SALT       16
#define ARGON2_HASH       32
/* A hash from a file is computed with the parameters it names, so the file
*  decides how much memory a login takes. Capped, so that a broken or
*  hostile line cannot make every login ask for more than the machine has:
*  sshd checks a password in each of up to four sessions at once, and
*  four times the old cap of 16 MiB was all of a 64 MiB machine. 4 MiB
*  each is 16 MiB for four, which leaves the desktop its room; it is four
*  times what "sshd -P" writes, so a hash made elsewhere with somewhat
*  stronger settings still works. */
#define ARGON2_MAX_KIB    4096
#define ARGON2_MAX_PASSES 64
#define ARGON2_MAX_LANES  8

static int argon2(const char *password, const unsigned char *salt,
                  size_t salt_len, uint32_t alg, uint32_t kib,
                  uint32_t passes, uint32_t lanes, unsigned char out[32])
{
	crypto_argon2_config cfg;
	crypto_argon2_inputs in;
	void *work = malloc((size_t)kib * 1024);

	if(work == 0) return SSH_E_NOMEM;
	cfg.algorithm = alg;
	cfg.nb_blocks = kib;
	cfg.nb_passes = passes;
	cfg.nb_lanes  = lanes;
	in.pass      = (const uint8_t *)password;
	in.pass_size = (uint32_t)strlen(password);
	in.salt      = salt;
	in.salt_size = (uint32_t)salt_len;
	crypto_argon2(out, ARGON2_HASH, work, cfg, in, crypto_argon2_no_extras);
	/* The work area holds what the password was mixed into; it goes. */
	crypto_wipe(work, (size_t)kib * 1024);
	free(work);
	return 0;
}

int ssh_password_hash(const char *password, char *out, size_t cap)
{
	unsigned char salt[ARGON2_SALT], hash[ARGON2_HASH];
	char s64[32], h64[48];
	int rc, n;

	if(getentropy(salt, sizeof(salt)) != 0) return SSH_E_ENTROPY;
	rc = argon2(password, salt, sizeof(salt), CRYPTO_ARGON2_I, ARGON2_KIB,
	            ARGON2_PASSES, 1, hash);
	if(rc != 0) return rc;
	b64_encode(salt, sizeof(salt), s64, sizeof(s64), 0);
	b64_encode(hash, sizeof(hash), h64, sizeof(h64), 0);
	ssh_wipe(hash, sizeof(hash));
	n = snprintf(out, cap, "$argon2i$v=19$m=%d,t=%d,p=1$%s$%s",
	             ARGON2_KIB, ARGON2_PASSES, s64, h64);
	if(n < 0 || (size_t)n >= cap) return SSH_E_ARG;
	return n;
}

/* A decimal number up to the next non-digit; *p moves past it. -1 if there
*  is none or it is out of range. */
static long phc_number(const char **p, long max)
{
	long v = 0;
	const char *s = *p;

	if(*s < '0' || *s > '9') return -1;
	while(*s >= '0' && *s <= '9')
	{
		v = v * 10 + (*s++ - '0');
		if(v > max) return -1;
	}
	*p = s;
	return v;
}

static int phc_expect(const char **p, const char *what)
{
	size_t n = strlen(what);

	if(strncmp(*p, what, n) != 0) return -1;
	*p += n;
	return 0;
}

int ssh_password_check(const char *password, const char *phc)
{
	unsigned char salt[64], want[ARGON2_HASH + 1], got[ARGON2_HASH];
	const char *p = phc, *dollar;
	long m, t, lanes;
	uint32_t alg;
	int slen, hlen, rc;

	if(phc_expect(&p, "$argon2id$") == 0) alg = CRYPTO_ARGON2_ID;
	else if(phc_expect(&p, "$argon2i$") == 0) alg = CRYPTO_ARGON2_I;
	else return SSH_E_ARG;
	/* v=19 is the only version Monocypher computes (0x13, RFC 9106); a
	*  string without it is the older 0x10, which is not the same hash. */
	if(phc_expect(&p, "v=19$") != 0) return SSH_E_ARG;
	if(phc_expect(&p, "m=") != 0 || (m = phc_number(&p, ARGON2_MAX_KIB)) < 0 ||
	   phc_expect(&p, ",t=") != 0 || (t = phc_number(&p, ARGON2_MAX_PASSES)) < 1 ||
	   phc_expect(&p, ",p=") != 0 || (lanes = phc_number(&p, ARGON2_MAX_LANES)) < 1 ||
	   phc_expect(&p, "$") != 0)
		return SSH_E_ARG;
	if(m < 8 * lanes) return SSH_E_ARG;

	dollar = strchr(p, '$');
	if(dollar == 0) return SSH_E_ARG;
	slen = b64_decode(p, (size_t)(dollar - p), salt, sizeof(salt));
	p = dollar + 1;
	hlen = b64_decode(p, strcspn(p, " \t\r\n"), want, sizeof(want));
	if(slen < 8 || hlen != ARGON2_HASH) return SSH_E_ARG;

	rc = argon2(password, salt, (size_t)slen, alg, (uint32_t)m, (uint32_t)t,
	            (uint32_t)lanes, got);
	if(rc != 0) return rc;
	/* Monocypher's comparison takes the same time wherever the two differ. */
	rc = crypto_verify32(got, want) == 0 ? 0 : SSH_E_DENIED;
	ssh_wipe(got, sizeof(got));
	return rc;
}
