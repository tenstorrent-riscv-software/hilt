#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
#
# Build an SD card image: a GPT disk with one partition for each image HILT
# boots from, and one for the U-Boot environment:
#
#     1  HILT boot stage SIMG, where the mask ROM looks for it
#     2  U-Boot environment, left empty
#     3  platform-fw FIT
#     4  ascalon-fw FIT
#
# The first argument is the HILT boot stage SIMG. The optional second and third
# arguments are the platform-fw and ascalon-fw FITs. Their partitions are
# created even when no FIT is given for them.
#
# The partition names and sizes are read from src/include/platform/layout.h,
# which the firmware is built from: <IMAGE>_SD_PARTITION and <IMAGE>_MAX_SIZE,
# and U_BOOT_ENV_SD_PARTITION and U_BOOT_ENV_MAX_SIZE.
#
#     tools/mksd.py -o build/sd.img build/hilt.simg build/platform-fw.fit
#     tools/mksd.py -o sd.img hilt.simg platform-fw.fit ascalon-fw.fit
#     tools/mksd.py -s 64M -o sd.img build/hilt.simg
#

import argparse
import os
import re
import struct
import sys
import uuid
import zlib

from cdefines import read_defines
from mknor import FDT_MAGIC, LAYOUT_HEADER, MAX_SIZES, SLOT_DEFINES, parse_size
from mksimg import SIMG_MAGIC, SIMG_PAYLOAD_HILT_BOOT, parse_simg

BLOCK_SIZE = 512

# Partitions start on a 1 MiB boundary, as partitioning tools make them.
PART_ALIGN = (1 << 20) // BLOCK_SIZE

GPT_NUM_ENTRIES = 128
GPT_ENTRY_SIZE = 128
GPT_HEADER_SIZE = 92
GPT_NAME_LEN = 36
GPT_ENTRIES_BLOCKS = GPT_NUM_ENTRIES * GPT_ENTRY_SIZE // BLOCK_SIZE

# The GUIDs are derived from names rather than random, so that the same inputs
# give the same image. HILT finds its partitions by name and the mask ROM by
# position, so the type only has to be one that nothing else lays claim to.
GUID_NAMESPACE = uuid.uuid5(
    uuid.NAMESPACE_URL, "https://github.com/tenstorrent-riscv-software/hilt")
DISK_GUID = uuid.uuid5(GUID_NAMESPACE, "sd-image")
FIRMWARE_TYPE_GUID = uuid.uuid5(GUID_NAMESPACE, "firmware-partition")

# The partition for the U-Boot environment. It holds no image, so it is not
# one of the slots that mknor knows about.
ENV_SLOT = "u-boot-env"
ENV_SIZE_DEFINE = "U_BOOT_ENV_MAX_SIZE"

DEFAULT_OUTPUT = "sd.img"
DEFAULT_SIZE = "32M"

_STRING_DEFINE_RE = re.compile(
    r'^\s*#\s*define\s+(\w+)\s+"([^"\\]*)"\s*(?:/\*.*|//.*)?$')


def read_partition_names(path: str) -> dict:
    """slot name -> GPT partition name, from the <IMAGE>_SD_PARTITION defines
    of a C header."""
    try:
        with open(path) as f:
            defines = {m[1]: m[2]
                       for m in map(_STRING_DEFINE_RE.match, f) if m}
    except OSError as e:
        sys.exit(f"mksd: {e}")

    names = {}
    for slot, image in {**SLOT_DEFINES, ENV_SLOT: "U_BOOT_ENV"}.items():
        define = f"{image}_SD_PARTITION"
        if define not in defines:
            sys.exit(f"mksd: {path}: no string #define for {define}")
        name = defines[define]
        if not name or len(name) > GPT_NAME_LEN or not name.isascii():
            sys.exit(f"mksd: {path}: {define} must be 1 to {GPT_NAME_LEN} "
                     f"ASCII characters")
        if name in names.values():
            sys.exit(f"mksd: {path}: two partitions are named {name!r}")
        names[slot] = name
    return names


