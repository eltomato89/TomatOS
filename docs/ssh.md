# SSH

TomatOS v0.10 speaks SSH 2.0 with a library of its own, `user/lib/ssh`
(`libssh.a`, header `tomatos/ssh.h`), on two vendored cryptography
libraries: BearSSL (`third_party/bearssl`, also under TLS) and Monocypher
4.0.2 (`third_party/monocypher`; its `TOMATOS.txt` says what is taken from
it and why). On top of the library sit the programs:

| Program | File in /BIN | What it does |
|---|---|---|
| `ssh` | `SSH.ELF` | the client: log in, or run a command |
| `sshkeygen` | `SSHKEYGEN.ELF` (8.3 alias `SSHKEY~1.ELF`) | make an Ed25519 key, print fingerprints |
| `sshtest` | `SSHTEST.ELF` | the cryptography against published vectors |

This file describes the client side. The server, `sshd`, is described in
its own section when it arrives.

## Using ssh

    ssh [-v] [-t|-T] [-p port] [-i key] [-l user] [-o option=value]
        [user@]host [command ...]

    ssh -p 2222 -l jens 10.0.2.2              a shell on the host (QEMU)
    ssh jens@build.example.org uname -a       one command, then back
    ssh -v -o Ciphers=aes128-gcm@openssh.com host true

`host` is a dotted quad or a name the resolver looks up (`getaddrinfo()`,
see [sockets.md](sockets.md)). The user is `-l`, `user@`, `$USER`, or
`root`. With a command, the command runs without a terminal, its output and
errors come back on stdout and stderr, and ssh exits with its exit status.
Without one, ssh asks for a pseudo-terminal of the console's size and a
shell, and puts the console into raw mode, so every key -- Ctrl+C included
-- goes to the other side. `-t` asks for a terminal with a command too,
`-T` never asks for one.

The console's own terminal type, `TERM=tomatos`, means nothing to another
machine's terminfo database, and the console draws text and nothing else,
so the remote side is told `dumb`. Set `TERM` to something else to send
that instead.

**Escapes** (with a terminal only), typed at the start of a line: `~.`
ends the connection, `~~` sends a single `~`, `~?` lists them.

**Exit status**: the remote command's, or 255 when ssh could not get that
far (refused, no route, host key, authentication) or the connection ended
without one, as OpenSSH's ssh does. The shell does not show statuses; `-v`
prints `ssh: exit status N` last.

