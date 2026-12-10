/* TomatOS - HTTP for programs
*  Desc: URLs, the response parser, and one GET driven without waiting.
*
*  <tomatos/http.h> describes the three layers. What is below is the why
*  of the parts that are not obvious.
*
*  ------------------------------------------------------------------------
*  HTTP/1.1, with Connection: close
*  ------------------------------------------------------------------------
*  fetch used to ask in HTTP/1.0 so that "the server closed the connection"
*  would always mean "the body is over", and the end of a body cost no code.
*  That stopped being enough: a browser will want persistent connections,
*  where the framing is the ONLY way to find the end, and 1.1 is the version
*  every server is tested against -- some answer 1.0 differently or not at
*  all. So the request is 1.1 and the parser finds the end of a body the way
*  1.1 says, in this order (RFC 9112, 6.3):
*
*    1. 1xx, 204 and 304 have no body, whatever the headers claim. A 1xx is
*       an interim answer and the real status line follows it.
*    2. Transfer-Encoding ending in "chunked": the body is a sequence of
*       chunks, each a hexadecimal length on a line of its own and that many
*       bytes, and a chunk of length 0 ends it (followed by optional trailer
*       lines and a blank one). Decoded here; the sink sees only the data.
*    3. Content-Length: exactly that many bytes.
*    4. Otherwise: everything until the server closes.
*
*  Connection: close is still sent. One request per connection keeps this
*  layer free of connection reuse for now, and rule 4 working for servers
*  that rely on it.
*
*  Accept-Encoding: identity asks for the body uncompressed -- there is no
*  inflate here yet. A server that compresses anyway is reported through
*  the parser's "compressed" flag rather than shown as noise.
*
*  ------------------------------------------------------------------------
*  Bytes, not chunks
*  ------------------------------------------------------------------------
*  fetch's old note on the classic bug still holds and the parser is built
*  the same way: the line states (status line, headers, chunk sizes, the
*  CR LF after a chunk, trailers) consume one byte at a time with their
*  state in the struct, so a split anywhere -- inside "\r\n\r\n", inside a
*  chunk size -- is not a case. Body bytes are handed out in runs, as large
*  as the input and the framing allow, because those are most of the bytes.
*  '\r' is dropped in line states and a line ends at '\n', so bare "\n"
*  line ends from hand-written servers work too. A line longer than
*  HTTP_LINE_MAX is cut, counted in "dropped", and still ends where its
*  '\n' is, so it can never be mistaken for the blank line.
*
*  A reply whose first bytes are not "HTTP/" is not HTTP, and nothing is
*  stripped from it: everything that arrived is handed out as body, and the
*  caller can tell from "not_http".
*
*  ------------------------------------------------------------------------
*  One request, stepped
*  ------------------------------------------------------------------------
*  http_step() does what the current phase allows and returns: look the
*  name up, open the connection, the TLS handshake, the request, the
*  response. The socket is non-blocking from the moment it exists, so
*  connect() answers EINPROGRESS and the connection's outcome is read later
*  -- poll() says POLLOUT once there is one, and SO_ERROR says whether it
*  is a connection or a refusal -- and send() and recv() answer EAGAIN
*  instead of waiting. Nothing here sleeps: the caller does, in poll() on
*  what http_wants() names, and watches the keyboard while it is at it. A
*  request that makes no progress for HTTP_IDLE_MS is given up, so a server
*  that accepts and then says nothing cannot hold a program forever.
*
*  The exception is the name lookup. getaddrinfo() waits for its answer --
*  there is no POSIX way to ask for a name without waiting, and the kernel's
*  resolver call waits too -- so a step in HTTP_RESOLVING can take as long
*  as the resolver's own schedule, about ten seconds when nothing answers.
*  An address in dotted form is taken as it is and never waits.
*/
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/http.h>

#define HTTP_AGENT          "TomatOS"

/* The parser's states. */
#define PS_STATUS           0    /* the status line                       */
#define PS_HEADER           1    /* header lines, until the blank one     */
#define PS_LENGTH           2    /* a body of known length                */
#define PS_UNTIL_END        3    /* a body that runs until the close      */
#define PS_CHUNK_SIZE       4    /* a chunk's size line                   */
#define PS_CHUNK_DATA       5    /* a chunk's bytes                       */
#define PS_CHUNK_END        6    /* the CR LF after a chunk's bytes       */
#define PS_TRAILER          7    /* trailer lines after the last chunk    */
#define PS_DONE             8

