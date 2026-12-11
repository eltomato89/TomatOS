/* TomatOS - SSH library: what the client programs share
*  Desc: Connecting, deciding about the host key, logging in -- ssh's way,
*        for ssh and sftp (tomatos/sshcli.h says why it is here).
*
*  This is the one file of the library that talks to a person: it prints,
*  it asks at the console, and it waits. The protocol underneath does none
*  of that, so a server -- sshd -- links the same archive and never pulls
*  this file in.
*/
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/sshcli.h>

void sshcli_init(sshcli *o, const char *prog)
{
	memset(o, 0, sizeof(*o));
	o->prog        = prog;
	o->port        = 22;
	o->identity    = SSHCLI_KEY_DEFAULT;
	o->known_hosts = SSHCLI_KNOWN_DEFAULT;
	o->strict      = SSHCLI_STRICT_ASK;
}

/* ------------------------------------------------------------------ */
/* Asking the person                                                   */
/* ------------------------------------------------------------------ */

/* fd 0 is the console here: there is no /dev/tty to go round a redirected
*  input. Echo is switched off for a secret and back on afterwards. */
int sshcli_ask(const char *prompt, char *buf, size_t cap, int secret)
{
	struct termios t, old;
	int have = tcgetattr(0, &old) == 0;
	size_t n = 0;
	char ch;

	fputs(prompt, stderr);
	fflush(stderr);
	if(secret && have)
	{
		t = old;
		t.c_lflag &= ~(tcflag_t)ECHO;
		tcsetattr(0, TCSANOW, &t);
	}
	for(;;)
	{
		ssize_t r = read(0, &ch, 1);

		if(r <= 0)
		{
			if(n == 0)
			{
				if(secret && have) tcsetattr(0, TCSANOW, &old);
				return -1;
			}
			break;
		}
		if(ch == '\n' || ch == '\r') break;
		if(n + 1 < cap) buf[n++] = ch;
	}
	buf[n] = 0;
	if(secret && have)
	{
		tcsetattr(0, TCSANOW, &old);
		fputs("\n", stderr);
	}
	return (int)n;
}

/* known_hosts writes "[host]:port" for a port other than 22; a person
*  reads it the same way. */
static void host_label(const sshcli *o, char *out, size_t cap)
{
	if(o->port == 22) snprintf(out, cap, "%s", o->host);
	else snprintf(out, cap, "[%s]:%d", o->host, o->port);
}

