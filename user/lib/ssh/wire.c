/* TomatOS - SSH library: the wire format
*  Desc: SSH's data types (RFC 4251 section 5), base64, name-lists, and the
*        error sentences.
*
*  Everything the peer sends is read through ssh_rbuf, and nothing else
*  reads a message: a getter that would run past the end sets err and
*  returns nothing harmful (0, an empty string), so a parser reads all its
*  fields and checks err once at the end. A message that is too short is
*  then one error at one place, not a length test at every field that is
*  easy to forget at one of them.
*/
#include <string.h>

#include "ssh_int.h"

/* ------------------------------------------------------------------ */
/* Reading                                                             */
/* ------------------------------------------------------------------ */

void rb_init(ssh_rbuf *r, const void *p, size_t len)
{
	r->p   = p;
	r->len = len;
	r->err = 0;
}

static const unsigned char *rb_take(ssh_rbuf *r, size_t n)
{
	const unsigned char *p;

	if(r->err || n > r->len)
	{
		r->err = 1;
		r->len = 0;
		return 0;
	}
	p = r->p;
	r->p   += n;
	r->len -= n;
	return p;
}

uint8_t rb_u8(ssh_rbuf *r)
{
	const unsigned char *p = rb_take(r, 1);

	return p ? p[0] : 0;
}

uint32_t rb_u32(ssh_rbuf *r)
{
	const unsigned char *p = rb_take(r, 4);

	return p ? get_u32(p) : 0;
}

int rb_bool(ssh_rbuf *r)
{
	return rb_u8(r) != 0;
}

const unsigned char *rb_string(ssh_rbuf *r, size_t *len)
{
	uint32_t n = rb_u32(r);
	const unsigned char *p = rb_take(r, n);

	*len = p ? n : 0;
	return p ? p : (const unsigned char *)"";
}

void rb_cstring(ssh_rbuf *r, char *out, size_t cap)
{
	size_t len;
	const unsigned char *p = rb_string(r, &len);

	if(r->err || len >= cap || memchr(p, 0, len) != 0)
	{
		r->err = 1;
		if(cap) out[0] = 0;
		return;
	}
	memcpy(out, p, len);
	out[len] = 0;
}

const unsigned char *rb_mpint(ssh_rbuf *r, size_t *len)
{
	size_t n;
	const unsigned char *p = rb_string(r, &n);

	/* Negative numbers have no place in anything SSH signs with. */
	if(n > 0 && (p[0] & 0x80)) r->err = 1;
	while(n > 0 && p[0] == 0)
	{
		p++;
		n--;
	}
	*len = n;
	return p;
}

/* ------------------------------------------------------------------ */
/* Writing                                                             */
/* ------------------------------------------------------------------ */

void put_u32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)(v >> 24);
	p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8);
	p[3] = (unsigned char)v;
}

uint32_t get_u32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

void wb_init(ssh_wbuf *w, void *p, size_t cap)
{
	w->p   = p;
	w->len = 0;
	w->cap = cap;
	w->err = 0;
}

void wb_bytes(ssh_wbuf *w, const void *p, size_t len)
{
	if(w->err || len > w->cap - w->len)
	{
		w->err = 1;
		return;
	}
	if(len) memmove(w->p + w->len, p, len);
	w->len += len;
}

void wb_u8(ssh_wbuf *w, uint8_t v)
{
	wb_bytes(w, &v, 1);
}

void wb_u32(ssh_wbuf *w, uint32_t v)
{
	unsigned char b[4];

	put_u32(b, v);
	wb_bytes(w, b, 4);
}

void wb_string(ssh_wbuf *w, const void *p, size_t len)
{
	wb_u32(w, (uint32_t)len);
	wb_bytes(w, p, len);
}

void wb_cstring(ssh_wbuf *w, const char *s)
{
	wb_string(w, s, strlen(s));
}

