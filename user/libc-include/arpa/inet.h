/* TomatOS - <arpa/inet.h>
*  Desc: IPv4 addresses between text and binary.
*
*  inet_pton() and inet_ntop() are the ones to use; inet_addr(),
*  inet_aton() and inet_ntoa() are the older interfaces that ported code
*  still calls. All of them are pure library code in libtomatos (inet.c).
*  AF_INET6 is refused with EAFNOSUPPORT.
*/
#ifndef _ARPA_INET_H
#define _ARPA_INET_H

#include <sys/cdefs.h>
#include <netinet/in.h>

#ifdef __cplusplus
extern "C" {
#endif

in_addr_t   inet_addr(const char *text);
int         inet_aton(const char *text, struct in_addr *out);
char       *inet_ntoa(struct in_addr addr);
const char *inet_ntop(int family, const void *__restrict src,
                      char *__restrict dst, socklen_t size);
int         inet_pton(int family, const char *__restrict src, void *__restrict dst);

#ifdef __cplusplus
}
#endif

#endif
