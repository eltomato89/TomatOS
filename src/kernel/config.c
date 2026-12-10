/* TomatOS - the system settings
*  Desc: /ETC/SYSTEM.CFG, as config.h describes it.
*
*  THE STUB. Phase 0 of v0.9 put the interface in place so that the callers
*  -- the autostart, the network at boot, the default environment -- ask
*  this file rather than carrying the values themselves. It reads nothing
*  yet and answers with what the machine did before there was a file:
*  start "gui", ask DHCP, and the environment exec.c used to carry. Stream
*  D replaces the body; nothing outside changes when it does.
*/
#include <system.h>
#include <config.h>
#include <tomatos/abi.h>

/* TZ is the rule timer.c applies to the RTC, written the POSIX way so the
*  C library's localtime() agrees with the clock in the menu bar. */
static const char *const config_env[] =
{
	"PATH=/BIN",
	"HOME=/",
	"TZ=CET-1CEST,M3.5.0,M10.5.0/3",
	"TERM=tomatos"
};
#define CONFIG_ENVC ((int)(sizeof(config_env) / sizeof(config_env[0])))

typedef char config_env_fits[(CONFIG_ENVC <= CONFIG_ENV_MAX) ? 1 : -1];

void config_load(void)
{
}

const char *config_autostart(void)
{
	return "gui";
}

int config_net_mode(void)
{
	return CONFIG_NET_DHCP;
}

void config_net_static(uint32_t *ip, uint32_t *mask, uint32_t *gateway,
                       uint32_t *dns)
{
	*ip = 0;
	*mask = 0;
	*gateway = 0;
	*dns = 0;
}

int config_default_env(const char **out, int max)
{
	int i;

	for (i = 0; i < CONFIG_ENVC && i < max; i++)
		out[i] = config_env[i];

	return i;
}

/* Nothing to report yet beyond what is compiled in; stream D fills in the
*  rest from the file. */
int config_kinfo_system(tos_ki_system *out)
{
	(void)out;
	return -TOS_ENOSYS;
}

int config_kctl(uint32_t op, const void *arg, uint32_t len)
{
	(void)op;
	(void)arg;
	(void)len;
	return -TOS_ENOSYS;
}
