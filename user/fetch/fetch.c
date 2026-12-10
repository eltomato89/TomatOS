/* TomatOS - fetch: retrieve a page over HTTP or HTTPS
*  Desc: The command line face of the HTTP library, user/lib/http/http.c.
*
*  This program is the reason TCP is not a shell command. The kernel gained
*  calls to look a name up and to connect, send, receive and close -- the
*  BSD sockets now: getaddrinfo(), socket(), connect(), send(), recv(),
*  close(). What sits on top of them is a text protocol, a TLS library and
*  a formatter for a human reader, and none of those has any business
*  running with the whole address space in reach. "ping" and "nslookup"
*  stayed in the kernel because they ARE the protocol they speak; an HTTP
*  client is a program that happens to use one.
*
*  The protocol itself now lives in the library -- URLs, the request, the
*  response parser with chunked decoding, TLS through BearSSL -- because a
*  browser will need exactly those pieces and should not have to take them
*  out of a command line tool. What is left here is what a person at the
*  console needs: arguments, messages, the screen, the disk.
*
*  ------------------------------------------------------------------------
*  The command line: a URL, or the three old arguments
*  ------------------------------------------------------------------------
*      fetch [-i] [-k | -A FILE] [-o FILE] URL
*      fetch [-i] [-o FILE] HOST [PATH] [PORT]
*
*  fetch used to refuse URLs: splitting one meant a parser, and the three
*  parts typed apart were exactly what the calls wanted. Redirects changed
*  that. A Location: header IS a URL, often a relative one, so a URL parser
*  had to exist anyway, and with it typing one is free. "https://" is also
*  the only way to say "use TLS" that anybody would guess.
*
*  The old form still works and still means plain HTTP: one argument is a
*  URL (http:// assumed when no scheme is given, so "example.com/x" works),
*  two or three are HOST PATH PORT as before. Scripts and fingers that know
*  "fetch 10.0.2.2 / 8080" keep working.
*
*  ------------------------------------------------------------------------
*  HTTPS, and -k
*  ------------------------------------------------------------------------
*  An https URL gets TLS 1.2 and the server's certificate checked against
*  the roots in /SHARE/TLS/CACERTS.PEM (Mozilla's list) and, if there is
*  one, /ETC/TLS/CACERTS.PEM (the user's own): the chain, the signatures,
*  the dates and the name. -A FILE checks against the roots in FILE alone. A certificate that fails any of it ends the fetch with the reason
*  in words ("the certificate has expired", "issued for a different name"),
*  before the request is sent -- a page from a server that cannot prove who
*  it is is not shown at all.
*
*  -k turns the check off. It exists for test servers with a certificate of
*  their own making, and the line that reports the handshake says, every
*  time, that nothing was checked. It is not a way to "make an error go
*  away": with -k, anybody between here and the server can read the page and
*  change it.
*
*  ------------------------------------------------------------------------
*  Redirects are followed
*  ------------------------------------------------------------------------
*  This used to be a decision against: most redirects went to https, which
*  this machine could not speak, so following them mostly moved the same
*  error one connection later. With TLS that reason is gone. 301, 302, 303,
*  307 and 308 are followed, up to FETCH_HOPS of them -- a loop between two
*  addresses ends there and says so. Each hop's status line is printed,
*  then where it leads; its body (a stub nobody reads) is not. -o applies to
*  the page at the end of the chain.
*
*  ------------------------------------------------------------------------
*  Nothing waits but the loop
*  ------------------------------------------------------------------------
*  The library never blocks on the network -- its socket is non-blocking,
*  and every call answers EAGAIN instead of waiting -- so the waiting
*  happens here, in a loop that steps the request and, when a step moved
*  nothing, waits in poll() for whatever the request waits for
*  (http_wants()) AND for the keyboard. A key stops the fetch at any point:
*  a connection that is not answered, a handshake with a server that has
*  gone quiet, or a page that will not end. With the old blocking calls a
*  stuck receive could only be waited out.
*
*  The one step a key cannot interrupt is looking up a name: getaddrinfo()
*  waits for its answer, up to about ten seconds when no DNS server
*  answers. Ctrl+C still ends it, as it ends any program -- Ctrl+C is the
*  shell's, not this program's, see below. An address typed as digits is
*  never looked up.
*
*  ------------------------------------------------------------------------
*  The keyboard is a terminal now
*  ------------------------------------------------------------------------
*  The console is a terminal with a line discipline (src/kernel/tty.c), and
*  in its normal, canonical mode a key is not readable until Enter ends the
*  line -- and it is echoed on the way. That would turn "a key stops it"
*  into "a line stops it" and print the key into the page. So while the
*  requests run, the terminal is switched to non-canonical mode without
*  echo, where each key is readable the moment it is pressed, and it is
*  switched back as soon as the transfer is over. An atexit() handler, and
*  the kernel, which puts the settings back when the program that changed
*  them ends however it ends, make sure it never stays that way.
*
*  ISIG stays on: Ctrl+C is not a key this program reads but the shell's
*  request to stop it, and the shell does. When standard input is not a
*  terminal -- a file, or another program -- nothing is watched: reading it
*  would take input that is not a key press.
*
*  ------------------------------------------------------------------------
*  A page can be a JPEG
*  ------------------------------------------------------------------------
*  cat faced this exact question about files and answered it (see the long
*  note in user/cat/cat.c); this program answers it the same way rather than
*  inventing a second convention for the same screen. The console processes
*  no output: it acts on the control characters it is handed, so 0x08 walks
*  the cursor backwards over text that is already there and 0x0D throws it
*  to the left margin for the next line to overwrite. An image printed
*  verbatim does not display as garbage, it scribbles over the shell.
*
*  So: printable ASCII 0x20..0x7E, '\n' and '\t' pass through; '\r' is
*  dropped because CR LF line ends would otherwise decorate every line;
*  everything else becomes '.'. And, as in cat, what is not shown is COUNTED
*  -- the trailer's "not printable" figure is what turns a screen of dots
*  from a lie about the bytes into a statement about them.
*
*  ------------------------------------------------------------------------
*  What the status code does, and what it does not do
*  ------------------------------------------------------------------------
*  The status line is always printed. A 404 or a 500 is the server answering
*  the question that was asked; the transaction succeeded and the exit status
*  says so. Exit 1 is kept for the cases where no answer arrived or the
*  answer was cut off -- the name did not resolve, the connection or the
*  certificate failed, the stream ended inside the response, a key press
*  stopped the transfer. A program that treated a 404 as its own failure
*  would be lying about which side of the wire the problem is on.
*
*  ------------------------------------------------------------------------
*  -o FILE: keeping the page instead of watching it go past
*  ------------------------------------------------------------------------
*  With -o the BODY goes to a file and nothing else changes: the status line,
*  the headers under -i and every message this program makes are still printed
*  on the screen. That split is the whole point. A 404 written silently into a
*  file is the worst outcome this program could produce -- the file would look
*  like the page that was asked for -- so what the server said is never the
*  thing that gets redirected away from the reader.
*
*  Four decisions make up the feature, and each of them is a refusal to guess:
*
*    1. ONLY A 200 IS WRITTEN. 200 is the one code that means "here is the
*       thing you asked for". A 404's body is an error page, a 301 that is
*       not followed has a stub nobody reads, and a reply that does not begin
*       with "HTTP/" is not a response at all. In each of those cases the
*       file is never created and the body is printed on the screen instead
*       -- because the reader now needs to SEE what the server actually
*       sent, which is exactly the information a saved file would have
*       hidden. And because -o asks for a file and no file was produced,
*       that exits non-zero, unlike a plain fetch of a 404 which is a
*       perfectly successful transaction.
*
*    2. AN EXISTING FILE IS NOT OVERWRITTEN. The file is opened with O_CREAT
*       and O_EXCL, which refuses a name that is taken, and this program
*       does not argue with that. What arrives over a network is not known
*       in advance -- it can be a redirect stub, a captive portal or nothing
*       at all -- and overwriting something that is already on the disk with
*       it, unasked, is a trade of a certainty for a guess. "rm FILE" is how
*       one says it was meant. The check is also made BEFORE the request goes
*       out, so a name that cannot be written -- taken, or in a directory
*       that is not there -- is discovered without spending a connection on
*       it.
*
*    3. THE FILE IS CREATED WHEN THE FIRST BODY BYTE IS DUE, not at startup.
*       A fetch that fails at the resolver, the connect or the certificate
*       then leaves nothing behind; an empty file named after a page that
*       was never retrieved is a small lie that outlives the message
*       explaining it.
*
*    4. A SHORT write() IS NOT AN ERROR, it is the volume filling up. The
*       write loop asks again for the remainder, and only ENOSPC -- not one
*       more byte was taken -- means "it will not take more". That case says
*       so, says how many bytes did reach the disk, and stops the transfer
*       -- there is no point pulling the rest of a page down a wire to throw
*       it away.
*
*  What is left behind after a failure differs between this program and cp,
*  and the difference is deliberate: a partial download is kept, because the
*  bytes came off a network and getting them again costs another transfer,
*  whereas cp deletes its partial copy because the source is still sitting
*  there intact and the fragment holds nothing the original does not.
*
*  The body reaches the file UNFILTERED. The 0x20..0x7E filter exists because
*  a control character reaching the console moves a cursor; a file has no
*  cursor, and "fetch -o" on a JPEG that stored dots instead of pixels would
*  be useless. So the filter is a property of the screen, not of the page, and
*  the trailer's "not printable" count -- which exists to repair the filter's
*  lie -- is absent when there is no filter to repair.
*/
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/http.h>

