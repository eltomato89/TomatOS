/* TomatOS - netstat: the TCP connections and what moved
*  Desc: One row per connection from kinfo(TOS_KI_TCP), then the counters
*        from kinfo(TOS_KI_NETSTAT).
*
*  The question netstat answers is why a transfer has stopped, so it shows
*  every connection the stack holds -- sixteen at most, listeners included
*  -- and the state each one is in, and nothing is filtered away. (The
*  spare slots a listener reserves for its backlog are not connections, and
*  the kernel does not list them.) The states are RFC 793's, which
*  is how abi.h numbers them.
*/
#include <stdio.h>
#include <tomatos/sys.h>

static const char *const tcp_states[] = {
	"?", "CLOSED", "LISTEN", "SYN_SENT", "SYN_RECEIVED", "ESTABLISHED",
	"FIN_WAIT_1", "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK",
	"TIME_WAIT"
};

static void endpoint(uint32_t ip, unsigned port, char *out)
{
	siprintf(out, "%lu.%lu.%lu.%lu:%u", (unsigned long)(ip >> 24),
	        (unsigned long)((ip >> 16) & 0xFF), (unsigned long)((ip >> 8) & 0xFF),
	        (unsigned long)(ip & 0xFF), port);
}

int main(int argc, char **argv)
{
	tos_ki_netstat s;
	tos_ki_tcp t;
	char local[24];
	char remote[24];
	uint32_t i;
	int rc;

	(void)argv;
	if (argc > 1)
	{
		iprintf("Syntax: netstat\n");
		iprintf("          show the TCP connections and the protocol counters\n");
		return 2;
	}

	iprintf("Active TCP connections:\n");
	for (i = 0; ; i++)
	{
		rc = tos_kinfo(TOS_KI_TCP, i, &t, sizeof(t));
		if (rc < 0) break;
		if (i == 0)
			iprintf("  %-22s %-22s %-12s %s\n", "Local", "Remote", "State",
			       "Unread");
		endpoint(t.local_ip, t.local_port, local);
		endpoint(t.remote_ip, t.remote_port, remote);
		iprintf("  %-22s %-22s %-12s %lu\n", local, remote,
		       t.state < sizeof(tcp_states) / sizeof(tcp_states[0])
		           ? tcp_states[t.state] : "?",
		       (unsigned long)t.rx_queued);
	}
	if (rc != -TOS_ENOENT)
	{
		iprintf("netstat: the kernel does not say (%d).\n", rc);
		return 1;
	}
	if (i == 0) iprintf("  none\n");

	if (tos_kinfo(TOS_KI_NETSTAT, 0, &s, sizeof(s)) >= 0)
	{
		iprintf("Counters:        in        out\n");
		iprintf("  frames  %10lu %10lu  (%lu dropped)\n",
		       (unsigned long)s.ip_in, (unsigned long)s.ip_out,
		       (unsigned long)s.ip_dropped);
		iprintf("  udp     %10lu %10lu\n", (unsigned long)s.udp_in,
		       (unsigned long)s.udp_out);
		iprintf("  tcp     %10lu %10lu\n", (unsigned long)s.tcp_in,
		       (unsigned long)s.tcp_out);
	}
	return 0;
}
