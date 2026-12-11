#!/usr/bin/env python3
"""Boot build/tomatos_boot.img in a headless QEMU and check that it came up.

WHY THIS EXISTS
---------------
The GitHub workflow in .github/workflows/build.yml exists so that a machine
without a Linux toolchain -- a Mac running UTM -- can get a bootable TomatOS
image out of a push. An image that was built but never booted is a guess: the
compiler was happy, the linker was happy, mtools wrote 32 MB of something, and
nobody has any evidence that a BIOS jumping to LBA 0 of it ends up at a shell
prompt. Everything this project can get wrong that a compiler cannot see lives
below that line -- a stage 2 that outgrew its sectors, a RAM disk loader
that stops one cluster short, a kernel whose .bss now overlaps where the RAM
disk gets loaded, a filesystem whose reserved sector count no longer matches
the boot chain. All of those produce a clean build and a dead machine.

So the image is booted here, in the same configuration the owner boots it in,
and the boot is read back and asserted on. The workflow only publishes an
artefact after this has passed.

HOW THE OUTPUT IS READ BACK
---------------------------
Through COM1. src/video/scrn.c mirrors every character that reaches putch()
onto the serial port, so "-serial file:..." hands us the whole boot as plain
text -- and putch() is the single funnel that printf(), puts(), the keyboard
echo and a program's write() all pass through, so the log is the screen.

Reading the VGA text buffer at 0xB8000 through the monitor instead would not
work for this image and it is worth writing down why, because it is the
obvious thing to reach for: the boot chain in boot/ sets a VBE graphics mode
before it enters the kernel, the console is then a framebuffer console, and
0xB8000 is a buffer nothing writes to any more. It holds whatever the BIOS
left there. The "-kernel" path does stay in EGA text mode and would be
readable that way, but that path is not what boots on a real machine or in
UTM, so it is not what is worth testing.

HOW THE SHELL IS DRIVEN
-----------------------
Through the QEMU monitor's "sendkey", i.e. by pressing keys on the emulated
PS/2 keyboard, because that is the only input the kernel has: the serial port
is output-only as far as the console is concerned, and nothing reads from it.
See KEYMAP below for the two things that makes surprising.

USAGE
-----
    tools/smoke-test.py                     # after "make bootdisk"
    tools/smoke-test.py --timeout 300       # a slow machine, or a slow runner
    tools/smoke-test.py --keep              # leave the QEMU process' log dir
    tools/smoke-test.py --image other.img

The exit status is 0 if every assertion held and 1 otherwise, and on failure
the captured boot log is printed in full. CI runs exactly this command, which
is the point of it being a file rather than a "run:" block in the workflow --
a test that only exists inside a YAML file is one nobody runs before pushing.
"""

import argparse
import hashlib
import http.server
import importlib.util
import os
import re
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time


# --- what the image has to say for itself ----------------------------------
#
# Five things, chosen because each one is a different way for a build to be
# broken while still compiling and linking without a word of complaint.

# 1. The kernel banner. Printed by kernel.c immediately after init_video(),
#    which is the first moment there is a console at all. Reaching this line
#    means stage 1 loaded stage 2, stage 2 loaded the kernel off the disk and
#    entered it with a Multiboot register contract the kernel accepted, and
#    the framebuffer the loader set up is one the console can drive. Almost
#    every way of breaking the boot chain stops before this.
BANNER = "TomatOS/x86 boot v0.2"

# 2. The boot RAM disk. Stage 2 loads the volume into memory up to its last
#    used cluster and hands it over as a Multiboot module (boot/stage2.asm,
#    s2_load_ramdisk); the kernel prints its size. The harness works the same
#    size out of the image on its own -- ramdisk_kib() below, the rule of
#    tools/fat-extent.sh -- so a loader that scans the FAT wrongly, stops
#    early or reads one cluster too many shows here as two different numbers.
RAMDISK_LINE = re.compile(r"^Boot RAM disk: (\d+) KiB, volume", re.M)

#    And what became of it. Booted from the IDE disk the kernel finds the
#    same volume on hd0, mounts that and gives the RAM copy back; booted from
#    a USB stick it cannot reach (xHCI), it mounts the copy as ram0.
RAMDISK_GIVEN_BACK = re.compile(r"^Boot RAM disk: (\S+) is the boot volume -- "
                                r"(\d+) KiB given back", re.M)

# 3. The filesystem. The boot chain and the FAT16 volume share one disk: the
#    boot chain lives in the volume's reserved sectors, which only works while
#    the reserved sector count in the BPB and the sector map in boot/layout.inc
#    agree. When they stop agreeing, the machine still boots -- stage 1 does
#    not read the BPB to find stage 2 -- and the kernel then mounts either
#    nothing or something with the boot chain inside its data area. kernel.c
#    prints "Filesystem: none (...)" for the first case, so the check is not
#    just "the word Filesystem appeared".
FILESYSTEM_LINE = re.compile(r"^Filesystem: (FAT\d+) on ([^,\s]+)", re.M)

# 4. The shell's own banner, from main() in src/kernel/main.c. Between the
#    kernel banner and this one lie the GDT, the IDT, the syscall gate, the
#    scheduler and the handover in taskmgr_boot_complete(); this line is
#    printed by a task, so it says the scheduler actually switched into one.
#    The version is NOT part of what is matched. It was, and the first time
#    somebody bumped it the test went red pointing at the shell banner, which
#    is the one thing that had not broken. What this line is here to prove is
#    that a task ran and printed something -- the version it prints is the
#    Makefile's business, and expected_version() below checks it separately
#    so that a mismatch says "wrong version" rather than "no shell".
SHELL_BANNER = "eltomato's TomatOS"

#    And the version it carries, checked separately -- see the version block
#    in main(). Matches what main.c prints from TOMATOS_VERSION and
#    TOMATOS_BUILD.
VERSION_LINE = re.compile(r"^eltomato's TomatOS (\S+) \[Build ([^\]]+)\]", re.M)

# 5. The screen mode. kernel.c prints the framebuffer the boot chain set up,
#    and it has to be the full 1920x1080 the desktop is designed for. This is
#    a check on QEMU's side as much as on ours: stage 2 takes the mode the
#    display's EDID prefers, QEMU's std VGA prefers 1280x800 unless it is told
#    otherwise, and a test that quietly ran at 1280x800 would pass a desktop
#    nobody looks at. The -global arguments in main() are what this asserts.
FRAMEBUFFER_LINE = re.compile(r"^Framebuffer: \S+ (\d+)x(\d+) (\d+) bpp", re.M)
WANTED_MODE = (1920, 1080)

# 6. The desktop. The shell starts "gui" by itself once it is up (see
#    run_autostart() in src/kernel/main.c), and gui says this on COM1 once
#    its first frame is on the screen -- putch() mirrors to the serial port
#    even while a program owns the framebuffer. Reaching it means a ring 3
#    program mapped the framebuffer, drew a whole screen, and is now in its
#    event loop; the screenshot taken next is what it drew.
DESKTOP_UP = "gui: desktop up"

# What the desktop prints as it ends, whichever way it was left: its frame
# statistics (user/gui/gui.c, main). Used to show that Escape does NOT
# end it any more.
DESKTOP_GONE = " damage rectangles, "

# 7. The prompt. The shell is at scan(), waiting for the keyboard, which means
#    the keyboard IRQ arrived and the console task is not spinning somewhere.
#    It is also what we have to see before it is any use pressing keys.
#
#    The shell runs BESIDE the desktop: it prints its prompt as soon as the
#    desktop has the screen, and reads what is typed into the desktop's
#    Terminal window. So the prompt that matters here is the one after
#    Ctrl+Shift+Backspace -- the shell prints it again on the console when the screen comes
#    back (the Ctrl+R that getch() hands scan() in src/drivers/input/kb.c),
#    which proves both the way back and that the shell noticed it.
PROMPT = "@TomatOS>"

# What the Terminal (/BIN/TERM.ELF, libtk) says once its window is up; its
# shell's prompt comes after it. See expect_terminal() below.
TERM_UP = "term: window up"

