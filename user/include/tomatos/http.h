/* TomatOS - HTTP for programs
*  Desc: URLs, one HTTP/1.1 GET over TCP or TLS, and the response taken apart.
*
*  The library is user/lib/http/http.c. Three layers, each usable alone:
*
*    http_url_*      parse a URL, resolve a Location: against the page it
*                    came from, print one back.
*    http_parser     takes the bytes of a response however they arrive --
*                    one at a time or 4 KiB at once, split anywhere -- and
*                    hands out the status line, each header and the body,
*                    with chunked transfer coding already removed.
*    http_request    the whole exchange: look the name up, connect, TLS for
*                    https, send the GET, feed the answer to the parser.
*                    Driven by http_step(), which never waits.
*
*  The request layer switches the program's network calls to the
*  non-waiting mode (SYS_NETOPT_NOWAIT) in http_start(); that is the price
*  of a step function, and the reason the waiting happens in the caller's
*  loop, where a key press can still be noticed.
*
*  Errors are negative: the SYS_E* codes from the network, the TLS_* codes
*  of tls.h, and the HTTP_E* codes below. http_strerror() has a sentence for
*  the last two kinds.
*/
#ifndef TOMATOS_HTTP_H
#define TOMATOS_HTTP_H

#include "stddef.h"
#include <tomatos/tls.h>

#define HTTP_HOST_MAX       256
#define HTTP_PATH_MAX       1024
#define HTTP_URL_MAX        (16 + HTTP_HOST_MAX + HTTP_PATH_MAX)
#define HTTP_LINE_MAX       1024     /* one header line; longer ones are cut */
#define HTTP_LOCATION_MAX   1024

/* HTTP's own errors -- clear of the SYS_E* codes and of tls.h's range
*  (-1000 to -2023), so one number says which layer it came from. */
#define HTTP_E_BASE         3000
#define HTTP_E_URL          (-(HTTP_E_BASE + 1))  /* not a URL this can fetch  */
#define HTTP_E_SCHEME       (-(HTTP_E_BASE + 2))  /* not http:// or https://   */
#define HTTP_E_TOO_LONG     (-(HTTP_E_BASE + 3))  /* host or path too long     */
#define HTTP_E_EMPTY        (-(HTTP_E_BASE + 4))  /* closed before one byte    */
#define HTTP_E_HEAD_CUT     (-(HTTP_E_BASE + 5))  /* ended inside the headers  */
#define HTTP_E_BODY_CUT     (-(HTTP_E_BASE + 6))  /* ended before the body did */
#define HTTP_E_CHUNK        (-(HTTP_E_BASE + 7))  /* chunked coding is broken  */
#define HTTP_E_LENGTH       (-(HTTP_E_BASE + 8))  /* Content-Length unusable   */
#define HTTP_E_TIMEOUT      (-(HTTP_E_BASE + 9))  /* no progress for too long  */

#define HTTP_IS_ERROR(e)    ((e) <= -HTTP_E_BASE && (e) > -(HTTP_E_BASE + 100))

/* ------------------------------------------------------------------ */
/* URLs                                                                */
/* ------------------------------------------------------------------ */

typedef struct
{
	int  https;                       /* 0 for http://, 1 for https://     */
	int  port;                        /* always set; 80 or 443 by default  */
	char host[HTTP_HOST_MAX];         /* lower case                        */
	char path[HTTP_PATH_MAX];         /* starts with '/', query included,  */
	                                  /*  fragment removed, spaces encoded */
} http_url;

/* "https://example.com:8443/a/b?c". Without a scheme, http:// is assumed,
*  so "example.com/index.html" works. Returns 0 or an HTTP_E_* code. */
int http_url_parse(http_url *out, const char *text);

/* A reference -- what a Location: header holds -- resolved against the URL
*  of the page it came from, as RFC 3986 section 5 does it: absolute,
*  "//host/x", "/x", "?q", "x" and "../x" all work. Returns 0 or HTTP_E_*. */
int http_url_join(http_url *out, const http_url *base, const char *ref);

/* The URL as text, the port only when it is not the scheme's default. */
void http_url_format(const http_url *u, char *buf, size_t len);

/* ------------------------------------------------------------------ */
/* The response parser                                                 */
/* ------------------------------------------------------------------ */

/* What the parser reports, as it finds it. Any of them may be 0. Lines come
*  without their CR LF and NUL terminated; a line longer than HTTP_LINE_MAX
*  is cut, and "cut" says so. */
typedef struct
{
	void (*status)(void *user, const char *line, int cut);
	void (*header)(void *user, const char *line, int cut);
	void (*head_done)(void *user);
	void (*body)(void *user, const unsigned char *data, unsigned long len);
} http_sink;

