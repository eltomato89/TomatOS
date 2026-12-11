/* TomatOS - SSH library: user authentication
*  Desc: RFC 4252 and RFC 4256 -- the client's attempts as calls, and the
*        server's side as requests the program answers.
*
*  THE CLIENT asks for the "ssh-userauth" service once, then sends one
*  USERAUTH_REQUEST per attempt and waits for SUCCESS or FAILURE. Each call
*  here starts an attempt on its first call and reports on the later ones,
*  so a program loops on it the way it loops on ssh_handshake(). The
*  methods:
*
*    none           asks nothing; the FAILURE that comes back lists what
*                   the server would take.
*    publickey      signs at once (RFC 4252 7, the variant with a
*                   signature). The signed data starts with the session
*                   identifier, so the signature is good for this
*                   connection only.
*    password       the password in the encrypted packet, as the RFC says.
*                   The server sees it in clear; that is the method.
*    keyboard-interactive
*                   the server sends prompts (INFO_REQUEST), the program
*                   answers them through its callback, and the server may
*                   ask again before it decides. What OpenSSH uses for
*                   passwords when PAM is on.
*
*  THE SERVER gets every USERAUTH_REQUEST as an ssh_request of kind
*  SSH_REQ_AUTH and answers with ssh_auth_reply(); ssh_request_publickey()
*  and ssh_request_password() take the method's fields apart, the first
*  checking the signature against this connection's session identifier.
*  Which users and keys are good is the program's business.
*/
#include <stdlib.h>
#include <string.h>

#include "ssh_int.h"

/* The user authentication service, asked for once. 0 once granted. */
static int ensure_service(ssh_conn *c)
{
	ssh_wbuf w;
	int rc;

	if(c->svc == AUTH_SVC_ACCEPTED) return 0;
	if(c->svc == AUTH_SVC_NONE)
	{
		pkt_begin(c, &w);
		wb_u8(&w, SSH_MSG_SERVICE_REQUEST);
		wb_cstring(&w, "ssh-userauth");
		rc = pkt_end(c, &w);
		if(rc < 0) return rc;
		c->svc = AUTH_SVC_ASKED;
		conn_pump(c);
	}
	return c->error ? c->error : SSH_AGAIN;
}

/* The common front of a USERAUTH_REQUEST. */
static void request_head(ssh_wbuf *w, const char *user, const char *method)
{
	wb_u8(w, SSH_MSG_USERAUTH_REQUEST);
	wb_cstring(w, user);
	wb_cstring(w, "ssh-connection");
	wb_cstring(w, method);
}

/* Where an attempt is: sends it (send() builds the request) when none is
*  out, reports the answer when it has come. */
static int attempt(ssh_conn *c, int method,
                   int (*send)(ssh_conn *, const void *, const void *),
                   const void *a, const void *b)
{
	int rc = conn_pump(c);

	if(rc < 0) return rc;
	if(c->role != SSH_ROLE_CLIENT) return SSH_E_STATE;
	if(c->authed) return 0;
	if(!c->initial_done) return SSH_AGAIN;
	rc = ensure_service(c);
	if(rc != 0) return rc;

	switch(c->auth)
	{
	case AUTH_IDLE:
		c->auth_method = method;
		rc = send(c, a, b);
		if(rc < 0) return rc;
		c->auth = AUTH_WAITING;
		rc = conn_pump(c);
		if(rc < 0) return rc;
		if(c->auth == AUTH_WAITING) return SSH_AGAIN;
		return attempt(c, method, send, a, b);

	case AUTH_WAITING:
		return SSH_AGAIN;

	case AUTH_SUCCESS:
		c->auth = AUTH_IDLE;
		return 0;

	default:
		c->auth = AUTH_IDLE;
		return SSH_E_DENIED;
	}
}

static int send_none(ssh_conn *c, const void *user, const void *unused)
{
	ssh_wbuf w;

	(void)unused;
	pkt_begin(c, &w);
	request_head(&w, user, "none");
	return pkt_end(c, &w);
}

