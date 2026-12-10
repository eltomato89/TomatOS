/* TomatOS - the system settings
*  Desc: What /ETC/SYSTEM.CFG says, as the rest of the kernel asks for it.
*
*  One file of "key = value" lines on the mounted volume, read once after
*  the volume is mounted (config_load()) and again on request
*  (TOS_KC_CONFIG_RELOAD). Every key has a default that is what the
*  machine did before the file existed, and a missing, unreadable or broken
*  file leaves every key at it: a bad line costs that line, never the boot.
*
*  /ETC belongs to the user. Updates replace /BIN and /SHARE and never touch
*  it, which is why the defaults live here and not in a shipped file.
*
*  Until stream D of v0.9 lands, config.c is a stub that answers with the
*  defaults and reads nothing. The interface is the one the callers keep.
*/
#ifndef __CONFIG_H
#define __CONFIG_H

#include "typedefs.h"
#include <tomatos/abi.h>

/* Most variables the default environment of a program can hold. */
#define CONFIG_ENV_MAX   8

/* How the network is configured at boot: "network = dhcp|static|off". */
#define CONFIG_NET_DHCP    1
#define CONFIG_NET_STATIC  2
#define CONFIG_NET_OFF     3

/* Reads /ETC/SYSTEM.CFG from the mounted volume. Safe to call with nothing
*  mounted: the defaults then stand. Called once from kernel() after the
*  volume is chosen. */
extern void config_load(void);

/* The command line started before the first prompt when there is a screen
*  for it ("autostart"), "" for none. Default "gui". */
extern const char *config_autostart(void);

/* CONFIG_NET_*, default CONFIG_NET_DHCP. With CONFIG_NET_STATIC the four
*  addresses (host byte order) say what to set; any may be 0. */
extern int config_net_mode(void);
extern void config_net_static(uint32_t *ip, uint32_t *mask, uint32_t *gateway,
                              uint32_t *dns);

/* The environment a program gets when its parent passes none, as
*  "NAME=value" strings: PATH, HOME, TZ, TERM, and LANG once there is a
*  language setting. Fills at most max entries and returns how many. */
extern int config_default_env(const char **out, int max);

/* kinfo(TOS_KI_SYSTEM): fills *out (zeroed by the caller), 0 or -TOS_E*.
*  And kctl() for TOS_KC_HOSTNAME and up: arg is len bytes of kernel
*  memory, already copied out of the caller; 0 or -TOS_E*. syskinfo.c
*  does the copying both ways. */
extern int config_kinfo_system(tos_ki_system *out);
extern int config_kctl(uint32_t op, const void *arg, uint32_t len);

#endif