# 8. The address. A kernel task asks for one by DHCP as soon as the card is
#    up (net_dhcp_task() in src/kernel/main.c) and says so in one line --
#    QEMU's user network always hands out the same lease, so the line is
#    known to the letter. Nothing has been typed when it appears: that is
#    the point of it.
AUTO_DHCP = "DHCP: 10.0.2.15 from 10.0.2.2, lease"

# What the shell prints when a program it started has ended -- see
# sys_exit() in src/kernel/syscall.c and the fault handler in isrs.c. Seen
# before the desktop is up, it means the desktop ended without coming up.
TASK_ENDED = re.compile(r"^Task \d+ (exited|aborted)", re.M)

# And the two things that mean there is no point waiting any longer. Both come
# from the fault handler in src/kernel/isrs.c: the first is the banner over its
# ASCII tomato, the second is what it prints just before it halts, and the
# scheduler prints the same words when it finds nothing left to run.
#
# Without this the test still fails -- it would simply sit out its whole
# timeout first, because a halted CPU produces no further output and looks
# exactly like a slow one. Four minutes of a runner and, worse, four minutes
# before anybody reading the log finds out that the answer was on screen the
# entire time.
PANIC_MARKERS = ("The kernel made a boo-boo", "CPU HALT")


# --- and what it has to be able to DO --------------------------------------
#
# A boot that reaches a prompt but cannot run a program is still a build worth
# failing, and it is a failure the five checks above cannot see: the RAM
# disk can be perfect and the ELF loader still broken. So two commands are
# typed at the prompt and their output is asserted on.
#
# Both are words the shell does not know, so both go through run_program(),
# which resolves them as /BIN/NAME.ELF on the mounted volume. That is the path
# a person actually uses, and it drags the whole stack behind it: read the
# directory, read the file, parse an ET_EXEC, build an address space, map the
# segments, start a ring 3 task, and carry its output back through write().
#
# "ls" is the one that would notice a volume that mounted but cannot be read:
# it walks a directory and prints what is in it. "hello" is the more decisive
# one about the loader -- it prints, it sleeps, and it returns an exit status
# that has to travel from a "return" in main() through _start() and sys_exit()
# back to the shell, so asserting on the number checks the way out of a
# program as well as the way in.
#
# Both are matched against the LAST thing typed, not against the whole log, so
# a string that happened to appear during boot cannot satisfy a command check.
COMMANDS = [
    (
        "ls",
        [
            # The header ls prints before the listing. Without a path it
            # lists the working directory and names it the way getcwd()
            # does, and a program the shell starts begins at the root.
            "Directory of /",
            # The directory the programs live in, put there from sysroot/,
            # and listed as "BIN/" -- the slash is how ls marks a
            # directory. It is upper case 8.3 from the days when the
            # kernel's directory reader skipped long names; since v0.8 ls
            # lists those too (tools/smoke_steps/files.py checks one).
            "BIN",
        ],
    ),
    (
        "hello",
        [
            "Hello from user space!",
            # HELLO_EXIT_STATUS in user/hello/hello.c. Asserting the number
            # rather than just the word makes this a check on the exit path:
            # the value travels from a "return" in main(), through _start() in
            # user/lib/crt/crt0.c and exit(), through the kernel, to the
            # shell.
            "Goodbye - exiting with status 42.",
        ],
    ),
]


# And typed into the desktop's Terminal instead of at the console, after the
# commands above have run: a program, to prove the keys reach the shell and
# the program's output comes back, and "gfx", which must refuse while the
# desktop has the screen rather than paint over it.
TERMINAL_COMMANDS = [
    ("hello", ["Goodbye - exiting with status 42."]),
    ("gfx", ["the desktop has the screen"]),
]


# --- the network, HTTPS, and the floating point unit ------------------------
#
# Then the platform a browser will stand on, typed at the same prompt. All of
# it stays inside the machine running the test: QEMU's user network answers
# DHCP itself and turns 10.0.2.2 into this host's loopback address, so the
# guest reaches two small servers this script starts -- plain HTTP and HTTPS,
# on ports the kernel of this host picks -- and nothing on the internet is
# involved. A test that needed example.com would fail whenever a runner's
# network did, and say nothing about TomatOS when it did.
#
# What each step proves -- dhcp and fputest are typed from here, the fetch
# steps from tools/smoke_steps/net.py, which takes the ports off the
# servers:
#
#   dhcp          the lease asked for again by hand, on top of the one the
#                 DHCP task took at boot: the shell's exchange and the
#                 task's must not get in each other's way.
#   /chunked      fetch over plain HTTP/1.1, the body in chunks of growing
#                 size, so the decoder in user/lib/http/http.c has to put
#                 the page back together -- the LAST line is the needle.
#   -k https      the TLS handshake through BearSSL: the program's heap
#                 (the connection is malloc()ed), its 64 KiB stack, SSE2,
#                 getrandom(), the non-waiting network calls. The
#                 certificate is a throwaway one made with openssl below,
#                 hence -k.
#   https         the same without -k must be REFUSED, and for the right
#                 reason: a self-made certificate is signed by nobody this
#                 machine trusts. The proof that certificates are checked at
#                 all -- a client that accepted everything would pass every
#                 other step.
#   /redir        a 302 from the plain server to the TLS one, followed.
#   /reset        no answer, a reset instead of one -- for socktest, which
#                 checks that POLLERR and SO_ERROR agree about it (proc.py).
#   fputest       two copies of a program filling every XMM and x87 register
#                 across task switches; both must report OK.
#
# Without openssl on the PATH the two https steps and the redirect cannot be
# set up; the test then says so and checks the rest, rather than failing for
# a missing tool or pretending to have checked TLS.
PAGE_LINES = 120
PAGE = "".join("line %d of the smoke test page\n" % n
               for n in range(1, PAGE_LINES + 1)).encode("ascii")
PAGE_LAST = "line %d of the smoke test page" % PAGE_LINES


class _PageHandler(http.server.BaseHTTPRequestHandler):
    """The test page, whole or chunked, a redirect to the TLS server, and
    a connection ended with a reset."""

    protocol_version = "HTTP/1.1"
    tls_port = None

    def log_message(self, *args):
        pass

    def _plain(self, code, body, headers=()):
        self.send_response(code)
        for name, value in headers:
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/page":
            self._plain(200, PAGE, [("Content-Type", "text/plain")])
        elif self.path == "/chunked":
            # Chunks of 1, 10, 37, 118 ... bytes, with an extension on each
            # size line and a trailer at the end: everything the decoder has
            # to step over, in one response.
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Connection", "close")
            self.end_headers()
            at, size = 0, 1
            while at < len(PAGE):
                piece = PAGE[at:at + size]
                self.wfile.write(b"%x;n=1\r\n" % len(piece) + piece + b"\r\n")
                at += size
                size = size * 3 + 7
            self.wfile.write(b"0\r\nX-Done: yes\r\n\r\n")
        elif self.path == "/redir" and self.tls_port is not None:
            self._plain(302, b"moved\n", [("Location", "https://10.0.2.2:%d/page"
                                                      % self.tls_port)])
        elif self.path == "/reset":
            # SO_LINGER with a time of 0 makes close() send RST instead of
            # FIN. The descriptor is taken away from the handler first:
            # socketserver ends every connection with shutdown(SHUT_WR),
            # which would send a FIN before the reset could go.
            gone = socket.socket(fileno=self.connection.detach())
            gone.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                            struct.pack("ii", 1, 0))
            gone.close()
            self.close_connection = True
        else:
            self._plain(404, b"not here\n")