/* publickey with its signature. What is signed is the request itself up
*  to the signature, with the session identifier as a string in front
*  (RFC 4252 section 7). */
static int send_publickey(ssh_conn *c, const void *user, const void *key)
{
	const ssh_privkey *k = key;
	unsigned char data[40 + 600], sig[96];
	ssh_wbuf w, d;
	int siglen;

	if(strlen(user) > 255) return SSH_E_ARG;

	wb_init(&d, data, sizeof(data));
	wb_string(&d, c->session_id, 32);
	request_head(&d, user, "publickey");
	wb_u8(&d, 1);
	wb_cstring(&d, ssh_pubkey_type_name(&k->pub));
	wb_string(&d, k->pub.blob, k->pub.len);
	if(d.err) return SSH_E_ARG;

	siglen = ssh_key_sign(k, data, d.len, sig, sizeof(sig));
	if(siglen < 0) return siglen;

	pkt_begin(c, &w);
	wb_bytes(&w, data + 36, d.len - 36);
	wb_string(&w, sig, (size_t)siglen);
	return pkt_end(c, &w);
}

static int send_password(ssh_conn *c, const void *user, const void *password)
{
	ssh_wbuf w;
	int rc;

	pkt_begin(c, &w);
	request_head(&w, user, "password");
	wb_u8(&w, 0);
	wb_cstring(&w, password);
	rc = pkt_end(c, &w);
	return rc;
}

static int send_kbdint(ssh_conn *c, const void *user, const void *unused)
{
	ssh_wbuf w;

	(void)unused;
	pkt_begin(c, &w);
	request_head(&w, user, "keyboard-interactive");
	wb_cstring(&w, "");                      /* language */
	wb_cstring(&w, "");                      /* submethods */
	return pkt_end(c, &w);
}

int ssh_auth_none(ssh_conn *c, const char *user)
{
	return attempt(c, AUTH_M_NONE, send_none, user, 0);
}

int ssh_auth_publickey(ssh_conn *c, const char *user, const ssh_privkey *k)
{
	return attempt(c, AUTH_M_PUBKEY, send_publickey, user, k);
}

int ssh_auth_password(ssh_conn *c, const char *user, const char *password)
{
	return attempt(c, AUTH_M_PASSWORD, send_password, user, password);
}

int ssh_auth_kbdint(ssh_conn *c, const char *user, ssh_prompt_fn fn, void *arg)
{
	c->kbd_fn  = fn;
	c->kbd_arg = arg;
	return attempt(c, AUTH_M_KBDINT, send_kbdint, user, 0);
}

const char *ssh_auth_methods(ssh_conn *c)
{
	return c->auth_methods;
}

int ssh_authenticated(ssh_conn *c)
{
	return c->authed;
}

/* An INFO_REQUEST: every prompt to the program, the answers back in one
*  INFO_RESPONSE. At most 16 prompts of a round, as OpenSSH's own limit. */
static int on_info_request(ssh_conn *c, ssh_rbuf *r)
{
	char name[128], instruction[512], prompt[256], answer[256];
	uint32_t n, i;
	ssh_wbuf w;
	size_t len;
	int echo, rc;

	rb_cstring(r, name, sizeof(name));
	rb_cstring(r, instruction, sizeof(instruction));
	rb_string(r, &len);                      /* language */
	n = rb_u32(r);
	if(r->err || n > 16) return SSH_E_PROTOCOL;
	/* All three are the server's words for the person's terminal. */
	ssh_printable(name, 1);
	ssh_printable(instruction, 1);

	pkt_begin(c, &w);
	wb_u8(&w, SSH_MSG_USERAUTH_INFO_RESPONSE);
	wb_u32(&w, n);
	for(i = 0; i < n; i++)
	{
		rb_cstring(r, prompt, sizeof(prompt));
		echo = rb_bool(r);
		if(r->err) return SSH_E_PROTOCOL;
		ssh_printable(prompt, 1);
		answer[0] = 0;
		if(c->kbd_fn == 0 ||
		   c->kbd_fn(c->kbd_arg, i == 0 ? name : "", i == 0 ? instruction : "",
		             prompt, echo, answer, sizeof(answer)) != 0)
		{
			/* Given up: an empty answer fails the round, and the next
			*  FAILURE ends the attempt. */
			answer[0] = 0;
		}
		answer[sizeof(answer) - 1] = 0;
		wb_cstring(&w, answer);
		ssh_wipe(answer, sizeof(answer));
	}
	rc = pkt_end(c, &w);
	return rc;
}