/* Exit statuses, as in ls and cat: 0 means the exchange completed, 1 means it
*  did not, 2 means the command line was wrong and nothing was attempted. */
#define FETCH_OK           0
#define FETCH_FAILED       1
#define FETCH_USAGE        2

/* The port of the old HOST PATH PORT form when none is given, and the range
*  one may be given in. */
#define FETCH_PORT         80
#define FETCH_PORT_MAX     65535

/* How many redirects are followed before the chain is called a loop. Five
*  is what curl's documentation suggests for interactive use and more than
*  any well-run site needs (http -> https -> www. is three). */
#define FETCH_HOPS         5

/* How long the loop waits in poll() when a step moved nothing. The socket
*  or a key ends the wait the moment either is ready, so this is not a
*  delay anybody sees: it is how often the request's own idle timeout gets
*  looked at while nothing happens at all. */
#define FETCH_WAIT_MS      500

/* The same, when the request names nothing to wait on (http_wants() says
*  0): a short sleep and another step, as this loop did before there was a
*  poll(). Short enough that a page is not slowed by it noticeably --
*  every step that DID move something is followed by the next at once --
*  and long enough that it costs no processor. */
#define FETCH_POLL_MS      10

/* What the server is told this is. Some servers answer 403 to a request with
*  no User-Agent at all, and Wikipedia asks for one that names the client. */
#define FETCH_AGENT        "TomatOS-fetch/2.0"

/* stdout's buffer. Everything on the screen -- the page, the headers and
*  every message -- goes through stdio, so it all keeps the order it was
*  written in, and stdout is fully buffered rather than flushed at every
*  line end: one write() per buffer instead of one per line of a page, as
*  the trap, the argument check and the console lock are per call, not per
*  byte. The buffer is emptied whenever the loop is about to wait (see
*  run_request()), so nothing that has arrived sits in it while nothing
*  else happens. */
#define FETCH_OUT          4096

/* How much body is staged before it is handed to write(). The filesystem
*  writes whole clusters, so a smaller buffer would only mean more traps for
*  the same bytes. A short return is handled by the loop in file_flush()
*  regardless of the size, so this is a throughput knob and nothing more. */
#define FETCH_FILE         4096

/* The one status code whose body is the thing that was asked for. See the
*  note at the top on why -o writes nothing for any other. */
#define FETCH_STATUS_OK    200

/* Where fetch's own messages wrap: the width every message in this file is
*  written to, so the sentences that come out of the HTTP and TLS libraries
*  line up with the rest. */
#define FETCH_WIDTH        72
#define FETCH_INDENT       "       "

/* cat's filter, byte for byte. */
#define FETCH_FIRST_PRINT  0x20
#define FETCH_LAST_PRINT   0x7E
#define FETCH_REPLACEMENT  '.'


/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

/* The request in flight -- the library's struct, which carries the parser,
*  the URL and 4 KiB of receive buffer. In .bss, as every buffer here is:
*  that started when the user stack was one 4 KiB page and stays as a
*  preference now that it is 64 KiB (src/kernel/tasks.c), because .bss costs
*  nothing in the file on disk. */
static http_request req;
static http_url next_url;               /* where the current reply redirects */
static char target[HTTP_URL_MAX];       /* the URL, as text, for messages    */

static char out_buf[FETCH_OUT];          /* stdout's buffer                  */
static char file_buf[FETCH_FILE];        /* body on its way to the disk      */

static int show_headers;                 /* -i was given                     */
static int insecure;                     /* -k was given                     */
static int hops;                         /* redirects followed so far        */
static int following;                    /* this reply is a redirect we take */

/* -o. out_path is the name that was given, or 0 when the body goes to the
*  screen as it always did -- so "out_path != 0" is the whole test for "this
*  is a fetch that is meant to produce a file".
*
*  The flags below are not one enum because they answer different questions
*  and a run can be in more than one of the states at once:
*
*    to_file      where a body byte goes right now. Decided once, when the
*                 headers are over and the status code is finally known.
*    file_made    the file exists on the disk because this program created it
*                 (and out_fd is open on it while the body arrives). What
*                 separates "nothing was written" from "something was".
*    file_stop    writing has stopped and the reason has already been printed.
*                 The main loop watches this and gives up the transfer.
*/
static const char *out_path;             /* -o FILE, or 0                    */
static int out_fd = -1;                  /* the file, while it is written    */
static int to_file;                      /* body bytes go to the file        */
static int file_made;                    /* open() created it                */
static int file_stop;                    /* writing failed, message printed  */
static int file_refused;                 /* -o given, nothing may be saved   */
static unsigned long file_written;       /* body bytes actually on the disk  */
static int file_held;                    /* body bytes staged in file_buf    */