**Options** (`-o`, OpenSSH's names):

| Option | Meaning |
|---|---|
| `StrictHostKeyChecking=ask` | the default: ask about an unknown host key |
| `StrictHostKeyChecking=yes` | refuse an unknown host key |
| `StrictHostKeyChecking=accept-new` (or `no`) | add an unknown key without asking |
| `UserKnownHostsFile=path` | instead of `/ETC/SSH/KNOWNHST` |
| `BatchMode=yes` | never ask: no host key question, no password |
| `Ciphers=`, `HostKeyAlgorithms=`, `KexAlgorithms=` | preference lists, from the names below |
| `RekeyLimit=bytes [seconds]` | rekey sooner than 1 GiB / one hour; `K`, `M`, `G` suffixes |
| `Port=`, `User=`, `IdentityFile=` | the same as `-p`, `-l`, `-i` |

A host key that is **different** from the one known_hosts has for the host
is refused whatever the options say, with OpenSSH's warning and the line
that holds the old key. If the change is expected, remove that line.

**Logging in.** ssh tries, in order: the key in `/ETC/SSH/ID_ED25519` (or
`-i`), then -- if the server offers them -- keyboard-interactive and
password, asking at the console without echo, three times at most. A
missing default key is not an error; a missing `-i` key is reported.

## Keys: sshkeygen

    sshkeygen [-q] [-t ed25519] [-f file] [-C comment] [-N ""]
    sshkeygen -l -f file          256 SHA256:... comment (ED25519)
    sshkeygen -y -f file          the public key line of a private key

Without `-l` or `-y`: a new Ed25519 key pair, the private key in `file`
(default `/ETC/SSH/ID_ED25519`) in OpenSSH's format, the public key as one
line in `file.PUB` (or `file.pub` when the name was typed in lower case:
the volume does not care, a person reading `ls` might). Both files are
interchangeable with OpenSSH's: its ssh-keygen reads the private key
TomatOS writes, and the other way round. The default comment is
`root@` and the host name. An existing file is not overwritten without a
"y".

The name is `sshkeygen` because a program is named by its directory under
`user/`, and its file in /BIN is that name in upper case. Nine letters do
not fit 8.3, so the file is `/BIN/SSHKEYGEN.ELF` under a VFAT long name;
the shell runs it as `sshkeygen` or by its alias `sshkey~1`.

**No passphrases.** OpenSSH encrypts a key with a passphrase with
bcrypt_pbkdf, which is built on Blowfish, and neither cryptography library
here has Blowfish. Such a key is refused with "the key has a passphrase,
which this SSH cannot read". To use a key from another machine, take the
passphrase off there first: `ssh-keygen -p -N "" -f key` (on a copy). Only
`-N ""` is accepted.

## Files in /ETC/SSH

| File | What |
|---|---|
| `ID_ED25519` | the client's private key (OpenSSH format, unencrypted) |
| `ID_ED25519.PUB` | its public key, one line, for a server's authorized_keys |
| `KNOWNHST` | known hosts, OpenSSH's known_hosts format |

`KNOWNHST` lines are `host keytype base64`, where host is the name as typed
-- `10.0.2.2`, `build.example.org` -- or `[name]:port` for a port other
than 22, exactly as OpenSSH writes them, so a line can be copied from
another machine's `~/.ssh/known_hosts`. Several names may share a line,
comma-separated. Hashed names (`|1|...`, Debian's default) and markers
(`@cert-authority`, `@revoked`) are skipped. A host may have one line per
key type; ssh asks the server for the type the file already knows first.

## Algorithms

| | Offered, in order of preference |
|---|---|
| Key exchange | `curve25519-sha256`, `curve25519-sha256@libssh.org` (X25519: BearSSL `br_ec_c25519_m31`) |
| Host keys (client checks) | `ssh-ed25519` (Monocypher), `ecdsa-sha2-nistp256` (BearSSL i31, constant-time P-256), `rsa-sha2-512`, `rsa-sha2-256` (BearSSL i31, 1024 to 4096 bits) |
| Ciphers | `chacha20-poly1305@openssh.com` (Monocypher's ChaCha20 and Poly1305), `aes128-gcm@openssh.com`, `aes256-gcm@openssh.com` (BearSSL's constant-time AES and GHASH) |
| MACs | none needed: every cipher is an AEAD. `hmac-sha2-256` is listed for peers that insist on a non-empty list and can never be chosen. |
| Compression | `none` |
| Client keys | `ssh-ed25519` |
| Extensions | `ext-info-c` (RFC 8308), `kex-strict-c-v00@openssh.com` (strict key exchange, the Terrapin countermeasure) |

Against OpenSSH 9.6 and 10.2 the negotiation ends at `curve25519-sha256,
ssh-ed25519, chacha20-poly1305@openssh.com` with strict key exchange; both
were tested with every cipher and every host key type above. OpenSSH 10's
default post-quantum exchange (`mlkem768x25519-sha256`) is not offered: it
needs ML-KEM, which neither library has, and the server falls back to
curve25519 without complaint.

Left out on purpose: `ssh-rsa` signatures (RSA with SHA-1; OpenSSH turned
them off in 8.8), CBC and CTR ciphers with separate MACs, Diffie-Hellman
groups, DSA, compression, and every algorithm older than these.

Rekeying happens after 1 GiB in either direction or one hour, whichever
comes first, started by either side.

## The library

`tomatos/ssh.h` is the reference; this is the shape. A connection is an
opaque `ssh_conn` over a connected, non-blocking socket. Nothing waits:
every call does what the bytes already there allow and returns `SSH_AGAIN`
otherwise, and `ssh_wants()` says what to `poll()` the socket for -- the
style of `tomatos/tls.h`. One library serves both roles:

    ssh_config cfg = { .role = SSH_ROLE_CLIENT, .check_host_key = check };
    c = ssh_open(sock, &cfg, &err);
    while((rc = ssh_handshake(c)) == SSH_AGAIN) poll(... ssh_wants(c) ...);
    while((rc = ssh_auth_publickey(c, user, &key)) == SSH_AGAIN) poll(...);
    ch = ssh_channel_open(c, "session", 0, 0);
    while((rc = ssh_channel_ready(c, ch)) == SSH_AGAIN) poll(...);
    t = ssh_channel_exec(c, ch, "uname -a");       /* a ticket */
    ... ssh_channel_result(c, ch, t), ssh_read(c, ch, buf, n, 0) ...
    status = ssh_channel_exit(c, ch, sig, sizeof sig);
    ssh_close(c);

Keys (`ssh_key_*`, `ssh_pubkey_*`), fingerprints and known_hosts
(`ssh_known_host*`) are plain functions. A server is given its Ed25519 host
key in `ssh_config.host_key` and receives what the client asks for --
authentication, channels, channel requests -- as `ssh_request`s it answers
with `ssh_auth_reply()` and `ssh_request_reply()`;
`ssh_request_publickey()` checks a client's signature against the
session.

Memory: one `malloc()` of about 140 KiB per connection, most of it the
receive buffer (one packet of the 35000 bytes RFC 4253 allows) and a
64 KiB send buffer, plus 64 KiB per open channel (two receive rings of
32 KiB, which are also the window the peer is given). Nothing grows with
what the peer sends: a longer packet is refused, a channel that would
overflow its window is a protocol error, and input is not read while the
output buffer cannot take the replies it would cause.

## Security, and its limits

What the protocol is given:

- The host key is checked twice: its signature over the exchange hash
  (so whoever answers holds the private key), and against `KNOWNHST` (so it
  is the key it was last time). A changed key ends the connection.
- Strict key exchange against OpenSSH 9.6 and later: nothing outside the
  key exchange is accepted before it is done, and sequence numbers restart
  at every NEWKEYS, which is what closes the Terrapin prefix truncation
  attack. Older servers get the old behaviour and are not told otherwise.
- Every comparison of a secret (tags, check values) takes the same time
  whatever the bytes; every primitive used is a constant-time
  implementation. Keys, the X25519 secret, the shared secret and the
  password are wiped from memory when they are no longer needed.
- Every buffer has a fixed size, and every length the peer sends is
  checked against it before it is used.

What it is not given:

- **Every program runs as root** and can read every file, so
  `/ETC/SSH/ID_ED25519` is readable by everything that runs on the
  machine. There are no file permissions on FAT to tighten either.
- **Randomness.** The X25519 secret and the key files come from
  `getentropy()`, the kernel's ChaCha20 generator (`src/kernel/random.c`).
  With RDRAND (the ThinkPad, any Intel since Ivy Bridge) it is as good as
  the processor's generator; without -- QEMU's default processor -- it
  rests on interrupt timing, which is weaker, and is not a certified
  source. A key made with `sshkeygen` under emulation is best not used for
  anything that matters.
- Keys with passphrases cannot be read (see above), so a key on disk is a
  key in clear.
- RSA host keys above 4096 bits cannot be checked (BearSSL's limit), and
  the old SHA-1 `ssh-rsa` signature is refused, so a server that offers
  nothing else cannot be reached.
- No agent, no forwarding of any kind (ports, X11, agent), no
  certificates, no GSSAPI, no `~/.ssh/config` file.

## Tests

`sshtest` checks every piece against vectors before anything is trusted to
talk to a server:

| Check | Source of the expected values |
|---|---|
| Ed25519 | RFC 8032 section 7.1, test 1 |
| X25519 | RFC 7748 section 6.1 |
| chacha20-poly1305@openssh.com | a packet computed by an independent Python implementation of PROTOCOL.chacha20poly1305, itself checked against RFC 8439's ChaCha20 block and Poly1305 vectors |
| AES-GCM | NIST GCM test cases 2 and 4 (McGrew and Viega); an aes256-gcm@openssh.com packet from an independent Python AES-GCM |
| Exchange hash | SHA-256 over fixed inputs, computed with Python's hashlib, with shared secrets that need a leading zero byte added and removed as mpints |
| base64 | RFC 4648 section 10 |
| Key files | RFC 8032's key in OpenSSH's private key format, read back by OpenSSH's ssh-keygen; its fingerprint as `ssh-keygen -l` prints it |

The smoke test (`tools/smoke_steps/sshc.py`) runs sshtest, then logs into
an OpenSSH sshd the harness starts on the host: the host key question
answered with yes, the key remembered on the second login, an exit status
carried back, a known_hosts file with a different key refused, a key the
server does not know refused, sshkeygen's fingerprint compared with
ssh-keygen's, and -- after the run -- the files the guest wrote read back
on the host. The host sshd's log is kept beside the boot log as
`sshd.log`.
