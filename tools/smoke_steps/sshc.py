"""Smoke steps for SSH's client side (v0.10).

sshtest checks the cryptography SSH rests on against the vectors its RFCs
publish -- Ed25519 from Monocypher so far -- before anything talks to a
real server: against one, a wrong signature, a wrong exchange hash and a
wrong cipher all look the same, "connection closed".

The harness runs an OpenSSH sshd on the host (servers.sshd) for the
guest's ssh to log into; the steps that use it come with the client.
"""


def console(servers):
    return [
        ("sshtest", ["sshtest: ed25519 signature (RFC 8032 test 1) ok",
                     "sshtest: OK"]),
    ]