static unsigned long hidden;             /* body bytes not shown as themselves */
static int at_margin = 1;                /* is the cursor at the left edge?  */

/* The keyboard, watched while the requests run if standard input is a
*  terminal. See "The keyboard is a terminal now" at the top. */
static int keys_watched;                 /* the terminal is in our mode      */
static struct termios keys_saved;        /* ... and this was its own         */


/* ------------------------------------------------------------------ */
/* The output side                                                     */
/* ------------------------------------------------------------------ */

/* Everything staged, onto the screen now. */
static void out_flush(void)
{
	fflush(stdout);
}

/* One character for the screen. stdout is the staging buffer -- see
*  FETCH_OUT -- so the filtered page, the headers and this program's own
*  messages share one stream and can never overtake each other. */
static void out_putc(char c)
{
	putchar((unsigned char)c);
}

/* A string this program wrote itself, among the filtered bytes around it. */
static void out_text(const char *s)
{
	fputs(s, stdout);
}

/* One byte that came off the network. cat's filter exactly, and "count"
*  selects whether a substitution is charged to the trailer's tally: it is
*  for the body, which is content, and is not for a header line shown under
*  -i, where a control character is a curiosity about the protocol rather
*  than a byte of the page that could not be shown. */
static void net_putc(unsigned char c, int count)
{
	if(c == '\n')
	{
		out_putc('\n');
		at_margin = 1;
		return;
	}

	if(c == '\t')
	{
		out_putc('\t');
		at_margin = 0;
		return;
	}

	if(c == '\r')
	{
		/* CR LF line ends: swallowed, the LF does the work. Still counted
		*  -- it is a byte that was not shown. */
		if(count) hidden++;
		return;
	}

	if(c >= FETCH_FIRST_PRINT && c <= FETCH_LAST_PRINT)
	{
		out_putc((char)c);
		at_margin = 0;
		return;
	}

	out_putc(FETCH_REPLACEMENT);
	at_margin = 0;
	if(count) hidden++;
}

/* Prints a line of the response head -- the status line, or a header under
*  -i. Filtered like everything else that arrived from the network: the
*  reason phrase and the header values are strings a server chose, and a
*  server that puts a backspace in one must not be able to walk the cursor
*  over the shell's screen. */
static void show_line(const char *line, int cut)
{
	while(*line != '\0') net_putc((unsigned char)*line++, 0);

	/* Said rather than hidden: a truncated header shown as if it were whole
	*  would be a quiet lie about what the server sent. */
	if(cut) out_text(" [...]");

	out_putc('\n');
	at_margin = 1;
}


/* ------------------------------------------------------------------ */
/* The file side, when -o was given                                    */
/* ------------------------------------------------------------------ */

/* "fetch: " and text, wrapped at FETCH_WIDTH with the continuation lines
*  indented under it, as every hand-written message here is. For sentences
*  this file did not write: the libraries' error texts, the TLS summary. */
static void say(const char *text)
{
	char word[FETCH_WIDTH + 1];
	const char *s;
	int col;
	int len;

	printf("fetch:");
	col = 6;

	for(s = text; *s != '\0'; )
	{
		while(*s == ' ') s++;
		if(*s == '\0') break;

		len = 0;
		while(s[len] != '\0' && s[len] != ' ' && len < FETCH_WIDTH) len++;
		memcpy(word, s, (size_t)len);
		word[len] = '\0';
		s += len;

		if(col + 1 + len > FETCH_WIDTH)
		{
			printf("\n%s", FETCH_INDENT);
			col = (int)sizeof(FETCH_INDENT) - 1;
		} else {
			printf(" ");
			col++;
		}

		printf("%s", word);
		col += len;
	}

	printf("\n");
}

/* Every message about the file goes through the same explain() the network
*  errors use, so that "fetch: out.txt: ..." reads the same whether the disk
*  or the wire produced it. It is defined further down with the rest of the
*  reporting, hence the declaration here. */
static void explain(const char *what, int rc);

/* Puts the screen back at the left margin before a message. Body bytes do not
*  reach the screen while -o is writing, but the status line, a header shown
*  under -i and a message from an earlier failure all can, and a diagnostic
*  that begins in the middle of somebody else's line is hard to read. */
static void break_line(void)
{
	out_flush();
	if(!at_margin)
	{
		printf("\n");
		at_margin = 1;
	}
}

/* Hands everything staged in file_buf to the filesystem.
*
*  write() returns how many bytes it TOOK, and a count short of what was
*  offered is not an error -- it is the volume running out underneath the
*  write. So the loop asks again for the remainder, and only ENOSPC, the
*  answer that not one more byte fits, is "it will not take any more". That
*  distinction is the whole of this function: treating a short count as a
*  failure would abandon a page that was still being written perfectly
*  well, and treating it as success would report bytes as saved that are
*  not on the disk.
*
*  file_written counts what has reached the disk. The descriptor keeps the
*  file position, which is the same number.
*
*  Returns 0 when everything staged was written, -1 when it was not; in the
*  second case the reason has already been printed and file_stop is set, so no
*  caller has to report it a second time. */
static int file_flush(void)
{
	ssize_t n;
	int done;
	int err;

	if(file_stop || file_held == 0) return file_stop ? -1 : 0;

	done = 0;

	while(done < file_held)
	{
		n = write(out_fd, file_buf + done, (size_t)(file_held - done));
		err = (n < 0) ? errno : 0;

		if(n < 0 && err == EINTR) continue;

		if(n == 0 || (n < 0 && err == ENOSPC))
		{
			/* No progress on a non-empty request: the volume is full. Said
			*  with the number, because "the disk is full" and "the disk is
			*  full and your file stops at byte 8192" are different pieces of
			*  news and only the second one can be acted on. */
			break_line();
			printf("fetch: the volume is full. %lu bytes of the page reached\n",
			       file_written);
			printf("       %s; the rest of it did not and the transfer is\n",
			       out_path);
			printf("       given up here. What was saved is kept -- \"rm %s\"\n",
			       out_path);
			printf("       gives the space back. \"df\" shows what is left.\n");
			file_stop = 1;
			return -1;
		}

		if(n < 0)
		{
			break_line();
			printf("fetch: writing to %s failed after %lu bytes:\n",
			       out_path, file_written);
			explain(out_path, -err);
			file_stop = 1;
			return -1;
		}

		/* A write claiming to have taken more than it was offered is the one
		*  number here that crossed the privilege boundary. It cannot happen,
		*  and it is checked anyway: believing it would count bytes as saved
		*  that were never handed over. */
		if(n > file_held - done)
		{
			break_line();
			printf("fetch: the kernel wrote %d bytes of a %d byte request.\n",
			       (int)n, file_held - done);
			file_stop = 1;
			return -1;
		}

		file_written += (unsigned long)n;
		done += (int)n;
	}

	file_held = 0;
	return 0;
}

