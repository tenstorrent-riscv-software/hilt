#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
#
# Access the boot settings of a HILT image: see
# src/include/platform/boot_settings.h.
#
# The image can be hilt.bin or hilt.simg.
#
# Usage:
#     tools/bsettool.py show build/hilt.simg

import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from cdefines import read_defines, read_names
from mksimg import (SIMG_HEADER_V1_SIZE, SIMG_MAGIC, SIMG_PAYLOAD_HILT_BOOT,
                    parse_simg)

INCLUDE_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "..", "src", "include", "platform")
LAYOUT_HEADER = os.path.join(INCLUDE_DIR, "layout.h")
SETTINGS_HEADER = os.path.join(INCLUDE_DIR, "boot_settings.h")
OPTIONS_HEADER = os.path.join(INCLUDE_DIR, "..", "boot_options.h")

# The start of struct boot_settings: magic, size, version, flags.
HEADER = struct.Struct("<IHHI")
FLAGS_OFFSET = 8

# The BOOT_OPTIONS_* of boot_options.h: bit -> name.
OPTIONS = {mask.bit_length() - 1: name
           for mask, name in read_names(read_defines(OPTIONS_HEADER),
                                        "BOOT_OPTIONS_").items()}

CPL_MAX_CORES = 8


def need(defines: dict, name: str, path: str) -> int:
    try:
        return defines[name]
    except KeyError:
        raise ValueError(f"{path} does not define {name}")


def describe_hz(value: int) -> str:
    return f"{value / 1e6:g} MHz"


def describe_options(options: int) -> str:
    """The names of the options that are set."""
    names = [name for bit, name in OPTIONS.items() if options >> bit & 1]
    unknown = options & ~sum(1 << bit for bit in OPTIONS)
    if unknown:
        names.append(f"unknown 0x{unknown:x}")
    return ", ".join(names) if names else "none"


def describe_fuse(fuse: int) -> str:
    """The fields of the CPL cluster fuse."""
    cores = []
    for core in range(CPL_MAX_CORES):
        field = (fuse >> (16 + 4 * core)) & 0xf
        if field & 1:
            cores.append(f"{core} (VID {field >> 1})")
    return (f"harvest strap 0x{fuse & 0xff:02x}, "
            f"cores enabled: {', '.join(cores) if cores else 'none'}")


class Field:
    """One member of struct boot_settings."""

    def __init__(self, name, bit, offset, fmt, hexadecimal=False,
                 describe=None):
        self.name = name
        self.bit = bit                # bit of its BOOT_SETTINGS_FLAGS_OVERRIDE_*
                                      # flag, None if it has none
        self.offset = offset          # from the start of the boot settings
        self.struct = struct.Struct("<" + fmt)
        self.hexadecimal = hexadecimal
        self.describe = describe

    @property
    def end(self) -> int:
        return self.offset + self.struct.size

    def format(self, value: int) -> str:
        text = f"0x{value:x}" if self.hexadecimal else str(value)
        if self.describe:
            text += f" ({self.describe(value)})"
        return text