void wb_mpint(ssh_wbuf *w, const unsigned char *p, size_t len)
{
	while(len > 0 && p[0] == 0)
	{
		p++;
		len--;
	}
	if(len > 0 && (p[0] & 0x80))
	{
		wb_u32(w, (uint32_t)len + 1);
		wb_u8(w, 0);
	}
	else
		wb_u32(w, (uint32_t)len);
	wb_bytes(w, p, len);
}

void hash_string(br_sha256_context *h, const void *p, size_t len)
{
	unsigned char b[4];

	put_u32(b, (uint32_t)len);
	br_sha256_update(h, b, 4);
	br_sha256_update(h, p, len);
}

/* The shared secret K goes into the exchange hash and every key derived
*  from it as an mpint. Its bytes are secret, so the leading zero bytes are
*  skipped without branching on their values: the number of them is the
*  only thing that leaks, through the length, as it does in every SSH
*  implementation (RFC 8731 section 3.1 discusses exactly this). */
void hash_mpint(br_sha256_context *h, const unsigned char *p, size_t len)
{
	unsigned char b[5];
	size_t skip = 0, i;
	uint32_t still = 1;

	for(i = 0; i < len; i++)
	{
		/* (x | -x) has its top bit set exactly when x is not 0. */
		uint32_t x = p[i];
		uint32_t nonzero = (x | (0u - x)) >> 31;

		still &= nonzero ^ 1;
		skip += still;
	}
	p   += skip;
	len -= skip;
	if(len > 0 && (p[0] & 0x80))
	{
		put_u32(b, (uint32_t)len + 1);
		b[4] = 0;
		br_sha256_update(h, b, 5);
	}
	else
	{
		put_u32(b, (uint32_t)len);
		br_sha256_update(h, b, 4);
	}
	br_sha256_update(h, p, len);
}

/* ------------------------------------------------------------------ */
/* Base64                                                              */
/* ------------------------------------------------------------------ */

static const char b64_digits[] =
	"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int b64_encode(const unsigned char *in, size_t len, char *out, size_t cap,
               int pad)
{
	size_t o = 0, i;
	uint32_t v;

	for(i = 0; i < len; i += 3)
	{
		size_t n = len - i < 3 ? len - i : 3;
		size_t k, digits = pad ? 4 : n + 1;

		v = (uint32_t)in[i] << 16;
		if(n > 1) v |= (uint32_t)in[i + 1] << 8;
		if(n > 2) v |= in[i + 2];
		if(o + digits >= cap) return -1;
		for(k = 0; k < digits; k++)
			out[o++] = k <= n ? b64_digits[(v >> (18 - 6 * k)) & 63] : '=';
	}
	if(o >= cap) return -1;
	out[o] = 0;
	return (int)o;
}

static int b64_value(char c)
{
	if(c >= 'A' && c <= 'Z') return c - 'A';
	if(c >= 'a' && c <= 'z') return c - 'a' + 26;
	if(c >= '0' && c <= '9') return c - '0' + 52;
	if(c == '+') return 62;
	if(c == '/') return 63;
	return -1;
}