/* Closes the file once the body is over or given up. A close is where a
*  filesystem may report a write it could not finish after all, so its
*  answer is looked at like every write's. Returns 0, or -1 with the reason
*  printed and file_stop set. */
static int file_close(void)
{
	int fd = out_fd;
	int err;

	if(fd < 0) return 0;
	out_fd = -1;

	if(close(fd) == 0) return 0;

	err = errno;
	break_line();
	printf("fetch: %s could not be closed after %lu bytes:\n",
	       out_path, file_written);
	explain(out_path, -err);
	file_stop = 1;
	return -1;
}

/* One body byte on its way to the disk. No filter: see the note at the top on
*  why the 0x20..0x7E substitution belongs to the screen, not to the page. */
static void file_putc(unsigned char c)
{
	file_buf[file_held++] = (char)c;
	if(file_held == FETCH_FILE) file_flush();
}

/* Creates the file, at the moment the first body byte is due rather than at
*  startup -- so a fetch that never got a body leaves nothing behind.
*
*  O_EXCL refusing a name that is taken is the guard that actually matters.
*  main() checks with stat() first, which is the check that produces a good
*  message without spending a connection, but that answer is a moment old by
*  the time the body arrives; this one is the filesystem's own and cannot be
*  raced. Returns 1 when the body may be written. */
static int file_begin(void)
{
	int err;

	out_fd = open(out_path, O_WRONLY | O_CREAT | O_EXCL, 0666);
	if(out_fd >= 0)
	{
		file_made = 1;
		return 1;
	}

	err = errno;
	break_line();
	printf("fetch: %s could not be created:\n", out_path);
	explain(out_path, -err);
	return 0;
}

/* Why nothing is being saved, said once, at the moment the body starts. The
*  body then goes to the SCREEN instead: the reader asked for a page and did
*  not get one, and what the server sent instead is the only thing that
*  explains why. Hiding it in a file, or dropping it, would leave the reader
*  with a status code and no way to see what it was about. */
static void file_not_saved(void)
{
	file_refused = 1;

	break_line();

	if(req.parser.not_http)
	{
		printf("fetch: nothing is written to %s -- the reply is not an HTTP\n",
		       out_path);
		printf("       response, so there is no body to separate from it.\n");
	}
	else if(req.parser.status < 0)
	{
		printf("fetch: nothing is written to %s -- the status line could not\n",
		       out_path);
		printf("       be read, so what follows is not known to be the page.\n");
	} else {
		printf("fetch: the server answered %d, not %d, so nothing is written\n",
		       req.parser.status, FETCH_STATUS_OK);
		printf("       to %s. What follows is the body it sent instead.\n",
		       out_path);
	}
}



/* ------------------------------------------------------------------ */
/* What the parser hands over                                          */
/* ------------------------------------------------------------------ */

/* Is the reply that just finished its headers a redirect this fetch will
*  follow? Decided at the end of the head, before any body arrives, so the
*  body of a hop never reaches the screen or the file. next_url is filled
*  in when the answer is yes. */
static int will_follow(void)
{
	const http_parser *p = &req.parser;

	if(p->status != 301 && p->status != 302 && p->status != 303 &&
	   p->status != 307 && p->status != 308) return 0;

	if(p->location[0] == '\0' || p->location_cut) return 0;
	if(hops >= FETCH_HOPS) return 0;

	return http_url_join(&next_url, &req.url, p->location) == 0;
}

/* The status line: always shown, and flushed at once -- on a slow server it
*  is the only sign of life for as long as the body takes. An interim 1xx
*  line comes through here too, followed later by the real one. */
static void on_status(void *user, const char *line, int cut)
{
	(void)user;

	show_line(line, cut);
	out_flush();
}

static void on_header(void *user, const char *line, int cut)
{
	(void)user;

	if(show_headers) show_line(line, cut);
}

/* The head is over and not one byte of the body has been handed out yet:
*  the one moment where the body's destination can be decided without
*  routing a byte the wrong way. */
static void on_head_done(void *user)
{
	const http_parser *p = &req.parser;

	(void)user;

	if(p->not_http)
	{
		out_flush();
		printf("fetch: the reply does not begin with \"HTTP/\", so it is not\n");
		printf("       an HTTP response, and what follows is the reply as it\n");
		printf("       arrived -- only blank lines before its first line and\n");
		printf("       that line's carriage returns are gone.\n");

		/* -o writes a page, and this is not one. Nothing is created; the
		*  bytes go to the screen, where they can at least be looked at. */
		if(out_path != 0) file_not_saved();
		return;
	}

	following = will_follow();
	if(following) return;

	if(p->compressed)
	{
		out_flush();
		printf("fetch: the server compressed the body although it was asked\n");
		printf("       not to (Content-Encoding), and fetch cannot unpack it.\n");
		printf("       What follows is the compressed bytes.\n");
	}

	if(out_path != 0)
	{
		if(p->status == FETCH_STATUS_OK)
		{
			to_file = 1;
			if(!file_begin())
			{
				/* Nothing to write to. The transfer is abandoned rather than
				*  quietly turned back into a screen dump: -o asked for a
				*  file, and pulling the page down to print it instead is not
				*  what was asked for. to_file stays set so on_body() drops
				*  what is already in flight. */
				file_stop = 1;
			}
		} else {
			file_not_saved();
		}
	}

	if(to_file) return;

	/* One empty line between what the protocol said and what the page says,
	*  so the two are never read as one block of text. */
	out_putc('\n');
	at_margin = 1;
	out_flush();
}

/* Body bytes, chunked coding already removed by the parser. To the screen
*  through the filter, or to the file unfiltered and uncounted: the filter and
*  the "not printable" tally exist to keep the SCREEN honest about bytes it
*  could not show, and a file shows every byte it is given. A redirect's body
*  goes nowhere. */
static void on_body(void *user, const unsigned char *data, unsigned long len)
{
	unsigned long i;

	(void)user;

	if(following) return;

	for(i = 0; i < len; i++)
	{
		if(to_file)
		{
			/* Writing has stopped and has said why. The rest is dropped
			*  and the main loop, which checks file_stop, ends the
			*  transfer. */
			if(file_stop) return;
			file_putc(data[i]);
			continue;
		}

		net_putc(data[i], 1);
	}
}

static const http_sink sink = { on_status, on_header, on_head_done, on_body };


/* ------------------------------------------------------------------ */
/* Saying what went wrong                                              */
/* ------------------------------------------------------------------ */

