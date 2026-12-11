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
| `sshd` | `SSHD.ELF` | the server: logins, commands, SFTP and scp |
| `sftp` | `SFTP.ELF` | the SFTP client: copy files to and from another machine |

The client comes first, then the server (`sshd`) and SFTP from
"The server" on.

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

A key of a **type** the file has no line for, for a host it knows with
another type (an RSA key from a host known by its Ed25519 key), is not
taken for a new host: ssh shows OpenSSH's "keys of different type are
already known for this host" with the line that has the other one, and
asks -- under `accept-new`, `no` and `BatchMode` too, where it refuses
instead, since asking is the only way such a key gets in. A real server
with several keys is asked for the known type first and never gets
here.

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
| `HOSTKEY`, `HOSTKEY.PUB` | the server's host key and its public half, made by sshd when missing |
| `AUTHKEYS` | the public keys that may log into this machine, OpenSSH's authorized_keys format |
| `SSHD.CFG` | the server's settings: user, port, password hash |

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
- Text from the other side is never handed to a terminal as it came: a
  DISCONNECT reason, a keyboard-interactive prompt, a banner, the list of
  methods, an SFTP file name or error, and on the server the user name a
  client sends, all have their control characters replaced by `?`
  (`ssh_printable()`), so a server cannot drive the client's terminal
  with escape sequences. A version line with control characters in it is
  refused, since it is part of the exchange hash and cannot be changed.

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

## The server

    sshd                 start the server in the background and return
    sshd -d              the same in the foreground, with debug lines
    sshd -P              set the login password (asked twice, not shown)

With `sshd = on` in `/ETC/SYSTEM.CFG` the kernel starts it at boot
([configuration.md](configuration.md)). Either way it logs short lines to
the console -- and with it the serial port:

    sshd: started at boot (pid 5)
    sshd: host key ED25519 SHA256:wQ048UJ6Zp8rlhQomdKjBpL2Zxi7IDDZYdAakZGUy9U
    sshd: listening on 10.0.2.15 port 22, user tomatos
    sshd: connection from 10.0.2.2:39518
    sshd: 10.0.2.2:39518: tomatos logged in with key ED25519 SHA256:wby+...
    sshd: 10.0.2.2:39518: closed

`kill PID` with the pid it printed ends it. Passwords and keys are never
logged, only a key's fingerprint.

### Setting it up