/* ------------------------------------------------------------------ */
/* URLs                                                                */
/* ------------------------------------------------------------------ */

/* Does the text start with "scheme://"? A scheme is a letter followed by
*  letters, digits, '+', '-' or '.', which is what tells "ftp://x" (a
*  scheme this cannot fetch) from "example.com/?u=http://x" (a host). */
static int scheme_length(const char *s)
{
	int n;

	if(!isalpha((unsigned char)s[0])) return 0;

	for(n = 1; s[n] != '\0'; n++)
	{
		if(s[n] == ':') return (s[n + 1] == '/' && s[n + 2] == '/') ? n : 0;
		if(!isalnum((unsigned char)s[n]) && s[n] != '+' && s[n] != '-' && s[n] != '.')
			return 0;
	}

	return 0;
}

/* host[:port] up to the first '/', '?' or '#'. *after is left there. */
static int parse_authority(http_url *u, const char *s, const char **after)
{
	const char *end;
	const char *colon;
	const char *c;
	unsigned long port;
	size_t n;
	size_t i;

	end = s;
	while(*end != '\0' && *end != '/' && *end != '?' && *end != '#') end++;

	/* "user:password@host" -- credentials in a URL are not sent anywhere
	*  by this code, and silently dropping them would fetch something other
	*  than what was asked for. */
	for(c = s; c < end; c++)
		if(*c == '@') return HTTP_E_URL;

	/* "[::1]" -- the network stack is IPv4 only. */
	if(*s == '[') return HTTP_E_URL;

	colon = 0;
	for(c = s; c < end; c++)
		if(*c == ':') { colon = c; break; }

	n = (size_t)((colon != 0 ? colon : end) - s);
	if(n == 0) return HTTP_E_URL;
	if(n >= sizeof(u->host)) return HTTP_E_TOO_LONG;

	for(i = 0; i < n; i++)
	{
		unsigned char ch = (unsigned char)s[i];

		if(!isalnum(ch) && ch != '-' && ch != '.' && ch != '_') return HTTP_E_URL;
		u->host[i] = (char)tolower(ch);
	}
	u->host[n] = '\0';

	u->port = u->https ? 443 : 80;

	if(colon != 0 && colon + 1 < end)
	{
		port = 0;
		for(c = colon + 1; c < end; c++)
		{
			if(*c < '0' || *c > '9') return HTTP_E_URL;
			port = port * 10 + (unsigned long)(*c - '0');
			if(port > 65535) return HTTP_E_URL;
		}
		if(port == 0) return HTTP_E_URL;
		u->port = (int)port;
	}

	*after = end;
	return 0;
}

/* The path and query, from s up to a '#' or the end. A missing leading '/'
*  is supplied, and bytes that cannot appear in a request line -- spaces,
*  control characters, anything past ASCII -- are percent-encoded, as a
*  browser does with what is typed into its address bar. */
static int set_path(http_url *u, const char *s)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t n = 0;
	unsigned char c;

	if(*s != '/') u->path[n++] = '/';

	for(; *s != '\0' && *s != '#'; s++)
	{
		c = (unsigned char)*s;

		if(c <= 0x20 || c >= 0x7F)
		{
			if(n + 3 >= sizeof(u->path)) return HTTP_E_TOO_LONG;
			u->path[n++] = '%';
			u->path[n++] = hex[c >> 4];
			u->path[n++] = hex[c & 15];
			continue;
		}

		if(n + 1 >= sizeof(u->path)) return HTTP_E_TOO_LONG;
		u->path[n++] = (char)c;
	}

	u->path[n] = '\0';
	return 0;
}