static int check_host_key(void *arg, const ssh_pubkey *key)
{
	sshcli *o = arg;
	char fp[SSH_FINGERPRINT_LEN], label[300], answer[16];
	int line = 0, rc;
	const char *type = ssh_pubkey_short_name(key);

	ssh_pubkey_fingerprint(key, fp, sizeof(fp));
	host_label(o, label, sizeof(label));
	if(o->verbose)
		fprintf(stderr, "%s: server host key: %s %s\n", o->prog,
		        ssh_pubkey_type_name(key), fp);

	switch(ssh_known_host(o->known_hosts, o->host, o->port, key, &line))
	{
	case SSH_HOST_KNOWN:
		if(o->verbose)
			fprintf(stderr, "%s: host '%s' is known and matches the %s host key\n",
			        o->prog, label, type);
		return 0;

	case SSH_HOST_CHANGED:
		fprintf(stderr,
		        "@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@\n"
		        "@    WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!     @\n"
		        "@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@\n"
		        "IT IS POSSIBLE THAT SOMEONE IS DOING SOMETHING NASTY!\n"
		        "Someone could be eavesdropping on you right now "
		        "(man-in-the-middle attack)!\n"
		        "It is also possible that a host key has just been changed.\n"
		        "The fingerprint for the %s key sent by the remote host is\n"
		        "%s.\n"
		        "Offending %s key in %s:%d\n"
		        "Remove that line if the change is expected.\n"
		        "Host key for %s has changed and you have requested strict "
		        "checking.\n",
		        type, fp, type, o->known_hosts, line, label);
		return -1;

	case SSH_HOST_OTHER:
		/* Known, with a key of another type: OpenSSH's warning, and the
		*  question even under accept-new -- which adds keys for hosts
		*  never seen, and this one has been seen. A man in the middle
		*  without the server's Ed25519 key can offer an RSA key of his
		*  own (hostkey_order() asks for the known type first, so a real
		*  server that has it uses it); answering this question is the
		*  only way such a key gets in. */
		{
			ssh_pubkey known;

			memset(&known, 0, sizeof(known));
			known.type = ssh_known_host_type(o->known_hosts, o->host, o->port);
			fprintf(stderr,
			        "The authenticity of host '%s' can't be established\n"
			        "but keys of different type are already known for this host:\n"
			        "%s key in %s:%d\n"
			        "%s key fingerprint is %s.\n",
			        label, ssh_pubkey_short_name(&known), o->known_hosts, line,
			        type, fp);
		}
		if(o->strict != SSHCLI_STRICT_ASK || o->batch)
		{
			fprintf(stderr, "Host key verification needs a person here: a %s key "
			        "for a host known by another key type is never added "
			        "without asking.\n", type);
			return -1;
		}
		rc = sshcli_ask("Are you sure you want to continue connecting (yes/no)? ",
		                answer, sizeof(answer), 0);
		for(;;)
		{
			if(rc < 0 || strcasecmp(answer, "no") == 0) return -1;
			if(strcasecmp(answer, "yes") == 0) break;
			rc = sshcli_ask("Please type 'yes' or 'no': ", answer, sizeof(answer), 0);
		}
		goto add;

	default:
		break;
	}

	if(o->strict == SSHCLI_STRICT_YES || (o->strict == SSHCLI_STRICT_ASK && o->batch))
	{
		fprintf(stderr, "No %s host key is known for %s and you have "
		        "requested strict checking.\n", type, label);
		return -1;
	}
	if(o->strict == SSHCLI_STRICT_ASK)
	{
		fprintf(stderr, "The authenticity of host '%s' can't be established.\n"
		        "%s key fingerprint is %s.\n", label, type, fp);
		rc = sshcli_ask("Are you sure you want to continue connecting (yes/no)? ",
		                answer, sizeof(answer), 0);
		for(;;)
		{
			if(rc < 0 || strcasecmp(answer, "no") == 0) return -1;
			if(strcasecmp(answer, "yes") == 0) break;
			rc = sshcli_ask("Please type 'yes' or 'no': ", answer, sizeof(answer), 0);
		}
	}
add:
	rc = ssh_known_host_add(o->known_hosts, o->host, o->port, key);
	if(rc != 0)
		fprintf(stderr, "%s: could not add the host key to %s: %s\n",
		        o->prog, o->known_hosts, ssh_strerror(rc));
	else
		fprintf(stderr, "Warning: Permanently added '%s' (%s) to the list of "
		        "known hosts.\n", label, type);
	return 0;
}

/* A banner is the server's text, shown before the login. The library has
*  made it printable (ssh_printable(): control characters other than line
*  ends are the server's to send, not to have interpreted by this
*  console), as it has the prompts below, the DISCONNECT reasons and the
*  list of methods this file prints. */
static void show_banner(void *arg, const char *text)
{
	(void)arg;
	fputs(text, stderr);
	fflush(stderr);
}

