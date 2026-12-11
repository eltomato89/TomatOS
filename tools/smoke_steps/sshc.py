"""Smoke steps for SSH's client side (v0.10).

sshtest checks the cryptography SSH rests on against the vectors its RFCs
publish -- Ed25519, X25519, both packet ciphers, the exchange hash, the key
files -- before anything talks to a real server: against one, a wrong
signature, a wrong exchange hash and a wrong cipher all look the same,
"connection closed".

Then the client against the harness's OpenSSH sshd on the host
(servers.sshd, reached from the guest as 10.0.2.2), at the console:

  prepare()     copies the test run's client key onto the image as
                /ETC/SSH/ID_ED25519 and .PUB (and the .PUB once more as
                CLIENT.PUB, a name the keyboard can type: "_" is not among
                the keys _keys.py knows), and writes /ETC/SSH/WRONGKH, a
                known_hosts file that names a different key for the
                server -- the client key's public half, a valid Ed25519 key
                that is not the host's.
  first login   "ssh -v -p PORT -l USER 10.0.2.2 echo hello": the host key
                is unknown, so ssh asks; "yes" is typed, the key is added to
                /ETC/SSH/KNOWNHST, "hello" comes back, and ssh's exit status
                is 0 (-v prints it, the shell does not show statuses).
  second login  the same command again: the key is known now, so there must
                be no question.
  exit status   "exit 3" on the server makes ssh exit with 3.
  changed key   with -o UserKnownHostsFile=/ETC/SSH/WRONGKH the server's key
                does not match what the file says: the warning, "Host key
                verification failed.", and the command does not run.
  sshkeygen     makes /ETC/SSH/OTHER and .PUB; -l prints the client key's
                fingerprint exactly as the host's ssh-keygen -l does.
  wrong key     ssh -i /ETC/SSH/OTHER (a key the server does not know) ends
                with "Permission denied (publickey)." and the prompt.
  after exit    (IDE only: from the stick everything went to the RAM disk)
                KNOWNHST holds the server's host key for [10.0.2.2]:PORT,
                and OpenSSH's ssh-keygen reads the private key sshkeygen
                wrote and derives the public key the guest wrote beside it.

The whole SSH part is skipped, with a note, when the harness has no sshd
(servers.sshd.port is None); sshtest runs regardless.
"""

import importlib.util
import os
import shutil
import subprocess

_spec = importlib.util.spec_from_file_location(
    "smoke_steps__keys", os.path.join(os.path.dirname(__file__), "_keys.py"))
keys = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(keys)

QUESTION = "Are you sure you want to continue connecting (yes/no)?"


def console(servers):
    return [
        ("sshtest", ["sshtest: ed25519 signature (RFC 8032 test 1) ok",
                     "sshtest: x25519 shared secret A (RFC 7748) ok",
                     "sshtest: chacha20-poly1305@openssh.com packet ok",
                     "sshtest: aes256-gcm@openssh.com second packet ok",
                     "sshtest: fingerprint as ssh-keygen -l prints it ok",
                     "sshtest: OK"]),
    ]


def _mtools(ctx, tool, *args):
    env = dict(os.environ)
    env["MTOOLS_SKIP_CHECK"] = "1"
    result = subprocess.run([tool, "-i", ctx.image] + list(args),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env=env)
    return result.returncode, result.stdout.decode("utf-8", "replace")


