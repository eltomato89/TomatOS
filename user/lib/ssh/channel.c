/* TomatOS - SSH library: channels
*  Desc: The connection protocol (RFC 4254): channels, their windows, their
*        requests, and the global requests.
*
*  A channel is a pair of byte streams with flow control of its own. Each
*  side tells the other how many bytes it may send (the window) and grows
*  the window as it consumes them (WINDOW_ADJUST). Here the window is tied
*  to memory: a channel gets two rings of SSH_CHAN_WINDOW bytes, one for the
*  data and one for the extended data (stderr), and the window the peer
*  holds plus everything buffered never exceeds that size -- so whatever
*  the peer may send fits, and the connection never has to stop reading
*  because one channel's reader is slow. When the program has read half a
*  window's worth, the window is opened by that much again.
*
*  Requests a channel makes with want_reply are answered in order (RFC 4254
*  5.4), so a ticket -- the request's number on that channel -- is all it
*  takes to match an answer to its request.
*
*  The messages that only a program can answer -- a client opening a
*  channel to a server, a request on one, a global request -- are handed
*  out as ssh_request (server side). A client answers the few a server
*  sends it by itself: exit-status and exit-signal are recorded, anything
*  else asking for a reply is refused, and a channel the server tries to
*  open (forwarding, which was never asked for) is refused too.
*/
#include <stdlib.h>
#include <string.h>

#include "ssh_int.h"

/* ------------------------------------------------------------------ */
/* Rings                                                               */
/* ------------------------------------------------------------------ */

static void ring_put(ssh_ring *r, const unsigned char *p, size_t n)
{
	size_t at = (r->head + r->len) % SSH_CHAN_WINDOW;
	size_t first = SSH_CHAN_WINDOW - at < n ? SSH_CHAN_WINDOW - at : n;

	memcpy(r->buf + at, p, first);
	memcpy(r->buf, p + first, n - first);
	r->len += n;
}

static size_t ring_get(ssh_ring *r, unsigned char *p, size_t n)
{
	size_t first;

	if(n > r->len) n = r->len;
	first = SSH_CHAN_WINDOW - r->head < n ? SSH_CHAN_WINDOW - r->head : n;
	memcpy(p, r->buf + r->head, first);
	memcpy(p + first, r->buf, n - first);
	r->head = (r->head + n) % SSH_CHAN_WINDOW;
	r->len -= n;
	return n;
}

/* ------------------------------------------------------------------ */
/* The table                                                           */
/* ------------------------------------------------------------------ */

static ssh_channel *chan_get(ssh_conn *c, int ch)
{
	if(ch < 0 || ch >= SSH_MAX_CHANNELS || c->ch[ch].state == CH_FREE) return 0;
	return &c->ch[ch];
}

static int chan_alloc(ssh_conn *c)
{
	int i;

	for(i = 0; i < SSH_MAX_CHANNELS; i++)
		if(c->ch[i].state == CH_FREE)
		{
			ssh_channel *h = &c->ch[i];

			memset(h, 0, sizeof(*h));
			h->mem = malloc(2 * SSH_CHAN_WINDOW);
			if(h->mem == 0) return SSH_E_NOMEM;
			h->in[0].buf = h->mem;
			h->in[1].buf = h->mem + SSH_CHAN_WINDOW;
			h->local_window = SSH_CHAN_WINDOW;
			h->exit_status  = -1;
			return i;
		}
	return SSH_E_CHANNELS;
}

static void chan_release(ssh_channel *h)
{
	if(h->mem)
	{
		ssh_wipe(h->mem, 2 * SSH_CHAN_WINDOW);
		free(h->mem);
	}
	memset(h, 0, sizeof(*h));
}

void chan_free_all(ssh_conn *c)
{
	int i;

	for(i = 0; i < SSH_MAX_CHANNELS; i++)
		if(c->ch[i].state != CH_FREE) chan_release(&c->ch[i]);
}

/* A channel is gone for good once both sides have closed it and the
*  program has let go of it. */
static void chan_maybe_release(ssh_channel *h)
{
	if(h->app_closed && (h->state == CH_FAILED || (h->sent_close && h->got_close)))
		chan_release(h);
}