class _SilentServer(object):
    """Takes a connection and the request on it, and never answers -- the
    program that waits for the answer is the one Ctrl+C has to stop. Each
    connection is held until the test ends."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(4)
        self.port = self.sock.getsockname()[1]
        self.held = []
        self.closed = False

    def serve_forever(self):
        while not self.closed:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            self.held.append(conn)

    def shutdown(self):
        self.closed = True

    def server_close(self):
        for conn in self.held:
            try:
                conn.close()
            except OSError:
                pass
        try:
            self.sock.close()
        except OSError:
            pass


def free_port():
    """A TCP port on loopback that nothing holds right now. Taken by binding
    to port 0 and letting go: the window in which something else could take
    it before QEMU or sshd does is real but tiny, and a collision fails
    loudly at start rather than quietly later."""
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]
    finally:
        probe.close()


class _HostSshd(object):
    """OpenSSH's sshd on the host, for the guest's ssh and sftp to log into
    (v0.10). Unprivileged when the harness is (a CI runner), as root in the
    build container: either way its whole world is one directory of the
    test's own -- host key, the client key the guest is given, the
    authorized keys, the config -- and it listens on loopback only, where
    QEMU's user network delivers the guest's 10.0.2.2.

    The client key is made here and copied onto the guest's volume by the
    step that needs it (tools/smoke_steps/sshc.py): a key made for one test
    run and thrown away with it. Nothing is started when sshd or ssh-keygen
    is missing; self.note then says so and the SSH steps skip themselves.
    """

    def __init__(self, workdir):
        self.port = None
        self.note = None
        self.process = None
        self.user = None
        self.dir = os.path.join(workdir, "sshd")
        self.client_key = os.path.join(self.dir, "id_ed25519")
        self.host_key = os.path.join(self.dir, "host_ed25519")

        sshd = shutil.which("sshd") or ("/usr/sbin/sshd"
                                        if os.path.exists("/usr/sbin/sshd")
                                        else None)
        keygen = shutil.which("ssh-keygen")
        if sshd is None or keygen is None:
            self.note = "no OpenSSH on this machine, so the ssh steps are skipped"
            return

        os.makedirs(self.dir, mode=0o700)
        try:
            for path in (self.host_key, self.client_key):
                subprocess.run([keygen, "-q", "-t", "ed25519", "-N", "",
                                "-C", "tomatos-smoke", "-f", path],
                               stdout=subprocess.DEVNULL,
                               stderr=subprocess.PIPE, check=True)
        except (OSError, subprocess.CalledProcessError) as why:
            self.note = "ssh-keygen failed (%s), so the ssh steps are skipped" % why
            return
        shutil.copyfile(self.client_key + ".pub",
                        os.path.join(self.dir, "authorized_keys"))

        import getpass
        self.user = getpass.getuser()
        # As root sshd insists on its privilege separation directory, which
        # a fresh container does not have; unprivileged it does not ask.
        if os.geteuid() == 0:
            os.makedirs("/run/sshd", mode=0o755, exist_ok=True)

        self.port = free_port()
        config = os.path.join(self.dir, "sshd_config")
        with open(config, "w") as handle:
            handle.write("\n".join([
                "ListenAddress 127.0.0.1",
                "Port %d" % self.port,
                "HostKey %s" % self.host_key,
                "AuthorizedKeysFile %s" % os.path.join(self.dir, "authorized_keys"),
                "PidFile none",
                "UsePAM no",
                "StrictModes no",
                "PermitRootLogin yes",
                "PasswordAuthentication no",
                "KbdInteractiveAuthentication no",
                "PubkeyAuthentication yes",
                "LogLevel VERBOSE",
                "Subsystem sftp internal-sftp",
                ""]))
        self.log = os.path.join(self.dir, "sshd.log")
        try:
            self.process = subprocess.Popen(
                [sshd, "-D", "-e", "-f", config],
                stdout=open(self.log, "wb"), stderr=subprocess.STDOUT)
        except OSError as why:
            self.note = "sshd would not start (%s), so the ssh steps are skipped" % why
            self.port = None
            return
        # Up when its port answers; a config it refuses makes it exit.
        deadline = time.time() + 10.0
        while time.time() < deadline:
            if self.process.poll() is not None:
                break
            try:
                socket.create_connection(("127.0.0.1", self.port), 0.5).close()
                return
            except OSError:
                time.sleep(0.1)
        with open(self.log, "rb") as handle:
            said = handle.read().decode("utf-8", "replace").strip()
        self.note = "sshd did not come up (%s), so the ssh steps are skipped" % said
        self.close()
        self.port = None

    def close(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
        self.process = None


class TestServers(object):
    """The plain HTTP server and, if openssl can make a certificate, the TLS
    one, and a server that never answers. Bound to loopback only: QEMU's user
    network delivers the guest's 10.0.2.2 there, and nothing else needs to
    reach them."""

    def __init__(self, workdir, guest_ssh_port=None, guest_listen_port=None):
        self.servers = []
        self.note = None
        self.tls_port = None
        self.workdir = workdir
        # The host's loopback port QEMU forwards to the guest's port 22 --
        # where the host's ssh and sftp reach the guest's sshd (v0.10).
        self.guest_ssh_port = guest_ssh_port
        # And the one it forwards to the guest's port 7, where listentest
        # listens (tools/smoke_steps/listen.py). A port of its own because
        # the guest's sshd holds 22 from the boot on.
        self.guest_listen_port = guest_listen_port
        # The host's sshd, for the guest's ssh and sftp; .port is None and
        # .note says why when there is none.
        self.sshd = _HostSshd(workdir)
        self.page_last = PAGE_LAST
        # The HTTPS server's certificate (PEM), for a step that wants the
        # guest to trust it -- None when openssl could not make one.
        self.cert_path = None

        silent = _SilentServer()
        self._start(silent)
        self.silent_port = silent.port

        handler = type("Handler", (_PageHandler,), {})
        plain = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self._start(plain)
        self.http_port = plain.server_address[1]

        cert = os.path.join(workdir, "cert.pem")
        key = os.path.join(workdir, "key.pem")
        try:
            subprocess.run(
                ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                 "-keyout", key, "-out", cert, "-days", "2",
                 "-subj", "/CN=10.0.2.2",
                 "-addext", "subjectAltName=DNS:10.0.2.2,IP:10.0.2.2"],
                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, check=True)
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(cert, key)
        except (OSError, subprocess.CalledProcessError, ssl.SSLError) as why:
            self.note = ("no certificate for the HTTPS server (%s), so the "
                         "https steps are skipped" % why)
            return

        self.cert_path = cert
        secure = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        secure.socket = context.wrap_socket(secure.socket, server_side=True)
        self._start(secure)
        self.tls_port = secure.server_address[1]
        handler.tls_port = self.tls_port

    def _start(self, server):
        server.daemon_threads = True    # harmless on the silent one
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.servers.append(server)

    def commands(self):
        """The steps that stay in this script. The fetch steps against
        these servers are in tools/smoke_steps/net.py, which reads the
        ports and PAGE_LAST off this object."""
        return [
            ("dhcp", ["Bound in"]),
            ("fputest", ["fputest: OK (", "fputest: OK child"]),
        ]

    def guest_ssh(self, argv, key=None, password=None, timeout=60, stdin=None,
                  program="ssh"):
        """Runs the host's ssh (or sftp, scp: program=) against the guest's
        sshd through QEMU's port forward, and returns the CompletedProcess.

        The guest's host key is new every run, so it is neither checked nor
        remembered. key is a private key file for public key login; password
        is typed by sshpass for password login. Never raises for a failed
        login: the step decides what a refusal means."""
        port_flag = "-P" if program in ("sftp", "scp") else "-p"
        command = [program, port_flag, str(self.guest_ssh_port),
                   "-o", "StrictHostKeyChecking=no",
                   "-o", "UserKnownHostsFile=/dev/null",
                   "-o", "LogLevel=ERROR",
                   "-o", "ConnectTimeout=20"]
        if key is not None:
            command += ["-i", key, "-o", "IdentitiesOnly=yes",
                        "-o", "PasswordAuthentication=no"]
        if password is not None:
            command = ["sshpass", "-p", password] + command + [
                "-o", "PubkeyAuthentication=no",
                "-o", "PreferredAuthentications=password,keyboard-interactive"]
        else:
            command += ["-o", "BatchMode=yes"]
        command += list(argv)
        try:
            return subprocess.run(command, input=stdin, timeout=timeout,
                                  stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT)
        except subprocess.TimeoutExpired as why:
            return subprocess.CompletedProcess(command, 124,
                                               why.output or b"", None)

    def close(self):
        for server in self.servers:
            server.shutdown()
            server.server_close()
        self.sshd.close()


# --- the keyboard ----------------------------------------------------------
#
# "sendkey" presses a key by its position on a US keyboard, and the kernel's
# keymap in src/drivers/input/kb.c is German -- so the character the guest sees
# is the one printed on a German key in that position, not the one QEMU's key
# name suggests. Two consequences, both of which have cost time before:
#
#   "-"  is where a US board has "/",  so it is  sendkey slash
#        ("sendkey minus" lands on the German sharp s instead)
#   "/"  is Shift+7 on a German board, so it is  sendkey shift-7
#
#   ":"  is Shift+. on a German board, so it is  sendkey shift-dot
#
# and because QWERTZ swaps two letters, "y" and "z" have to be swapped back.
# There is no upper case: sendkey has no notion of a shifted letter, it would
# have to be spelled "shift-a", so the commands above are lower case only.
#
# The URLs of the network steps need all three. Finding out about any of
# them from the symptom -- a shell that answers "Unknown command: sllash", or
# a fetch of "http.//10.0.2.2" -- is a bad afternoon.
KEYMAP = {" ": "spc", ".": "dot", "-": "slash", "/": "shift-7", ":": "shift-dot",
          "y": "z", "z": "y"}


def key_for(char):
    """The sendkey name for one character, or None if we cannot type it."""
    if char in KEYMAP:
        return KEYMAP[char]
    if char.isdigit():
        return char
    if char.isascii() and char.isalpha() and char.islower():
        return char
    return None


# --- steps that live in files of their own --------------------------------
#
# Every subsystem that grows a test program also grows the lines that run it,
# and a single list in this file would make every such change an edit to the
# same few lines. So tools/smoke_steps/*.py are read here, in name order, and
# each may define any of:
#
#   console(servers)   a list of (command, [needles]) typed at the console
#                      prompt after the built-in steps, exactly like
#                      COMMANDS -- needles matched in order against what
#                      came after the command, then the prompt awaited.
#   console_session(ctx)
#                      a function run at the console prompt after all the
#                      console() lines, for steps that are not a typed line:
#                      a program started there that wants keys while it
#                      runs. ctx is a StepContext; the hook leaves the
#                      prompt back on the console when it is done.
#   terminal(servers)  the same, typed into the desktop's Terminal after
#                      TERMINAL_COMMANDS.
#   desktop(ctx)       a function run while the desktop is up with the
#                      Terminal in front, after the terminal() lines, for
#                      steps that are not a typed line: keys sent to a
#                      window, screenshots. ctx is a StepContext.
#   after_exit(ctx)    run once QEMU has quit cleanly, with ctx.image the
#                      disk image the guest wrote to -- the place for a
#                      check of the filesystem it left behind.
#
# A file whose name starts with "_" is skipped, so helpers can sit beside the
# steps. Every hook may raise StepFailure("what went wrong") to fail the test
# with the log attached.
STEPS_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                         "smoke_steps")


class StepFailure(Exception):
    """Raised by a step file's hook to fail the test with a reason."""


