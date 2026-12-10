"""Smoke steps for fetch (v0.8) and its roots in files (v0.9).

The first four check what fetch shows: a chunked page over HTTP, a page
over TLS without checking the certificate (-k), the same page with the
check, and a redirect from HTTP to HTTPS.

Since v0.9 the roots a certificate is checked against are files:
/SHARE/TLS/CACERTS.PEM (Mozilla's list, shipped) and /ETC/TLS/CACERTS.PEM
(the user's own, if there is one). prepare() copies the test server's
self-made certificate into the second one on the image before it boots,
so the checked fetch has to SUCCEED -- the certificate is a root the user
added. "fetch -A /SHARE/TLS/CACERTS.PEM" then checks against the shipped
list alone, which has to fail with "not signed by any authority". Booted
from the USB stick that is also a test of stage 2: the file added after
the build has to lie inside what it loads into the RAM disk.

The others check the two things fetch does besides, both of which moved
onto newlib's calls:

  -o FILE      the body written to a file -- open() with O_EXCL, write(),
               close() -- under a long name in the root directory; then the
               same command again, which has to refuse, because fetch never
               overwrites a file (stat() finds it first). Once QEMU has
               quit, mtools reads the file back and it has to hold exactly
               the bytes the test's HTTP server serves.
  a key        fetch from the server that never answers, and a key press
               instead of Ctrl+C: the terminal is in non-canonical mode
               while fetch waits in poll() on the socket and the keyboard,
               so the key has to end the wait at once and fetch has to say
               it stopped. Ctrl+C on the same server is smoke-test.py's.

fsck.fat (zz_fsck.py) then checks the volume with the file on it.
"""

import importlib.util
import os
import shutil
import subprocess
import urllib.request

_spec = importlib.util.spec_from_file_location(
    "smoke_steps__keys", os.path.join(os.path.dirname(__file__), "_keys.py"))
keys = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(keys)

# Lower case and too long for 8.3, so fetch creates it with a long name.
SAVED_NAME = "fetch-page.txt"

# The test page is 120 lines of "line N of the smoke test page\n".
PAGE_BYTES = 3732


def console(servers):
    last = servers.page_last
    steps = [
        ("fetch http://10.0.2.2:%d/chunked" % servers.http_port,
         ["HTTP/1.1 200 OK", last, "(chunked)"]),
    ]
    if servers.tls_port is not None:
        steps += [
            ("fetch -k https://10.0.2.2:%d/page" % servers.tls_port,
             ["TLS 1.2", "HTTP/1.1 200 OK", last]),
            ("fetch https://10.0.2.2:%d/page" % servers.tls_port,
             ["certificate verified for", "HTTP/1.1 200 OK", last]),
            ("fetch -k http://10.0.2.2:%d/redir" % servers.http_port,
             ["302 -- following it to https://", last, "1 redirect"]),
        ]

    command = "fetch -o /%s http://10.0.2.2:%d/page" % (SAVED_NAME,
                                                        servers.http_port)
    return steps + [
        (command, ["HTTP/1.1 200 OK",
                   "%d bytes saved to /%s" % (PAGE_BYTES, SAVED_NAME)]),
        (command, ["/%s is already there (%d bytes)" % (SAVED_NAME,
                                                        PAGE_BYTES)]),
    ]


def _mtools(ctx, tool, *args):
    env = dict(os.environ)
    env["MTOOLS_SKIP_CHECK"] = "1"
    return subprocess.run([tool, "-i", ctx.image] + list(args),
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          env=env)


def prepare(ctx):
    """The test server's certificate as the user's own root."""
    cert = ctx.servers.cert_path
    if cert is None:
        return
    mmd, mcopy = shutil.which("mmd"), shutil.which("mcopy")
    if mmd is None or mcopy is None:
        raise ctx.failure("no mmd/mcopy on the PATH (mtools) -- the test "
                          "certificate cannot be put on the image")
    _mtools(ctx, mmd, "::/ETC/TLS")      # fails harmlessly if it is there
    result = _mtools(ctx, mcopy, "-o", cert, "::/ETC/TLS/CACERTS.PEM")
    if result.returncode != 0:
        raise ctx.failure("mcopy of the test certificate to "
                          "/ETC/TLS/CACERTS.PEM failed:\n"
                          + result.stdout.decode("utf-8", "replace"))
    print("  prepare : the test certificate is /ETC/TLS/CACERTS.PEM")


def console_session(ctx):
    if ctx.servers.tls_port is not None:
        # Typed by _keys, because the harness's own typing has no capitals.
        keys.run(ctx, "fetch -A /SHARE/TLS/CACERTS.PEM https://10.0.2.2:%d/page"
                 % ctx.servers.tls_port, ["not signed by any authority"])
        ctx.report("fetch -A", "the shipped roots alone refuse the test server")

    mark = ctx.mark()
    ctx.monitor.type_line("fetch 10.0.2.2 / %d" % ctx.servers.silent_port)
    ctx.expect("fetch to connect to the server that never answers",
               "fetch: connected", since=mark)
    ctx.monitor.command("sendkey q", settle=0.1)
    ctx.expect("fetch to stop at a key press",
               "fetch: stopped by a key press", since=mark)
    ctx.expect("the prompt after a key stopped fetch", ctx.prompt,
               since=mark)
    ctx.report("fetch key", "a key stopped the transfer")


# Reads back what the guest wrote, which booted from the USB stick went to the
# RAM disk and is gone once QEMU quits.
AFTER_EXIT_MODES = ("ide",)


def after_exit(ctx):
    mtype = shutil.which("mtype")
    if mtype is None:
        print("  note    : no mtype on the PATH (mtools) -- the page fetch "
              "saved was not read back")
        return

    env = dict(os.environ)
    env["MTOOLS_SKIP_CHECK"] = "1"
    result = subprocess.run([mtype, "-i", ctx.image, "::/" + SAVED_NAME],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env=env)
    saved = result.stdout

    url = "http://127.0.0.1:%d/page" % ctx.servers.http_port
    with urllib.request.urlopen(url, timeout=10) as reply:
        served = reply.read()

    if result.returncode != 0 or saved != served:
        raise ctx.failure("mtype of /%s gave %d bytes%s, the server serves "
                          "%d -- fetch -o did not save the page as it came"
                          % (SAVED_NAME, len(saved),
                             " (exit %d)" % result.returncode
                             if result.returncode != 0 else "",
                             len(served)))
    ctx.report("fetch -o", "mtype reads the %d bytes back" % len(saved))