/* ------------------------------------------------------------------ */
/* Sending                                                             */
/* ------------------------------------------------------------------ */

static int send_simple(ssh_conn *c, int type, uint32_t recipient)
{
	ssh_wbuf w;

	pkt_begin(c, &w);
	wb_u8(&w, (uint8_t)type);
	wb_u32(&w, recipient);
	return pkt_end(c, &w);
}

static int send_close(ssh_conn *c, ssh_channel *h)
{
	if(h->sent_close) return 0;
	h->sent_close = 1;
	return send_simple(c, SSH_MSG_CHANNEL_CLOSE, h->remote_id);
}

/* Opens the window again once the program has made room for half of it.
*
*  WHEN. Not only when the program reads: the adjustment can be due while
*  there is no room to send it, and the program may then read nothing more
*  for a long time -- it has read everything there is, and nothing more
*  will come, because the peer is waiting for exactly this adjustment.
*  Bulk output does that: ssh_write() fills the output buffer down to
*  SSH_OBUF_RESERVE, the reader of a full ring frees half a window at that
*  very moment, and the adjustment found no room. It used to be tried only
*  from ssh_read() with data in the ring, so it was never tried again and
*  both sides waited for ever. Now conn_pump() tries it for every channel
*  on every round (chan_adjust_all()), right after the output buffer was
*  drained into the socket, so it goes as soon as there is room.
*
*  ROOM. 64 bytes are all a WINDOW_ADJUST takes sealed (9 bytes of payload,
*  the header, padding and tag), so that is all it waits for. It used to
*  wait for 64 plus SSH_OBUF_RESERVE, which is what ssh_write() leaves free
*  -- the dispatcher's reserve is for replies to input, and input is not
*  dispatched while the reserve is short anyway (transport.c, process()),
*  so an adjustment eating into it delays reading, never a reply.
*
*  NOT DURING A KEY EXCHANGE. It would be held back in the small buffer of
*  messages waiting for NEWKEYS (pkt_end()), and there is no hurry: the
*  next conn_pump() after the exchange sends it. */
#define ADJUST_ROOM 64

static void maybe_adjust(ssh_conn *c, ssh_channel *h)
{
	size_t used = h->local_window + h->in[0].len + h->in[1].len;
	size_t room = SSH_CHAN_WINDOW - used;
	ssh_wbuf w;

	if(h->state != CH_OPEN || h->sent_close || h->got_close || h->got_eof)
		return;
	if(room < SSH_CHAN_WINDOW / 2 || c->error) return;
	if(conn_kex_busy(c) || pkt_room(c) < ADJUST_ROOM) return;     /* later */

	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_CHANNEL_WINDOW_ADJUST);
	wb_u32(&w, h->remote_id);
	wb_u32(&w, (uint32_t)room);
	if(pkt_end(c, &w) == 0) h->local_window += (uint32_t)room;
}

void chan_adjust_all(ssh_conn *c)
{
	int i;

	for(i = 0; i < SSH_MAX_CHANNELS; i++)
		if(c->ch[i].state == CH_OPEN) maybe_adjust(c, &c->ch[i]);
}

/* ------------------------------------------------------------------ */
/* Receiving                                                           */
/* ------------------------------------------------------------------ */

/* The channel a message is for, by our number. */
static ssh_channel *recipient(ssh_conn *c, ssh_rbuf *r)
{
	uint32_t id = rb_u32(r);

	if(r->err || id >= SSH_MAX_CHANNELS || c->ch[id].state == CH_FREE) return 0;
	return &c->ch[id];
}