static void usage(void)
{
	printf("Syntax: fetch [-i] [-k | -A FILE] [-o FILE] URL\n");
	printf("        fetch [-i] [-o FILE] HOST [PATH] [PORT]\n");
	printf("          URL      http://... or https://...; http:// if no\n");
	printf("                   scheme is given\n");
	printf("          HOST     a name or a dotted quad, over plain HTTP\n");
	printf("          PATH     what to ask for, \"/\" if not given\n");
	printf("          PORT     the TCP port, %d if not given\n", FETCH_PORT);
	printf("          -i       print the response headers too\n");
	printf("          -k       https WITHOUT checking the certificate --\n");
	printf("                   for test servers only\n");
	printf("          -A FILE  trust only the roots in FILE (PEM), not\n");
	printf("                   /SHARE/TLS and /ETC/TLS/CACERTS.PEM\n");
	printf("          -o FILE  write the body to FILE instead of the screen.\n");
	printf("                   Only a %d is saved, and an existing FILE is\n",
	       FETCH_STATUS_OK);
	printf("                   never overwritten -- \"rm FILE\" first.\n");
	printf("        Redirects are followed, up to %d. A key stops it.\n",
	       FETCH_HOPS);
	printf("          fetch https://example.com/\n");
	printf("          fetch -o /page.txt 10.0.2.2 /page.txt 8080\n");
}

/* Turns a failure into a sentence: -errno from a socket or file call, or
*  one of the libraries' own codes. "what" names the step that failed, so
*  that every message reads the same however far the exchange had got.
*
*  ENETDOWN gets the most words because it is nearly always the same
*  situation: the machine has no lease. One is asked for at boot and again in
*  the background, so by the time this program runs it is either there or
*  the network did not answer -- and "network is down" would send the reader
*  looking at the card rather than at the network.
*
*  A number nothing here has words for is said with strerror(), the C
*  library's sentence for it, rather than as a bare number. */
static void explain(const char *what, int rc)
{
	const char *why;
	char text[256];
	struct stat st;

	/* The library's own errors -- TLS and HTTP -- come with a sentence of
	*  their own. */
	why = http_strerror(rc);
	if(why != 0)
	{
		snprintf(text, sizeof(text), "%s: %s.", what, why);
		say(text);
		return;
	}

	switch(-rc)
	{
		case ENETDOWN:
			printf("fetch: %s: the network stack has nothing to work with.\n",
			       what);
			printf("       Either no card was found, or no address has been\n");
			printf("       obtained yet. \"dhcp\" asks for one now --\n");
			printf("       \"ifconfig\" shows what the machine currently has.\n");
			break;

		case ENOENT:
			printf("fetch: %s: there is no such name.\n", what);
			break;

		case ETIMEDOUT:
			printf("fetch: %s: nothing answered in the time allowed.\n", what);
			break;

		/* A refusal -- a reset answering the SYN -- and a reset later on
		*  read the same to the person at the keyboard: the other side does
		*  not want this conversation. */
		case ECONNREFUSED:
		case ECONNRESET:
			printf("fetch: %s: the peer refused or reset the connection.\n",
			       what);
			break;

		case EPIPE:
			printf("fetch: %s: the connection was already closed.\n", what);
			break;

		case EINVAL:
			printf("fetch: %s: the kernel rejected the request as nonsense.\n",
			       what);
			break;

		case EFAULT:
			printf("fetch: %s: the kernel would not read that argument --\n",
			       what);
			printf("       it is longer than the interface accepts.\n");
			break;

		/* connect() says ENOBUFS when every TCP connection the kernel can
		*  hold is in use. */
		case ENOMEM:
		case ENOBUFS:
			printf("fetch: %s: the kernel has no room for another connection.\n",
			       what);
			break;

		case EIO:
			/* Both sides of this program can produce it: the card refusing
			*  a packet and the disk refusing a sector. "what" is the step or
			*  the file name, which is what tells the two apart. */
			printf("fetch: %s: the hardware refused.\n", what);
			break;

		/* --- the ones that only -o can reach ----------------------------- */

		case EEXIST:
		case EISDIR:
			/* O_EXCL answers EEXIST for a DIRECTORY of that name as well:
			*  the name is taken, by something that is not a file. The
			*  difference matters because the advice differs -- "rm /docs"
			*  is advice rm would refuse to take. */
			if(stat(what, &st) == 0 && S_ISDIR(st.st_mode))
			{
				printf("fetch: %s is a directory, not a file.\n", what);
				printf("       -o writes a page to a file; give it a name that\n");
				printf("       is free, such as %s/page.txt.\n", what);
				break;
			}

			printf("fetch: %s: that file is already there.\n", what);
			printf("       fetch will not overwrite it with whatever a server\n");
			printf("       happens to send -- \"rm %s\" first, or pick\n", what);
			printf("       another name.\n");
			break;

		case ENOTDIR:
			printf("fetch: %s: a part of that path is a file, not a\n", what);
			printf("       directory.\n");
			break;

		case ENAMETOOLONG:
			printf("fetch: %s: the name is longer than the filesystem allows.\n",
			       what);
			break;

		case ENOSPC:
			printf("fetch: %s: the volume is full.\n", what);
			printf("       \"df\" shows how much room is left.\n");
			break;

		case EROFS:
		case ENODEV:
			printf("fetch: %s: nothing is mounted that can be written to.\n",
			       what);
			printf("       Booting without a disk is a normal case here --\n");
			printf("       \"df\" shows what the drivers did find.\n");
			break;

		case ENOSYS:
			/* This program is a file on a disk, and the kernel booting it
			*  may be older than the calls the C library makes. Worth naming,
			*  because everything else about the machine looks perfectly
			*  healthy. */
			printf("fetch: %s: this kernel has no such system call.\n", what);
			printf("       The program on disk is newer than the kernel that\n");
			printf("       is running it -- rebuild and copy both.\n");
			break;

		default:
			if(rc < 0)
				printf("fetch: %s: %s.\n", what, strerror(-rc));
			else
				printf("fetch: %s: failed with error %d.\n", what, rc);
			break;
	}
}


/* Which step a failure belongs to, for the start of its message. */
static const char *phase_name(int phase)
{
	switch(phase)
	{
	case HTTP_RESOLVING:  return req.url.host;
	case HTTP_CONNECTING: return "connect";
	case HTTP_HANDSHAKE:  return "TLS";
	case HTTP_SENDING:    return "sending the request";
	default:              return "receiving";
	}
}


/* ------------------------------------------------------------------ */
/* What the answer meant                                               */
/* ------------------------------------------------------------------ */

