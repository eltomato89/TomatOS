/* TomatOS - libtomatos, randomness
*  Desc: getentropy(), on the kernel's ChaCha20 generator.
*
*  getentropy() is the BSD and POSIX 2024 interface for "bytes nobody can
*  predict", and the one newlib's arc4random() seeds itself from. The kernel
*  has exactly that in SYS_GETRANDOM (src/kernel/random.c); this only
*  translates the limits.
*
*  getentropy() refuses more than 256 bytes per call -- GETENTROPY_MAX -- so
*  that it can always be answered in one go and never comes back short.
*  SYS_GETRANDOM's own ceiling is the same number today, but the loop below
*  does not depend on that: it keeps asking until the buffer is full.
*/
#include <unistd.h>

#include "tomatos.h"

#define GETENTROPY_LIMIT 256

int getentropy(void *buf, size_t len)
{
	unsigned char *p = buf;
	size_t done = 0;

	if(len > GETENTROPY_LIMIT) return __tomatos_fail(EIO);

	while(done < len)
	{
		size_t want = len - done;
		int got;

		if(want > SYS_RANDOM_MAX) want = SYS_RANDOM_MAX;

		got = sys_getrandom(p + done, (int)want);
		if(got < 0) return __tomatos_sysfail(got);
		if(got == 0) return __tomatos_fail(EIO);
		done += (size_t)got;
	}

	return 0;
}