static int on_channel_request(ssh_conn *c, ssh_channel *h, ssh_rbuf *r)
{
	char type[64], sig[32];
	int want;
	size_t len;

	rb_cstring(r, type, sizeof(type));
	want = rb_bool(r);
	if(r->err) return SSH_E_PROTOCOL;

	if(c->role == SSH_ROLE_SERVER)
	{
		memset(&c->req, 0, sizeof(c->req));
		c->req.kind       = SSH_REQ_CHANNEL;
		c->req.channel    = (int)(h - c->ch);
		c->req.want_reply = want;
		strcpy(c->req.name, type);
		c->req.data = r->p;
		c->req.len  = r->len;
		c->req_pending = 1;
		return 0;
	}

	if(strcmp(type, "exit-status") == 0)
	{
		uint32_t st = rb_u32(r);

		if(r->err) return SSH_E_PROTOCOL;
		h->exited = 1;
		h->exit_status = (int)(st & 0x7fffffff);
	}
	else if(strcmp(type, "exit-signal") == 0)
	{
		rb_cstring(r, sig, sizeof(sig));
		if(r->err) return SSH_E_PROTOCOL;
		h->exited = 1;
		h->exit_status = -1;
		strncpy(h->exit_signal, sig, sizeof(h->exit_signal) - 1);
		h->exit_signal[sizeof(h->exit_signal) - 1] = 0;
		ssh_printable(h->exit_signal, 0);   /* ssh prints the name */
		rb_bool(r);
		rb_string(r, &len);
	}
	if(want)
		return send_simple(c, SSH_MSG_CHANNEL_FAILURE, h->remote_id);
	return 0;
}

static int on_channel_open(ssh_conn *c, ssh_rbuf *r)
{
	char type[64];
	uint32_t sender, window, packet;
	ssh_wbuf w;

	rb_cstring(r, type, sizeof(type));
	sender = rb_u32(r);
	window = rb_u32(r);
	packet = rb_u32(r);
	if(r->err) return SSH_E_PROTOCOL;

	if(c->role == SSH_ROLE_SERVER)
	{
		memset(&c->req, 0, sizeof(c->req));
		c->req.kind = SSH_REQ_CHANNEL_OPEN;
		c->req.channel = -1;
		c->req.want_reply = 1;
		strcpy(c->req.name, type);
		c->req.data = r->p;
		c->req.len  = r->len;
		c->req_sender = sender;
		c->req_window = window;
		c->req_packet = packet;
		c->req_pending = 1;
		return 0;
	}

	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_CHANNEL_OPEN_FAILURE);
	wb_u32(&w, sender);
	wb_u32(&w, 1);                           /* administratively prohibited */
	wb_cstring(&w, "the client opens no channels");
	wb_cstring(&w, "");
	return pkt_end(c, &w);
}

