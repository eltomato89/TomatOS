/* TomatOS - sshkeygen: make an SSH key, or show one's fingerprint
*  Desc: OpenSSH's ssh-keygen for the three things TomatOS needs of it.
*
*      sshkeygen [-q] [-t ed25519] [-f file] [-C comment] [-N ""]
*          A new Ed25519 key pair: the private key in OpenSSH's format in
*          file (default /ETC/SSH/ID_ED25519), the public key as one line
*          in file.PUB -- or file.pub when the name was given in lower
*          case; the volume is FAT and does not care, a person reading
*          "ls" might. Both files are what OpenSSH's ssh-keygen writes and
*          reads.
*      sshkeygen -l -f file
*          The fingerprint, as OpenSSH prints it:
*          "256 SHA256:... comment (ED25519)". file may be a .pub file, an
*          authorized_keys or known_hosts line, or a private key.
*      sshkeygen -y -f file
*          The public key line of a private key.
*
*  The name is "sshkeygen", not "ssh-keygen": programs are named by their
*  directory under user/, and their /BIN file by the name in upper case.
*  Nine letters is more than 8.3 has room for, so the file is
*  /BIN/SSHKEYGEN.ELF under a VFAT long name (and SSHKEY~1.ELF as its short
*  one); the shell runs it by either (docs/ssh.md).
*
*  No passphrases: a key with one is encrypted with a Blowfish-based KDF
*  that nothing on TomatOS implements (key.c says more). -N "" is accepted
*  for scripts written for OpenSSH; any other -N is refused.
*/
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <tomatos/ssh.h>

#define KEY_DEFAULT "/ETC/SSH/ID_ED25519"

static void usage(void)
{
	fprintf(stderr,
	        "usage: sshkeygen [-q] [-t ed25519] [-f file] [-C comment] [-N \"\"]\n"
	        "       sshkeygen -l -f file\n"
	        "       sshkeygen -y -f file\n");
	exit(1);
}

/* The .pub file beside a key file, in the key file's case. */
static void pub_path(const char *path, char *out, size_t cap)
{
	const char *p, *slash = strrchr(path, '/');
	int lower = 0;

	for(p = slash ? slash + 1 : path; *p; p++)
		if(*p >= 'a' && *p <= 'z') lower = 1;
	snprintf(out, cap, "%s%s", path, lower ? ".pub" : ".PUB");
}

static int fingerprint(const char *path)
{
	ssh_pubkey pub;
	ssh_privkey priv;
	char comment[SSH_COMMENT_MAX], fp[SSH_FINGERPRINT_LEN];
	int rc;

	comment[0] = 0;
	rc = ssh_pubkey_load(path, &pub, comment, sizeof(comment));
	if(rc != 0)
	{
		rc = ssh_key_load(path, &priv);
		if(rc != 0)
		{
			fprintf(stderr, "sshkeygen: %s: %s\n", path, ssh_strerror(rc));
			return 1;
		}
		pub = priv.pub;
		strcpy(comment, priv.comment);
		ssh_key_wipe(&priv);
	}
	ssh_pubkey_fingerprint(&pub, fp, sizeof(fp));
	printf("%d %s %s (%s)\n", ssh_pubkey_bits(&pub), fp,
	       comment[0] ? comment : "no comment", ssh_pubkey_short_name(&pub));
	return 0;
}

static int show_public(const char *path)
{
	ssh_privkey k;
	char line[1600];
	int rc = ssh_key_load(path, &k);

	if(rc != 0)
	{
		fprintf(stderr, "sshkeygen: %s: %s\n", path, ssh_strerror(rc));
		return 1;
	}
	rc = ssh_pubkey_format(&k.pub, k.comment, line, sizeof(line));
	ssh_key_wipe(&k);
	if(rc < 0) return 1;
	fputs(line, stdout);
	return 0;
}

static int generate(const char *path, const char *comment, int quiet)
{
	static ssh_privkey k;
	char pub[300], fp[SSH_FINGERPRINT_LEN], dflt[SSH_COMMENT_MAX], answer[8];
	struct stat st;
	struct utsname u;
	int rc;

	if(comment == 0)
	{
		snprintf(dflt, sizeof(dflt), "root@%s",
		         uname(&u) == 0 && u.nodename[0] ? u.nodename : "tomatos");
		comment = dflt;
	}
	pub_path(path, pub, sizeof(pub));

	if(stat(path, &st) == 0)
	{
		printf("%s already exists.\nOverwrite (y/n)? ", path);
		fflush(stdout);
		if(fgets(answer, sizeof(answer), stdin) == 0 ||
		   (answer[0] != 'y' && answer[0] != 'Y'))
			return 1;
	}

	if(!quiet) printf("Generating public/private ed25519 key pair.\n");
	rc = ssh_key_generate(&k, comment);
	if(rc != 0)
	{
		fprintf(stderr, "sshkeygen: %s\n", ssh_strerror(rc));
		return 1;
	}
	rc = ssh_key_save(path, &k);
	if(rc != 0)
	{
		fprintf(stderr, "sshkeygen: saving %s: %s\n", path, ssh_strerror(rc));
		ssh_key_wipe(&k);
		return 1;
	}
	rc = ssh_pubkey_save(pub, &k.pub, k.comment);
	if(rc != 0)
	{
		fprintf(stderr, "sshkeygen: saving %s: %s\n", pub, ssh_strerror(rc));
		ssh_key_wipe(&k);
		return 1;
	}
	if(!quiet)
	{
		ssh_pubkey_fingerprint(&k.pub, fp, sizeof(fp));
		printf("Your identification has been saved in %s\n"
		       "Your public key has been saved in %s\n"
		       "The key fingerprint is:\n%s %s\n", path, pub, fp, k.comment);
	}
	ssh_key_wipe(&k);
	return 0;
}

int main(int argc, char **argv)
{
	const char *file = 0, *comment = 0;
	int i, list = 0, show = 0, quiet = 0;

	for(i = 1; i < argc; i++)
	{
		const char *a = argv[i];

		if(a[0] != '-' || a[1] == 0 || a[2] != 0) usage();
		switch(a[1])
		{
		case 'l': list = 1; break;
		case 'y': show = 1; break;
		case 'q': quiet = 1; break;
		case 'f': case 'C': case 'N': case 't':
			if(i + 1 >= argc) usage();
			i++;
			if(a[1] == 'f') file = argv[i];
			if(a[1] == 'C') comment = argv[i];
			if(a[1] == 'N' && argv[i][0] != 0)
			{
				fprintf(stderr, "sshkeygen: passphrases are not supported\n");
				return 1;
			}
			if(a[1] == 't' && strcmp(argv[i], "ed25519") != 0)
			{
				fprintf(stderr, "sshkeygen: only ed25519 keys can be made\n");
				return 1;
			}
			break;
		default:
			usage();
		}
	}
	if(list || show)
	{
		if(file == 0) usage();
		return list ? fingerprint(file) : show_public(file);
	}
	return generate(file ? file : KEY_DEFAULT, comment, quiet);
}