class ImageFile:
    """A file holding the HILT image and the location of HILT within that file.

    kind is "bin" (hilt.bin) or "simg" (hilt.simg). `hilt` is the HILT image
    as it is in memory: 512 bytes of SIMG header, then the code, with the
    boot settings at RCPU_BOOT_SETTINGS_OFFSET.
    """

    def __init__(self, path: str):
        self.path = path
        with open(path, "rb") as f:
            self.data = bytearray(f.read())

        self.table_offset = need(read_defines(LAYOUT_HEADER),
                                 "RCPU_BOOT_SETTINGS_OFFSET", LAYOUT_HEADER)
        defines = read_defines(SETTINGS_HEADER)
        self.magic = need(defines, "BOOT_SETTINGS_MAGIC", SETTINGS_HEADER)
        self.version = need(defines, "BOOT_SETTINGS_VERSION", SETTINGS_HEADER)
        self.table_max = need(defines, "BOOT_SETTINGS_RESERVED_SIZE",
                              SETTINGS_HEADER)
        # The PLATFORM_* of boot_settings.h: value -> name.
        self.platforms = read_names(defines, "PLATFORM_")

        def flag(member: str) -> int:
            """The bit of the BOOT_SETTINGS_FLAGS_OVERRIDE_* of `member`."""
            mask = need(defines,
                        f"BOOT_SETTINGS_FLAGS_OVERRIDE_{member.upper()}",
                        SETTINGS_HEADER)
            return mask.bit_length() - 1

        # Keep in step with struct boot_settings in boot_settings.h. A member
        # is only ever added at the end.
        self.fields = [
            Field("platform", flag("platform"), 0x0c, "B",
                  describe=lambda value: self.platforms.get(value, "invalid")),
            Field("options", None, 0x0e, "H", hexadecimal=True,
                  describe=describe_options),
            Field("baud", flag("baud"), 0x10, "I"),
            Field("frequency", flag("frequency"), 0x14, "I",
                  describe=describe_hz),
            Field("cpl_cluster_fuse", flag("cpl_cluster_fuse"), 0x18, "Q",
                  hexadecimal=True, describe=describe_fuse),
            Field("cpl_reset_vector", flag("cpl_reset_vector"), 0x20, "Q",
                  hexadecimal=True),
        ]

        self.header = self._simg_header(self.data)
        if self.header is None:
            self.kind = "bin"
            self.hilt = self.data
        else:
            self.kind = "simg"
            if self.header["payload_type"] != SIMG_PAYLOAD_HILT_BOOT:
                raise ValueError(f"SIMG payload type "
                                 f"{self.header['payload_type']} is not "
                                 f"HILT")
            self.hilt = self.data[:self.header["signature_offset"]]

        self._check_table()

    @staticmethod
    def _simg_header(blob):
        """The header of a SIMG that `blob` starts with,
        None if there is none. hilt.bin starts with the SIMG magic too, but
        its header is a placeholder with no CRC."""
        if len(blob) < SIMG_HEADER_V1_SIZE:
            return None
        header = parse_simg(bytes(blob))
        if header["magic"] != SIMG_MAGIC or not header["crc_valid"]:
            return None
        if len(blob) < header["total_size"]:
            return None
        return header

    def _check_table(self) -> None:
        if len(self.hilt) < self.table_offset + HEADER.size:
            raise ValueError("too short to hold the boot settings")
        magic, size, version, _ = HEADER.unpack_from(self.hilt,
                                                     self.table_offset)
        if magic != self.magic:
            raise ValueError(
                f"no boot settings at offset 0x{self.table_offset:x} "
                f"(found 0x{magic:08x}, expected 0x{self.magic:08x}); "
                f"is this a HILT image?")
        # The version is a minor version: a newer one only adds members.
        if version < self.version:
            raise ValueError(f"boot settings are version {version}, older "
                             f"than version {self.version}")
        if not HEADER.size <= size <= self.table_max or \
                len(self.hilt) < self.table_offset + size:
            raise ValueError(f"boot settings have a bad size, {size} bytes")
        self.table_size = size
        self.table_version = version

    def has(self, field: Field) -> bool:
        """Is `field` in this image's boot settings?"""
        return field.end <= self.table_size

    @property
    def flags(self) -> int:
        return HEADER.unpack_from(self.hilt, self.table_offset)[3]

    def get(self, field: Field) -> int:
        return field.struct.unpack_from(self.hilt,
                                        self.table_offset + field.offset)[0]


KIND_NAMES = {
    "bin": "raw HILT binary",
    "simg": "SIMG",
}


def cmd_show(args) -> int:
    image = ImageFile(args.image)
    print(f"{args.image}: {KIND_NAMES[image.kind]}, boot settings at offset "
          f"0x{image.table_offset:x}, version {image.table_version}, "
          f"{image.table_size} bytes")
    width = max(len(field.name) for field in image.fields)
    known = 0
    for field in image.fields:
        if not image.has(field):
            print(f"  {field.name:<{width}}  not in this image")
            continue
        text = field.format(image.get(field))
        if field.bit is not None:
            known |= 1 << field.bit
            user = (image.flags >> field.bit) & 1
            text += "  [user]" if user else "  [default]"
        print(f"  {field.name:<{width}}  {text}")
    unknown = image.flags & ~known
    if unknown:
        print(f"  unknown flags: 0x{unknown:x}")
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="bsettool.py",
        description="Access the boot settings of a HILT image "
                    "(hilt.bin or hilt.simg).")
    commands = parser.add_subparsers(dest="command", required=True)

    show = commands.add_parser(
        "show", help="print every member and whether the user set it")
    show.add_argument("image", metavar="IMAGE")
    show.set_defaults(func=cmd_show)

    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (OSError, ValueError) as e:
        sys.exit(f"bsettool: {args.image}: {e}")


if __name__ == "__main__":
    sys.exit(main())