int chan_dispatch(ssh_conn *c, int type, ssh_rbuf *r)
{
	ssh_channel *h;
	const unsigned char *p;
	uint32_t n, sender, code;
	size_t len;
	int stream;

	if(type == SSH_MSG_GLOBAL_REQUEST)
	{
		char name[64];
		int want;

		rb_cstring(r, name, sizeof(name));
		want = rb_bool(r);
		if(r->err) return SSH_E_PROTOCOL;
		if(c->role == SSH_ROLE_SERVER && want)
		{
			memset(&c->req, 0, sizeof(c->req));
			c->req.kind = SSH_REQ_GLOBAL;
			c->req.channel = -1;
			c->req.want_reply = 1;
			strcpy(c->req.name, name);
			c->req.data = r->p;
			c->req.len  = r->len;
			c->req_pending = 1;
			return 0;
		}
		/* hostkeys-00@openssh.com and the like: nothing to do. */
		if(want)
		{
			ssh_wbuf w;

			pkt_begin(c, &w);
			wb_u8(&w, SSH_MSG_REQUEST_FAILURE);
			return pkt_end(c, &w);
		}
		return 0;
	}
	if(type == SSH_MSG_REQUEST_SUCCESS || type == SSH_MSG_REQUEST_FAILURE)
		return 0;                            /* we send no global requests */
	if(type == SSH_MSG_CHANNEL_OPEN)
		return on_channel_open(c, r);

	h = recipient(c, r);
	if(h == 0) return SSH_E_PROTOCOL;

	switch(type)
	{
	case SSH_MSG_CHANNEL_OPEN_CONFIRMATION:
		if(h->state != CH_OPENING) return SSH_E_PROTOCOL;
		sender = rb_u32(r);
		h->remote_window = rb_u32(r);
		h->remote_packet = rb_u32(r);
		if(r->err) return SSH_E_PROTOCOL;
		h->remote_id = sender;
		h->state = CH_OPEN;
		if(h->app_closed) return send_close(c, h);
		return 0;

	case SSH_MSG_CHANNEL_OPEN_FAILURE:
		if(h->state != CH_OPENING) return SSH_E_PROTOCOL;
		code = rb_u32(r);
		rb_cstring(r, c->peer_msg, sizeof(c->peer_msg));
		ssh_printable(c->peer_msg, 0);
		(void)code;
		h->state = CH_FAILED;
		chan_maybe_release(h);
		return 0;

	case SSH_MSG_CHANNEL_WINDOW_ADJUST:
		n = rb_u32(r);
		if(r->err || h->state != CH_OPEN) return SSH_E_PROTOCOL;
		/* Capped where it would wrap (RFC 4254 5.2: 2^32 - 1 at most). */
		h->remote_window = n > 0xffffffffu - h->remote_window
		                   ? 0xffffffffu : h->remote_window + n;
		return 0;

	case SSH_MSG_CHANNEL_DATA:
	case SSH_MSG_CHANNEL_EXTENDED_DATA:
		stream = 0;
		if(type == SSH_MSG_CHANNEL_EXTENDED_DATA)
		{
			if(rb_u32(r) != 1) r->err = 1;   /* SSH_EXTENDED_DATA_STDERR */
			stream = 1;
		}
		p = rb_string(r, &len);
		if(r->err || h->state != CH_OPEN || h->got_eof || h->got_close)
			return SSH_E_PROTOCOL;
		if(len > h->local_window || len > SSH_CHAN_PACKET)
			return SSH_E_PROTOCOL;        /* more than it was allowed */
		h->local_window -= (uint32_t)len;
		/* After the program closed its end nobody will read it. */
		if(!h->app_closed) ring_put(&h->in[stream], p, len);
		return 0;

	case SSH_MSG_CHANNEL_EOF:
		h->got_eof = 1;
		return 0;

	case SSH_MSG_CHANNEL_CLOSE:
		if(h->state != CH_OPEN) return SSH_E_PROTOCOL;
		h->got_close = 1;
		if(send_close(c, h) < 0) return c->error ? c->error : SSH_E_STATE;
		chan_maybe_release(h);
		return 0;

	case SSH_MSG_CHANNEL_REQUEST:
		if(h->state != CH_OPEN) return SSH_E_PROTOCOL;
		return on_channel_request(c, h, r);

	case SSH_MSG_CHANNEL_SUCCESS:
	case SSH_MSG_CHANNEL_FAILURE:
		if(h->tickets_done == h->tickets_sent) return SSH_E_PROTOCOL;
		if(type == SSH_MSG_CHANNEL_FAILURE)
			h->refused |= 1u << (h->tickets_done % SSH_CHAN_TICKETS);
		else
			h->refused &= ~(1u << (h->tickets_done % SSH_CHAN_TICKETS));
		h->tickets_done++;
		return 0;

	default:
		return SSH_E_PROTOCOL;
	}
}

/* ------------------------------------------------------------------ */
/* The calls                                                           */
/* ------------------------------------------------------------------ */

int ssh_channel_open(ssh_conn *c, const char *type, const void *extra,
                     size_t extra_len)
{
	ssh_wbuf w;
	int ch, rc = conn_pump(c);

	if(rc < 0) return rc;
	if(!c->authed) return SSH_E_STATE;
	ch = chan_alloc(c);
	if(ch < 0) return ch;

	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_CHANNEL_OPEN);
	wb_cstring(&w, type);
	wb_u32(&w, (uint32_t)ch);
	wb_u32(&w, SSH_CHAN_WINDOW);
	wb_u32(&w, SSH_CHAN_PACKET);
	wb_bytes(&w, extra, extra_len);
	rc = pkt_end(c, &w);
	if(rc < 0)
	{
		chan_release(&c->ch[ch]);
		return rc;
	}
	c->ch[ch].state = CH_OPENING;
	conn_pump(c);
	return ch;
}

