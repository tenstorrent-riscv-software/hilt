#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
"""
Fault injection test of the FIT HILT takes over the UART, in QEMU.

QEMU runs the stock ZSBL in UART boot mode. This sends it hilt.simg over its
console UART with lrzsz `sb`, as ZSBL expects, and then, once the HILT stage
it started waits for a FIT, the platform firmware FIT. A proxy sits between `sb`
and the console pty and, while the FIT is sent, drops, corrupts and duplicates
bytes in either direction. The receiver and `sb` have to recover with
retransmissions, and the images still have to land and hash correctly.

Other scenarios send damaged FITs, or stop sending, and check that HILT refuses
them and does not hand off.

  BUILD       meson build dir with hilt.simg and platform-fw.fit (default build)
  QEMU_BUILD  dir with qemu-system-riscv64 (default ~/repos/tt-qemu/build)
  SB          the YMODEM sender (default sb)
"""

import argparse
import os
import pty
import random
import re
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import time
import tty

PROMPT_ZSBL = b"waiting for FSBL"
PROMPT_FIT = b"waiting for the FIT"
DONE = (b"HILT: complete",)
RETRY = b"send it again"


class Faults:
    """Per byte probabilities of dropping and corrupting, per chunk of repeating."""

    def __init__(self, seed, drop=0.0, flip=0.0, dup=0.0, cut_after=None):
        self.rng = random.Random(seed)
        self.drop, self.flip, self.dup, self.cut_after = drop, flip, dup, cut_after
        self.count = 0  # faults injected
        self.sent = 0   # bytes that went through

    def apply(self, data):
        out = bytearray()
        for b in data:
            if self.cut_after is not None and self.sent >= self.cut_after:
                self.count += 1  # the line is dead
                continue
            self.sent += 1
            r = self.rng.random()
            if r < self.drop:
                self.count += 1
            elif r < self.drop + self.flip:
                self.count += 1
                out.append(b ^ self.rng.randrange(1, 256))
            else:
                out.append(b)
        out = bytes(out)
        if out and self.dup and self.rng.random() < self.dup:
            self.count += 1
            out += out
        return out


def pll_no_lock(qemu_bin):
    """The option that keeps HILT at 24 MHz, if this QEMU has it.

    HILT sets the timer to 600 MHz once the PLL has locked, but QEMU's cycle
    counter stays at 24 MHz, so the delays and timeouts of the boot take about
    25 times as long as on the hardware. A QEMU with the pll-no-lock property of
    the PRCM can be told the PLL never locks. One without it does not take the
    option, so it is only given to one that has it."""
    with open(qemu_bin, "rb") as f:
        if b"pll-no-lock" in f.read():
            return ["-global", "driver=tt.atlantis.prcm.rcpu,property=pll-no-lock,value=true"]
    return []


class Qemu:
    def __init__(self, qemu_build, workdir):
        self.out = os.path.join(workdir, "qemu-stdout.log")
        # What the console prints, from the start: nothing is kept for a pty
        # that is not open yet.
        self.console = os.path.join(workdir, "rcpu-console.log")
        qemu_bin = os.path.join(qemu_build, "qemu-system-riscv64")
        pll = pll_no_lock(qemu_bin)
        # Without the option the timeouts of HILT take 25 times as long
        self.slow = not pll
        args = [
            qemu_bin,
            "-M", "tt-atlantis,rcpu=on",
            *pll,
            "-global", "driver=tt.atlantis.prcm.rcpu,property=boot-mode,value=uart",
            "-display", "none",
            "-serial", "file:" + os.path.join(workdir, "asc-console.log"),
            "-chardev", "pty,id=rcpu,logfile=" + self.console,
            "-serial", "chardev:rcpu",
            "-L", qemu_build, "-L", os.path.join(qemu_build, "share/qemu"),
            "-monitor", "none",
        ]
        self.log = open(self.out, "wb")
        self.proc = subprocess.Popen(args, stdout=self.log, stderr=subprocess.STDOUT)
        path = None
        for _ in range(100):
            m = re.search(rb"redirected to (/dev/pts/\d+)", open(self.out, "rb").read())
            if m:
                path = m.group(1).decode()
                break
            time.sleep(0.1)
        if not path:
            self.stop()
            raise RuntimeError("QEMU did not report its console pty")
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd)

    def stop(self):
        self.proc.kill()
        self.proc.wait()
        self.log.close()
        if hasattr(self, "fd"):
            os.close(self.fd)


# How long, once HILT is done, a sender that has to finish is given to do so
SENDER_GRACE = 30


def strip(console):
    """The console as text: no YMODEM control bytes or carriage returns."""
    return re.sub(rb"[\x00-\x08\x0b-\x1f]", b"", console).decode("latin-1")