int b64_decode(const char *in, size_t len, unsigned char *out, size_t cap)
{
	uint32_t acc = 0;
	int bits = 0;
	size_t o = 0, i;

	for(i = 0; i < len; i++)
	{
		char ch = in[i];
		int v;

		if(ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') continue;
		if(ch == '=') break;
		v = b64_value(ch);
		if(v < 0) return -1;
		acc = (acc << 6) | (uint32_t)v;
		bits += 6;
		if(bits >= 8)
		{
			bits -= 8;
			if(o >= cap) return -1;
			out[o++] = (unsigned char)(acc >> bits);
		}
	}
	return (int)o;
}

/* ------------------------------------------------------------------ */
/* Odds and ends                                                       */
/* ------------------------------------------------------------------ */

int namelist_has(const char *list, size_t list_len, const char *name)
{
	size_t n = strlen(name), i = 0;

	while(i <= list_len)
	{
		size_t j = i;

		while(j < list_len && list[j] != ',') j++;
		if(j - i == n && memcmp(list + i, name, n) == 0) return 1;
		i = j + 1;
	}
	return 0;
}

int ct_differ(const void *a, const void *b, size_t len)
{
	const unsigned char *x = a, *y = b;
	unsigned char d = 0;
	size_t i;

	for(i = 0; i < len; i++) d |= x[i] ^ y[i];
	return d != 0;
}

/* memset() through a volatile pointer, which the compiler may not drop as a
*  store to memory nobody reads again. */
void ssh_wipe(void *p, size_t len)
{
	volatile unsigned char *v = p;

	while(len--) *v++ = 0;
}

/* Text from the peer, to be shown to a person. Every control character
*  -- the bytes below 32 and DEL -- becomes '?', except a line end and a
*  tab where the text may have lines (a banner, keyboard-interactive's
*  instruction). ESC is the one that matters: a server's DISCONNECT
*  reason, a prompt or a file name is printed on the user's terminal, and
*  a terminal obeys what it is sent -- moving the cursor over what was
*  said before, setting the window title, on some terminals answering
*  back with bytes that arrive as typed input. CR goes too, since it
*  draws over the start of a line. Bytes from 128 up are left alone:
*  they are UTF-8, and neither TomatOS's Terminal nor a UTF-8 xterm takes
*  a lone C1 byte for a control. */
char *ssh_printable(char *s, int lines)
{
	unsigned char *p = (unsigned char *)s;

	for(; *p; p++)
		if((*p < 32 || *p == 127) && !(lines && (*p == '\n' || *p == '\t')))
			*p = '?';
	return s;
}

/* ------------------------------------------------------------------ */
/* Errors                                                              */
/* ------------------------------------------------------------------ */

const char *ssh_strerror(int err)
{
	switch(err)
	{
	case SSH_AGAIN:         return "not yet";
	case SSH_E_PROTOCOL:    return "the peer broke the SSH protocol";
	case SSH_E_MAC:         return "a packet was corrupted or forged (MAC error)";
	case SSH_E_TOOBIG:      return "the peer sent a packet over the size limit";
	case SSH_E_NOALG:       return "no algorithm in common with the peer";
	case SSH_E_SIGNATURE:   return "a signature did not verify";
	case SSH_E_HOSTKEY:     return "host key verification failed";
	case SSH_E_DISCONNECT:  return "the peer disconnected";
	case SSH_E_CLOSED:      return "the connection was closed by the peer";
	case SSH_E_NOMEM:       return "out of memory";
	case SSH_E_ENTROPY:     return "no random numbers (getentropy failed)";
	case SSH_E_STATE:       return "the call does not fit the connection's state";
	case SSH_E_DENIED:      return "permission denied";
	case SSH_E_KEY:         return "not a valid key";
	case SSH_E_KEYTYPE:     return "a key type this SSH does not support";
	case SSH_E_ENCRYPTED:   return "the key has a passphrase, which this SSH cannot read";
	case SSH_E_VERSION:     return "the peer does not speak SSH 2.0";
	case SSH_E_REFUSED:     return "the peer refused";
	case SSH_E_CHANNELS:    return "no free channel";
	case SSH_E_EOF:         return "the channel is closed for writing";
	case SSH_E_ARG:         return "invalid argument";
	case -ECONNREFUSED:     return "connection refused";
	case -ECONNRESET:       return "connection reset by peer";
	case -ETIMEDOUT:        return "connection timed out";
	case -EPIPE:            return "broken pipe";
	case -ENOENT:           return "no such file";
	case -EACCES:           return "permission denied";
	case -EHOSTUNREACH:     return "no route to host";
	case -ENETUNREACH:      return "network is unreachable";
	default:                return "error";
	}
}