/* Printed after the page, where the reader's eye ends up, and after the
*  trailer so that the last line on the screen is the one worth acting on.
*
*  Nothing here changes the exit status. The server answered; whatever it
*  answered, this program did its job. */
static void report_status(void)
{
	const http_parser *p = &req.parser;
	const char *why;
	const char *s;
	int status = p->status;

	if(status < 0)
	{
		if(!p->not_http)
		{
			printf("fetch: the status line could not be read. The reply began\n");
			printf("       with \"HTTP/\" but what followed was not a code.\n");
		}
		return;
	}

	if(status >= 300 && status < 400)
	{
		if(p->location[0] == '\0')
		{
			printf("fetch: %d is a redirect, but the reply named no Location:\n",
			       status);
			printf("       header, so there is nothing to redirect to.\n");
			return;
		}

		if(p->location_cut)
		{
			printf("fetch: %d is a redirect to an address too long to follow.\n",
			       status);
			return;
		}

		/* Filtered like every other string the server chose: this one
		*  reaches the screen here rather than through show_line(). */
		printf("fetch: %d is a redirect. The page is at\n", status);
		printf("         ");
		for(s = p->location; *s != '\0'; s++)
			printf("%c", (*s >= 0x20 && *s < 0x7F) ? *s : '?');
		printf("\n");

		if(hops >= FETCH_HOPS)
		{
			printf("       fetch has followed %d redirects already and stops\n"
			       "       here -- a chain this long is usually a loop.\n",
			       FETCH_HOPS);
			return;
		}

		/* A redirect fetch would have followed if it could: the address
		*  is one it cannot fetch (ftp://, a user name, IPv6). */
		why = http_strerror(http_url_join(&next_url, &req.url, p->location));
		if(why != 0) printf("       which fetch cannot follow: %s.\n", why);
		else         printf("       fetch follows 301, 302, 303, 307 and 308 by\n"
		                    "       itself; this one is left to the reader.\n");
		return;
	}

	if(status >= 400)
	{
		printf("fetch: %d is the server's answer to the request, not a fault\n",
		       status);
		printf("       here. What is printed above is the page it sent\n");
		printf("       instead of the one that was asked for.\n");
	}
}

/* The trailer, in cat's shape and for cat's reason: the filter substitutes
*  bytes, which is a statement about the page that is not true, and the only
*  thing that repairs it is counting what was not shown. "0 not printable"
*  out of 1256 bytes is a page that is exactly what it appeared to be. */
static void report_transfer(int ms)
{
	const http_parser *p = &req.parser;

	printf("[%s: ", target);

	if(p->status >= 0) printf("%d, ", p->status);
	else               printf("no status, ");

	printf("%lu bytes received", req.received);

	if(!p->not_http) printf(", %lu body", p->body_bytes);
	if(p->chunked == 1) printf(" (chunked)");
	if(file_made) printf(", %lu written", file_written);
	if(hidden != 0) printf(", %lu not printable", hidden);
	if(p->dropped != 0) printf(", %lu cut from over-long header or chunk lines", p->dropped);
	if(hops != 0) printf(", %d redirect%s", hops, hops == 1 ? "" : "s");

	printf(", %d ms]\n", ms);
}

/* The last word on the disk, printed after everything else so that the final
*  line on the screen answers the question -o was asked: is it there or not?
*
*  "failed" is main()'s verdict on the transfer as a whole, and it is what
*  turns a file that was written into a file that is INCOMPLETE -- a key press
*  or a reset connection stops the body without any write ever failing, so
*  file_stop alone would not notice. A truncated file that is reported as
*  saved is the one outcome this whole feature exists to avoid. */
static void report_file(int failed)
{
	if(out_path == 0) return;

	if(!file_made)
	{
		/* Why is already on the screen -- a status that was not 200, a reply
		*  that was not HTTP, a file that could not be created, a transfer
		*  that never reached a body. This is the one-line version of it, and
		*  it says which of the two kinds it was: a reply that was not worth
		*  saving, or a save that was not possible. */
		if(file_refused)
			printf("fetch: %s was not created -- the reply was not a page to\n"
			       "       save.\n", out_path);
		else
			printf("fetch: nothing was written to %s.\n", out_path);
		return;
	}

	if(file_stop || failed)
	{
		printf("fetch: %s IS INCOMPLETE -- it holds the first %lu bytes of a\n",
		       out_path, file_written);
		printf("       page that did not finish arriving.\n");
		return;
	}

	printf("fetch: %lu bytes saved to %s.\n", file_written, out_path);
}

/* -o, before a single packet is sent. Every check here could be left to
*  open() when the body starts, and each is made here instead for the same
*  reason: a name that cannot be written to is worth discovering before a
*  connection, a request and a page have been spent on finding it out.
*
*  Returns 1 when the fetch may go ahead. */
static int prepare_output(void)
{
	char dir[PATH_MAX];
	struct statvfs vfs;
	struct stat st;
	const char *slash;
	size_t len;
	int err;

	/* There is one volume, and without it there is nothing to write to:
	*  statvfs() of the root fails. */
	if(statvfs("/", &vfs) != 0)
	{
		printf("fetch: -o %s: no filesystem is mounted, so there is nowhere\n",
		       out_path);
		printf("       to write. Either no disk was found or nothing on it\n");
		printf("       could be read -- booting without a disk is a normal\n");
		printf("       case here, not a fault. \"df\" shows what there is.\n");
		return 0;
	}

	/* The name is taken: by a directory, which a page cannot replace, or
	*  by a file, which this program will not. */
	if(stat(out_path, &st) == 0)
	{
		if(S_ISDIR(st.st_mode))
		{
			printf("fetch: %s is a directory, not a file.\n", out_path);
			printf("       -o writes a page to a file; give it a name that is\n");
			printf("       free, such as %s/page.txt.\n", out_path);
			return 0;
		}

		printf("fetch: %s is already there (%lu bytes).\n", out_path,
		       (unsigned long)st.st_size);
		printf("       fetch will not overwrite a file that exists with\n");
		printf("       whatever a server happens to send -- what arrives over\n");
		printf("       a network is not known until it has arrived. Remove it\n");
		printf("       with \"rm %s\", or give -o another name.\n", out_path);
		return 0;
	}

	/* Anything but "not there" -- a path through a file, a name too long --
	*  is a name no file can be made under. */
	err = errno;
	if(err != ENOENT)
	{
		explain(out_path, -err);
		return 0;
	}

	/* Not there, as it should be -- but neither is the file's directory,
	*  perhaps, and fetch makes files, not directories. "page.txt" goes into
	*  the working directory, which exists; "/docs/page.txt" needs /docs. */
	slash = strrchr(out_path, '/');
	if(slash == 0) return 1;

	len = (size_t)(slash - out_path);
	if(len == 0) len = 1;                       /* "/page.txt": the root */
	if(len >= sizeof(dir)) len = sizeof(dir) - 1;
	memcpy(dir, out_path, len);
	dir[len] = '\0';

	if(stat(dir, &st) != 0 || !S_ISDIR(st.st_mode))
	{
		printf("fetch: -o %s: there is no directory %s to put it in.\n",
		       out_path, dir);
		printf("       fetch writes files, it does not make directories.\n");
		return 0;
	}

	return 1;
}