int auth_dispatch(ssh_conn *c, int type, ssh_rbuf *r)
{
	char text[1024];
	size_t len;

	switch(type)
	{
	case SSH_MSG_SERVICE_ACCEPT:
		if(c->svc != AUTH_SVC_ASKED) return SSH_E_PROTOCOL;
		c->svc = AUTH_SVC_ACCEPTED;
		return 0;

	case SSH_MSG_USERAUTH_SUCCESS:
		if(c->auth != AUTH_WAITING) return SSH_E_PROTOCOL;
		c->auth   = AUTH_SUCCESS;
		c->authed = 1;
		return 0;

	case SSH_MSG_USERAUTH_FAILURE:
		if(c->auth != AUTH_WAITING) return SSH_E_PROTOCOL;
		rb_cstring(r, c->auth_methods, sizeof(c->auth_methods));
		rb_bool(r);                          /* partial success */
		if(r->err) return SSH_E_PROTOCOL;
		ssh_printable(c->auth_methods, 0);  /* "Permission denied (...)" */
		c->auth = AUTH_FAILURE;
		return 0;

	case SSH_MSG_USERAUTH_BANNER:
		{
			const unsigned char *p = rb_string(r, &len);

			if(r->err) return SSH_E_PROTOCOL;
			if(len >= sizeof(text)) len = sizeof(text) - 1;
			memcpy(text, p, len);
			text[len] = 0;
			if(c->cfg.banner) c->cfg.banner(c->cfg.arg, ssh_printable(text, 1));
			return 0;
		}

	case SSH_MSG_USERAUTH_60:
		if(c->auth != AUTH_WAITING) return SSH_E_PROTOCOL;
		if(c->auth_method == AUTH_M_KBDINT) return on_info_request(c, r);
		if(c->auth_method == AUTH_M_PASSWORD)
		{
			/* PASSWD_CHANGEREQ: the password has expired. Changing it is
			*  not something this client does; the attempt has failed. */
			strcpy(c->peer_msg, "the server wants the password changed");
			c->auth = AUTH_FAILURE;
			return 0;
		}
		return SSH_E_PROTOCOL;               /* PK_OK: we never query */

	default:
		return SSH_E_PROTOCOL;
	}
}

/* ------------------------------------------------------------------ */
/* The server's side                                                   */
/* ------------------------------------------------------------------ */

int auth_server_dispatch(ssh_conn *c, int type, ssh_rbuf *r)
{
	char name[64];
	ssh_wbuf w;

	switch(type)
	{
	case SSH_MSG_SERVICE_REQUEST:
		rb_cstring(r, name, sizeof(name));
		if(r->err || strcmp(name, "ssh-userauth") != 0)
		{
			conn_send_disconnect(c, SSH_DISC_SERVICE_NOT_AVAILABLE,
			                     "service not available");
			return SSH_E_PROTOCOL;
		}
		pkt_begin(c, &w);
		wb_u8(&w, SSH_MSG_SERVICE_ACCEPT);
		wb_cstring(&w, name);
		c->svc = AUTH_SVC_ACCEPTED;
		return pkt_end(c, &w);

	case SSH_MSG_USERAUTH_REQUEST:
		/* After success further requests are to be ignored (RFC 4252 5.1). */
		if(c->authed) return 0;
		if(c->svc != AUTH_SVC_ACCEPTED) return SSH_E_PROTOCOL;
		memset(&c->req, 0, sizeof(c->req));
		c->req.kind = SSH_REQ_AUTH;
		rb_cstring(r, c->req.user, sizeof(c->req.user));
		rb_cstring(r, c->req.service, sizeof(c->req.service));
		rb_cstring(r, c->req.name, sizeof(c->req.name));
		if(r->err) return SSH_E_PROTOCOL;
		c->req.data = r->p;
		c->req.len  = r->len;
		c->req_pending = 1;
		return 0;

	default:
		/* keyboard-interactive's INFO_RESPONSE belongs to a server side
		*  of that method, which this library does not have yet. */
		return SSH_E_PROTOCOL;
	}
}