int chan_accept(ssh_conn *c, uint32_t remote_id, uint32_t window,
                uint32_t packet)
{
	ssh_wbuf w;
	int ch = chan_alloc(c), rc;

	if(ch < 0) return ch;
	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_CHANNEL_OPEN_CONFIRMATION);
	wb_u32(&w, remote_id);
	wb_u32(&w, (uint32_t)ch);
	wb_u32(&w, SSH_CHAN_WINDOW);
	wb_u32(&w, SSH_CHAN_PACKET);
	rc = pkt_end(c, &w);
	if(rc < 0)
	{
		chan_release(&c->ch[ch]);
		return rc;
	}
	c->ch[ch].state         = CH_OPEN;
	c->ch[ch].remote_id     = remote_id;
	c->ch[ch].remote_window = window;
	c->ch[ch].remote_packet = packet;
	return ch;
}

int ssh_channel_ready(ssh_conn *c, int ch)
{
	ssh_channel *h;
	int rc = conn_pump(c);

	h = chan_get(c, ch);
	if(h == 0) return SSH_E_ARG;
	if(h->state == CH_OPEN) return 0;
	if(h->state == CH_FAILED) return SSH_E_REFUSED;
	return rc < 0 ? rc : SSH_AGAIN;
}

int ssh_channel_request(ssh_conn *c, int ch, const char *type, int want_reply,
                        const void *data, size_t len)
{
	ssh_channel *h = chan_get(c, ch);
	ssh_wbuf w;
	int rc;

	if(h == 0) return SSH_E_ARG;
	if(c->error) return c->error;
	if(h->state == CH_OPENING) return SSH_AGAIN;
	if(h->state != CH_OPEN || h->sent_close || h->got_close) return SSH_E_EOF;
	if(want_reply && h->tickets_sent - h->tickets_done >= SSH_CHAN_TICKETS)
		return SSH_AGAIN;

	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_CHANNEL_REQUEST);
	wb_u32(&w, h->remote_id);
	wb_cstring(&w, type);
	wb_u8(&w, want_reply ? 1 : 0);
	wb_bytes(&w, data, len);
	rc = pkt_end(c, &w);
	if(rc < 0) return rc;
	conn_pump(c);
	return want_reply ? (int)(h->tickets_sent++ & 0x7fffffff) : 0;
}

int ssh_channel_result(ssh_conn *c, int ch, int ticket)
{
	ssh_channel *h;
	int rc = conn_pump(c);

	h = chan_get(c, ch);
	if(h == 0) return SSH_E_ARG;
	if((int32_t)((uint32_t)ticket - h->tickets_done) >= 0)
		return rc < 0 ? rc : SSH_AGAIN;
	return (h->refused >> ((uint32_t)ticket % SSH_CHAN_TICKETS)) & 1
	       ? SSH_E_REFUSED : 0;
}

int ssh_channel_pty(ssh_conn *c, int ch, const char *term, int cols, int rows,
                    int erase)
{
	unsigned char b[256];
	unsigned char modes[16];
	ssh_wbuf w, m;

	/* The terminal modes (RFC 4254 8): opcode, uint32 value, ..., 0. */
	wb_init(&m, modes, sizeof(modes));
	if(erase >= 0)
	{
		wb_u8(&m, 3);                        /* VERASE */
		wb_u32(&m, (uint32_t)erase);
	}
	wb_u8(&m, 0);                            /* TTY_OP_END */

	wb_init(&w, b, sizeof(b));
	wb_cstring(&w, term);
	wb_u32(&w, (uint32_t)cols);
	wb_u32(&w, (uint32_t)rows);
	wb_u32(&w, 0);
	wb_u32(&w, 0);
	wb_string(&w, modes, m.len);
	if(w.err) return SSH_E_ARG;
	return ssh_channel_request(c, ch, "pty-req", 1, b, w.len);
}

/* A request whose data is one string. */
static int request_string(ssh_conn *c, int ch, const char *type, int want,
                          const char *s)
{
	size_t n = strlen(s);
	unsigned char *b = malloc(4 + n);
	int rc;

	if(b == 0) return SSH_E_NOMEM;
	put_u32(b, (uint32_t)n);
	memcpy(b + 4, s, n);
	rc = ssh_channel_request(c, ch, type, want, b, 4 + n);
	free(b);
	return rc;
}