class StepContext(object):
    """What a step file's console_session(), desktop() and after_exit() hooks
    get to work with.

    monitor   the QEMU monitor: type_line(text), command("sendkey x"),
              screenshot_png(path)
    expect    expect(what, needle, since) -- wait for needle in the log after
              offset since, or fail the test saying "what" was not seen
    mark()    the current length of the log, to pass as since
    report    report(label, detail="") prints one "  ok      :" line
    servers   the TestServers, for their ports
    outdir    where screenshots and the log go
    image     the disk image QEMU boots: a private copy, which prepare()
              may still change (mtools) and after_exit() reads back
    mode      "ide" or "usb", the --boot the test runs with
    prompt    the shell's prompt text
    expect_terminal(since)
              wait for the Terminal "gui -t" opened after since, and for
              its shell's prompt; returns the log
    failure   StepFailure, to raise without importing this script
    """

    failure = StepFailure

    def __init__(self, monitor, expect, log_path, started, servers, outdir):
        self.monitor = monitor
        self.expect = expect
        self.log_path = log_path
        self.started = started
        self.servers = servers
        self.outdir = outdir
        self.image = None
        self.mode = "ide"
        self.prompt = PROMPT

    def mark(self):
        return len(read_log(self.log_path))

    def wait_line(self, what, pattern, since=0, seconds=5.0):
        """The first match of the regex pattern in the log after since,
        waited for briefly.

        For a line whose front expect() has already seen: COM1 is written
        a character at a time, so a number at the end of the line can
        still be on its way when expect() returns. Raises a StepFailure
        naming what if the match has not come after seconds.
        """
        deadline = time.time() + seconds
        while True:
            match = re.search(pattern, read_log(self.log_path)[since:])
            if match is not None:
                return match
            if time.time() >= deadline:
                raise StepFailure(what)
            time.sleep(0.1)

    def report(self, label, detail=""):
        print("  ok      : %-14s %.1f s%s"
              % (label, time.time() - self.started,
                 "  (%s)" % detail if detail else ""))


