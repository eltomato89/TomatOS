/* TomatOS - <netdb.h>
*  Desc: Names to addresses: getaddrinfo() and the older gethostbyname().
*
*  The kernel resolves one host name to one IPv4 address with its own DNS
*  client (resolve4 in abi/tomatos/abi.h); everything else is library code
*  in libtomatos (netdb.c): numeric addresses and ports, the handful of
*  service names a program is likely to ask for, and building the result.
*  There is no /etc/hosts and no /etc/services, and IPv6 is not answered.
*
*  The EAI_* codes are Linux's (negative), the AI_* and NI_* flags too.
*/
#ifndef _NETDB_H
#define _NETDB_H

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>

#ifdef __cplusplus
extern "C" {
#endif

struct hostent
{
	char  *h_name;
	char **h_aliases;
	int    h_addrtype;
	int    h_length;
	char **h_addr_list;
};
#define h_addr h_addr_list[0]

struct addrinfo
{
	int              ai_flags;
	int              ai_family;
	int              ai_socktype;
	int              ai_protocol;
	socklen_t        ai_addrlen;
	struct sockaddr *ai_addr;
	char            *ai_canonname;
	struct addrinfo *ai_next;
};

#define AI_PASSIVE      0x0001
#define AI_CANONNAME    0x0002
#define AI_NUMERICHOST  0x0004
#define AI_V4MAPPED     0x0008
#define AI_ALL          0x0010
#define AI_ADDRCONFIG   0x0020
#define AI_NUMERICSERV  0x0400

#define EAI_BADFLAGS    (-1)
#define EAI_NONAME      (-2)
#define EAI_AGAIN       (-3)
#define EAI_FAIL        (-4)
#define EAI_FAMILY      (-6)
#define EAI_SOCKTYPE    (-7)
#define EAI_SERVICE     (-8)
#define EAI_MEMORY      (-10)
#define EAI_SYSTEM      (-11)
#define EAI_OVERFLOW    (-12)

#define NI_MAXHOST      1025
#define NI_MAXSERV      32
#define NI_NUMERICHOST  0x0001
#define NI_NUMERICSERV  0x0002
#define NI_NOFQDN       0x0004
#define NI_NAMEREQD     0x0008
#define NI_DGRAM        0x0010

/* gethostbyname()'s error, in h_errno. */
#define HOST_NOT_FOUND  1
#define TRY_AGAIN       2
#define NO_RECOVERY     3
#define NO_DATA         4
#define NO_ADDRESS      NO_DATA

extern int h_errno;

int             getaddrinfo(const char *__restrict node,
                            const char *__restrict service,
                            const struct addrinfo *__restrict hints,
                            struct addrinfo **__restrict result);
void            freeaddrinfo(struct addrinfo *list);
const char     *gai_strerror(int code);
int             getnameinfo(const struct sockaddr *__restrict addr, socklen_t len,
                            char *__restrict host, socklen_t hostlen,
                            char *__restrict serv, socklen_t servlen, int flags);
struct hostent *gethostbyname(const char *name);

#ifdef __cplusplus
}
#endif

#endif