def read_image(path: str) -> bytes:
    try:
        with open(path, "rb") as f:
            return f.read()
    except OSError as e:
        sys.exit(f"mksd: {e}")


def check_hilt_simg(path: str, blob: bytes) -> None:
    """Exit unless blob is a well-formed SIMG of the HILT boot stage."""
    try:
        header = parse_simg(blob)
    except ValueError as e:
        sys.exit(f"mksd: {path}: {e}")
    if header["magic"] != SIMG_MAGIC:
        sys.exit(f"mksd: {path}: not a SIMG (bad magic)")
    if not header["crc_valid"]:
        sys.exit(f"mksd: {path}: SIMG header CRC mismatch")
    if not header["length_valid"]:
        sys.exit(f"mksd: {path}: is {header['image_length']} bytes, but its "
                 f"header describes a {header['total_size']}-byte SIMG")
    if header["payload_type"] != SIMG_PAYLOAD_HILT_BOOT:
        sys.exit(f"mksd: {path}: payload type {header['payload_type']} is not "
                 f"the HILT boot stage")


def gpt_header(my_lba: int, alternate_lba: int, entries_lba: int,
               first_usable: int, last_usable: int, entries_crc: int) -> bytes:
    def pack(header_crc: int) -> bytes:
        return struct.pack(
            "<8sIIIIQQQQ16sQIII",
            b"EFI PART", 0x00010000, GPT_HEADER_SIZE, header_crc, 0,
            my_lba, alternate_lba, first_usable, last_usable,
            DISK_GUID.bytes_le, entries_lba, GPT_NUM_ENTRIES, GPT_ENTRY_SIZE,
            entries_crc)

    return pack(zlib.crc32(pack(0)))


def protective_mbr(total_blocks: int) -> bytes:
    """One partition of type 0xee covering the disk, which keeps tools that do
    not know about GPT from treating the disk as empty."""
    mbr = bytearray(BLOCK_SIZE)
    struct.pack_into("<B3sB3sII", mbr, 0x1be,
                     0x00, b"\x00\x02\x00", 0xee, b"\xff\xff\xff",
                     1, min(total_blocks - 1, 0xffffffff))
    mbr[0x1fe:0x200] = b"\x55\xaa"
    return bytes(mbr)


