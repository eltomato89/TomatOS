/* TomatOS - libtomatos, names to addresses
*  Desc: getaddrinfo(), getnameinfo() and gethostbyname().
*
*  The kernel's DNS client answers one question: the first IPv4 address of
*  a host name (resolve4). The rest is here: numeric addresses without
*  asking anybody, the port from a number or one of a few well-known
*  service names (there is no /etc/services), and the result in the shape
*  each interface wants. One name gives one address; IPv6 is not answered.
*/
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tomatos.h"

int h_errno;

/* The services a program is likely to name rather than number. */
static const struct { const char *name; unsigned short port; } services[] =
{
	{ "ftp",     21 }, { "ssh",     22 }, { "telnet",  23 }, { "smtp",    25 },
	{ "domain",  53 }, { "gopher",  70 }, { "finger",  79 }, { "http",    80 },
	{ "www",     80 }, { "pop3",   110 }, { "ntp",    123 }, { "imap",   143 },
	{ "irc",    194 }, { "https", 443 }, { "submission", 587 }, { "imaps", 993 },
	{ "pop3s",  995 },
};

/* The port in network order, or an EAI_* code. */
static int service_port(const char *service, int flags, unsigned short *port)
{
	char *end;
	unsigned long n;
	size_t i;

	if(service == 0 || service[0] == '\0')
	{
		*port = 0;
		return 0;
	}

	n = strtoul(service, &end, 10);
	if(*end == '\0')
	{
		if(n > 65535) return EAI_SERVICE;
		*port = htons((unsigned short)n);
		return 0;
	}
	if(flags & AI_NUMERICSERV) return EAI_NONAME;

	for(i = 0; i < sizeof services / sizeof services[0]; i++)
		if(strcmp(service, services[i].name) == 0)
		{
			*port = htons(services[i].port);
			return 0;
		}
	return EAI_SERVICE;
}

/* A kernel error from resolve4 in getaddrinfo()'s terms. */
static int resolve_error(int r)
{
	switch(-r)
	{
	case TOS_ENOENT:
	case TOS_EHOSTUNREACH:
		return EAI_NONAME;
	case TOS_EAGAIN:
	case TOS_ETIMEDOUT:
	case TOS_ENETDOWN:
	case TOS_ENETUNREACH:
		return EAI_AGAIN;
	case TOS_ENOMEM:
		return EAI_MEMORY;
	default:
		errno = -r;
		return EAI_SYSTEM;
	}
}

/* The address of a host: numeric first, the resolver only for a name. */
static int host_address(const char *node, int flags, uint32_t *addr)
{
	struct in_addr a;
	int r;

	if(inet_aton(node, &a))
	{
		*addr = a.s_addr;
		return 0;
	}
	if(flags & AI_NUMERICHOST) return EAI_NONAME;

	r = tos_resolve4(node, addr);
	return r < 0 ? resolve_error(r) : 0;
}

/* One allocation per entry -- the addrinfo, its address and its name side
*  by side -- so freeaddrinfo() frees each entry once. */
struct ai_block
{
	struct addrinfo    ai;
	struct sockaddr_in sin;
	char               name[];
};

int getaddrinfo(const char *restrict node, const char *restrict service,
                const struct addrinfo *restrict hints,
                struct addrinfo **restrict result)
{
	int flags = 0, family = AF_UNSPEC, socktype = 0, protocol = 0;
	unsigned short port;
	uint32_t addr;
	struct ai_block *b;
	size_t namelen = 0;
	int r;

	if(hints != 0)
	{
		flags    = hints->ai_flags;
		family   = hints->ai_family;
		socktype = hints->ai_socktype;
		protocol = hints->ai_protocol;
	}
	if(node == 0 && service == 0) return EAI_NONAME;
	if(family != AF_UNSPEC && family != AF_INET) return EAI_FAMILY;
	if(socktype != 0 && socktype != SOCK_STREAM && socktype != SOCK_DGRAM)
		return EAI_SOCKTYPE;

	r = service_port(service, flags, &port);
	if(r != 0) return r;

	if(node == 0)
	{
		addr = htonl((flags & AI_PASSIVE) ? INADDR_ANY : INADDR_LOOPBACK);
	}
	else
	{
		r = host_address(node, flags, &addr);
		if(r != 0) return r;
	}

