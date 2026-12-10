/* TomatOS - how the network gets its addresses
*  Desc: The one place the interface's configuration is set from: at boot
*        as /ETC/SYSTEM.CFG says (DHCP, static or off), and later through
*        kctl() (TOS_KC_NET_SET, TOS_KC_DHCP).
*/
#ifndef __NETCFG_H
#define __NETCFG_H

#include "typedefs.h"

/* At boot, once the volume is mounted and the settings are read: start the
*  DHCP task, set the static addresses, or leave the interface alone. */
extern void netcfg_boot(void);

/* Sets the interface's address, mask and gateway, and the DNS server that
*  wins over a lease's (0: the lease's again). Host byte order. Takes the
*  network lock itself. */
extern void netcfg_apply(uint32_t ip, uint32_t mask, uint32_t gateway,
                         uint32_t dns);

#endif