def _fingerprint(path):
    """What OpenSSH's ssh-keygen -l says: "256 SHA256:... comment (ED25519)"."""
    out = subprocess.run(["ssh-keygen", "-l", "-f", path],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return out.stdout.decode("utf-8", "replace").split()[1]


def prepare(ctx):
    sshd = ctx.servers.sshd
    ctx.sshc_skip = sshd.port is None
    if ctx.sshc_skip:
        print("  prepare : no ssh client steps -- %s" % sshd.note)
        return
    mcopy = shutil.which("mcopy")
    if mcopy is None:
        raise ctx.failure("no mcopy on the PATH (mtools) -- the ssh key "
                          "cannot be put onto the image")

    with open(sshd.client_key + ".pub") as handle:
        client_pub = handle.read().split()
    wrong = os.path.join(ctx.outdir, "WRONGKH")
    with open(wrong, "w") as handle:
        handle.write("[10.0.2.2]:%d %s %s\n" % (sshd.port, client_pub[0],
                                                client_pub[1]))
    for src, dst in ((sshd.client_key, "/ETC/SSH/ID_ED25519"),
                     (sshd.client_key + ".pub", "/ETC/SSH/ID_ED25519.PUB"),
                     (sshd.client_key + ".pub", "/ETC/SSH/CLIENT.PUB"),
                     (wrong, "/ETC/SSH/WRONGKH")):
        rc, out = _mtools(ctx, mcopy, "-o", src, "::" + dst)
        if rc != 0:
            raise ctx.failure("mcopy to %s failed:\n%s" % (dst, out))
    ctx.sshc_client_fp = _fingerprint(sshd.client_key + ".pub")
    ctx.sshc_host_fp = _fingerprint(sshd.host_key + ".pub")
    print("  prepare : the client key as /ETC/SSH/ID_ED25519, a wrong "
          "known_hosts as /ETC/SSH/WRONGKH")


def _log_since(ctx, mark):
    """The log after mark, read as smoke-test.py's read_log() reads it --
    CRs taken out -- since that is what mark counts in."""
    with open(ctx.log_path, "rb") as handle:
        text = handle.read().decode("utf-8", errors="replace")
    return text.replace("\r", "")[mark:]


def _ssh(ctx, extra, command):
    sshd = ctx.servers.sshd
    return "ssh %s-p %d -l %s 10.0.2.2 %s" % (extra, sshd.port, sshd.user,
                                              command)


def console_session(ctx):
    if getattr(ctx, "sshc_skip", True):
        print("  note    : %-14s %s" % ("ssh", ctx.servers.sshd.note))
        return

    # The first login: the question, "yes", the command's output, status 0.
    line = _ssh(ctx, "-v ", "echo hello")
    mark = ctx.mark()
    keys.type_line(ctx, line)
    ctx.expect("ssh to show the unknown host key's fingerprint",
               "ED25519 key fingerprint is %s." % ctx.sshc_host_fp, since=mark)
    ctx.expect("ssh to ask about the unknown host key", QUESTION, since=mark)
    keys.type_line(ctx, "yes")
    ctx.expect("ssh to add the host key to /ETC/SSH/KNOWNHST",
               "Permanently added '[10.0.2.2]:%d' (ED25519)"
               % ctx.servers.sshd.port, since=mark)
    connected = ctx.wait_line("ssh -v to say what was negotiated",
                              r"ssh: connected to (SSH-2\.0-[^,]+), ([^\r\n]+)",
                              since=mark, seconds=120.0)
    ctx.expect("the remote echo's output", "\nhello", since=mark)
    ctx.expect("ssh's exit status 0", "ssh: exit status 0", since=mark)
    ctx.expect("the prompt after the first ssh", ctx.prompt, since=mark)
    ctx.report("ssh first", "%s: %s" % (connected.group(1), connected.group(2)))

    # The second: known now, no question.
    mark = keys.run(ctx, line, ["is known and matches the ED25519 host key",
                                "\nhello", "ssh: exit status 0"])
    text = _log_since(ctx, mark)
    if QUESTION in text:
        raise ctx.failure("ssh asked about the host key again, although the "
                          "first login added it to /ETC/SSH/KNOWNHST")
    ctx.report("ssh again", "host key remembered")

    keys.run(ctx, _ssh(ctx, "-v ", "exit 3"), ["ssh: exit status 3"])
    ctx.report("ssh status", "exit 3 on the server, 3 from ssh")

    # A known_hosts that says something else about the server.
    mark = keys.run(ctx, _ssh(ctx, "-o UserKnownHostsFile=/ETC/SSH/WRONGKH ",
                              "echo changed"),
                    ["REMOTE HOST IDENTIFICATION HAS CHANGED",
                     "Offending ED25519 key in /ETC/SSH/WRONGKH:1",
                     "Host key verification failed."])
    text = _log_since(ctx, mark)
    if "\nchanged" in text:
        raise ctx.failure("ssh ran the command although the host key did "
                          "not match the known_hosts file")
    ctx.report("ssh changed", "a different host key refused")

    # sshkeygen, and a key the server does not know.
    keys.run(ctx, "sshkeygen -f /ETC/SSH/OTHER -C other",
             ["Your public key has been saved in /ETC/SSH/OTHER.PUB",
              "The key fingerprint is:", "SHA256:"])
    # ID_ED25519.PUB again under a name without "_", which sendkey cannot
    # type on the German layout.
    keys.run(ctx, "sshkeygen -l -f /ETC/SSH/CLIENT.PUB",
             ["256 %s " % ctx.sshc_client_fp, "(ED25519)"])
    ctx.report("sshkeygen", "a new key; -l as OpenSSH prints it")
    keys.run(ctx, _ssh(ctx, "-i /ETC/SSH/OTHER -o BatchMode=yes ", "echo hello"),
             ["%s@10.0.2.2: Permission denied (publickey)."
              % ctx.servers.sshd.user])
    ctx.report("ssh wrong key", "refused, and back at the prompt")


AFTER_EXIT_MODES = ("ide",)


def after_exit(ctx):
    if getattr(ctx, "sshc_skip", True):
        return
    mtype, mcopy = shutil.which("mtype"), shutil.which("mcopy")
    if mtype is None or mcopy is None:
        print("  note    : no mtools on the PATH -- the ssh files were not "
              "read back")
        return
    sshd = ctx.servers.sshd
    with open(sshd.host_key + ".pub") as handle:
        host = handle.read().split()
    rc, text = _mtools(ctx, mtype, "::/ETC/SSH/KNOWNHST")
    want = "[10.0.2.2]:%d %s %s" % (sshd.port, host[0], host[1])
    if rc != 0 or want not in text:
        raise ctx.failure("/ETC/SSH/KNOWNHST does not hold the server's host "
                          "key (mtype exit %d):\n%s" % (rc, text))

    # The key sshkeygen wrote, read by OpenSSH.
    private = os.path.join(ctx.outdir, "OTHER")
    for name in ("OTHER", "OTHER.PUB"):
        rc, out = _mtools(ctx, mcopy, "-o", "::/ETC/SSH/" + name,
                          os.path.join(ctx.outdir, name))
        if rc != 0:
            raise ctx.failure("mcopy of /ETC/SSH/%s failed:\n%s" % (name, out))
    os.chmod(private, 0o600)
    derived = subprocess.run(["ssh-keygen", "-y", "-f", private],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    with open(private + ".PUB") as handle:
        written = handle.read().split()
    got = derived.stdout.decode("utf-8", "replace").split()
    if derived.returncode != 0 or got[:2] != written[:2]:
        raise ctx.failure("OpenSSH's ssh-keygen does not read the key "
                          "sshkeygen wrote the way the guest's .PUB says:\n"
                          "%s\n%s" % (" ".join(got), " ".join(written)))
    print("  ok      : %-14s %s" % ("ssh files", "KNOWNHST has the host key; "
                                    "ssh-keygen -y reads sshkeygen's key"))