/* ------------------------------------------------------------------ */
/* Running one request                                                 */
/* ------------------------------------------------------------------ */

/* Milliseconds on the clock that never steps, for "how long did it take".
*  64 bits of milliseconds do not wrap in the lifetime of anything. */
static long long now_ms(void)
{
	struct timespec ts;

	if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Milliseconds since a mark, as the int the messages print. */
static int since(long long mark)
{
	long long d = now_ms() - mark;

	if(d < 0) return 0;
	if(d > INT_MAX) return INT_MAX;
	return (int)d;
}

/* A phase has just ended; say what it achieved. */
static void phase_done(int phase, long long started)
{
	char text[HTTP_HOST_MAX + 192];
	char addr[INET_ADDRSTRLEN];
	char tls[96];

	switch(phase)
	{
	case HTTP_RESOLVING:
		if(inet_ntop(AF_INET, &req.addr, addr, sizeof(addr)) == 0)
			strcpy(addr, "?");
		printf("fetch: %s is %s, connecting to port %d\n", req.url.host,
		       addr, req.url.port);
		break;

	case HTTP_HANDSHAKE:
		tls_describe(req.tls, tls, sizeof(tls));
		if(insecure)
			snprintf(text, sizeof(text), "%s -- the certificate was NOT "
			         "checked (-k): anyone on the way could read or change "
			         "this page", tls);
		else
			snprintf(text, sizeof(text), "%s, certificate verified for %s",
			         tls, req.url.host);
		say(text);
		break;

	case HTTP_SENDING:
		printf("fetch: connected and %lu bytes sent in %d ms\n",
		       req.sent, since(started));
		break;

	default:
		break;
	}
}

/* The terminal back as it was. Called when the transfer is over, and from
*  atexit() for a way out that does not pass there; twice is harmless. */
static void keys_release(void)
{
	if(!keys_watched) return;

	keys_watched = 0;
	tcsetattr(STDIN_FILENO, TCSANOW, &keys_saved);
}

/* Makes a key press readable the moment it happens -- see "The keyboard is
*  a terminal now" at the top. Non-canonical, so a key is not held back
*  until Enter; no echo, so it does not land in the page; VMIN 1 and VTIME
*  0, so a read takes what is there. ISIG is left as it was: Ctrl+C stays
*  the shell's. Nothing happens when standard input is not a terminal. */
static void keys_watch(void)
{
	static int registered;
	struct termios t;

	if(!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &keys_saved) != 0)
		return;

	t = keys_saved;
	t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
	t.c_cc[VMIN]  = 1;
	t.c_cc[VTIME] = 0;

	if(!registered)
	{
		atexit(keys_release);
		registered = 1;
	}

	if(tcsetattr(STDIN_FILENO, TCSANOW, &t) == 0) keys_watched = 1;
}

/* Was a key pressed? Called when poll() said standard input has something.
*  The key is taken, so that it does not reach the shell's prompt as the
*  start of the next command; what it was does not matter. A terminal that
*  reports an error or a hang-up is simply not watched any more. */
static int key_pressed(short revents)
{
	unsigned char c;

	if(revents & (POLLERR | POLLHUP | POLLNVAL))
	{
		keys_release();
		return 0;
	}
	if(!(revents & POLLIN)) return 0;

	(void)read(STDIN_FILENO, &c, 1);
	return 1;
}

/* Steps the request until it is over, waiting in poll() when nothing moves
*  and watching the keyboard throughout. Returns 0 when the reply is
*  complete, 1 when it is not -- and in that case why has been printed. */
static int run_request(long long started)
{
	struct pollfd fds[2];
	int nfds;
	int keys;
	int phase;
	int moved;
	int want;
	int sock;
	int wait;

	if(http_start(&req) != 0)
	{
		explain("the request", req.error);
		return 1;
	}

	moved = 1;

	for(;;)
	{
		/* What to wait for: the request's socket, as the request says, and
		*  the keyboard. After a step that moved something, nothing is
		*  waited for -- poll() only looks -- and the next step comes at
		*  once; after one that did not, the screen is brought up to date
		*  first, since the wait may be long. */
		nfds = 0;
		keys = -1;

		want = http_wants(&req, &sock);
		if(want != 0)
		{
			fds[nfds].fd      = sock;
			fds[nfds].events  = (short)want;
			fds[nfds].revents = 0;
			nfds++;
		}

		if(keys_watched)
		{
			keys = nfds++;
			fds[keys].fd      = STDIN_FILENO;
			fds[keys].events  = POLLIN;
			fds[keys].revents = 0;
		}

		if(moved) wait = 0;
		else
		{
			out_flush();
			wait = (want != 0) ? FETCH_WAIT_MS : FETCH_POLL_MS;
		}

		if(nfds > 0 || wait > 0)
		{
			if(poll(fds, (nfds_t)nfds, wait) < 0 && errno != EINTR)
				keys = -1;
		}

		/* A page has no length limit, this console has no pager, and a
		*  server can go quiet at any point: the way out is a key, and it
		*  works in every phase but the name lookup, the one step that
		*  waits. A key pressed during that one is read here afterwards. */
		if(keys >= 0 && key_pressed(fds[keys].revents))
		{
			http_stop(&req);
			out_flush();
			if(!at_margin) printf("\n");
			printf("fetch: stopped by a key press -- the page is incomplete.\n");
			return 1;
		}

		phase = req.phase;
		moved = http_step(&req);

		if(req.phase != phase && req.phase != HTTP_FAILED)
			phase_done(phase, started);

		/* A redirect we take was decided at the end of its head, and its
		*  body is of no use to anyone: the hop ends there, rather than
		*  waiting for a body that may be long, broken, or -- from a server
		*  that ignores Connection: close -- never end. */
		if(following)
		{
			http_stop(&req);
			return 0;
		}

		/* The disk gave up: the volume filled, a write failed, or the file
		*  could not be created at all. All three have already printed what
		*  happened. Pulling the rest of the page down a wire to drop it on
		*  the floor would cost the reader time and buy nothing. */
		if(file_stop)
		{
			http_stop(&req);
			return 1;
		}

		if(req.phase == HTTP_FINISHED) return 0;

		if(req.phase == HTTP_FAILED)
		{
			out_flush();
			if(!at_margin) printf("\n");
			at_margin = 1;
			explain(phase_name(phase), req.error);
			return 1;
		}
	}
}


/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