static int kbd_prompt(void *arg, const char *name, const char *instruction,
                      const char *prompt, int echo, char *answer, size_t cap)
{
	sshcli *o = arg;

	if(o->batch) return -1;
	if(name[0]) fprintf(stderr, "%s\n", name);
	if(instruction[0]) fprintf(stderr, "%s\n", instruction);
	return sshcli_ask(prompt, answer, cap, !echo) < 0 ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* Waiting                                                             */
/* ------------------------------------------------------------------ */

void sshcli_wait(sshcli *o, ssh_conn *c, const char *what)
{
	struct pollfd p;

	if(time(0) > o->deadline)
	{
		if(o->cleanup) o->cleanup();
		fprintf(stderr, "%s: timed out %s\n", o->prog, what);
		exit(255);
	}
	p.fd = ssh_socket(c);
	p.events = (short)ssh_wants(c);
	p.revents = 0;
	poll(&p, 1, 1000);
}

#define WAIT(c, call, what) \
	while((rc = (call)) == SSH_AGAIN) sshcli_wait(o, c, what)

/* ------------------------------------------------------------------ */
/* Connecting                                                          */
/* ------------------------------------------------------------------ */

/* A connected non-blocking socket, or -1 once the reason was said. */
static int connect_to(sshcli *o)
{
	struct sockaddr_in to;
	struct addrinfo hints, *found;
	struct pollfd p;
	socklen_t len;
	int s, err, rc;

	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_port   = htons((unsigned short)o->port);
	if(inet_pton(AF_INET, o->host, &to.sin_addr) != 1)
	{
		memset(&hints, 0, sizeof(hints));
		hints.ai_family   = AF_INET;
		hints.ai_socktype = SOCK_STREAM;
		rc = getaddrinfo(o->host, 0, &hints, &found);
		if(rc != 0)
		{
			fprintf(stderr, "%s: Could not resolve hostname %s: %s\n",
			        o->prog, o->host, gai_strerror(rc));
			return -1;
		}
		to.sin_addr = ((struct sockaddr_in *)(void *)found->ai_addr)->sin_addr;
		freeaddrinfo(found);
	}

	s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if(s < 0) goto failed;
	if(connect(s, (struct sockaddr *)&to, sizeof(to)) != 0 && errno != EINPROGRESS)
		goto failed;

	p.fd = s;
	p.events = POLLOUT;
	p.revents = 0;
	rc = poll(&p, 1, SSHCLI_CONNECT_SECONDS * 1000);
	if(rc == 0)
	{
		errno = ETIMEDOUT;
		goto failed;
	}
	err = 0;
	len = sizeof(err);
	if(getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len) != 0) err = errno;
	if(err != 0)
	{
		errno = err;
		goto failed;
	}
	return s;

failed:
	err = errno;
	if(s >= 0) close(s);
	fprintf(stderr, "%s: connect to host %s port %d: %s\n", o->prog, o->host,
	        o->port, ssh_strerror(-err));
	return -1;
}

/* ------------------------------------------------------------------ */
/* Logging in                                                          */
/* ------------------------------------------------------------------ */

static int has_method(ssh_conn *c, const char *m)
{
	const char *list = ssh_auth_methods(c);
	size_t n = strlen(m);

	while(*list)
	{
		const char *end = strchr(list, ',');
		size_t len = end ? (size_t)(end - list) : strlen(list);

		if(len == n && strncmp(list, m, n) == 0) return 1;
		if(!end) break;
		list = end + 1;
	}
	return 0;
}

