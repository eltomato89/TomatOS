/* TomatOS - uname: what this system is
*  Desc: The name, the host, the version and the build.
*
*      uname          the system's name
*      uname -a       all of it
*      uname -n|-r|-v|-m|-s
*                     the host name, the release, the build, the machine,
*                     the system's name
*
*  The host name is a setting (/ETC/SYSTEM.CFG) and comes from
*  kinfo(TOS_KI_SYSTEM). A kernel that does not have that record yet --
*  it answers ENOSYS -- is called "tomatos", and the version and build then
*  come from sysinfo(), which every kernel since v0.8 answers.
*/
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>

int main(int argc, char **argv)
{
	tos_ki_system s;
	tos_sysinfo si;
	const char *host;
	const char *release;
	const char *build;
	const char *want;
	int i;

	memset(&s, 0, sizeof(s));
	memset(&si, 0, sizeof(si));
	host = "tomatos";
	release = "?";
	build = "?";

	if (tos_sysinfo_get(&si, sizeof(si)) >= 0)
	{
		release = si.kernel_version;
		build = si.kernel_build;
	}
	if (tos_kinfo(TOS_KI_SYSTEM, 0, &s, sizeof(s)) >= 0)
	{
		s.hostname[sizeof(s.hostname) - 1] = '\0';
		s.version[sizeof(s.version) - 1] = '\0';
		s.build[sizeof(s.build) - 1] = '\0';
		if (s.hostname[0] != '\0') host = s.hostname;
		if (s.version[0] != '\0') release = s.version;
		if (s.build[0] != '\0') build = s.build;
	}

	want = (argc > 1) ? argv[1] : "-s";
	if (argc > 2 || want[0] != '-' || strlen(want) != 2
	    || strchr("asnrvm", want[1]) == 0)
	{
		iprintf("Syntax: uname [-a|-s|-n|-r|-v|-m]\n");
		iprintf("          -a all, -s system, -n host name, -r release,\n");
		iprintf("          -v build, -m machine\n");
		return 2;
	}

	for (i = 0; "snrvm"[i] != '\0'; i++)
	{
		char c = "snrvm"[i];

		if (want[1] != 'a' && want[1] != c) continue;
		if (want[1] == 'a' && i > 0) iprintf(" ");
		switch (c)
		{
		case 's': iprintf("TomatOS"); break;
		case 'n': iprintf("%s", host); break;
		case 'r': iprintf("%s", release); break;
		case 'v': iprintf("%s", build); break;
		case 'm': iprintf("i686"); break;
		}
	}
	iprintf("\n");
	return 0;
}