def load_step_files():
    """The modules in tools/smoke_steps, in name order."""
    modules = []
    if not os.path.isdir(STEPS_DIR):
        return modules
    for name in sorted(os.listdir(STEPS_DIR)):
        if not name.endswith(".py") or name.startswith("_"):
            continue
        path = os.path.join(STEPS_DIR, name)
        spec = importlib.util.spec_from_file_location(
            "smoke_steps_" + name[:-3], path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        modules.append(module)
    return modules


def step_lists(modules, hook, servers, mode):
    """Concatenate the lists returned by one hook of every step file."""
    steps = []
    for module in modules:
        function = getattr(module, hook, None)
        if function is not None and in_mode(module, hook, mode):
            steps += list(function(servers))
    return steps


def expected_version(repo_root):
    """The version the banner should carry, read out of the Makefile.

    The Makefile owns the number, so the Makefile is where it is read from. Returns None when it cannot be
    parsed, and the caller then checks only that a version is present -- a
    test that cannot establish what to expect should say so and check less,
    not invent an expectation and fail on it.
    """
    makefile = os.path.join(repo_root, "Makefile")
    try:
        with open(makefile, "r", encoding="utf-8", errors="replace") as handle:
            for line in handle:
                match = re.match(r"^VERSION\s*:?=\s*(\S+)\s*$", line)
                if match:
                    return match.group(1)
    except OSError:
        pass
    print("  note: could not read VERSION out of %s, so the banner's version "
          "is not checked" % makefile)
    return None


def ramdisk_kib(image):
    """What stage 2 loads of image, in KiB, by the rule tools/fat-extent.sh
    and s2_load_ramdisk share: sector 0, the FATs, the root directory and the
    data area up to the last cluster FAT #1 marks as used. None when the
    image is not a FAT16 volume the boot chain would load at all.
    """
    with open(image, "rb") as handle:
        bpb = handle.read(64)
        bps, spc, rsvd, nfats, rootent, tot16 = struct.unpack_from(
            "<HBHBHH", bpb, 11)
        fatsz = struct.unpack_from("<H", bpb, 22)[0]
        tot = tot16 or struct.unpack_from("<I", bpb, 32)[0]
        if bps != 512 or spc == 0 or rsvd == 0 or fatsz == 0 \
                or nfats not in (1, 2):
            return None
        rootsecs = (rootent * 32 + 511) // 512
        first = rsvd + nfats * fatsz + rootsecs
        entries = min((tot - first) // spc + 2, fatsz * 256)
        handle.seek(rsvd * 512)
        fat = struct.unpack("<%dH" % entries, handle.read(entries * 2))
    last = max([i for i, value in enumerate(fat) if value != 0] + [1])
    sectors = 1 + nfats * fatsz + rootsecs + (last - 1) * spc
    return (sectors * 512 + 1023) // 1024


def sha256_of(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def in_mode(module, hook, mode):
    """Whether a step file's hook runs in this boot mode.

    A step file says which modes it belongs to with MODES (default: both),
    and one hook can narrow that with <HOOK>_MODES -- AFTER_EXIT_MODES =
    ("ide",) for a check that reads back what the guest wrote, which in USB
    mode went to the RAM disk and was lost with it.
    """
    modes = getattr(module, hook.upper() + "_MODES",
                    getattr(module, "MODES", ("ide", "usb")))
    return mode in modes


class Monitor(object):
    """The QEMU monitor on a Unix socket.

    A Unix socket rather than a TCP port because two of these may well run at
    once -- a workflow with a matrix, or somebody running this locally while
    CI runs it too -- and a fixed port number would have them fight over it
    while a private socket cannot collide with anything.
    """

    def __init__(self, path, deadline, qemu):
        self.sock = None
        while time.time() < deadline:
            if qemu.poll() is not None:
                raise RuntimeError(
                    "QEMU exited with status %d before opening its monitor "
                    "socket. What it said:\n%s"
                    % (qemu.returncode, qemu.communicate()[0].decode(
                        "utf-8", errors="replace").rstrip()))
            try:
                self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.sock.connect(path)
                break
            except OSError:
                self.sock = None
                time.sleep(0.1)
        if self.sock is None:
            raise RuntimeError("the QEMU monitor socket at %s never accepted a "
                               "connection -- did QEMU start at all?" % path)
        # Every recv() has a timeout, so no read here can wedge the test. We
        # never parse the monitor's answers: the assertions all come from the
        # serial log, and the monitor is only used to press keys and to take a
        # picture. Draining is purely so the socket buffer cannot fill up.
        self.sock.settimeout(0.5)

    def command(self, text, settle=0.05):
        self.sock.sendall((text + "\n").encode("ascii"))
        time.sleep(settle)
        try:
            self.sock.recv(65536)
        except OSError:
            pass

    def type_line(self, text):
        """Type one line at the guest's prompt and press Return."""
        for char in text:
            name = key_for(char)
            if name is None:
                raise RuntimeError(
                    "cannot type %r with sendkey -- see KEYMAP in %s"
                    % (char, os.path.basename(__file__)))
            # A key press is a scancode pair with a hold in between, and the
            # keyboard IRQ has to be taken for each one. Typing flat out drops
            # characters on a TCG guest that is also still doing its own work,
            # and a dropped character shows up as a mystifying "Unknown
            # command" rather than as anything resembling a timing problem.
            self.command("sendkey " + name, settle=0.08)
        self.command("sendkey ret", settle=0.08)

    def screendump(self, path):
        self.command("screendump " + path, settle=1.0)

    def screenshot_png(self, png_path):
        """A PNG of the screen at png_path, however this QEMU can make one.

        "screendump -f png" needs a QEMU built with libpng, and writes the
        file a moment after the command returns, so the file is waited for
        until it ends in an IEND chunk. A QEMU that cannot do it writes
        nothing, and then a PPM is taken and converted here instead.
        """
        if os.path.exists(png_path):
            os.unlink(png_path)
        self.command("screendump %s -f png" % png_path, settle=0.5)
        for _ in range(50):
            try:
                with open(png_path, "rb") as handle:
                    if handle.read().endswith(b"IEND\xaeB`\x82"):
                        return True
            except OSError:
                pass
            time.sleep(0.1)
        ppm_path = os.path.splitext(png_path)[0] + ".ppm"
        self.command("screendump " + ppm_path, settle=1.0)
        for _ in range(50):
            if os.path.exists(ppm_path) and os.path.getsize(ppm_path) > 0:
                break
            time.sleep(0.1)
        try:
            ok = ppm_to_png(ppm_path, png_path)
        except (OSError, ValueError, IndexError):
            ok = False
        if ok:
            os.unlink(ppm_path)
        return ok

    def close(self):
        if self.sock is not None:
            try:
                self.command("quit", settle=0.2)
            except OSError:
                pass
            self.sock.close()
            self.sock = None


def ppm_to_png(ppm_path, png_path):
    """Convert QEMU's binary PPM screendump to PNG, with the standard library.

    A PNG is what a browser shows when somebody clicks on the CI artefact; a
    PPM is something they have to find a program for. QEMU writes PNG itself
    when it was built with libpng ("screendump -f png"), and this is the way
    round for one that was not: a PNG is a zlib stream of filtered rows with
    a CRC per chunk, and "no filter" on every row is a valid filter. Returns
    False if the file is not the P6 that QEMU writes.
    """
    import struct
    import zlib

    with open(ppm_path, "rb") as handle:
        data = handle.read()
    fields = []
    pos = 0
    while len(fields) < 4:
        while data[pos:pos + 1].isspace():
            pos += 1
        if data[pos:pos + 1] == b"#":
            pos = data.index(b"\n", pos) + 1
            continue
        end = pos
        while not data[end:end + 1].isspace():
            end += 1
        fields.append(data[pos:end])
        pos = end
    pos += 1
    if fields[0] != b"P6" or fields[3] != b"255":
        return False
    width, height = int(fields[1]), int(fields[2])
    stride = width * 3
    rows = b"".join(b"\0" + data[pos + y * stride:pos + (y + 1) * stride]
                    for y in range(height))

    def chunk(kind, body):
        return (struct.pack(">I", len(body)) + kind + body
                + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF))

    with open(png_path, "wb") as handle:
        handle.write(b"\x89PNG\r\n\x1a\n"
                     + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height,
                                                  8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(rows, 6))
                     + chunk(b"IEND", b""))
    return True


def read_log(path):
    """The serial log so far, as text with the CRs taken back out.

    write_serial() sends CR LF for a newline because that is what a terminal on
    the other end of a real serial line expects. Nothing here wants to see them
    and a stray CR in the middle of a match would be a maddening way to fail.
    """
    try:
        with open(path, "rb") as handle:
            return handle.read().decode("utf-8", errors="replace").replace("\r", "")
    except OSError:
        return ""


def wait_for(log_path, needle, deadline, qemu, since=0):
    """Poll the serial log until `needle` appears in it, and say what happened.

    Returns (outcome, log text), where outcome is one of:

        "ok"       the needle turned up
        "panic"    the kernel died and said so
        "gone"     the QEMU process exited
        "timeout"  the deadline passed with the guest still running

    `since` is an offset into the log: everything before it is ignored for the
    purpose of matching, which is how a command's output is told apart from
    text that happened to appear during boot.

    All four outcomes are given names rather than being folded into a bare
    True/False because the caller has something different and more useful to
    say about each of them, and "it did not work" is the least helpful thing a
    failing test can print.
    """
    while True:
        text = read_log(log_path)
        if needle in text[since:]:
            return "ok", text
        for marker in PANIC_MARKERS:
            if marker in text[since:]:
                return "panic", text
        if qemu.poll() is not None:
            # A guest that triple faults exits, because we start QEMU with
            # -no-reboot. Sitting out the rest of the timeout waiting for
            # output from a process that is gone buys nothing at all.
            return "gone", text
        if time.time() >= deadline:
            return "timeout", text
        time.sleep(0.25)


def fail(message, log_text, shot=None):
    """Report a failure with the evidence attached, and exit non-zero.

    The log is printed in full and not summarised. A red X with no output is
    useless to whoever reads it: the interesting part of a boot failure is
    almost always the last line before it stopped, and which line that is
    cannot be known in advance.
    """
    print("")
    print("SMOKE TEST FAILED: %s" % message)
    print("")
    print("--- captured boot log (%d bytes) %s" % (len(log_text), "-" * 30))
    if log_text.strip():
        for number, line in enumerate(log_text.rstrip("\n").split("\n"), 1):
            print("%4d | %s" % (number, line))
    else:
        print("     | (nothing at all came out of COM1)")
        print("     |")
        print("     | Either the guest never got far enough to print anything --")
        print("     | the line above this block says which -- or the console is")
        print("     | no longer being mirrored to the serial port. For the")
        print("     | second: putch() in src/video/scrn.c has to call")
        print("     | serial_console_putc(), which is the only way this test")
        print("     | can see what the guest is doing.")
    print("--- end of boot log " + "-" * 46)
    if shot:
        print("")
        print("A screenshot of the guest at the moment of failure: %s" % shot)
    sys.exit(1)


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

    parser = argparse.ArgumentParser(
        description="Boot the TomatOS disk image headless and assert that it "
                    "comes up, mounts its filesystem and can run a program.")
    parser.add_argument(
        "--image", default=os.path.join(repo_root, "build", "tomatos_boot.img"),
        help="the disk image to boot (default: build/tomatos_boot.img)")
    parser.add_argument(
        "--qemu", default="qemu-system-x86_64",
        help="the QEMU binary (default: qemu-system-x86_64, the one UTM uses)")
    parser.add_argument(
        "--outdir", default=None,
        help="where to write the boot log and any screenshot "
             "(default: <image dir>/smoke-test)")
    parser.add_argument(
        "--timeout", type=float, default=240.0,
        help="give up after this many seconds in total (default: 240). This is "
             "a ceiling, not a wait: everything below polls and finishes as "
             "soon as it can.")
    parser.add_argument(
        "--boot", choices=("ide", "usb"), default="ide",
        help="boot from the IDE disk (default), or from a USB stick on an "
             "xHCI controller with no IDE disk at all -- the T430's case: "
             "the kernel cannot reach the stick and runs on the boot RAM "
             "disk")
    parser.add_argument(
        "--keep", action="store_true",
        help="print the boot log even when everything passed")
    args = parser.parse_args()

    if not os.path.isfile(args.image):
        print("smoke test: no image at %s -- run \"make bootdisk\" first."
              % args.image)
        return 1

    outdir = args.outdir or os.path.join(os.path.dirname(os.path.abspath(args.image)),
                                         "smoke-test")
    # Absolute, because QEMU runs with outdir as its working directory and
    # is handed paths inside it: a relative --outdir would be looked for
    # inside itself.
    outdir = os.path.abspath(outdir)
    if not os.path.isdir(outdir):
        os.makedirs(outdir)
    log_path = os.path.join(outdir, "boot.log")
    shot_path = os.path.join(outdir, "screen.ppm")
    desktop_path = os.path.join(outdir, "desktop.png")
    terminal_path = os.path.join(outdir, "terminal.png")
    for stale in (log_path, shot_path, desktop_path, terminal_path):
        if os.path.exists(stale):
            os.unlink(stale)

    # The monitor socket does NOT go next to the log, and that is not a taste
    # decision. A Unix socket address is a fixed 108 byte field in the kernel,
    # path included, and bind() fails outright above it -- so a checkout under
    # a deep enough directory would make this test unrunnable for a reason
    # having nothing whatsoever to do with the kernel being tested. A private
    # directory under $TMPDIR keeps the path short wherever the repository
    # happens to live; it is removed again in the finally block below.
    sockdir = tempfile.mkdtemp(prefix="tomatos-smoke-")
    monitor_path = os.path.join(sockdir, "mon")

    # QEMU boots a COPY of the image, in the same private directory. The
    # steps write to the disk -- fstest leaves its directory, fetch -o its
    # page -- and the image named on the command line is the one CI uploads
    # and publishes as the release: the bytes that were built, which this
    # test is here to vouch for, not those bytes plus a test run's leftovers.
    # A second run on the same build would also find the first run's files
    # and fail where it should pass. The after_exit checks read the copy,
    # which is the disk the guest wrote.
    boot_image = os.path.join(sockdir, "boot.img")
    shutil.copyfile(args.image, boot_image)

    # The first nine arguments are, deliberately and exactly, the ones the
    # owner boots this image with in UTM on a Mac (the README's UTM section
    # has the same list). A smoke test that passed under a
    # different machine type, a different accelerator or a different amount of
    # memory would be testing a configuration nobody runs. -accel tcg is not a
    # concession to CI either: a runner has no KVM, and neither does UTM when
    # it emulates x86 on Apple silicon, so plain interpretation is the real
    # target rather than a slow substitute for one.
    #
    # The display is part of that: "-vga std" with its EDID set to 1920x1080
    # is what makes stage 2 pick the mode the desktop is designed for; left
    # alone, QEMU's std VGA asks for 1280x800. See FRAMEBUFFER_LINE.
    #
    # What follows them is the test harness and nothing else:
    #
    #   -display none      no window. The screen is still there to be
    #                      photographed through the monitor.
    #   -parallel none     the camera's aim. With -display none QEMU still
    #                      makes a text console for its default parallel port,
    #                      and screendump then photographs THAT -- a black
    #                      rectangle -- instead of the VGA screen.
    #   -serial file:      the console, mirrored out of COM1. The whole reason
    #                      this test can assert on text instead of pixels.
    #   -monitor unix:     the keyboard. Also the camera, on failure.
    #   -no-reboot         a triple fault ends the process instead of starting
    #                      the boot again. Without it a kernel that dies early
    #                      loops, the log fills with identical copies of the
    #                      same half boot, and the failure looks like a hang.
    #
    # --boot usb swaps the IDE disk for a USB stick on an xHCI controller,
    # which SeaBIOS boots from and the kernel cannot see (its USB storage
    # runs over UHCI only) -- so the kernel has nothing but the RAM disk
    # stage 2 loaded, which is the situation on real hardware.
    # The network card, named rather than left to QEMU's default -- the same
    # e1000 on the same user network, but with port forwards, which the
    # default card cannot carry: the host's ssh and sftp reach the guest's
    # sshd on 127.0.0.1:<guest_ssh_port> (v0.10), and listentest, which
    # cannot share port 22 with a running sshd, is reached on
    # 127.0.0.1:<guest_listen_port> at the guest's port 7. Forwarded
    # connections arrive from 10.0.2.2, as everything from the host does.
    guest_ssh_port = free_port()
    guest_listen_port = free_port()
    while guest_listen_port == guest_ssh_port:
        guest_listen_port = free_port()
    net_args = ["-nic", "user,model=e1000,hostfwd=tcp:127.0.0.1:%d-:22,"
                "hostfwd=tcp:127.0.0.1:%d-:7"
                % (guest_ssh_port, guest_listen_port)]

    if args.boot == "usb":
        drive_args = [
            "-device", "qemu-xhci,id=xhci",
            "-drive", "if=none,id=stick,file=%s,format=raw" % boot_image,
            "-device", "usb-storage,bus=xhci.0,drive=stick,bootindex=0",
        ]
    else:
        drive_args = [
            "-drive", "file=%s,format=raw,index=0,media=disk" % boot_image,
        ]
    argv = [
        args.qemu,
        "-machine", "pc",
        "-accel", "tcg",
    ] + drive_args + net_args + [
        "-m", "64",
        "-vga", "std",
        "-global", "VGA.xres=%d" % WANTED_MODE[0],
        "-global", "VGA.yres=%d" % WANTED_MODE[1],
        "-display", "none",
        "-parallel", "none",
        "-serial", "file:%s" % log_path,
        "-monitor", "unix:%s,server=on,wait=off" % monitor_path,
        "-no-reboot",
    ]

    # The whole command line is printed, not summarised: when this fails on a
    # runner the first question is always "what exactly was it running", and
    # the answer should be copy-pasteable into a local terminal.
    print("smoke test: %s (%.1f MB)"
          % (args.image, os.path.getsize(args.image) / (1024.0 * 1024.0)))
    print("  qemu    : %s" % " ".join(argv))
    print("  log     : %s" % log_path)

    # The servers for the network steps, before QEMU: their ports have to
    # be known before anything is typed, and a certificate that cannot be
    # made is better reported before the boot than after it.
    servers = TestServers(sockdir, guest_ssh_port, guest_listen_port)
    step_files = load_step_files()
    commands = (COMMANDS + servers.commands()
                + step_lists(step_files, "console", servers, args.boot))
    print("  servers : http on %d, %s"
          % (servers.http_port, "https on %d" % servers.tls_port
             if servers.tls_port is not None else servers.note))
    print("  ssh     : %s; the guest's port 22 is 127.0.0.1:%d, its port 7 "
          "127.0.0.1:%d"
          % ("sshd on %d" % servers.sshd.port if servers.sshd.port is not None
             else servers.sshd.note, guest_ssh_port, guest_listen_port))

    # prepare() hooks put files onto the copy before it boots (mtools). In
    # USB mode that is also a test of stage 2: a file added after the build
    # moves the end of the used data, and the RAM disk has to follow it.
    # The size and the hash are taken after them, from what QEMU will boot.
    context = StepContext(None, None, log_path, time.time(), servers, outdir)
    context.image = boot_image
    context.mode = args.boot
    for module in step_files:
        if hasattr(module, "prepare") and in_mode(module, "prepare", args.boot):
            module.prepare(context)
    wanted_kib = ramdisk_kib(boot_image)
    booted_hash = sha256_of(boot_image)
    print("  boot    : %s, RAM disk %s KiB by the FAT"
          % (args.boot, wanted_kib))

    started = time.time()
    deadline = started + args.timeout

    qemu = subprocess.Popen(argv, cwd=outdir,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    monitor = None
    try:
        monitor = Monitor(monitor_path, min(deadline, started + 30.0), qemu)
        context.monitor = monitor
        context.started = started

        def expect(what, needle, since=0):
            """Wait for one string, or fail saying which one and why.

            The failure text is assembled here so that all four ways of not
            seeing a string read the same and each says the one useful thing
            about itself. A screenshot is taken only when the guest is still
            alive to be photographed, which rules out the "gone" case; on a
            graphics-mode boot it is the only view of the screen there is,
            because the framebuffer never touches the text buffer.
            """
            outcome, log_text = wait_for(log_path, needle, deadline, qemu, since)
            if outcome == "ok":
                return log_text
            if outcome == "gone":
                reason = ("QEMU exited with status %d before %s"
                          % (qemu.returncode, what))
            else:
                if outcome == "panic":
                    reason = "the kernel panicked before %s" % what
                else:
                    reason = ("timed out after %.0f s waiting for %s (%r)"
                              % (time.time() - started, what, needle))
                monitor.screendump(shot_path)
            fail(reason, log_text, shot_path if os.path.exists(shot_path) else None)

        def expect_terminal(since):
            """The Terminal that "gui -t" opens, and its shell's prompt.

            The kernel shell prints its own prompt the moment the desktop
            has the screen, so that prompt says nothing about the Terminal:
            the one that counts is the first after the Terminal said its
            window is up -- sh's, copied to the console by "term -l".
            """
            log_text = expect("the Terminal's window (/BIN/TERM.ELF) after "
                              "\"gui -t\"", TERM_UP, since=since)
            at = log_text.index(TERM_UP, since)
            return expect("the prompt of the shell in the Terminal (sh on "
                          "a pty, copied to the console by term -l)",
                          PROMPT, since=at)

        context.expect_terminal = expect_terminal

        # --- the boot ---------------------------------------------------
        for label, needle in (("kernel banner", BANNER),
                              ("shell banner", SHELL_BANNER)):
            expect("the %s" % label, needle)
            print("  ok      : %-14s %.1f s" % (label, time.time() - started))

        text = read_log(log_path)

        # --- the screen mode --------------------------------------------
        match = FRAMEBUFFER_LINE.search(text)
        if match is None:
            fail("the kernel reports no framebuffer, so the boot chain left "
                 "the machine in text mode and there will be no desktop", text)
        mode = (int(match.group(1)), int(match.group(2)))
        if mode != WANTED_MODE:
            fail("the framebuffer is %dx%d, not %dx%d: stage 2 picks the mode "
                 "the display's EDID prefers, so either QEMU ignored the "
                 "-global VGA.xres/yres arguments or stage 2 stopped honouring "
                 "them" % (mode + WANTED_MODE), text)
        print("  ok      : %-14s %dx%d, %s bpp"
              % ("framebuffer", mode[0], mode[1], match.group(3)))

        # --- the desktop -------------------------------------------------
        #
        # The desktop ending first means it died before its first frame, or
        # never got the screen; either way there is no point in sitting out
        # the timeout for a line that is not coming. (The prompt is no sign
        # of that any more: the shell prints it as soon as the desktop has
        # the screen, which is before the desktop's first frame.)
        #
        # Searched from the shell's banner on, not from where the log ended
        # when the framebuffer was checked: the desktop can be up by then,
        # and its line would lie behind the mark and never be found -- a
        # 300 s wait for a line already written, seen once in CI.
        mark = text.find(SHELL_BANNER)
        if mark < 0:
            mark = 0
        while True:
            text = read_log(log_path)
            if DESKTOP_UP in text[mark:]:
                break
            if TASK_ENDED.search(text, mark):
                fail("the desktop ended without having come up -- the lines "
                     "above say why", text)
            outcome, text = wait_for(log_path, DESKTOP_UP, min(deadline,
                                     time.time() + 1.0), qemu, mark)
            if outcome == "ok":
                break
            if outcome != "timeout" or time.time() >= deadline:
                expect("the desktop to come up", DESKTOP_UP, mark)
        print("  ok      : %-14s %.1f s" % ("desktop", time.time() - started))

        # Give the desktop a moment past its first frame -- it prints the line
        # before it measures itself -- and then photograph it. The picture is
        # evidence, not an assertion: CI uploads it with the log.
        time.sleep(2.0)
        if monitor.screenshot_png(desktop_path):
            print("  ok      : %-14s %s" % ("screenshot", desktop_path))
        else:
            print("  note    : %-14s QEMU could not write one" % "screenshot")

        # Escape is the window's since v0.10, so vi in the Terminal can
        # have it: pressed here it must NOT end the desktop. The desktop
        # says how many frames it drew when it ends (DESKTOP_GONE), so
        # that line not appearing within two seconds is the check.
        mark = len(read_log(log_path))
        monitor.command("sendkey esc", settle=0.1)
        time.sleep(2.0)
        if DESKTOP_GONE in read_log(log_path)[mark:]:
            fail("Escape ended the desktop; since v0.10 it belongs to the "
                 "window in front and only Ctrl+Shift+Backspace leaves",
                 read_log(log_path))
        print("  ok      : %-14s %s" % ("escape", "the desktop stayed"))

        mark = len(read_log(log_path))
        monitor.command("sendkey ctrl-shift-backspace", settle=0.1)
        text = expect("the shell prompt after Ctrl+Shift+Backspace closed "
                      "the desktop", PROMPT, since=mark)
        print("  ok      : %-14s %.1f s" % ("shell prompt", time.time() - started))

        # --- the version -------------------------------------------------
        #
        # Checked apart from the banner so that a bumped VERSION that did not
        # reach the image reads as "wrong version" rather than as "the shell
        # never started". The Makefile owns the number; if it cannot be read,
        # expected_version() says so and we check only that some version and
        # some build stamp are there at all.
        match = VERSION_LINE.search(text)
        if match is None:
            fail("the shell banner carries no version: expected a line like "
                 "\"eltomato's TomatOS 0.4 [Build 2026-09-01]\". main.c "
                 "prints TOMATOS_VERSION and TOMATOS_BUILD, and the Makefile "
                 "defines both for main.o only", text)
        got, stamp = match.group(1), match.group(2)
        wanted_version = expected_version(repo_root)
        if wanted_version is not None and got != wanted_version:
            fail("the image says version %s, the Makefile says %s -- most "
                 "likely main.o was not rebuilt after VERSION changed, since "
                 "make does not track compiler flags. \"make clean\" settles "
                 "it" % (got, wanted_version), text)
        print("  ok      : %-14s %s, built %s" % ("version", got, stamp))

        # --- the boot RAM disk ------------------------------------------
        match = RAMDISK_LINE.search(text)
        if match is None:
            fail("no \"Boot RAM disk: N KiB\" line -- stage 2 handed the "
                 "kernel no RAM disk (its own line on the screen says why: "
                 "\"skipped, not FAT16\" or \"skipped, too big\")", text)
        got_kib = int(match.group(1))
        if wanted_kib is not None and got_kib != wanted_kib:
            fail("the RAM disk is %d KiB, the FAT of the image says %d KiB: "
                 "stage 2 does not load the volume up to its last used "
                 "cluster" % (got_kib, wanted_kib), text)
        print("  ok      : %-14s %d KiB" % ("ram disk", got_kib))

        # --- the filesystem ---------------------------------------------
        match = FILESYSTEM_LINE.search(text)
        if match is None:
            fail("nothing was mounted: kernel.c printed no \"Filesystem: FAT.. "
                 "on ..\" line, so either no drive answered or the volume in "
                 "the image is not one the FAT driver recognises", text)
        wanted_dev = "ram0" if args.boot == "usb" else "hd0"
        if match.group(2) != wanted_dev:
            fail("the volume is mounted on %s, booted from %s it belongs on "
                 "%s" % (match.group(2), args.boot, wanted_dev), text)
        given = RAMDISK_GIVEN_BACK.search(text)
        if args.boot == "ide" and (given is None or given.group(1) != "hd0"):
            fail("hd0 is the boot volume, but the kernel did not say so and "
                 "give the RAM disk back -- the serial, label or size it "
                 "compares do not match", text)
        if args.boot == "usb" and given is not None:
            fail("booted from a USB stick the kernel cannot reach, yet it "
                 "found %s to be the boot volume" % given.group(1), text)
        print("  ok      : %-14s %s on %s"
              % ("filesystem", match.group(1), match.group(2)))

        # --- the address, asked for at boot -----------------------------
        text = expect("the address the DHCP task asks for at boot, before "
                      "anything was typed", AUTO_DHCP)
        print("  ok      : %-14s %s" % ("dhcp at boot", "10.0.2.15"))

        # --- and now make it do something -------------------------------
        for command, expectations in commands:
            # Everything already in the log was printed before this command was
            # typed and must not be allowed to satisfy it, so each expectation
            # is matched only against what comes after this mark.
            mark = len(text)
            monitor.type_line(command)
            for needle in expectations:
                text = expect(
                    "the output of \"%s\" at the prompt -- the system boots "
                    "but cannot run a program" % command, needle, since=mark)

            # And then wait for the prompt to come back before typing the next
            # one. Not politeness: a program's last line of output is printed
            # while it is still running, so without this the next command is
            # typed into a shell that is not at scan() and the characters sit
            # in the keyboard buffer while another task is on the CPU. That is
            # a legitimate thing for a person to do and the kernel is supposed
            # to survive it -- but it is not what this test is trying to find
            # out, and a test that quietly depends on a race is one that will
            # eventually fail for a reason that has nothing to do with the
            # commit that turned it red.
            text = expect("the prompt to come back after \"%s\"" % command,
                          PROMPT, since=mark)
            print("  ok      : %-14s %.1f s%s"
                  % ("ran \"%s\"" % command.split()[0], time.time() - started,
                     "  (%s)" % command if " " in command else ""))

        # The steps at the console that are more than a typed line. One
        # context for every hook from here on.
        context.expect = expect
        for module in step_files:
            if hasattr(module, "console_session") and \
                    in_mode(module, "console_session", args.boot):
                module.console_session(context)
        text = read_log(log_path)

        # --- the Terminal ----------------------------------------------
        #
        # The desktop again, this time with a Terminal open in front
        # ("gui -t"): /BIN/TERM.ELF, with /BIN/SH.ELF on a pseudo-terminal
        # (v0.10). Every key below goes to the desktop, which hands it to the
        # Terminal's window, which writes it to the pty; every line asserted
        # on is what the shell and its programs wrote to the pty, which the
        # Terminal started with -l copies to the console and so to COM1. The
        # screenshot is the evidence that the window shows it.
        mark = len(text)
        monitor.type_line("gui -t")
        expect("the desktop to come up again for the Terminal", DESKTOP_UP,
               since=mark)
        expect("the kernel shell's prompt beside the desktop -- run_wait() "
               "lets a program that has the screen run on its own",
               PROMPT, since=mark)
        text = expect_terminal(mark)
        print("  ok      : %-14s %.1f s" % ("gui -t", time.time() - started))

        # The window reads the console on the desktop's next turn; a moment
        # for it, so that the first key is not typed at a window that is
        # still being drawn.
        time.sleep(1.0)

        for command, expectations in (TERMINAL_COMMANDS + step_lists(
                step_files, "terminal", servers, args.boot)):
            mark = len(text)
            monitor.type_line(command)
            for needle in expectations:
                text = expect("the output of \"%s\" typed into the Terminal"
                              % command, needle, since=mark)
            text = expect("the prompt to come back in the Terminal after "
                          "\"%s\"" % command, PROMPT, since=mark)
            print("  ok      : %-14s %.1f s"
                  % ("term \"%s\"" % command, time.time() - started))

        for module in step_files:
            if hasattr(module, "desktop") and \
                    in_mode(module, "desktop", args.boot):
                module.desktop(context)
        text = read_log(log_path)

        # Ctrl+C: a fetch from a server that takes the request and never
        # answers, which would hold the shell until fetch gave up on its own.
        # The shell must abort it and come back at once.
        mark = len(text)
        monitor.type_line("fetch 10.0.2.2 / %d" % servers.silent_port)
        text = expect("fetch to connect to the server that never answers",
                      "fetch: connected", since=mark)
        stopped = time.time()
        monitor.command("sendkey ctrl-c", settle=0.1)
        text = expect("^C in the Terminal after Ctrl+C -- the pty ends "
                      "the job in front, and sh says so (fetch has echo "
                      "off, so the pty itself does not)", "^C", since=mark)
        text = expect("the prompt after Ctrl+C stopped fetch", PROMPT,
                      since=mark)
        print("  ok      : %-14s %.1f s after the key"
              % ("ctrl+c", time.time() - stopped))

        terminal_path = os.path.join(outdir, "terminal.png")
        if monitor.screenshot_png(terminal_path):
            print("  ok      : %-14s %s" % ("screenshot", terminal_path))

        mark = len(read_log(log_path))
        monitor.command("sendkey ctrl-shift-backspace", settle=0.1)
        text = expect("the prompt on the console again after "
                      "Ctrl+Shift+Backspace closed the desktop with the "
                      "Terminal open", PROMPT, since=mark)
        print("  ok      : %-14s %.1f s" % ("console again", time.time() - started))

        # The hooks that look at the disk afterwards want the image as the
        # guest left it, so QEMU is told to quit rather than killed: "quit"
        # closes the drive, and with it whatever QEMU still had buffered.
        monitor.command("quit", settle=0.0)
        try:
            qemu.wait(timeout=10)
        except subprocess.TimeoutExpired:
            fail("QEMU did not quit when asked", read_log(log_path))

        # Booted from the stick, everything the steps wrote went to the RAM
        # disk: the stick itself must come back exactly as it went in.
        if args.boot == "usb":
            if sha256_of(boot_image) != booted_hash:
                fail("the USB stick changed during the run, although the "
                     "kernel cannot reach it and was running on ram0",
                     read_log(log_path))
            print("  ok      : %-14s %s" % ("stick intact",
                                            "nothing was written to it"))

        for module in step_files:
            if hasattr(module, "after_exit") and \
                    in_mode(module, "after_exit", args.boot):
                module.after_exit(context)

        print("")
        print("smoke test PASSED in %.1f s -- %s booted from %s into the "
              "desktop, "
              "went back to the console, mounted its filesystem, ran %s, "
              "fetched pages over HTTP%s, ran fputest, and drove the shell "
              "through the desktop's Terminal, Ctrl+C included."
              % (time.time() - started, os.path.basename(args.image),
                 "a USB stick" if args.boot == "usb" else "the IDE disk",
                 " and ".join('"%s"' % name for name, _ in COMMANDS),
                 " and HTTPS" if servers.tls_port is not None else ""))
        if servers.note:
            print("  note    : %s" % servers.note)
        if args.keep:
            print("")
            print(read_log(log_path))
        return 0

    except StepFailure as problem:
        fail(str(problem), read_log(log_path))

    except RuntimeError as problem:
        # Something went wrong with the harness rather than with the guest --
        # QEMU refused to start, the monitor never opened, a command contains a
        # character sendkey cannot type. Reported the same way as any other
        # failure, and with the log attached, because a Python traceback in the
        # middle of a CI log is a worse way to say the same thing.
        fail(str(problem), read_log(log_path))

    finally:
        # Nothing below may raise, and nothing below may block: this is the
        # only path on which the QEMU process is guaranteed to be reaped, and
        # a smoke test that leaves a guest running on a CI runner is worse
        # than one that fails.
        if monitor is not None:
            try:
                monitor.close()
            except OSError:
                pass
        if qemu.poll() is None:
            qemu.terminate()
            try:
                qemu.wait(timeout=5)
            except subprocess.TimeoutExpired:
                qemu.kill()
                try:
                    qemu.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    pass
        servers.close()
        # The host sshd's log lives in sockdir, which goes now; it is the
        # other half of every ssh step's story, so it is kept with the boot
        # log.
        sshd_log = getattr(servers.sshd, "log", None)
        if sshd_log and os.path.exists(sshd_log):
            try:
                shutil.copyfile(sshd_log, os.path.join(outdir, "sshd.log"))
            except OSError:
                pass
        shutil.rmtree(sockdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