/* 0 once logged in, -1 once the refusal was said. */
static int login(sshcli *o, ssh_conn *c)
{
	static ssh_privkey key;
	char password[256], prompt[300];
	int rc, have_key = 0, tries;

	rc = ssh_key_load(o->identity, &key);
	if(rc == 0)
		have_key = 1;
	else if(o->identity_given || rc != -ENOENT)
		fprintf(stderr, "%s: not using key %s: %s\n", o->prog, o->identity,
		        ssh_strerror(rc));

	if(have_key)
	{
		if(o->verbose)
			fprintf(stderr, "%s: offering public key %s\n", o->prog, o->identity);
		WAIT(c, ssh_auth_publickey(c, o->user, &key), "while logging in");
		ssh_key_wipe(&key);
	}
	else
		WAIT(c, ssh_auth_none(c, o->user), "while logging in");
	if(rc == 0) return 0;
	if(rc != SSH_E_DENIED) goto broken;

	for(tries = 0; tries < 3 && !o->batch; tries++)
	{
		if(has_method(c, "keyboard-interactive"))
		{
			WAIT(c, ssh_auth_kbdint(c, o->user, kbd_prompt, o), "while logging in");
		}
		else if(has_method(c, "password"))
		{
			snprintf(prompt, sizeof(prompt), "%s@%s's password: ", o->user, o->host);
			if(sshcli_ask(prompt, password, sizeof(password), 1) < 0) break;
			WAIT(c, ssh_auth_password(c, o->user, password), "while logging in");
			/* ssh_wipe(), not memset(): after the last attempt nothing
			*  reads the buffer again, and a compiler may drop a memset()
			*  of memory nobody reads -- leaving the password on the
			*  stack for whatever runs next. */
			ssh_wipe(password, sizeof(password));
		}
		else
			break;
		if(rc == 0) return 0;
		if(rc != SSH_E_DENIED) goto broken;
		fprintf(stderr, "Permission denied, please try again.\n");
	}
	fprintf(stderr, "%s@%s: Permission denied (%s).\n", o->user, o->host,
	        ssh_auth_methods(c));
	return -1;

broken:
	if(rc == SSH_E_DISCONNECT)
		fprintf(stderr, "%s: disconnected by %s: %s\n", o->prog, o->host,
		        ssh_peer_message(c));
	else
		fprintf(stderr, "%s: authentication: %s\n", o->prog, ssh_strerror(rc));
	return -1;
}

/* ------------------------------------------------------------------ */
/* Options                                                             */
/* ------------------------------------------------------------------ */

int sshcli_option(sshcli *o, const char *opt)
{
	const char *eq = strchr(opt, '=');
	char key[40];
	const char *v;
	size_t n;

	if(eq == 0) eq = strchr(opt, ' ');
	if(eq == 0 || (n = (size_t)(eq - opt)) >= sizeof(key))
	{
		fprintf(stderr, "%s: option needs a value: %s\n", o->prog, opt);
		return -1;
	}
	memcpy(key, opt, n);
	key[n] = 0;
	v = eq + 1;

	if(strcasecmp(key, "StrictHostKeyChecking") == 0)
	{
		if(strcasecmp(v, "yes") == 0) o->strict = SSHCLI_STRICT_YES;
		else if(strcasecmp(v, "ask") == 0) o->strict = SSHCLI_STRICT_ASK;
		else if(strcasecmp(v, "accept-new") == 0 || strcasecmp(v, "no") == 0 ||
		        strcasecmp(v, "off") == 0) o->strict = SSHCLI_STRICT_NEW;
		else
		{
			fprintf(stderr, "%s: StrictHostKeyChecking is yes, ask, accept-new "
			        "or no\n", o->prog);
			return -1;
		}
	}
	else if(strcasecmp(key, "UserKnownHostsFile") == 0) o->known_hosts = v;
	else if(strcasecmp(key, "BatchMode") == 0) o->batch = strcasecmp(v, "yes") == 0;
	else if(strcasecmp(key, "Ciphers") == 0) o->ciphers = v;
	else if(strcasecmp(key, "HostKeyAlgorithms") == 0) o->hostkey_algs = v;
	else if(strcasecmp(key, "KexAlgorithms") == 0) o->kex_algs = v;
	else if(strcasecmp(key, "RekeyLimit") == 0)
	{
		char *end;

		o->rekey_bytes = strtoul(v, &end, 10);
		if(*end == 'K' || *end == 'k') o->rekey_bytes <<= 10, end++;
		else if(*end == 'M' || *end == 'm') o->rekey_bytes <<= 20, end++;
		else if(*end == 'G' || *end == 'g') o->rekey_bytes <<= 30, end++;
		while(*end == ' ' || *end == ',') end++;
		if(*end) o->rekey_seconds = strtoul(end, 0, 10);
	}
	else if(strcasecmp(key, "Port") == 0) o->port = atoi(v);
	else if(strcasecmp(key, "User") == 0) o->user = v;
	else if(strcasecmp(key, "IdentityFile") == 0)
	{
		o->identity = v;
		o->identity_given = 1;
	}
	else
	{
		fprintf(stderr, "%s: unknown option %s\n", o->prog, key);
		return -1;
	}
	return 0;
}