	if((flags & AI_CANONNAME) && node != 0) namelen = strlen(node) + 1;

	b = calloc(1, sizeof *b + namelen);
	if(b == 0) return EAI_MEMORY;

	b->sin.sin_family      = AF_INET;
	b->sin.sin_port        = port;
	b->sin.sin_addr.s_addr = addr;

	/* Only TCP exists, so no socket type means a stream; a datagram socket
	*  asked for by name still gets its address -- the socket() call is
	*  where it will be refused. */
	b->ai.ai_family   = AF_INET;
	b->ai.ai_socktype = socktype != 0 ? socktype : SOCK_STREAM;
	b->ai.ai_protocol = protocol != 0 ? protocol
	                  : b->ai.ai_socktype == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP;
	b->ai.ai_addrlen  = sizeof b->sin;
	b->ai.ai_addr     = (struct sockaddr *)&b->sin;
	if(namelen != 0)
	{
		memcpy(b->name, node, namelen);
		b->ai.ai_canonname = b->name;
	}

	*result = &b->ai;
	return 0;
}

void freeaddrinfo(struct addrinfo *list)
{
	while(list != 0)
	{
		struct addrinfo *next = list->ai_next;

		free(list);       /* the ai_block starts with it */
		list = next;
	}
}

const char *gai_strerror(int code)
{
	switch(code)
	{
	case 0:            return "Success";
	case EAI_BADFLAGS: return "Bad value for ai_flags";
	case EAI_NONAME:   return "Name or service not known";
	case EAI_AGAIN:    return "Temporary failure in name resolution";
	case EAI_FAIL:     return "Non-recoverable failure in name resolution";
	case EAI_FAMILY:   return "Address family not supported";
	case EAI_SOCKTYPE: return "Socket type not supported";
	case EAI_SERVICE:  return "Service not supported for socket type";
	case EAI_MEMORY:   return "Memory allocation failure";
	case EAI_SYSTEM:   return "System error";
	case EAI_OVERFLOW: return "Argument buffer overflow";
	default:           return "Unknown error";
	}
}

/* Numbers only: there is no reverse lookup, so NI_NAMEREQD cannot be
*  satisfied and every host comes back as its address. */
int getnameinfo(const struct sockaddr *restrict sa, socklen_t len,
                char *restrict host, socklen_t hostlen,
                char *restrict serv, socklen_t servlen, int flags)
{
	const struct sockaddr_in *sin = (const struct sockaddr_in *)(const void *)sa;

	if(sa == 0 || len < sizeof *sin) return EAI_FAIL;
	if(sa->sa_family != AF_INET) return EAI_FAMILY;

	if(host != 0 && hostlen != 0)
	{
		if(flags & NI_NAMEREQD) return EAI_NONAME;
		if(inet_ntop(AF_INET, &sin->sin_addr, host, hostlen) == 0)
			return EAI_OVERFLOW;
	}
	if(serv != 0 && servlen != 0)
	{
		int n = snprintf(serv, servlen, "%u", ntohs(sin->sin_port));

		if(n < 0 || (socklen_t)n >= servlen) return EAI_OVERFLOW;
	}
	return 0;
}

/* The old interface: one static result, overwritten by the next call,
*  h_errno on failure. */
struct hostent *gethostbyname(const char *name)
{
	static struct hostent he;
	static struct in_addr addr;
	static char *addrs[2];
	static char *aliases[1];
	static char hname[256];
	uint32_t a;
	int r;

	if(name == 0)
	{
		h_errno = HOST_NOT_FOUND;
		return 0;
	}

	r = host_address(name, 0, &a);
	if(r != 0)
	{
		h_errno = r == EAI_AGAIN ? TRY_AGAIN
		        : r == EAI_NONAME ? HOST_NOT_FOUND : NO_RECOVERY;
		return 0;
	}

	addr.s_addr = a;
	addrs[0] = (char *)&addr;
	addrs[1] = 0;
	aliases[0] = 0;
	strncpy(hname, name, sizeof hname - 1);
	hname[sizeof hname - 1] = '\0';

	he.h_name      = hname;
	he.h_aliases   = aliases;
	he.h_addrtype  = AF_INET;
	he.h_length    = 4;
	he.h_addr_list = addrs;
	return &he;
}
