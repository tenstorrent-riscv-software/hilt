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

  BUILD       meson build dir with hilt.simg and platform-fw-qemu.fit (default build)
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


class Qemu:
    def __init__(self, qemu_build, workdir):
        self.out = os.path.join(workdir, "qemu-stdout.log")
        # What the console prints, from the start: nothing is kept for a pty
        # that is not open yet.
        self.console = os.path.join(workdir, "rcpu-console.log")
        args = [
            os.path.join(qemu_build, "qemu-system-riscv64"),
            "-M", "tt-atlantis,rcpu=on",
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


def strip(console):
    """The console as text: no YMODEM control bytes or carriage returns."""
    return re.sub(rb"[\x00-\x08\x0b-\x1f]", b"", console).decode("latin-1")


def run_scenario(args, workdir, fit, up=None, down=None, timeout=120, then=None):
    """Boot, send hilt.simg and then fit. Returns the console, as text.

    HILT asks for a FIT again when one is no good. Without then, the run ends
    there. With it, that file is sent then, and the run ends when HILT boots."""
    qemu = Qemu(args.qemu_build, workdir)
    master, slave = pty.openpty()
    tty.setraw(slave)
    console = b""
    sender = None
    sent_simg = sent_fit = sent_then = False
    deadline = time.time() + timeout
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
                break
    finally:
        if sender and sender.poll() is None:
            sender.kill()
        qemu.stop()
        os.close(master)
        os.close(slave)
    return strip(console)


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

    # A load address that is neither SRAM that is free nor CPL SRAM
    bad = bytearray(fit)
    bad[:total] = fit[:total].replace(struct.pack(">I", 0x20180000), struct.pack(">I", 0x30000000))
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
                    help="also repeat chunks sent to the receiver. A packet sent twice "
                    "back to back is ACKed twice if it is not thrown away, and the sender "
                    "takes that for the ACK of the next packet and falls out of step. The "
                    "receiver drains what is queued after each ACK, as lrzsz does, but "
                    "only sees what is in the 16 byte FIFO at that moment, so a few "
                    "percent of these still fail. Not run by default because of that.")
    ap.add_argument("--keep", action="store_true", help="keep the logs")
    ap.add_argument("--list", action="store_true", help="list the scenarios")
    args = ap.parse_args()

    args.simg = os.path.join(args.build, "hilt.simg")
    fit = os.path.join(args.build, "platform-fw-qemu.fit")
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
    for name, path, up, down, check in scenarios:
        if args.only and args.only not in name:
            continue
        up, down = up() if up else None, down() if down else None
        t0 = time.time()
        text = run_scenario(args, work, path, up, down,
                            then=fit if check is recovered else None)
        injected = sum(f.count for f in (up, down) if f)
        ok = check(text)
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