def run_scenario(args, workdir, fit, up=None, down=None, timeout=120, then=None,
                 wait_sender=False):
    """Boot, send hilt.simg and then fit. Returns the console, as text, and the
    exit status of the sender of the last file, None if it had to be killed.

    HILT asks for a FIT again when one is no good. Without then, the run ends
    there. With it, that file is sent then, and the run ends when HILT boots.
    With wait_sender the run also waits, for a while, for the sender to finish:
    HILT handing off is not enough when the sender never got the last ACK."""
    qemu = Qemu(args.qemu_build, workdir)
    master, slave = pty.openpty()
    tty.setraw(slave)
    console = b""
    sender = None
    sent_simg = sent_fit = sent_then = False
    # A QEMU that cannot hold HILT at 24 MHz runs its retries, one second
    # each, 25 times slower: ten of them after the sender goes quiet take over
    # four minutes.
    deadline = time.time() + timeout * (4 if qemu.slow else 1)
    end = None

    def spawn(path):
        return subprocess.Popen([args.sb, "-q", path], stdin=slave, stdout=slave,
                                stderr=subprocess.DEVNULL)

    try:
        while time.time() < deadline:
            r, _, _ = select.select([qemu.fd, master], [], [], 0.05)
            if qemu.fd in r:
                data = os.read(qemu.fd, 4096)
                if sender and sender.poll() is None:
                    if sent_fit and down:
                        data = down.apply(data)
                    if data:
                        os.write(master, data)
            if master in r:
                data = os.read(master, 4096)
                if sent_fit and up:
                    data = up.apply(data)
                if data:
                    os.write(qemu.fd, data)

            console = open(qemu.console, "rb").read()
            if not sent_simg and PROMPT_ZSBL in console:
                sender, sent_simg = spawn(args.simg), True
            elif sent_simg and not sent_fit and PROMPT_FIT in console:
                if sender.poll() is not None:  # the SIMG has been sent
                    termios.tcflush(master, termios.TCIFLUSH)
                    sender, sent_fit = spawn(fit), True
            elif (then and sent_fit and not sent_then and RETRY in console
                  and sender.poll() is not None):
                termios.tcflush(master, termios.TCIFLUSH)
                sender, sent_then = spawn(then), True
            done = DONE if then else DONE + (RETRY,)
            if any(d in console for d in done) and end is None:
                end = time.time() + 1.5  # let the last of the output arrive
            if end and time.time() > end:
                if (not wait_sender or sender is None or sender.poll() is not None
                        or time.time() > end + SENDER_GRACE):
                    break
        status = sender.poll() if sender else None
    finally:
        if sender and sender.poll() is None:
            sender.kill()
            sender.wait()
        qemu.stop()
        os.close(master)
        os.close(slave)
    return strip(console), status


def loaded(text):
    return text.count("hash ok") >= 2 and "HILT: handoff" in text and "mismatch" not in text


def refused(*messages):
    def check(text):
        return all(m in text for m in messages) and "HILT: handoff" not in text
    return check


def recovered(text):
    """A bad FIT was refused and the one sent after it was loaded."""
    first, _, rest = text.partition("send it again")
    return "HILT: handoff" not in first and loaded(rest)


def fdt_size(fit):
    return struct.unpack(">I", fit[4:8])[0]


