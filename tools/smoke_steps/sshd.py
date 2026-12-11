"""Smoke steps for SSH's server side and SFTP (v0.10).

The guest's sshd, started at boot, is logged into from the host with
OpenSSH -- ssh, sftp and scp, run by servers.guest_ssh() through QEMU's
forward of 127.0.0.1:<servers.guest_ssh_port> to the guest's port 22 --
and the guest's own sftp client fetches a file from the host's sshd.

  prepare()     "sshd = off" in /ETC/SYSTEM.CFG becomes "sshd = on" (in
                place: config.py counts the file's lines), the test run's
                client key goes into /ETC/SSH/AUTHKEYS, and the guest's
                sftp client gets a batch file, /ETC/SSH/SFTPB, that fetches
                a random file from the host (sftpsrc.bin in the outdir).
  boot          the kernel started sshd ("sshd: started at boot"), which
                made a host key -- on the RAM disk of a USB boot it says
                that it will be a new one every boot -- logged its
                fingerprint and listens on 10.0.2.15. The fingerprint is
                the one ssh-keyscan gets from the forward.
  sshd -P       typed at the console: the password twice, not echoed; the
                hash goes into /ETC/SSH/SSHD.CFG. A fixed password,
                PASSWORD below -- the hash is made by the guest, so the
                host needs no Argon2 of its own.
  key login     "ls /BIN" lists SH.ELF, "uname -a" says TomatOS, a command
                line with a failing ls ends with "exit 3": ssh exits 3,
                stdout and stderr both arrive. A pipeline inside the
                guest's sh.
  password      sshpass with PASSWORD logs in; three wrong passwords (an
                SSH_ASKPASS script, with ssh willing to try six times) end
                in "Too many authentication failures" from the server.
  sftp -b       puts a 300 KB random file, lists it, gets it back (equal
                SHA-256), renames and removes it, makes and removes a
                directory.
  scp           the same file up and down again (SFTP underneath, OpenSSH
                9.0 and later).
  pty           ssh -tt with "echo hi; exit" on stdin: the shell on a
                pseudo-terminal prints hi and the session ends with it.
  sftp client   the guest's sftp runs the batch file against the host's
                sshd; the host then fetches the file back from the guest
                with its sftp and compares it with the original.

Skipped, with a note, when the harness has no OpenSSH (servers.sshd.port
is None). The password steps need sshpass, and are skipped without it.
"""

import hashlib
import importlib.util
import os
import re
import shutil
import subprocess
import time

_spec = importlib.util.spec_from_file_location(
    "smoke_steps__keys", os.path.join(os.path.dirname(__file__), "_keys.py"))
keys = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(keys)

CONFIG = "/ETC/SYSTEM.CFG"
USER = "tomatos"
TARGET = USER + "@127.0.0.1"
# Typed at the console with sendkey: lower case and digits only.
PASSWORD = "smokepass7"
RANDOM_SIZE = 300000


def _mtools(ctx, tool, *args):
    env = dict(os.environ)
    env["MTOOLS_SKIP_CHECK"] = "1"
    result = subprocess.run([tool, "-i", ctx.image] + list(args),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env=env)
    return result.returncode, result.stdout.decode("utf-8", "replace")


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def prepare(ctx):
    sshd = ctx.servers.sshd
    ctx.sshd_skip = sshd.port is None
    if ctx.sshd_skip:
        print("  prepare : no sshd steps -- %s" % sshd.note)
        return
    mtype, mcopy = shutil.which("mtype"), shutil.which("mcopy")
    if mtype is None or mcopy is None:
        raise ctx.failure("no mtype/mcopy on the PATH (mtools) -- sshd "
                          "cannot be switched on in the image")

    rc, text = _mtools(ctx, mtype, "::" + CONFIG)
    if rc != 0:
        raise ctx.failure("mtype %s failed:\n%s" % (CONFIG, text))
    lines = text.splitlines()
    if "sshd = off" in lines:
        lines[lines.index("sshd = off")] = "sshd = on"
    else:
        lines.append("sshd = on")
    path = os.path.join(ctx.outdir, "SYSTEM.CFG.sshd")
    with open(path, "w") as handle:
        handle.write("\n".join(lines) + "\n")

    # The file the guest's sftp fetches from the host, and its batch.
    ctx.sshd_hostfile = os.path.join(ctx.outdir, "sftpsrc.bin")
    data = os.urandom(100000)
    with open(ctx.sshd_hostfile, "wb") as handle:
        handle.write(data)
    ctx.sshd_hostfile_sha = _sha(data)
    batch = os.path.join(ctx.outdir, "SFTPB")
    with open(batch, "w") as handle:
        handle.write("pwd\n"
                     "get \"%s\" /HOSTGET.BIN\n"
                     "ls -l \"%s\"\n"
                     "lpwd\n" % (ctx.sshd_hostfile, ctx.outdir))

    for src, dst in ((path, CONFIG),
                     (sshd.client_key + ".pub", "/ETC/SSH/AUTHKEYS"),
                     (batch, "/ETC/SSH/SFTPB")):
        rc, out = _mtools(ctx, mcopy, "-o", src, "::" + dst)
        if rc != 0:
            raise ctx.failure("mcopy to %s failed:\n%s" % (dst, out))
    ctx.sshd_sshpass = shutil.which("sshpass") is not None
    print("  prepare : sshd = on, the client key in /ETC/SSH/AUTHKEYS, an "
          "sftp batch as /ETC/SSH/SFTPB")