/* "." and ".." segments out of the path, as RFC 3986 5.2.4 does it; the
*  query after a '?' is left alone. The result is never longer than the
*  input, so it is written back in place. */
static void remove_dots(char *path)
{
	char out[HTTP_PATH_MAX];
	const char *query;
	const char *in;
	const char *seg;
	size_t len;
	size_t o;

	query = strchr(path, '?');
	if(query == 0) query = path + strlen(path);

	in = path;
	o  = 0;

	/* "in" is always at a '/': the path starts with one and every segment
	*  ends at the next. */
	while(in < query)
	{
		seg = in + 1;
		len = 0;
		while(seg + len < query && seg[len] != '/') len++;
		in = seg + len;

		if(len == 1 && seg[0] == '.')
		{
			if(in == query) out[o++] = '/';      /* "/a/."  -> "/a/" */
			continue;
		}

		if(len == 2 && seg[0] == '.' && seg[1] == '.')
		{
			while(o > 0 && out[o - 1] != '/') o--;
			if(o > 0) o--;
			if(in == query) out[o++] = '/';      /* "/a/b/.." -> "/a/" */
			continue;
		}

		out[o++] = '/';
		memcpy(out + o, seg, len);
		o += len;
	}

	if(o == 0) out[o++] = '/';

	len = strlen(query);
	if(o + len >= sizeof(out)) return;          /* cannot happen; keep as is */
	memcpy(out + o, query, len + 1);

	memcpy(path, out, o + len + 1);
}

int http_url_parse(http_url *out, const char *text)
{
	const char *rest;
	int slen;
	int rc;

	memset(out, 0, sizeof(*out));

	while(*text == ' ' || *text == '\t') text++;

	slen = scheme_length(text);

	if(slen == 0)
	{
		out->https = 0;
		rest = text;
	}
	else if(slen == 4 && strncasecmp(text, "http", 4) == 0)
	{
		out->https = 0;
		rest = text + 7;
	}
	else if(slen == 5 && strncasecmp(text, "https", 5) == 0)
	{
		out->https = 1;
		rest = text + 8;
	}
	else
	{
		return HTTP_E_SCHEME;
	}

	rc = parse_authority(out, rest, &rest);
	if(rc != 0) return rc;

	rc = set_path(out, rest);
	if(rc != 0) return rc;

	remove_dots(out->path);
	return 0;
}

int http_url_join(http_url *out, const http_url *base, const char *ref)
{
	char merged[HTTP_PATH_MAX + HTTP_LOCATION_MAX];
	char scheme_ref[8 + HTTP_LOCATION_MAX];
	http_url u;
	const char *cut;
	size_t keep;
	int rc;

	while(*ref == ' ' || *ref == '\t') ref++;

	/* Absolute: a URL of its own. */
	if(scheme_length(ref) != 0) return http_url_parse(out, ref);

	/* "//host/path": the page's scheme, everything else new. */
	if(ref[0] == '/' && ref[1] == '/')
	{
		rc = snprintf(scheme_ref, sizeof(scheme_ref), "%s:%s",
		              base->https ? "https" : "http", ref);
		if(rc < 0 || (size_t)rc >= sizeof(scheme_ref)) return HTTP_E_TOO_LONG;
		return http_url_parse(out, scheme_ref);
	}

	/* Everything else keeps the scheme, the host and the port. Built in a
	*  copy, so out may be the same struct as base. */
	u = *base;

	if(ref[0] == '\0' || ref[0] == '#')
	{
		*out = u;
		return 0;
	}

	if(ref[0] == '/')
	{
		rc = set_path(&u, ref);
	}
	else
	{
		/* "?q" replaces the query; "x" replaces the last segment. Either
		*  way the base path is kept up to a point and the reference goes
		*  after it. */
		cut = strchr(base->path, '?');
		keep = (cut != 0) ? (size_t)(cut - base->path) : strlen(base->path);

		if(ref[0] != '?')
			while(keep > 0 && base->path[keep - 1] != '/') keep--;

		if(keep + strlen(ref) >= sizeof(merged)) return HTTP_E_TOO_LONG;

		memcpy(merged, base->path, keep);
		strlcpy(merged + keep, ref, sizeof(merged) - keep);
		rc = set_path(&u, merged);
	}

	if(rc != 0) return rc;

	remove_dots(u.path);
	*out = u;
	return 0;
}

void http_url_format(const http_url *u, char *buf, size_t len)
{
	if(u->port == (u->https ? 443 : 80))
		snprintf(buf, len, "%s://%s%s", u->https ? "https" : "http",
		         u->host, u->path);
	else
		snprintf(buf, len, "%s://%s:%d%s", u->https ? "https" : "http",
		         u->host, u->port, u->path);
}

/* ------------------------------------------------------------------ */
/* The response parser                                                 */
/* ------------------------------------------------------------------ */

