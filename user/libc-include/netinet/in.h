/* TomatOS - <netinet/in.h>
*  Desc: Internet addresses, IPv4, and the byte order helpers.
*
*  struct sockaddr_in is byte for byte the kernel's tos_sockaddr_in
*  (abi/tomatos/abi.h): family, port and address in network byte order,
*  eight bytes of zero. libtomatos passes it to connect() as it is;
*  user/lib/tomatos/abi_check.c holds the two layouts together.
*
*  The IPv6 structures are here so that code which handles both families
*  compiles; a socket of family AF_INET6 is refused with EAFNOSUPPORT.
*/
#ifndef _NETINET_IN_H
#define _NETINET_IN_H

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <stdint.h>
#include <machine/endian.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef _IN_ADDR_T_DECLARED
typedef uint32_t in_addr_t;
#define _IN_ADDR_T_DECLARED
#endif

#ifndef _IN_PORT_T_DECLARED
typedef uint16_t in_port_t;
#define _IN_PORT_T_DECLARED
#endif

struct in_addr
{
	in_addr_t s_addr;
};

struct sockaddr_in
{
	sa_family_t    sin_family;
	in_port_t      sin_port;
	struct in_addr sin_addr;
	unsigned char  sin_zero[8];
};

struct in6_addr
{
	uint8_t s6_addr[16];
};

struct sockaddr_in6
{
	sa_family_t     sin6_family;
	in_port_t       sin6_port;
	uint32_t        sin6_flowinfo;
	struct in6_addr sin6_addr;
	uint32_t        sin6_scope_id;
};

#define IPPROTO_IP       0
#define IPPROTO_ICMP     1
#define IPPROTO_TCP      6
#define IPPROTO_UDP     17
#define IPPROTO_IPV6    41
#define IPPROTO_RAW    255

#define INADDR_ANY        ((in_addr_t)0x00000000)
#define INADDR_BROADCAST  ((in_addr_t)0xffffffff)
#define INADDR_NONE       ((in_addr_t)0xffffffff)
#define INADDR_LOOPBACK   ((in_addr_t)0x7f000001)

#define INET_ADDRSTRLEN   16
#define INET6_ADDRSTRLEN  46

/* newlib's <machine/endian.h> has the byte swaps; the names are the
*  sockets API's. Functions of the same names are in libtomatos for code
*  that takes their address. */
uint32_t htonl(uint32_t);
uint16_t htons(uint16_t);
uint32_t ntohl(uint32_t);
uint16_t ntohs(uint16_t);
#define htonl(x) __htonl(x)
#define htons(x) __htons(x)
#define ntohl(x) __ntohl(x)
#define ntohs(x) __ntohs(x)

#ifdef __cplusplus
}
#endif

#endif