1. A way to log in. Either put your public key -- the line of your
   `~/.ssh/id_ed25519.pub` -- into `/ETC/SSH/AUTHKEYS` (one key a line,
   `#` for comments, OpenSSH's authorized_keys format), or type `sshd -P`
   at the console and choose a password. A line with options in front of
   its key (`from=`, `command=`, `restrict`, ...) is not used at all:
   sshd obeys no options, and a key whose line restricts it must not get
   everything because of that. The log says so when such a key is
   offered.
2. `sshd = on` in `/ETC/SYSTEM.CFG` and a reboot, or just `sshd`.
3. From the other machine: `ssh tomatos@ADDRESS`. The first login asks
   about the host key; compare it with the `host key` line on the console.

Under QEMU the guest's port 22 is not reachable from the host until it
is forwarded:

    make run HOSTFWD=2222
    ssh -p 2222 tomatos@127.0.0.1
    sftp -P 2222 tomatos@127.0.0.1
    scp -P 2222 file.txt tomatos@127.0.0.1:/

### The host key

`/ETC/SSH/HOSTKEY` (Ed25519, OpenSSH's private key format) is made the
first time sshd starts without one, with `HOSTKEY.PUB` beside it, and is
then kept. A machine booted from USB runs from the boot RAM disk, where
every write is gone at the next boot -- the key too, so clients see a new
host key after every boot and refuse it until the old line is removed
from their known_hosts. sshd says so:

    sshd: new host key in /ETC/SSH/HOSTKEY -- on the boot RAM disk, so a new one every boot

To keep a key, install TomatOS on a disk, or copy a `HOSTKEY` made
elsewhere (`ssh-keygen -t ed25519 -N "" -f HOSTKEY`) onto the image.

### Processes

The listener (`sshd -D`, which is what the kernel and a plain `sshd`
start) accepts on port 22 and starts `/BIN/SSHD.ELF -i` for every
connection, with the socket as its descriptor 0, in a process group of
its own. That process speaks SSH for the one connection and starts what
the client asks for. There is no fork, so the per-connection process is
a new program, not a copy: it reads the host key and `SSHD.CFG` itself.
At most four connections are served at a time, and at most two of them
before their client has logged in, so that logged-in sessions always keep
two places however many strangers connect. A connection that has not
logged in gets 20 seconds for the key exchange and a minute in all. When
the two places for logins are taken by one address and a connection from
another arrives, the oldest of that address's is ended to make room
(under QEMU every client is `10.0.2.2`, so this never happens there). A
connection that finds no place waits up to two seconds for one -- a
client logging in again right after logging out meets its old session
still closing -- and is then told "Too many sessions" and closed; the
listener goes on accepting meanwhile. Each session tells the listener
over a pipe on its descriptor 1 when its client has logged in, and the
pipe's end tells it the session is over (there is no SIGCHLD).

What a session channel may ask for:

| Request | What happens |
|---|---|
| `pty-req` | a pseudo-terminal of the size and with the control characters (Ctrl+C, erase, ...) the client sends |
| `shell` | `/BIN/SH.ELF` with the terminal as its controlling one (`TOS_SPAWN_SETSID`), or on pipes without a pty |
| `exec` | `sh -c COMMAND`, on the pty if there is one, else on three pipes: stdout as data, stderr as extended data |
| `subsystem sftp` | the SFTP server, inside the session process |
| `window-change` | `TIOCSWINSZ` on the pty |
| `env` | `LANG` and `TERM`; everything else is refused |
| `signal` | the signal to the program's group |

Anything else (X11, agent and port forwarding) is refused. The program
gets `PATH=/BIN`, `HOME=/`, `USER`, `LOGNAME`, `SHELL`, `TERM` (`dumb`
without a pty), `LANG`, `TZ` and `SSH_CONNECTION`. When it ends the
client gets `exit-status` (or `exit-signal`), then EOF, then CLOSE, in
that order, which is what OpenSSH's `ssh` waits for. A client that closes
the channel first hangs the terminal up: the shell gets SIGHUP.

### Logging in

Only the user named in `SSHD.CFG` (`tomatos` by default) may log in.
Everything runs as root on TomatOS, so the name is a lock, not an
identity.

- **publickey**: an Ed25519 key in `AUTHKEYS` (read again at every
  attempt, so a key added counts at once, and read for a wrong user name
  too, so the answer takes as long), with its signature over the session
  checked. Lines with options are skipped.
- **password**: only when `SSHD.CFG` has a hash. Three wrong passwords
  end the connection with "Too many authentication failures", as do ten
  failed attempts of any kind. The hash is computed before the user name
  is compared, so a wrong name takes as long as a wrong password.
- A minute without a login ends the connection, as do 20 seconds
  without a finished key exchange.

`sshd -P` writes the hash as a PHC string,
`$argon2i$v=19$m=1024,t=3,p=1$SALT$HASH`: Argon2i (Monocypher's
`crypto_argon2`) over 1 MiB in 3 passes with one lane, a 16-byte salt
from `getentropy()`, a 32-byte hash, both in unpadded base64. A login with it costs well
under a second under QEMU. The memory is small on purpose: a 64 MiB
machine may check four logins at once. The
check accepts `argon2i` and `argon2id` with up to 4 MiB, 64 passes and 8
lanes (16 MiB for four logins at once; more would let a hash line ask for
most of the machine), so a somewhat stronger hash made elsewhere works, and compares the 32 bytes
in constant time. The library's `ssh_password_hash()` and
`ssh_password_check()` (`tomatos/ssh.h`) are the two halves.

### SFTP

The server speaks SFTP version 3, the one OpenSSH's `sftp` and, since
OpenSSH 9.0, `scp` speak. It runs inside the session process
(`user/sshd/sftpd.c`), on the channel's bytes, with at most 16 open files
or directories at a time.

| Message | Notes |
|---|---|
| `INIT` / `VERSION` | version 3, extensions `posix-rename@openssh.com`, `statvfs@openssh.com`, `fsync@openssh.com` |
| `OPEN`, `CLOSE`, `READ`, `WRITE` | read and write at any offset; a read returns at most 32 KiB |
| `STAT`, `LSTAT`, `FSTAT` | size, permissions, times; uid and gid 0 |
| `SETSTAT`, `FSETSTAT` | the size (truncation); permissions and times are accepted and ignored, FAT has none of the one and keeps the others itself |
| `OPENDIR`, `READDIR` | 64 names an answer, each with an `ls -l` line |
| `REMOVE`, `MKDIR`, `RMDIR`, `RENAME` | `RENAME` refuses an existing target, the extension replaces it |
| `REALPATH` | `.` and relative paths against `/`, `..` resolved |
| `readlink`, `symlink` | `OP_UNSUPPORTED`: FAT has no links |

What OpenSSH needed besides the obvious: `sftp` sends `REALPATH .` first
and `STAT`s every target of `cd`; `scp` (SFTP mode) `STAT`s the target to
see whether it is a directory, opens with `CREAT|TRUNC`, `FSETSTAT`s the
times after writing, and uses `posix-rename` when present. Errors map to
`NO_SUCH_FILE`, `PERMISSION_DENIED` and `FAILURE` with the C library's
text.

FAT names are case-insensitive: `get readme.txt` finds `README.TXT`. A
listing shows the names as FAT keeps them -- long names as written, short
ones in capitals.

### The sftp client

    sftp [-v] [-P port] [-i key] [-b batchfile] [-o option=value] [user@]host

Connecting and logging in are ssh's own (the shared code is
`user/lib/ssh/cli.c`, `tomatos/sshcli.h`): the same `KNOWNHST`, the same
question about a new key, the same `-o` options. The commands:

| Command | What |
|---|---|
| `ls [-l] [path]` | list a remote directory, sorted |
| `cd path`, `pwd` | the remote working directory |
| `lcd path`, `lpwd` | the local one |
| `get remote [local]` | copy a file here |
| `put local [remote]` | copy a file there |
| `mkdir`, `rmdir`, `rm path` | |
| `rename old new` | |
| `help`, `quit`, `exit`, `bye` | |

With `-b FILE` the commands come from the file and are echoed after
`sftp> `; the first that fails ends the run with exit status 1, unless the
line starts with `-`. As in OpenSSH, `-b` means nothing is asked, so the
login must work with the key and a known host key (or
`-o stricthostkeychecking=accept-new`). The client waits for each 32 KiB
block before asking for the next -- simple, and fast enough where a round
trip takes a millisecond.

### Sizes and limits

`SSHD.ELF` is about 250 KiB, `SFTP.ELF` about 185 KiB; most of it is the
library and its cryptography. The listener holds little beyond its
program. A connection's process holds the library's 110-140 KiB plus 64
KiB per channel, 8 KiB of buffers per session, and with SFTP about 100
KiB for its message buffers -- under half a megabyte including the
program, so four at once fit in a 64 MiB machine beside the desktop. A
connection takes one of the sixteen TCP slots ([sockets.md](sockets.md));
the listener with its four sessions, one connection waiting for a place
and a backlog of four holds ten at most.

Not there: more than one user, `~/.ssh` per user, `authorized_keys`
options (`command=`, `from=`, ...; a line with any is refused),
keyboard-interactive, port, X11 and
agent forwarding, `ssh-rsa` and ECDSA user keys (Ed25519 only), and
SFTP's `symlink` and `readlink`. Every program started over SSH runs as
root, as everything does: whoever logs in owns the machine.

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

`tools/smoke_steps/sshd.py` tests the server the other way round: it
switches `sshd = on` in the image, puts the harness's client key into
`AUTHKEYS`, and checks the boot's `sshd:` lines -- the fingerprint against
`ssh-keyscan`'s. It types `sshd -P` at the console, then logs in from the
host with OpenSSH: commands with output on both streams and an exit
status, a password through `sshpass`, three wrong ones ending in "Too many
authentication failures", an `sftp -b` batch moving a 300 KB file both
ways (compared by SHA-256), `scp` both ways, and `ssh -tt` with a shell on
a pty. Last the guest's own `sftp` fetches a file from the host's sshd,
and the host fetches it back from the guest to compare.

QEMU forwards a free port of the host to the guest's port 22 for this.
`listentest`'s step used to use that forward; it now listens on the
guest's port 7, with a second forward of its own, so the two never meet.
The step is skipped when the host has no OpenSSH, the password checks
when it has no `sshpass`.