def make_variants(src, dest):
    """Damaged copies of a FIT. Every packet of them has a good CRC."""
    fit = open(src, "rb").read()
    total = fdt_size(fit)
    paths = {}

    # An image damaged: only its hash notices
    bad = bytearray(fit)
    bad[-100] ^= 0x40
    paths["hash"] = bytes(bad)

    # A load address that is neither SRAM that is free nor CPL SRAM, in place
    # of the CPL SRAM that cpl-fw loads to
    bad = bytearray(fit)
    bad[:total] = fit[:total].replace(struct.pack(">I", 0xA2140000), struct.pack(">I", 0x30000000))
    paths["load"] = bytes(bad)

    paths["notfit"] = bytes(range(256)) * 20

    for name, data in paths.items():
        paths[name] = os.path.join(dest, name + ".fit")
        open(paths[name], "wb").write(data)
    return paths


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--build", default=os.environ.get("BUILD", "build"))
    ap.add_argument("--qemu-build",
                    default=os.environ.get("QEMU_BUILD", os.path.expanduser("~/repos/tt-qemu/build")))
    ap.add_argument("--sb", default=os.environ.get("SB", "sb"))
    ap.add_argument("--seeds", type=int, default=3, help="seeds of each fault scenario")
    ap.add_argument("--only", help="run the scenarios whose name has this in it")
    ap.add_argument("--duplicates", action="store_true",
                    help="also repeat chunks sent to the receiver, which a UART does not "
                    "do. A packet that arrives twice is ACKed twice, and the sender takes "
                    "the second ACK for the ACK of the next packet, which the receiver may "
                    "have thrown away by then, so the sender is a packet ahead for good. "
                    "The receiver cannot tell that from a retransmission after a lost ACK, "
                    "which has to be ACKed, so it gives up after its retries with a protocol "
                    "error and asks for the FIT again, which this test does not answer. "
                    "About 1 in 6 of the repeated chunk runs fail that way (7 of 40 seeds "
                    "measured), so they are not run by default.")
    ap.add_argument("--keep", action="store_true", help="keep the logs")
    ap.add_argument("--list", action="store_true", help="list the scenarios")
    args = ap.parse_args()

    args.simg = os.path.join(args.build, "hilt.simg")
    fit = os.path.join(args.build, "platform-fw.fit")
    if not args.list:
        for f in (args.simg, fit, os.path.join(args.qemu_build, "qemu-system-riscv64")):
            if not os.path.exists(f):
                sys.exit("missing: " + f)
        if not shutil.which(args.sb):
            sys.exit("missing: %s, install lrzsz or set SB" % args.sb)

    work = tempfile.mkdtemp(prefix="uart-fit-faults.")
    variants = {} if args.list else make_variants(fit, work)

    # (name, fit, up faults, down faults, check). Faults are made per seed.
    scenarios = [("clean", fit, None, None, loaded)]
    for seed in range(1, args.seeds + 1):
        s = str(seed)
        scenarios += [
            ("corrupt bytes, to the receiver, seed " + s, fit,
             lambda s=seed: Faults(s, flip=1e-4), None, loaded),
            ("dropped bytes, to the receiver, seed " + s, fit,
             lambda s=seed: Faults(s, drop=5e-5), None, loaded),
            ("corrupt and dropped replies, seed " + s, fit,
             None, lambda s=seed: Faults(s, flip=0.02, drop=0.02), loaded),
            ("everything at once, seed " + s, fit,
             lambda s=seed: Faults(s, flip=5e-5, drop=3e-5),
             lambda s=seed: Faults(s + 100, flip=0.01, drop=0.01), loaded),
        ]
        if args.duplicates:
            scenarios += [
                ("repeated chunks, to the receiver, seed " + s, fit,
                 lambda s=seed: Faults(s, dup=0.02), None, loaded),
                ("everything and repeated chunks, seed " + s, fit,
                 lambda s=seed: Faults(s, flip=5e-5, drop=3e-5, dup=0.01),
                 lambda s=seed: Faults(s + 100, flip=0.01, drop=0.01), loaded),
            ]
    scenarios += [
        ("sender goes quiet half way", fit,
         lambda: Faults(1, cut_after=30000), None,
         refused("Ymodem receive failed", "send it again")),
        ("image damaged, good packet CRCs", variants.get("hash"), None, None,
         refused("hash mismatch")),
        ("image to a load address not allowed", variants.get("load"), None, None,
         refused("is not loadable")),
        ("not a FIT", variants.get("notfit"), None, None, refused("not a FIT")),
        ("bad FIT, then a good one", variants.get("hash"), None, None, recovered),
        ("not a FIT, then a good one", variants.get("notfit"), None, None, recovered),
    ]

    if args.list:
        for name, *_ in scenarios:
            print(name)
        return 0

    failed = []
    done = 0
    for name, path, up, down, check in scenarios:
        if args.only and args.only not in name:
            continue
        up, down = up() if up else None, down() if down else None
        t0 = time.time()
        # A FIT that is loaded has to have been sent right to the end as well.
        # Not through a line that damages the replies: when the last ACK is
        # lost HILT has handed off, and the sender has nobody to retry to.
        sent = check in (loaded, recovered) and not down
        # Each scenario logs in a directory of its own, or the next one would
        # overwrite what a failure left behind.
        logdir = os.path.join(work, "s%02d" % done)
        os.mkdir(logdir)
        done += 1
        text, status = run_scenario(args, logdir, path, up, down,
                                    then=fit if check is recovered else None,
                                    wait_sender=sent)
        injected = sum(f.count for f in (up, down) if f)
        ok = check(text)
        if ok and sent and status != 0:
            ok = False
            text += "\n(the sender did not finish: status %s)" % status
        # A fault scenario that injected nothing proved nothing
        if (up or down) and not injected and not (up and up.cut_after is not None):
            ok = False
            text += "\n(no fault was injected)"
        print("%-4s %-48s %2d faults  %4.1fs" % ("PASS" if ok else "FAIL", name, injected,
                                                 time.time() - t0), flush=True)
        if not ok:
            failed.append(name)
            print("\n".join("     | " + l for l in text.splitlines()[-14:]))

    print("\n%d scenario(s) failed" % len(failed) if failed else "\nall scenarios passed")
    if args.keep or failed:
        print("logs in", work)
    else:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