def _run(ctx, argv, what, wanted_rc=0, needles=(), program="ssh",
         password=None, stdin=None, timeout=90):
    result = ctx.servers.guest_ssh(argv, key=None if password else
                                   ctx.servers.sshd.client_key,
                                   password=password, program=program,
                                   stdin=stdin, timeout=timeout)
    out = result.stdout.decode("utf-8", "replace").replace("\r", "")
    if result.returncode != wanted_rc:
        raise ctx.failure("%s: %s exited with %s, not %s:\n%s"
                          % (what, program, result.returncode, wanted_rc, out))
    for needle in needles:
        if needle not in out:
            raise ctx.failure("%s: %r is not in what %s printed:\n%s"
                              % (what, needle, program, out))
    return out


def _openssh_version():
    out = subprocess.run(["ssh", "-V"], stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT)
    return out.stdout.decode("utf-8", "replace").strip().split(",")[0]


def console_session(ctx):
    if getattr(ctx, "sshd_skip", True):
        print("  note    : %-14s %s" % ("sshd", ctx.servers.sshd.note))
        return
    servers = ctx.servers

    # --- the boot ----------------------------------------------------
    ctx.expect("the kernel to start sshd (\"sshd = on\")",
               "sshd: started at boot")
    if ctx.mode == "usb":
        ctx.expect("sshd to say its key is new every boot on the RAM disk",
                   "on the boot RAM disk, so a new one every boot")
    match = ctx.wait_line("sshd to log its host key's fingerprint",
                          r"sshd: host key ED25519 (SHA256:[A-Za-z0-9+/]{43})")
    logged_fp = match.group(1)
    ctx.expect("sshd to listen once DHCP gave the address",
               "sshd: listening on 10.0.2.15 port 22")
    scan = subprocess.run(["ssh-keyscan", "-t", "ed25519", "-p",
                           str(servers.guest_ssh_port), "127.0.0.1"],
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                          timeout=60)
    shown = subprocess.run(["ssh-keygen", "-l", "-f", "-"], input=scan.stdout,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    text = shown.stdout.decode("utf-8", "replace")
    if logged_fp not in text:
        raise ctx.failure("the host key sshd logged (%s) is not the one "
                          "ssh-keyscan gets from it:\n%s" % (logged_fp, text))
    ctx.report("sshd boot", "%s, listening on 10.0.2.15:22" % logged_fp)

    # --- sshd -P at the console --------------------------------------
    mark = ctx.mark()
    keys.type_line(ctx, "sshd -P")
    ctx.expect("sshd -P to ask for the password", "New password:", since=mark)
    keys.type_line(ctx, PASSWORD)
    ctx.expect("sshd -P to ask for it again", "Again:", since=mark)
    keys.type_line(ctx, PASSWORD)
    ctx.expect("sshd -P to write the hash",
               "sshd: password for %s set in /ETC/SSH/SSHD.CFG" % USER,
               since=mark)
    ctx.expect("the prompt after sshd -P", ctx.prompt, since=mark)
    with open(ctx.log_path, "rb") as handle:
        typed = handle.read().decode("utf-8", "replace")[mark:]
    if PASSWORD in typed:
        raise ctx.failure("sshd -P echoed the password:\n" + typed)
    ctx.report("sshd -P", "asked twice, not echoed")

    # --- logging in with the key -------------------------------------
    version = _openssh_version()
    _run(ctx, [TARGET, "ls /BIN"], "ls /BIN over ssh", needles=["SH.ELF"])
    _run(ctx, [TARGET, "uname -a"], "uname -a over ssh", needles=["TomatOS"])
    out = _run(ctx, [TARGET, "ls /NOPE; echo out; exit 3"],
               "a command line that ends with exit 3", wanted_rc=3,
               needles=["No such file", "out"])
    _run(ctx, [TARGET, "echo piped | cat"], "a pipeline in the guest's sh",
         needles=["piped"])
    ctx.report("ssh key", "%s: ls, uname, exit 3, a pipeline" % version)

    # --- passwords ---------------------------------------------------
    if ctx.sshd_sshpass:
        _run(ctx, [TARGET, "echo password-ok"], "a password login",
             password=PASSWORD, needles=["password-ok"])
        askpass = os.path.join(ctx.outdir, "askpass.sh")
        with open(askpass, "w") as handle:
            handle.write("#!/bin/sh\necho not-the-password\n")
        os.chmod(askpass, 0o755)
        env = dict(os.environ, SSH_ASKPASS=askpass,
                   SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
        mark = ctx.mark()
        result = subprocess.run(
            ["ssh", "-p", str(servers.guest_ssh_port),
             "-o", "StrictHostKeyChecking=no",
             "-o", "UserKnownHostsFile=/dev/null",
             "-o", "PubkeyAuthentication=no",
             "-o", "PreferredAuthentications=password",
             "-o", "NumberOfPasswordPrompts=6", TARGET, "echo in"],
            env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, timeout=90)
        out = result.stdout.decode("utf-8", "replace")
        if result.returncode != 255 or \
                "Too many authentication failures" not in out or \
                out.count("Permission denied") != 3:
            raise ctx.failure("three wrong passwords should end the "
                              "connection (ssh exit %d):\n%s"
                              % (result.returncode, out))
        ctx.expect("sshd to log the third wrong password",
                   "wrong password for %s (3 of 3)" % USER, since=mark)
        ctx.report("ssh password", "the right one in, three wrong ones out")
    else:
        print("  note    : %-14s no sshpass on this machine" % "ssh password")

    # --- sftp and scp ------------------------------------------------
    data = os.urandom(RANDOM_SIZE)
    local = os.path.join(ctx.outdir, "sftp-up.bin")
    back = os.path.join(ctx.outdir, "sftp-back.bin")
    with open(local, "wb") as handle:
        handle.write(data)
    batch = os.path.join(ctx.outdir, "sftp-batch")
    with open(batch, "w") as handle:
        handle.write("put %s /RANDOM.BIN\n"
                     "ls -l /\n"
                     "get /RANDOM.BIN %s\n"
                     "rename /RANDOM.BIN /RANDOM2.BIN\n"
                     "ls /\n"
                     "rm /RANDOM2.BIN\n"
                     "mkdir /SFTPDIR\n"
                     "cd /SFTPDIR\n"
                     "pwd\n"
                     "cd /\n"
                     "rmdir /SFTPDIR\n" % (local, back))
    started = time.time()
    out = _run(ctx, ["-b", batch, TARGET], "sftp -b against the guest",
               program="sftp", timeout=240,
               needles=["RANDOM.BIN", "RANDOM2.BIN",
                        "Remote working directory: /SFTPDIR"])
    if not re.search(r"-r\S+\s+1 root\s+root\s+%d .* RANDOM\.BIN" % RANDOM_SIZE,
                     out):
        raise ctx.failure("sftp's ls -l does not show RANDOM.BIN with its "
                          "size:\n" + out)
    with open(back, "rb") as handle:
        if _sha(handle.read()) != _sha(data):
            raise ctx.failure("the file sftp got back differs from the one "
                              "it put")
    ctx.report("sftp", "%d bytes up and down, equal SHA-256, %.1f s"
               % (RANDOM_SIZE, time.time() - started))

    _run(ctx, [local, TARGET + ":/SCP.BIN"], "scp to the guest",
         program="scp", timeout=240)
    scp_back = os.path.join(ctx.outdir, "scp-back.bin")
    _run(ctx, [TARGET + ":/SCP.BIN", scp_back], "scp from the guest",
         program="scp", timeout=240)
    with open(scp_back, "rb") as handle:
        if _sha(handle.read()) != _sha(data):
            raise ctx.failure("the file scp got back differs from the one "
                              "it sent")
    _run(ctx, [TARGET, "rm /SCP.BIN"], "rm over ssh")
    ctx.report("scp", "both ways, equal SHA-256")

    # --- a terminal ----------------------------------------------------
    out = _run(ctx, ["-tt", TARGET], "a shell on a pty", stdin=b"echo hi; exit\n")
    if not re.search(r"^hi$", out, re.M):
        raise ctx.failure("the shell on the pty did not print hi:\n" + out)
    ctx.report("ssh -tt", "a shell on a pty, echo hi, exit")

    # --- the guest's sftp client against the host's sshd ---------------
    if getattr(ctx, "sshc_skip", True):
        print("  note    : %-14s the ssh client steps did not run" % "sftp client")
        return
    sshd = servers.sshd
    # No "@": the German layout's AltGr+Q is not among the keys _keys.py
    # types, so the user goes in as an option, as sshc.py's -l does. No
    # StrictHostKeyChecking either: sshc.py put the host into KNOWNHST, and
    # the shell's line holds 80 characters.
    line = "sftp -b /etc/ssh/sftpb -o user=%s -P %d 10.0.2.2" % (sshd.user,
                                                              sshd.port)
    mark = ctx.mark()
    keys.type_line(ctx, line)
    for needle in ("sftp> get ", "Fetching ", "100000 bytes",
                   "sftpsrc.bin", "sftp> lpwd"):
        ctx.expect("the guest's sftp to say \"%s\"" % needle, needle,
                   since=mark)
    ctx.expect("the prompt after the guest's sftp", ctx.prompt, since=mark)
    fetched = os.path.join(ctx.outdir, "hostget-back.bin")
    _run(ctx, [TARGET + ":/HOSTGET.BIN", fetched],
         "fetching what the guest's sftp got", program="scp", timeout=240)
    with open(fetched, "rb") as handle:
        if _sha(handle.read()) != ctx.sshd_hostfile_sha:
            raise ctx.failure("the file the guest's sftp fetched from the "
                              "host differs from the original")
    ctx.report("sftp client", "the guest fetched 100000 bytes from the host")
