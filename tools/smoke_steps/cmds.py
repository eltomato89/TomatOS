"""Smoke steps for the kernel shell's commands that became programs (v0.9).

Until v0.9 ps, df, lspci, lsusb, ifconfig, arp, ping, netstat and nslookup
were built into the kernel shell. They are programs in /BIN now, reading
what the kernel knows through kinfo() and changing it through kctl(), and
each is run here once, at the console, with the lines that say it read the
right record: the test's own address in ifconfig, QEMU's e1000 (8086:100e) in lspci,
the gateway in the ARP cache once ping has talked to it.

Everything stays inside QEMU's user network: ping asks the gateway, and
nslookup is asked only what needs no answer from the internet -- the
server it would ask, and an address it refuses to look up. dhcp is
servers.commands()' step ("Bound in"), and gfx the Terminal's ("the
desktop has the screen").

Then the shell's new working directory: "cd /bin" and a bare "ls" lists
/bin, because the shell hands its directory to what it starts; "cd /"
puts it back for every step after this file. And "mem -t" and "page -t",
the two self-tests that stayed in the kernel.

df is a console_session() step, because what it has to say depends on the
boot: the IDE disk is hd0, and a USB stick the kernel cannot read leaves
it on the boot RAM disk, whose line has to warn that changes are lost.

gfx is run there too: at the console it has the screen to itself, draws,
says so, is photographed (gfx.png), and gives the screen back at a key.
In the Terminal it has to refuse, which is the Terminal's own step.
"""

import os
import time


def console(servers):
    return [
        ("ps", ["PID", "PPID", "STATE", "Statusbar Update Task", "program"]),
        ("lspci", ["Slot", "8086:100e", "network"]),
        ("lsusb", ["Controllers:", "Devices:"]),
        ("ifconfig", ["eth0", "10.0.2.15", "255.255.255.0", "10.0.2.2",
                      "dhcp"]),
        ("ping -c 2 10.0.2.2", ["seq 1: reply from 10.0.2.2",
                                "seq 2: reply from 10.0.2.2",
                                "2 sent, 2 received, 0% loss"]),
        ("arp", ["Hardware address", "10.0.2.2"]),
        ("netstat", ["Active TCP connections:"]),
        ("nslookup", ["Server:  10.0.2.3"]),
        ("nslookup 10.0.2.2", ["10.0.2.2 is already an address"]),
        ("mouse", ["Mouse:", "Pointer:", "Packets:"]),
        ("uname -a", ["tomatos"]),
        ("cd /bin", []),
        ("pwd", ["/bin"]),
        ("ls", ["Directory of /bin", "HELLO.ELF", "PS.ELF", "UNAME.ELF"]),
        ("cd /", []),
        ("mem -t", ["Result: 7 of 7 checks passed"]),
        ("page -t", ["Result: 9 of 9 checks passed"]),
    ]


def console_session(ctx):
    mark = ctx.mark()
    ctx.monitor.type_line("df")
    if ctx.mode == "ide":
        ctx.expect("df to show the IDE disk mounted",
                   "Filesystem: FAT16 on hd0", since=mark)
        ctx.expect("df to list hd0 as mounted", "mounted", since=mark)
    else:
        ctx.expect("df to show the boot RAM disk mounted",
                   "Filesystem: FAT16 on ram0", since=mark)
        ctx.expect("df to warn that the RAM disk forgets",
                   "changes are lost at reboot", since=mark)
    ctx.expect("the prompt after df", ctx.prompt, since=mark)
    ctx.report("ran \"df\"", "on hd0" if ctx.mode == "ide" else "on ram0")

    mark = ctx.mark()
    ctx.monitor.type_line("gfx")
    ctx.expect("gfx to take the screen at the console and draw",
               "any key gives the screen back", since=mark)
    time.sleep(1.5)
    shot = os.path.join(ctx.outdir, "gfx.png")
    if ctx.monitor.screenshot_png(shot):
        ctx.report("screenshot", shot)
    ctx.monitor.command("sendkey q", settle=0.1)
    ctx.expect("gfx to give the screen back at a key",
               "the screen is the console's again", since=mark)
    ctx.expect("the prompt after gfx", ctx.prompt, since=mark)
    ctx.report("ran \"gfx\"", "at the console")