void http_parser_init(http_parser *p, const http_sink *sink, void *user)
{
	memset(p, 0, sizeof(*p));
	p->status = -1;
	p->state  = PS_STATUS;
	p->sink   = sink;
	p->user   = user;
}

static void give_body(http_parser *p, const unsigned char *data, unsigned long n)
{
	if(n == 0) return;

	p->body_bytes += n;
	if(p->sink != 0 && p->sink->body != 0) p->sink->body(p->user, data, n);
}

static void tell_head_done(http_parser *p)
{
	if(p->sink != 0 && p->sink->head_done != 0) p->sink->head_done(p->user);
}

/* Not HTTP: say the head is over and hand out what was held as body. */
static void go_raw(http_parser *p, int with_newline)
{
	p->not_http = 1;
	p->state = PS_UNTIL_END;

	tell_head_done(p);
	give_body(p, (const unsigned char *)p->line, (unsigned long)p->line_held);
	if(with_newline) give_body(p, (const unsigned char *)"\n", 1);

	p->line_held = 0;
	p->line_cut  = 0;
}

/* "HTTP/1.1 200 OK" -> 200; -1 for anything not shaped like that. */
static int status_from(const char *line)
{
	const char *s;
	int code;
	int i;

	s = strchr(line, ' ');
	if(s == 0) return -1;
	s++;

	code = 0;
	for(i = 0; i < 3; i++)
	{
		if(s[i] < '0' || s[i] > '9') return -1;
		code = code * 10 + (s[i] - '0');
	}

	if(s[3] != '\0' && s[3] != ' ') return -1;
	return code;
}

/* The value of the header in line if it is the one named, leading blanks
*  skipped; 0 otherwise. Header names are case-insensitive. */
static const char *header_value(const char *line, const char *name)
{
	size_t n = strlen(name);

	if(strncasecmp(line, name, n) != 0 || line[n] != ':') return 0;

	line += n + 1;
	while(*line == ' ' || *line == '\t') line++;
	return line;
}