typedef struct
{
	/* What has been learned so far. */
	int           status;             /* the code, -1 until known/readable */
	int           not_http;           /* the reply did not begin "HTTP/"   */
	int           chunked;            /* Transfer-Encoding: chunked        */
	int           has_length;         /* Content-Length was given          */
	unsigned long length;             /* ... and said this                 */
	int           compressed;         /* Content-Encoding other than identity */
	char          location[HTTP_LOCATION_MAX];
	int           location_cut;       /* Location was longer than that     */
	unsigned long body_bytes;         /* body handed out so far            */
	unsigned long dropped;            /* header bytes past HTTP_LINE_MAX   */

	/* The parser's own. */
	int           state;
	unsigned long left;               /* body or chunk bytes still due     */
	unsigned long seen;               /* bytes fed in, all of them         */
	int           line_held;
	int           line_cut;
	char          line[HTTP_LINE_MAX];

	const http_sink *sink;
	void         *user;
} http_parser;

#define HTTP_MORE           0        /* http_parser_feed(): keep feeding   */
#define HTTP_DONE           1        /* the response is complete           */

void http_parser_init(http_parser *p, const http_sink *sink, void *user);

/* Feeds len bytes. Returns HTTP_MORE, HTTP_DONE (bytes after the end are
*  ignored), or a negative HTTP_E_* code. */
int http_parser_feed(http_parser *p, const unsigned char *data, unsigned long len);

/* The connection has ended: HTTP_DONE if the response is complete by its
*  own rules, or the HTTP_E_* code saying where it was cut off. */
int http_parser_end(http_parser *p);

/* ------------------------------------------------------------------ */
/* One request                                                         */
/* ------------------------------------------------------------------ */

#define HTTP_INSECURE       0x01     /* https without checking the certificate */

/* Where a request is. They follow each other in this order. */
#define HTTP_RESOLVING      0
#define HTTP_CONNECTING     1
#define HTTP_HANDSHAKE      2        /* https only                          */
#define HTTP_SENDING        3
#define HTTP_RECEIVING      4
#define HTTP_FINISHED       5        /* the response is complete            */
#define HTTP_FAILED         6        /* see .error                          */

/* How long a request may go without any progress before it is given up --
*  the kernel's own timeouts end most failures sooner. */
#define HTTP_IDLE_MS        30000

#define HTTP_REQUEST_MAX    (HTTP_HOST_MAX + HTTP_PATH_MAX + 256)
#define HTTP_CHUNK          4096

typedef struct
{
	/* Filled in by the caller before http_start(). */
	http_url         url;
	unsigned         flags;           /* HTTP_INSECURE                     */
	const char      *agent;           /* User-Agent, 0 for the default     */
	const http_sink *sink;
	void            *user;

	/* Read by the caller. */
	int              phase;           /* HTTP_*                            */
	int              error;           /* when HTTP_FAILED                  */
	unsigned long    ip;              /* once resolved                     */
	unsigned long    sent;            /* request bytes sent                */
	unsigned long    received;        /* response bytes, as HTTP sees them */
	http_parser      parser;
	tls_conn        *tls;             /* https, once connected             */

	/* The library's. */
	int              sock;
	int              request_len;
	int              last_progress;   /* sys_uptime() of the last progress */
	char             request[HTTP_REQUEST_MAX];
	unsigned char    buf[HTTP_CHUNK];
} http_request;

/* Begins the exchange. Returns 0, or a negative error and HTTP_FAILED.
*  A request that was started before must have ended -- HTTP_FINISHED,
*  HTTP_FAILED or http_stop() -- before it is started again: this resets the
*  struct and does not look at what it held. */
int http_start(http_request *r);

/* Does whatever can be done now. Returns 1 when something happened (call
*  again straight away), 0 when it is waiting for the network (call again
*  after a short sleep). The phase says when it is over. A call does a
*  bounded amount of work, so the caller's own checks -- a key, a clock --
*  keep running however fast the data comes. */
int http_step(http_request *r);

/* Ends the exchange wherever it is and gives back the connection. Safe to
*  call more than once, and after HTTP_FINISHED or HTTP_FAILED. */
void http_stop(http_request *r);

/* An HTTP_E_* or TLS error as a sentence without a full stop; 0 for the
*  SYS_E* codes, which the caller explains in its own words. */
const char *http_strerror(int err);

#endif