int ssh_auth_reply(ssh_conn *c, int result, const char *methods)
{
	ssh_wbuf w;
	ssh_rbuf r;
	const unsigned char *alg, *blob;
	size_t alen, blen;
	int rc;

	if(!c->req_pending || c->req.kind != SSH_REQ_AUTH) return SSH_E_STATE;

	pkt_begin(c, &w);
	switch(result)
	{
	case SSH_AUTH_OK:
		wb_u8(&w, SSH_MSG_USERAUTH_SUCCESS);
		break;
	case SSH_AUTH_PK_OK:
		rb_init(&r, c->req.data, c->req.len);
		rb_bool(&r);
		alg  = rb_string(&r, &alen);
		blob = rb_string(&r, &blen);
		if(r.err) return SSH_E_STATE;
		wb_u8(&w, SSH_MSG_USERAUTH_60);
		wb_string(&w, alg, alen);
		wb_string(&w, blob, blen);
		break;
	default:
		wb_u8(&w, SSH_MSG_USERAUTH_FAILURE);
		wb_cstring(&w, methods ? methods : "");
		wb_u8(&w, 0);
		break;
	}
	rc = pkt_end(c, &w);
	if(rc < 0) return rc;
	if(result == SSH_AUTH_OK) c->authed = 1;
	conn_request_done(c);
	return conn_pump(c);
}

int ssh_request_publickey(ssh_conn *c, const ssh_request *req,
                          ssh_pubkey *key, int *has_sig)
{
	ssh_rbuf r;
	const unsigned char *alg, *blob, *sig;
	size_t alen, blen, slen, signed_len;
	unsigned char *data;
	int hkalg, rc;

	if(req->kind != SSH_REQ_AUTH || strcmp(req->name, "publickey") != 0)
		return SSH_E_STATE;
	rb_init(&r, req->data, req->len);
	*has_sig = rb_bool(&r);
	alg  = rb_string(&r, &alen);
	blob = rb_string(&r, &blen);
	if(r.err) return SSH_E_PROTOCOL;
	rc = ssh_pubkey_from_blob(key, blob, blen);
	if(rc != 0) return rc;
	hkalg = hkalg_by_name((const char *)alg, alen);
	if(hkalg < 0 || hkalg_key_type(hkalg) != key->type) return SSH_E_KEYTYPE;
	if(!*has_sig) return r.len == 0 ? 0 : SSH_E_PROTOCOL;

	/* The signed data is the request up to here, behind the session
	*  identifier: string session_id, then the payload so far. */
	signed_len = (size_t)(r.p - (c->ibuf + c->ipkt_payload));
	sig = rb_string(&r, &slen);
	if(r.err || r.len != 0) return SSH_E_PROTOCOL;

	data = malloc(36 + signed_len);
	if(data == 0) return SSH_E_NOMEM;
	put_u32(data, 32);
	memcpy(data + 4, c->session_id, 32);
	memcpy(data + 36, c->ibuf + c->ipkt_payload, signed_len);
	rc = key_verify_alg(key, hkalg, sig, slen, data, 36 + signed_len);
	free(data);
	return rc;
}

int ssh_request_password(ssh_conn *c, const ssh_request *req,
                         char *out, size_t cap)
{
	ssh_rbuf r;

	(void)c;
	if(req->kind != SSH_REQ_AUTH || strcmp(req->name, "password") != 0)
		return SSH_E_STATE;
	rb_init(&r, req->data, req->len);
	if(rb_bool(&r)) return SSH_E_REFUSED;
	rb_cstring(&r, out, cap);
	return r.err ? SSH_E_PROTOCOL : 0;
}