/* The old form, HOST [PATH] [PORT], into a URL. Plain http, as it always
*  was; a path without its leading slash gets one, as before. */
static int legacy_url(http_url *u, const char *host, const char *path,
                      const char *port_text)
{
	char text[HTTP_URL_MAX];
	int port;
	int n;

	port = FETCH_PORT;

	if(port_text != 0)
	{
		char *end = 0;
		long value = -1;

		/* Digits and nothing else: strtol() alone would take " 80", "+80"
		*  and "80x" as well. */
		errno = 0;
		if(*port_text >= '0' && *port_text <= '9')
			value = strtol(port_text, &end, 10);

		if(value < 1 || value > FETCH_PORT_MAX || *end != '\0' || errno != 0)
		{
			printf("fetch: \"%s\" is not a port number between 1 and %d.\n",
			       port_text, FETCH_PORT_MAX);
			return FETCH_USAGE;
		}
		port = (int)value;
	}

	if(strstr(host, "://") != 0 || strchr(host, '/') != 0)
	{
		printf("fetch: \"%s\" is a URL, and a URL comes alone -- the path\n",
		       host);
		printf("       and the port go inside it.\n");
		return FETCH_USAGE;
	}

	n = snprintf(text, sizeof(text), "http://%s:%d%s%s", host, port,
	             path[0] == '/' ? "" : "/", path);
	if(n < 0 || (size_t)n >= sizeof(text))
	{
		printf("fetch: the host and path together are too long.\n");
		return FETCH_USAGE;
	}

	n = http_url_parse(u, text);
	if(n != 0)
	{
		printf("fetch: \"%s\": %s.\n", host, http_strerror(n));
		return FETCH_USAGE;
	}

	return 0;
}

int main(int argc, char **argv)
{
	long long started;
	int elapsed;
	int failed;
	int rest;
	int arg;
	int rc;

	/* Before anything is printed: see FETCH_OUT. */
	setvbuf(stdout, out_buf, _IOFBF, sizeof(out_buf));

	/* The options, and they come before the URL. The loop below is the
	*  parser: it accepts them in any order, and anything it does not
	*  recognise is a mistake rather than a host that begins with a dash --
	*  no such host exists. */
	arg = 1;

	while(arg < argc && argv[arg][0] == '-')
	{
		if(strcmp(argv[arg], "-i") == 0)
		{
			show_headers = 1;
			arg++;
			continue;
		}

		if(strcmp(argv[arg], "-k") == 0)
		{
			insecure = 1;
			arg++;
			continue;
		}

		if(strcmp(argv[arg], "-A") == 0)
		{
			if(arg + 1 >= argc || argv[arg + 1][0] == '\0')
			{
				printf("fetch: -A wants a PEM file after it.\n");
				usage();
				return FETCH_USAGE;
			}

			/* Before the first connection, which is when the roots are
			*  read; nothing has connected yet. */
			tls_use_roots(argv[arg + 1]);
			arg += 2;
			continue;
		}

		if(strcmp(argv[arg], "-o") == 0)
		{
			if(arg + 1 >= argc)
			{
				printf("fetch: -o wants a file name after it.\n");
				usage();
				return FETCH_USAGE;
			}

			out_path = argv[arg + 1];

			/* "fetch -o -i example.com" would otherwise create a file called
			*  "-i" and then fetch the wrong thing. Long names allow a dash
			*  in front now, but a mistyped command is far likelier than a
			*  file that wants one -- and "./-name" still writes it. */
			if(out_path[0] == '-')
			{
				printf("fetch: \"%s\" looks like an option, not a file name\n",
				       out_path);
				printf("       for -o to write to.\n");
				usage();
				return FETCH_USAGE;
			}

			if(out_path[0] == '\0')
			{
				printf("fetch: -o was given an empty file name.\n");
				usage();
				return FETCH_USAGE;
			}

			arg += 2;
			continue;
		}

		printf("fetch: \"%s\" is not an option here.\n", argv[arg]);
		usage();
		return FETCH_USAGE;
	}

	rest = argc - arg;

	if(rest < 1)
	{
		printf("fetch: no URL given.\n");
		usage();
		return FETCH_USAGE;
	}

	if(rest > 3)
	{
		printf("fetch: %d arguments after the host; at most two are used.\n",
		       rest - 1);
		usage();
		return FETCH_USAGE;
	}

	if(rest == 1)
	{
		rc = http_url_parse(&req.url, argv[arg]);
		if(rc != 0)
		{
			char text[160];

			snprintf(text, sizeof(text), "\"%.60s\": %s.", argv[arg],
			         http_strerror(rc));
			say(text);
			return FETCH_USAGE;
		}
	} else {
		rc = legacy_url(&req.url, argv[arg], argv[arg + 1],
		                rest == 3 ? argv[arg + 2] : 0);
		if(rc != 0) return rc;
	}

	req.flags = insecure ? HTTP_INSECURE : 0;
	req.agent = FETCH_AGENT;
	req.sink  = &sink;
	req.user  = 0;

	/* Before the network, not after it: see prepare_output(). */
	if(out_path != 0 && !prepare_output()) return FETCH_FAILED;

	started = now_ms();

	/* From here a key stops the transfer; see the top of this file. */
	keys_watch();

	/* One request per hop. A hop that is a redirect we follow ends with
	*  "following" set and next_url filled in; anything else is the last. */
	for(;;)
	{
		http_url_format(&req.url, target, sizeof(target));
		following = 0;

		/* "connected and sent in N ms" is about this hop's connection;
		*  the trailer's time is the whole chain's. */
		failed = run_request(now_ms());
		if(failed || !following) break;

		hops++;
		out_flush();
		if(!at_margin) printf("\n");
		at_margin = 1;

		http_url_format(&next_url, target, sizeof(target));
		printf("fetch: %d -- following it to %s\n", req.parser.status, target);

		req.url = next_url;
	}

	/* The clock is read HERE, before anything is reported: the number is
	*  meant to answer "how long did the page take", redirects included. */
	elapsed = since(started);

	/* The transfer is over, and with it the reason for the terminal's
	*  mode: what follows is printed to a terminal as the shell left it. */
	keys_release();

	/* Whatever the last chunk left staged, on either side. The tail of a page
	*  reaches the screen -- or the disk -- this way almost always, so both of
	*  these are the normal path and not an exceptional one. The file is
	*  flushed after the clock was read: what the last write costs is not
	*  hidden, it simply is not reported as network time. */
	if(to_file && file_flush() != 0) failed = 1;
	if(file_close() != 0) failed = 1;

	out_flush();
	if(!at_margin) printf("\n");

	/* Without -o, a 404 is a successful fetch: the server answered the
	*  question that was asked and this program printed the answer. With -o
	*  the job was to produce a FILE holding the page, and no file was
	*  produced -- so the two cases part company here. The exit status is the
	*  only part of any of this that a caller who did not read the screen can
	*  see, and it must not say "fine" about an empty hand. */
	if(out_path != 0 && !file_made) failed = 1;

	/* The trailer and the verdict on the status only when a reply was being
	*  read: a failed lookup, connect or handshake has said everything
	*  already, and a trailer of zeroes would add nothing. */
	if(req.parser.seen != 0)
	{
		report_transfer(elapsed);
		if(!failed || req.parser.status >= 0) report_status();
	}

	report_file(failed);

	return failed ? FETCH_FAILED : FETCH_OK;
}