def build_image(size: int, parts: list) -> tuple:
    """parts: (partition name, size in bytes, contents) in partition order.
    Returns the image and the (name, first block, blocks) of each partition."""
    if size % BLOCK_SIZE:
        sys.exit(f"mksd: image size {size:#x} is not a multiple of "
                 f"{BLOCK_SIZE}")
    total = size // BLOCK_SIZE

    # Protective MBR, primary header, entries, partitions, entries, backup
    # header.
    first_usable = 2 + GPT_ENTRIES_BLOCKS
    backup_header_lba = total - 1
    backup_entries_lba = backup_header_lba - GPT_ENTRIES_BLOCKS
    last_usable = backup_entries_lba - 1

    image = bytearray(size)
    entries = bytearray(GPT_NUM_ENTRIES * GPT_ENTRY_SIZE)
    placed = []
    cursor = first_usable
    for i, (name, part_size, blob) in enumerate(parts):
        first_lba = -(-cursor // PART_ALIGN) * PART_ALIGN
        blocks = -(-part_size // BLOCK_SIZE)
        last_lba = first_lba + blocks - 1
        if last_lba > last_usable:
            sys.exit(f"mksd: the {part_size:#x}-byte {name} partition does "
                     f"not fit in a {size:#x}-byte image")
        struct.pack_into(
            "<16s16sQQQ72s", entries, i * GPT_ENTRY_SIZE,
            FIRMWARE_TYPE_GUID.bytes_le,
            uuid.uuid5(GUID_NAMESPACE, f"partition/{name}").bytes_le,
            first_lba, last_lba, 0, name.encode("utf-16-le"))
        offset = first_lba * BLOCK_SIZE
        image[offset:offset + len(blob)] = blob
        placed.append((name, first_lba, blocks))
        cursor = last_lba + 1

    entries_crc = zlib.crc32(entries)
    image[0:BLOCK_SIZE] = protective_mbr(total)
    image[BLOCK_SIZE:BLOCK_SIZE + GPT_HEADER_SIZE] = gpt_header(
        1, backup_header_lba, 2, first_usable, last_usable, entries_crc)
    image[2 * BLOCK_SIZE:2 * BLOCK_SIZE + len(entries)] = entries
    offset = backup_entries_lba * BLOCK_SIZE
    image[offset:offset + len(entries)] = entries
    offset = backup_header_lba * BLOCK_SIZE
    image[offset:offset + GPT_HEADER_SIZE] = gpt_header(
        backup_header_lba, 1, backup_entries_lba, first_usable, last_usable,
        entries_crc)
    return bytes(image), placed


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="mksd.py",
        description="Build a GPT SD card image with a partition for the HILT "
                    "boot stage SIMG, one for the U-Boot environment and one "
                    "each for the platform-fw and ascalon-fw FITs.")
    parser.add_argument("simg", metavar="SIMG",
                        help="HILT boot stage SIMG, for the first partition")
    parser.add_argument("platform_fw", nargs="?", metavar="PLATFORM_FW_FIT",
                        help="platform-fw FIT to place in its partition")
    parser.add_argument("ascalon_fw", nargs="?", metavar="ASCALON_FW_FIT",
                        help="ascalon-fw FIT to place in its partition")
    parser.add_argument("-s", "--size", type=parse_size, default=DEFAULT_SIZE,
                        metavar="SIZE",
                        help="image size in bytes, decimal or 0x/0o/0b "
                             "prefixed, optional K/M/G suffix. QEMU wants a "
                             f"power of two (default: {DEFAULT_SIZE})")
    parser.add_argument("-o", "--output", default=DEFAULT_OUTPUT, metavar="FILE",
                        help="output image (default: %(default)s)")
    args = parser.parse_args(argv)

    names = read_partition_names(LAYOUT_HEADER)
    sizes = dict(MAX_SIZES)
    try:
        sizes[ENV_SLOT] = read_defines(LAYOUT_HEADER).get(ENV_SIZE_DEFINE)
    except OSError as e:
        sys.exit(f"mksd: {e}")
    if not sizes[ENV_SLOT]:
        sys.exit(f"mksd: {LAYOUT_HEADER}: no integer #define for "
                 f"{ENV_SIZE_DEFINE}")

    # The mask ROM takes the first partition to be the HILT boot stage.
    parts = []
    files = {}
    for slot, path in (("hilt-boot", args.simg),
                       (ENV_SLOT, None),
                       ("platform-fw", args.platform_fw),
                       ("ascalon-fw", args.ascalon_fw)):
        blob = b""
        if path is not None:
            blob = read_image(path)
            if slot == "hilt-boot":
                check_hilt_simg(path, blob)
            elif not blob.startswith(FDT_MAGIC):
                sys.exit(f"mksd: {path}: not a FIT (bad magic)")
            if len(blob) > sizes[slot]:
                sys.exit(f"mksd: {path} is {len(blob)} bytes, larger than the "
                         f"{sizes[slot]:#x}-byte {names[slot]} partition")
            files[names[slot]] = (os.path.basename(path), len(blob))
        parts.append((names[slot], sizes[slot], blob))

    image, placed = build_image(args.size, parts)

    for i, (name, first_lba, blocks) in enumerate(placed, start=1):
        base, length = files.get(name, ("empty", 0))
        print(f"  {i}: {name} @ block {first_lba}, {blocks} blocks: {base}"
              + (f", {length} bytes" if name in files else ""))

    try:
        with open(args.output, "wb") as f:
            f.write(image)
    except OSError as e:
        sys.exit(f"mksd: {e}")
    print(f"{args.output}: {args.size:#x}-byte SD card image, "
          f"{len(placed)} partition(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
