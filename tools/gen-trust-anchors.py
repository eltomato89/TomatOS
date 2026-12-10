#!/usr/bin/env python3
# ============================================================================
#  TomatOS -- the certificates HTTPS trusts
#
#  WHAT THIS MAKES
#
#  sysroot/SHARE/TLS/CACERTS.PEM: the root certificates a TLS connection is
#  allowed to end in, as PEM. On the volume it is /SHARE/TLS/CACERTS.PEM,
#  which user/lib/tls/tls.c reads the first time a program checks a
#  certificate, together with /ETC/TLS/CACERTS.PEM if the user made one. A
#  program that checks a server's certificate walks the chain the server
#  sends up to one of these, and refuses the connection if it ends anywhere
#  else.
#
#  Until v0.9 this script turned the list into C (trust_anchors.c, compiled
#  into every program that spoke TLS). As a file the list can be replaced by
#  an update without rebuilding a program, and the user can add a root of
#  their own in /ETC without touching what ships.
#
#  WHERE THEY COME FROM
#
#  Mozilla's root store, the list Firefox trusts, as the curl project
#  publishes it in PEM form: https://curl.se/docs/caextract.html. That is the
#  usual source for systems without a store of their own, and its dated
#  copies never change, so the input is pinned by URL and SHA-256 below and a
#  rerun produces the same file. Moving to a newer list means changing the
#  two constants, running "make trust-anchors", and committing the result.
#
#  HOW
#
#  The download goes into a new, empty directory of its own, is checked
#  against the pinned SHA-256 there, and only a file that matches is copied
#  into the tree -- byte for byte, so that the hash in this script is the
#  hash of the committed file and anyone can check the one against the
#  other. Run with "python3 -I" (the Makefile does): nothing from the
#  current directory or the download's is imported.
#
#  WHY THE OUTPUT IS COMMITTED
#
#  For the reason tools/gen-assets.py gives for its own: a normal build then
#  needs no network, and a change to what the system trusts shows up as a
#  diff somebody can read.
# ============================================================================

import hashlib
import os
import shutil
import sys
import tempfile
import urllib.request

PEM_URL    = "https://curl.se/ca/cacert-2026-12-03.pem"
PEM_SHA256 = "e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12"
PEM_DATE   = "2026-12-03"

ROOT   = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTPUT = os.path.join(ROOT, "sysroot", "SHARE", "TLS", "CACERTS.PEM")

# A root store has well over a hundred; a file with fewer is not one.
MIN_CERTS = 50


def sha256_of(path):
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 16), b""):
            digest.update(block)
    return digest.hexdigest()


def main():
    if os.path.exists(OUTPUT) and sha256_of(OUTPUT) == PEM_SHA256:
        print("  OK      %s is the pinned list of %s"
              % (os.path.relpath(OUTPUT, ROOT), PEM_DATE))
        return

    workdir = tempfile.mkdtemp(prefix="tomatos-cacert-")
    try:
        download = os.path.join(workdir, "cacert.pem")
        print("  GET     " + PEM_URL)
        req = urllib.request.Request(PEM_URL,
                                     headers={"User-Agent": "tomatos-build"})
        with urllib.request.urlopen(req, timeout=60) as reply, \
                open(download, "wb") as f:
            shutil.copyfileobj(reply, f)

        digest = sha256_of(download)
        if digest != PEM_SHA256:
            sys.exit("ERROR: %s has SHA-256 %s, expected %s.\n"
                     "       Update PEM_SHA256 only if the pinned bundle was "
                     "changed on purpose." % (PEM_URL, digest, PEM_SHA256))

        with open(download, "rb") as f:
            count = f.read().count(b"-----BEGIN CERTIFICATE-----")
        if count < MIN_CERTS:
            sys.exit("ERROR: %d certificates in %s; that is not a root store."
                     % (count, PEM_URL))

        os.makedirs(os.path.dirname(OUTPUT), exist_ok=True)
        shutil.copyfile(download, OUTPUT)
    finally:
        shutil.rmtree(workdir, ignore_errors=True)

    print("  GEN     %s (%d roots of %s)"
          % (os.path.relpath(OUTPUT, ROOT), count, PEM_DATE))


if __name__ == "__main__":
    main()
