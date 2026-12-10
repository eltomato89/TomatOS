/* TomatOS - how the network gets its addresses
*  Desc: The one place the interface's configuration is set from: at boot
*        as /ETC/SYSTEM.CFG says (DHCP, static or off), and later through
*        kctl() (TOS_KC_NET_SET, TOS_KC_DHCP). netcfg.c has the DHCP task.
*/
#ifndef __NETCFG_H
#define __NETCFG_H

#include "typedefs.h"

/* At boot, once the volume is mounted and the settings are read: start the
*  DHCP task, set the static addresses, or leave the interface alone. */
extern void netcfg_boot(void);

/* Sets the interface's address, mask and gateway, and the DNS server that
*  wins over a lease's (0: the lease's again), and calls the configuration
*  static. Host byte order. Takes the network lock itself. */
extern void netcfg_apply(uint32_t ip, uint32_t mask, uint32_t gateway,
                         uint32_t dns);

/* Where the configuration came from: TOS_KI_NET_DHCP, _STATIC or _OFF. */
extern int netcfg_mode(void);

/* kctl(TOS_KC_DHCP): starts an exchange now and hands it to the DHCP task.
*  0 once it is under way -- kinfo(DHCP) says ASKING from then on until it
*  ends -- or -TOS_ENXIO (no card), -TOS_EAGAIN (no task), -TOS_EIO. */
extern int netcfg_dhcp_now(void);

/* kctl(TOS_KC_NET_SET): config is TOS_KI_NET_*; ip, mask and gateway count
*  for STATIC only, dns (0: keep the one there is) for STATIC and DHCP.
*  -TOS_EINVAL for a zero address or a mask that is not contiguous. */
extern int netcfg_set(uint32_t config, uint32_t ip, uint32_t mask,
                      uint32_t gateway, uint32_t dns);

#endif