int ssh_channel_exec(ssh_conn *c, int ch, const char *command)
{
	return request_string(c, ch, "exec", 1, command);
}

int ssh_channel_shell(ssh_conn *c, int ch)
{
	return ssh_channel_request(c, ch, "shell", 1, 0, 0);
}

int ssh_channel_subsystem(ssh_conn *c, int ch, const char *name)
{
	return request_string(c, ch, "subsystem", 1, name);
}

int ssh_channel_env(ssh_conn *c, int ch, const char *name, const char *value)
{
	unsigned char b[512];
	ssh_wbuf w;

	wb_init(&w, b, sizeof(b));
	wb_cstring(&w, name);
	wb_cstring(&w, value);
	if(w.err) return SSH_E_ARG;
	return ssh_channel_request(c, ch, "env", 0, b, w.len);
}

int ssh_channel_window_change(ssh_conn *c, int ch, int cols, int rows)
{
	unsigned char b[16];

	put_u32(b, (uint32_t)cols);
	put_u32(b + 4, (uint32_t)rows);
	put_u32(b + 8, 0);
	put_u32(b + 12, 0);
	return ssh_channel_request(c, ch, "window-change", 0, b, 16);
}

int ssh_channel_exit_status(ssh_conn *c, int ch, uint32_t status)
{
	unsigned char b[4];

	put_u32(b, status);
	return ssh_channel_request(c, ch, "exit-status", 0, b, 4);
}

int ssh_read(ssh_conn *c, int ch, void *buf, size_t len, int stream)
{
	ssh_channel *h;
	size_t n;
	int rc = conn_pump(c);

	h = chan_get(c, ch);
	if(h == 0 || stream < 0 || stream > 1) return SSH_E_ARG;
	if(len == 0) return 0;

	/* What was received is handed out even after the connection ended:
	*  a command's last output and its close often come in one go. */
	if(h->in[stream].len > 0)
	{
		n = ring_get(&h->in[stream], buf, len);
		maybe_adjust(c, h);
		conn_pump(c);
		return (int)n;
	}
	/* Nothing to read: an adjustment that found no room before may find
	*  some now (conn_pump() above tried too; this is the same, cheaply). */
	maybe_adjust(c, h);
	if(h->got_eof || h->got_close || h->state == CH_FAILED) return 0;
	return rc < 0 ? rc : SSH_AGAIN;
}

/* How much one write may put in a packet right now. */
static size_t write_room(ssh_conn *c, ssh_channel *h)
{
	size_t room = pkt_room(c), n;

	if(room < SSH_OBUF_RESERVE + 64) return 0;
	n = room - SSH_OBUF_RESERVE - 64;
	if(n > h->remote_window) n = h->remote_window;
	if(n > h->remote_packet) n = h->remote_packet;
	if(n > SSH_CHAN_PACKET) n = SSH_CHAN_PACKET;
	return n;
}

int ssh_write(ssh_conn *c, int ch, const void *buf, size_t len, int stream)
{
	ssh_channel *h;
	ssh_wbuf w;
	size_t n;
	int rc = conn_pump(c);

	h = chan_get(c, ch);
	if(h == 0 || stream < 0 || stream > 1) return SSH_E_ARG;
	if(rc < 0) return rc;
	if(h->state == CH_OPENING) return SSH_AGAIN;
	if(h->state != CH_OPEN || h->sent_eof || h->sent_close || h->got_close)
		return SSH_E_EOF;
	if(len == 0) return 0;
	if(conn_kex_busy(c)) return SSH_AGAIN;

	n = write_room(c, h);
	if(n == 0) return SSH_AGAIN;
	if(n > len) n = len;

	pkt_begin(c, &w);
	wb_u8(&w, stream ? SSH_MSG_CHANNEL_EXTENDED_DATA : SSH_MSG_CHANNEL_DATA);
	wb_u32(&w, h->remote_id);
	if(stream) wb_u32(&w, 1);
	wb_string(&w, buf, n);
	rc = pkt_end(c, &w);
	if(rc < 0) return rc;
	h->remote_window -= (uint32_t)n;
	conn_pump(c);
	return (int)n;
}