void sshcli_target(sshcli *o, char *arg)
{
	char *at = strrchr(arg, '@');

	if(at)
	{
		*at = 0;
		if(o->user == 0) o->user = arg;
		o->host = at + 1;
	}
	else
		o->host = arg;
	if(o->user == 0) o->user = getenv("USER");
	if(o->user == 0 || o->user[0] == 0) o->user = "root";
}

/* The host key algorithms, the type known_hosts has for the host first:
*  a server with several keys then signs with the one that can be checked
*  (OpenSSH's ssh does the same). */
static const char *hostkey_order(sshcli *o)
{
	switch(ssh_known_host_type(o->known_hosts, o->host, o->port))
	{
	case SSH_KEY_ECDSA_P256:
		return "ecdsa-sha2-nistp256,ssh-ed25519,rsa-sha2-512,rsa-sha2-256";
	case SSH_KEY_RSA:
		return "rsa-sha2-512,rsa-sha2-256,ssh-ed25519,ecdsa-sha2-nistp256";
	default:
		return 0;
	}
}

/* ------------------------------------------------------------------ */
/* All of it                                                           */
/* ------------------------------------------------------------------ */

ssh_conn *sshcli_connect(sshcli *o)
{
	ssh_config cfg;
	ssh_conn *c;
	char desc[200];
	int s, rc;

	memset(&cfg, 0, sizeof(cfg));
	cfg.role = SSH_ROLE_CLIENT;
	cfg.check_host_key = check_host_key;
	cfg.banner = show_banner;
	cfg.arg = o;
	cfg.ciphers = o->ciphers;
	cfg.kex_algs = o->kex_algs;
	cfg.rekey_bytes = o->rekey_bytes;
	cfg.rekey_seconds = o->rekey_seconds;
	cfg.host_key_algs = o->hostkey_algs ? o->hostkey_algs : hostkey_order(o);

	s = connect_to(o);
	if(s < 0) return 0;
	c = ssh_open(s, &cfg, &rc);
	if(c == 0)
	{
		close(s);
		fprintf(stderr, "%s: setup: %s\n", o->prog, ssh_strerror(rc));
		return 0;
	}

	o->deadline = time(0) + SSHCLI_LOGIN_SECONDS;
	WAIT(c, ssh_handshake(c), "during the key exchange");
	if(rc != 0)
	{
		if(rc == SSH_E_HOSTKEY)
			fprintf(stderr, "Host key verification failed.\n");
		else if(rc == SSH_E_DISCONNECT)
			fprintf(stderr, "%s: disconnected by %s: %s\n", o->prog, o->host,
			        ssh_peer_message(c));
		else if(rc == SSH_E_NOALG)
			fprintf(stderr, "%s: %s: %s\n", o->prog, o->host, ssh_peer_message(c));
		else
			fprintf(stderr, "%s: key exchange with %s failed: %s\n", o->prog,
			        o->host, ssh_strerror(rc));
		ssh_close(c);
		return 0;
	}
	if(o->verbose)
	{
		ssh_describe(c, desc, sizeof(desc));
		fprintf(stderr, "%s: connected to %s, %s\n", o->prog,
		        ssh_peer_version(c), desc);
	}

	if(login(o, c) != 0)
	{
		ssh_close(c);
		return 0;
	}
	if(o->verbose)
		fprintf(stderr, "%s: authenticated to %s as %s\n", o->prog, o->host,
		        o->user);
	o->deadline = time(0) + SSHCLI_LOGIN_SECONDS;
	return c;
}
