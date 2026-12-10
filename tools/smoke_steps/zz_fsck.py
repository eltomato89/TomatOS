"""The filesystem the guest leaves behind, checked by somebody else's tool.

The kernel creates, writes, renames and deletes on the FAT volume during the
smoke test, and every one of those is a sequence of sector writes that has to
leave the volume consistent between any two of them -- the ordering rules at
the top of src/fs/fat.c. A FAT driver that checks its own work would share
its own misunderstandings, so the image is handed to fsck.fat from
dosfstools once QEMU has quit, read-only (-n): it knows nothing of TomatOS and
complains about anything a DOS, Windows or Linux would trip over -- lost
clusters, cross-linked chains, a size that disagrees with its chain, long
name entries whose checksum matches no short entry.

Named zz_ so it runs after every other step file's after_exit(), whatever
those leave on the disk. Without fsck.fat on the PATH it says so and checks
nothing, rather than failing on a missing tool.
"""

import shutil
import subprocess


def after_exit(ctx):
    tool = shutil.which("fsck.fat") or shutil.which("dosfsck")
    if tool is None:
        print("  note    : no fsck.fat on the PATH (dosfstools) -- the "
              "filesystem the guest left behind was not checked")
        return
    result = subprocess.run([tool, "-n", "-v", ctx.image],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            universal_newlines=True)
    if result.returncode != 0:
        # The step framework turns this into a failure with the log; the
        # tool's own words go in front, because they are the useful part.
        print(result.stdout)
        raise ctx.failure("fsck.fat found problems on %s (exit status %d) "
                          "-- its report is above"
                          % (ctx.image, result.returncode))
    ctx.report("fsck.fat", "the volume is consistent")