int ssh_channel_eof(ssh_conn *c, int ch)
{
	ssh_channel *h = chan_get(c, ch);

	if(h == 0) return SSH_E_ARG;
	if(c->error) return c->error;
	if(h->state != CH_OPEN || h->sent_eof || h->sent_close) return 0;
	h->sent_eof = 1;
	return send_simple(c, SSH_MSG_CHANNEL_EOF, h->remote_id);
}

int ssh_channel_close(ssh_conn *c, int ch)
{
	ssh_channel *h = chan_get(c, ch);
	int rc = 0;

	if(h == 0) return SSH_E_ARG;
	h->app_closed = 1;
	h->in[0].len = h->in[1].len = 0;
	if(h->state == CH_OPEN && !c->error) rc = send_close(c, h);
	/* A dead connection takes every channel with it. */
	if(c->error) h->state = CH_FAILED;
	chan_maybe_release(h);
	if(rc == 0 && !c->error) conn_pump(c);
	return rc;
}

int ssh_channel_state(ssh_conn *c, int ch)
{
	ssh_channel *h = chan_get(c, ch);
	int s = 0;

	if(h == 0) return 0;
	if(h->state == CH_OPEN && !h->got_close && !h->sent_close) s |= SSH_CH_OPEN;
	if(h->got_eof)   s |= SSH_CH_PEER_EOF;
	if(h->got_close || h->state == CH_FAILED) s |= SSH_CH_PEER_CLOSE;
	if(h->exited)    s |= SSH_CH_EXITED;
	if((s & SSH_CH_OPEN) && !h->sent_eof && !c->error && !conn_kex_busy(c) &&
	   write_room(c, h) > 0)
		s |= SSH_CH_WRITABLE;
	return s;
}

int ssh_channel_exit(ssh_conn *c, int ch, char *sig, size_t siglen)
{
	ssh_channel *h = chan_get(c, ch);

	if(h == 0) return SSH_E_ARG;
	if(!h->exited) return SSH_AGAIN;
	if(h->exit_status < 0 && sig && siglen)
	{
		strncpy(sig, h->exit_signal, siglen - 1);
		sig[siglen - 1] = 0;
	}
	return h->exit_status;
}

/* ------------------------------------------------------------------ */
/* Requests for the program (server side)                              */
/* ------------------------------------------------------------------ */

int ssh_request_next(ssh_conn *c, ssh_request *r)
{
	int rc = conn_pump(c);

	if(c->req_pending)
	{
		*r = c->req;
		return 1;
	}
	return rc < 0 ? rc : SSH_AGAIN;
}

int ssh_request_reply(ssh_conn *c, int ok)
{
	ssh_wbuf w;
	int rc = 0, ch;

	if(!c->req_pending || c->req.kind == SSH_REQ_AUTH) return SSH_E_STATE;

	switch(c->req.kind)
	{
	case SSH_REQ_CHANNEL_OPEN:
		if(ok)
		{
			ch = chan_accept(c, c->req_sender, c->req_window, c->req_packet);
			if(ch >= 0)
			{
				rc = ch;
				break;
			}
		}
		pkt_begin(c, &w);
		wb_u8(&w, SSH_MSG_CHANNEL_OPEN_FAILURE);
		wb_u32(&w, c->req_sender);
		wb_u32(&w, ok ? 4 : 1);              /* resource shortage / prohibited */
		wb_cstring(&w, ok ? "no free channel" : "refused");
		wb_cstring(&w, "");
		rc = pkt_end(c, &w);
		if(rc == 0) rc = ok ? SSH_E_CHANNELS : 0;
		break;

	case SSH_REQ_CHANNEL:
		if(c->req.want_reply)
			rc = send_simple(c, ok ? SSH_MSG_CHANNEL_SUCCESS : SSH_MSG_CHANNEL_FAILURE,
			                 c->ch[c->req.channel].remote_id);
		break;

	case SSH_REQ_GLOBAL:
		pkt_begin(c, &w);
		wb_u8(&w, ok ? SSH_MSG_REQUEST_SUCCESS : SSH_MSG_REQUEST_FAILURE);
		rc = pkt_end(c, &w);
		break;
	}
	conn_request_done(c);
	conn_pump(c);
	return rc;
}