/* Does the comma-separated list END in the token? Trailing blanks are
*  ignored, and so is case. "gzip, chunked" ends in chunked; "chunked, gzip"
*  does not, and then the body runs until the close (RFC 9112, 6.3). */
static int list_ends_with(const char *v, const char *token)
{
	size_t vlen = strlen(v);
	size_t tlen = strlen(token);
	size_t start;

	while(vlen > 0 && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t')) vlen--;
	if(vlen < tlen) return 0;

	start = vlen - tlen;
	if(strncasecmp(v + start, token, tlen) != 0) return 0;

	return start == 0 || v[start - 1] == ',' || v[start - 1] == ' ' || v[start - 1] == '\t';
}

/* The headers the parser itself acts on. */
static int header_seen(http_parser *p, const char *line, int cut)
{
	const char *v;
	unsigned long n;
	char *end;

	if((v = header_value(line, "Content-Length")) != 0)
	{
		if(*v < '0' || *v > '9') return HTTP_E_LENGTH;

		n = strtoul(v, &end, 10);
		while(*end == ' ' || *end == '\t') end++;
		if(*end != '\0' || n == 0xFFFFFFFFUL) return HTTP_E_LENGTH;

		/* Two lengths that disagree are how request smuggling starts;
		*  the same one twice is merely redundant. */
		if(p->has_length && p->length != n) return HTTP_E_LENGTH;

		p->has_length = 1;
		p->length     = n;
	}
	else if((v = header_value(line, "Transfer-Encoding")) != 0)
	{
		/* Recorded either way: a Transfer-Encoding that is not chunked
		*  still overrides Content-Length, and the body then runs to the
		*  close. "chunked" == 2 marks that case for head_end(). */
		p->chunked = list_ends_with(v, "chunked") ? 1 : 2;
	}
	else if((v = header_value(line, "Content-Encoding")) != 0)
	{
		if(strcasecmp(v, "identity") != 0 && *v != '\0') p->compressed = 1;
	}
	else if((v = header_value(line, "Location")) != 0)
	{
		strlcpy(p->location, v, sizeof(p->location));
		p->location_cut = cut || strlen(v) >= sizeof(p->location);
	}

	return 0;
}

/* The blank line after the headers. */
static void head_end(http_parser *p)
{
	/* 1xx: an interim answer. Its headers mean nothing for the real one,
	*  which starts with the next status line. */
	if(p->status >= 100 && p->status < 200)
	{
		p->status = -1;
		p->chunked = 0;
		p->has_length = 0;
		p->length = 0;
		p->compressed = 0;
		p->location[0] = '\0';
		p->location_cut = 0;
		p->state = PS_STATUS;
		return;
	}

	tell_head_done(p);

	if(p->status == 204 || p->status == 304)
		p->state = PS_DONE;
	else if(p->chunked == 1)
		p->state = PS_CHUNK_SIZE;
	else if(p->chunked == 2)
		p->state = PS_UNTIL_END;
	else if(p->has_length)
	{
		p->left  = p->length;
		p->state = (p->length == 0) ? PS_DONE : PS_LENGTH;
	}
	else
		p->state = PS_UNTIL_END;
}

/* A chunk's size line: hexadecimal, then optionally ";extension". */
static int chunk_size(http_parser *p, const char *line)
{
	unsigned long n = 0;
	int digits = 0;
	int d;

	while(*line == ' ' || *line == '\t') line++;

	for(; *line != '\0'; line++)
	{
		if(*line >= '0' && *line <= '9')      d = *line - '0';
		else if(*line >= 'a' && *line <= 'f') d = *line - 'a' + 10;
		else if(*line >= 'A' && *line <= 'F') d = *line - 'A' + 10;
		else break;

		if(n > (0xFFFFFFFFUL >> 4)) return HTTP_E_CHUNK;
		n = (n << 4) | (unsigned long)d;
		digits++;
	}

	if(digits == 0) return HTTP_E_CHUNK;
	while(*line == ' ' || *line == '\t') line++;
	if(*line != '\0' && *line != ';') return HTTP_E_CHUNK;

	if(n == 0)
	{
		p->state = PS_TRAILER;
	} else {
		p->left  = n;
		p->state = PS_CHUNK_DATA;
	}

	return 0;
}

/* A line of one of the line states is complete. */
static int line_done(http_parser *p)
{
	int held = p->line_held;
	int cut  = p->line_cut;

	p->line[held] = '\0';
	p->line_held  = 0;
	p->line_cut   = 0;

	switch(p->state)
	{
	case PS_STATUS:
		/* Blank lines before the status line are tolerated, as RFC 9112
		*  asks of a client. */
		if(held == 0) return 0;

		if(strncmp(p->line, "HTTP/", 5) != 0)
		{
			p->line_held = held;
			go_raw(p, 1);
			return 0;
		}

		p->status = status_from(p->line);
		if(p->sink != 0 && p->sink->status != 0) p->sink->status(p->user, p->line, cut);
		p->state = PS_HEADER;
		return 0;

	case PS_HEADER:
		if(held == 0)
		{
			head_end(p);
			return 0;
		}

		/* Blanks after a value are not part of it (RFC 9110, 5.5): a
		*  "Location: /next " goes to /next, not to /next%20. Trimmed
		*  only after the test above, so a line of blanks stays a line. */
		while(held > 0 && (p->line[held - 1] == ' ' || p->line[held - 1] == '\t'))
			p->line[--held] = '\0';

		if(p->sink != 0 && p->sink->header != 0) p->sink->header(p->user, p->line, cut);
		return header_seen(p, p->line, cut);

	case PS_CHUNK_SIZE:
		return chunk_size(p, p->line);

	case PS_CHUNK_END:
		if(held != 0) return HTTP_E_CHUNK;
		p->state = PS_CHUNK_SIZE;
		return 0;

	case PS_TRAILER:
		if(held == 0) p->state = PS_DONE;
		return 0;
	}

	return 0;
}

int http_parser_feed(http_parser *p, const unsigned char *data, unsigned long len)
{
	unsigned long i = 0;
	unsigned long n;
	unsigned char c;
	int rc;

	p->seen += len;

	while(i < len)
	{
		switch(p->state)
		{
		case PS_DONE:
			return HTTP_DONE;

		case PS_LENGTH:
		case PS_CHUNK_DATA:
			n = len - i;
			if(n > p->left) n = p->left;

			give_body(p, data + i, n);
			p->left -= n;
			i += n;

			if(p->left == 0)
				p->state = (p->state == PS_LENGTH) ? PS_DONE : PS_CHUNK_END;
			continue;

		case PS_UNTIL_END:
			give_body(p, data + i, len - i);
			i = len;
			continue;

		default:
			break;
		}

		/* One of the line states. */
		c = data[i++];

		if(c == '\r') continue;

		if(c == '\n')
		{
			rc = line_done(p);
			if(rc < 0) return rc;
			continue;
		}

		if(p->line_held < HTTP_LINE_MAX - 1)
		{
			p->line[p->line_held++] = (char)c;
		} else {
			p->line_cut = 1;
			p->dropped++;
		}

		/* Five bytes are enough to know whether this is HTTP at all. A
		*  binary reply may never contain a '\n', and waiting for one would
		*  hold all of it back. */
		if(p->state == PS_STATUS && p->line_held == 5 &&
		   strncmp(p->line, "HTTP/", 5) != 0)
			go_raw(p, 0);
	}

	return (p->state == PS_DONE) ? HTTP_DONE : HTTP_MORE;
}

int http_parser_end(http_parser *p)
{
	switch(p->state)
	{
	case PS_DONE:
	case PS_UNTIL_END:
		p->state = PS_DONE;
		return HTTP_DONE;

	case PS_STATUS:
		if(p->seen == 0) return HTTP_E_EMPTY;

		/* Fewer than five bytes, and they do not start "HTTP/": a reply,
		*  just not an HTTP one. */
		if(p->line_held > 0 && strncmp(p->line, "HTTP/", (size_t)p->line_held) != 0)
		{
			go_raw(p, 0);
			p->state = PS_DONE;
			return HTTP_DONE;
		}
		return HTTP_E_HEAD_CUT;

	case PS_HEADER:
		return HTTP_E_HEAD_CUT;

	/* The last chunk was in: every byte of the body arrived, and only the
	*  blank line that ends the trailer is missing. */
	case PS_TRAILER:
		p->state = PS_DONE;
		return HTTP_DONE;

	default:
		return HTTP_E_BODY_CUT;
	}
}

/* ------------------------------------------------------------------ */
/* One request                                                         */
/* ------------------------------------------------------------------ */

/* Milliseconds since some moment before this program started, for the
*  idle timeout. CLOCK_MONOTONIC is the clock that never steps, and in 64
*  bits it never wraps either. */
static long long now_ms(void)
{
	struct timespec ts;

	if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* A send() or recv() result as this library counts: bytes, or -errno. */
static int io_result(ssize_t n)
{
	return n < 0 ? -errno : (int)n;
}

/* Gives the connection back, whichever kind it is. */
static void release(http_request *r)
{
	if(r->tls != 0)
	{
		tls_close(r->tls);          /* closes the socket too */
		r->tls = 0;
		r->sock = -1;
	}
	else if(r->sock >= 0)
	{
		close(r->sock);
		r->sock = -1;
	}
}

static int fail(http_request *r, int err)
{
	release(r);
	r->error = err;
	r->phase = HTTP_FAILED;
	return 1;
}

static int finish(http_request *r)
{
	release(r);
	r->phase = HTTP_FINISHED;
	return 1;
}

int http_start(http_request *r)
{
	char port[8];
	int len;

	r->phase    = HTTP_RESOLVING;
	r->error    = 0;
	r->sent     = 0;
	r->received = 0;
	r->tls      = 0;
	r->sock     = -1;
	memset(&r->addr, 0, sizeof(r->addr));

	http_parser_init(&r->parser, r->sink, r->user);

	/* Host: carries the port only when it is not the scheme's own, as
	*  browsers send it; some servers compare it literally. */
	port[0] = '\0';
	if(r->url.port != (r->url.https ? 443 : 80))
		snprintf(port, sizeof(port), ":%d", r->url.port);

	len = snprintf(r->request, sizeof(r->request),
	               "GET %s HTTP/1.1\r\n"
	               "Host: %s%s\r\n"
	               "User-Agent: %s\r\n"
	               "Accept: */*\r\n"
	               "Accept-Encoding: identity\r\n"
	               "Connection: close\r\n"
	               "\r\n",
	               r->url.path, r->url.host, port,
	               r->agent != 0 ? r->agent : HTTP_AGENT);

	if(len < 0 || (size_t)len >= sizeof(r->request))
	{
		fail(r, HTTP_E_TOO_LONG);
		return HTTP_E_TOO_LONG;
	}

	r->request_len = len;
	r->last_progress = now_ms();
	return 0;
}

/* getaddrinfo()'s answer in this library's terms. The two outcomes a
*  person can act on get sentences of their own: the name does not exist,
*  or nobody could be asked -- no DNS server answered, or the machine has no
*  address yet, which getaddrinfo() reports alike as EAI_AGAIN. */
static int lookup_error(int rc)
{
	switch(rc)
	{
	case EAI_NONAME: return HTTP_E_NONAME;
	case EAI_MEMORY: return -ENOMEM;
	case EAI_SYSTEM: return errno != 0 ? -errno : HTTP_E_LOOKUP;
	default:         return HTTP_E_LOOKUP;
	}
}

/* The address, then a non-blocking socket and the connect() that puts the
*  SYN on the wire. A dotted quad is not sent to the resolver -- that is
*  what makes "fetch 10.0.2.2" work on a machine with an address but no DNS
*  server -- and inet_pton() is strict about what one is: four decimal
*  numbers, nothing around them. */
static int step_resolve(http_request *r)
{
	struct addrinfo hints;
	struct addrinfo *found;
	struct sockaddr_in to;
	int rc;

	if(inet_pton(AF_INET, r->url.host, &r->addr) != 1)
	{
		memset(&hints, 0, sizeof(hints));
		hints.ai_family   = AF_INET;
		hints.ai_socktype = SOCK_STREAM;

		rc = getaddrinfo(r->url.host, 0, &hints, &found);
		if(rc != 0) return fail(r, lookup_error(rc));

		r->addr = ((const struct sockaddr_in *)(const void *)
		           found->ai_addr)->sin_addr;
		freeaddrinfo(found);
	}

	r->sock = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
	if(r->sock < 0)
	{
		rc = -errno;
		r->sock = -1;
		return fail(r, rc);
	}

	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_port   = htons((uint16_t)r->url.port);
	to.sin_addr   = r->addr;

	if(connect(r->sock, (const struct sockaddr *)&to, sizeof(to)) != 0 &&
	   errno != EINPROGRESS)
		return fail(r, -errno);

	r->phase = HTTP_CONNECTING;
	return 1;
}

/* A non-blocking connect() is over when the socket is writable -- or has
*  failed, which poll() reports as writable too -- and SO_ERROR tells the
*  two apart: 0, or why it failed. ECONNREFUSED is a reset answering the
*  SYN, ETIMEDOUT is nothing answering at all. */
static int step_connect(http_request *r)
{
	struct pollfd p;
	socklen_t len;
	int err;

	p.fd      = r->sock;
	p.events  = POLLOUT;
	p.revents = 0;

	if(poll(&p, 1, 0) < 0) return fail(r, -errno);
	if(p.revents == 0) return 0;
	if(p.revents & POLLNVAL) return fail(r, -EBADF);

	err = 0;
	len = sizeof(err);
	if(getsockopt(r->sock, SOL_SOCKET, SO_ERROR, &err, &len) != 0)
		return fail(r, -errno);
	if(err != 0) return fail(r, -err);

	if(!r->url.https)
	{
		r->phase = HTTP_SENDING;
		return 1;
	}

	r->tls = tls_open(r->sock, r->url.host,
	                  (r->flags & HTTP_INSECURE) ? TLS_INSECURE : 0, &err);
	if(r->tls == 0) return fail(r, err);

	r->phase = HTTP_HANDSHAKE;
	return 1;
}

/* Bytes moving under TLS count as progress for the idle timeout even when
*  nothing comes out yet: a slow handshake, or a 16 KiB record arriving at a
*  trickle, is a connection that is alive. */
static int tls_moved(http_request *r, unsigned long before)
{
	return tls_received(r->tls) != before;
}

static int step_handshake(http_request *r)
{
	unsigned long before = tls_received(r->tls);
	int rc = tls_handshake(r->tls);

	if(rc == TLS_AGAIN) return tls_moved(r, before);
	if(rc != 0) return fail(r, rc);

	r->phase = HTTP_SENDING;
	return 1;
}

/* MSG_NOSIGNAL: a peer that has gone away is an EPIPE to report, not a
*  signal to die of. TomatOS delivers no SIGPIPE anyway; the flag says what
*  this code expects wherever it is compiled. */
static int step_send(http_request *r)
{
	const char *from = r->request + r->sent;
	unsigned long left = (unsigned long)r->request_len - r->sent;
	int n;

	if(r->tls != 0) n = tls_write(r->tls, from, left);
	else            n = io_result(send(r->sock, from, left, MSG_NOSIGNAL));

	if(n == -EAGAIN || n == 0) return 0;
	if(n < 0) return fail(r, n);
	if((unsigned long)n > left) return fail(r, -EINVAL);

	r->sent += (unsigned long)n;
	if(r->sent == (unsigned long)r->request_len) r->phase = HTTP_RECEIVING;
	return 1;
}

static int step_receive(http_request *r)
{
	unsigned long before = 0;
	int n;
	int rc;

	if(r->tls != 0)
	{
		before = tls_received(r->tls);
		n = tls_read(r->tls, r->buf, sizeof(r->buf));
		if(n == TLS_AGAIN) return tls_moved(r, before);
	}
	else n = io_result(recv(r->sock, r->buf, sizeof(r->buf), 0));

	if(n == -EAGAIN) return 0;
	if(n < 0) return fail(r, n);

	if(n == 0)
	{
		rc = http_parser_end(&r->parser);
		if(rc < 0) return fail(r, rc);
		return finish(r);
	}

	/* The count came across the privilege boundary (or out of BearSSL);
	*  believing one larger than the buffer would mean having read past it. */
	if((unsigned long)n > sizeof(r->buf)) return fail(r, -EINVAL);

	r->received += (unsigned long)n;

	rc = http_parser_feed(&r->parser, r->buf, (unsigned long)n);
	if(rc < 0) return fail(r, rc);
	if(rc == HTTP_DONE) return finish(r);
	return 1;
}

int http_step(http_request *r)
{
	long long now;
	int moved;

	switch(r->phase)
	{
	case HTTP_RESOLVING:  moved = step_resolve(r);   break;
	case HTTP_CONNECTING: moved = step_connect(r);   break;
	case HTTP_HANDSHAKE:  moved = step_handshake(r); break;
	case HTTP_SENDING:    moved = step_send(r);      break;
	case HTTP_RECEIVING:  moved = step_receive(r);   break;
	default:              return 0;
	}

	now = now_ms();

	if(moved)
	{
		r->last_progress = now;
		return 1;
	}

	if(now - r->last_progress > HTTP_IDLE_MS) return fail(r, HTTP_E_TIMEOUT);

	return 0;
}

/* Under TLS the engine decides: during the handshake, and even while this
*  side only reads, it may have records of its own to send first. */
int http_wants(const http_request *r, int *fd)
{
	*fd = r->sock;

	switch(r->phase)
	{
	case HTTP_CONNECTING:
		return POLLOUT;
	case HTTP_HANDSHAKE:
		return tls_wants(r->tls);
	case HTTP_SENDING:
		return r->tls != 0 ? tls_wants(r->tls) : POLLOUT;
	case HTTP_RECEIVING:
		return r->tls != 0 ? tls_wants(r->tls) : POLLIN;
	default:
		*fd = -1;
		return 0;
	}
}

void http_stop(http_request *r)
{
	release(r);
}

const char *http_strerror(int err)
{
	if(TLS_IS_ERROR(err)) return tls_strerror(err);

	switch(err)
	{
	case HTTP_E_URL:
		return "that is not a URL this can fetch (IPv4 hosts only, no "
		       "user names)";
	case HTTP_E_SCHEME:
		return "only http:// and https:// can be fetched";
	case HTTP_E_TOO_LONG:
		return "the host or the path is too long";
	case HTTP_E_EMPTY:
		return "the server accepted the connection and closed it without "
		       "sending a single byte";
	case HTTP_E_HEAD_CUT:
		return "the reply ended inside its headers";
	case HTTP_E_BODY_CUT:
		return "the reply ended before its body was complete";
	case HTTP_E_CHUNK:
		return "the reply's chunked encoding is broken";
	case HTTP_E_LENGTH:
		return "the reply's Content-Length is unusable";
	case HTTP_E_TIMEOUT:
		return "nothing happened for 30 seconds, so the request was "
		       "given up";
	case HTTP_E_NONAME:
		return "there is no such name";
	case HTTP_E_LOOKUP:
		return "the name could not be looked up -- no DNS server "
		       "answered, or this machine has no address yet "
		       "(\"ifconfig\" shows what it has)";
	default:
		return 0;
	}
}
