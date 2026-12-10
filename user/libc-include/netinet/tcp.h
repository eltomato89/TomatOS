/* TomatOS - <netinet/tcp.h>
*  Desc: TCP's socket options: TCP_NODELAY, the one the kernel has.
*/
#ifndef _NETINET_TCP_H
#define _NETINET_TCP_H

/* Send small segments at once instead of waiting to fill one (Nagle's
*  algorithm off) -- what an interactive protocol like SSH wants. */
#define TCP_NODELAY 1

#endif
