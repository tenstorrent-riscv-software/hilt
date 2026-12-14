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
#     tools/bset.py show build/hilt.simg

import argparse
import os
import struct
import sys

from cdefines import read_defines, read_names
from mksimg import (
    FIELD_OFFSETS,
    SIMG_HEADER_V1_SIZE,
    SIMG_MAGIC,
    SIMG_PAYLOAD_HILT_BOOT,
    parse_simg,
)

INCLUDE_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "..", "src", "include", "platform")
LAYOUT_HEADER = os.path.join(INCLUDE_DIR, "layout.h")
SETTINGS_HEADER = os.path.join(INCLUDE_DIR, "boot_settings.h")
OPTIONS_HEADER = os.path.join(INCLUDE_DIR, "..", "boot_options.h")

# The start of struct boot_settings: magic, size, version, flags.
HEADER = struct.Struct("<IHHI")
FLAGS_OFFSET = 8

CPL_MAX_CORES = 8


def need(defines: dict, name: str, path: str) -> int:
    """The value of `name`, which the header at `path` must define."""
    if name not in defines:
        raise ValueError(f"{path} does not define {name}")
    return defines[name]


def bit_number(mask: int) -> int:
    """The bit set in `mask`: 4 for BIT(4)."""
    return mask.bit_length() - 1


def override_bit(defines: dict, member: str) -> int:
    """The bit of BOOT_SETTINGS_FLAGS_OVERRIDE_<MEMBER>."""
    name = f"BOOT_SETTINGS_FLAGS_OVERRIDE_{member.upper()}"
    return bit_number(need(defines, name, SETTINGS_HEADER))


def read_options(defines: dict) -> dict:
    """The BOOT_OPTIONS_* of boot_options.h: bit -> name."""
    options = {}
    for mask, name in read_names(defines, "BOOT_OPTIONS_").items():
        options[bit_number(mask)] = name
    return options


def describe_hz(value: int) -> str:
    return f"{value / 1e6:g} MHz"


def describe_options(options: int, known: dict) -> str:
    """The names of the options that are set. `known` is bit -> name."""
    names = []
    for bit, name in known.items():
        if options & (1 << bit):
            names.append(name)
            options &= ~(1 << bit)

    # Any bit still set is not a known option.
    if options:
        names.append(f"unknown 0x{options:x}")

    if not names:
        return "none"
    return ", ".join(names)


def describe_fuse(fuse: int) -> str:
    """The fields of the CPL cluster fuse."""
    cores = []
    for core in range(CPL_MAX_CORES):
        field = (fuse >> (16 + 4 * core)) & 0xf
        if field & 1:
            cores.append(f"{core} (VID {field >> 1})")

    if cores:
        enabled = ", ".join(cores)
    else:
        enabled = "none"
    return f"harvest strap 0x{fuse & 0xff:02x}, cores enabled: {enabled}"


class Field:
    """One member of struct boot_settings.

    name:        the member's name
    bit:         the bit of its BOOT_SETTINGS_FLAGS_OVERRIDE_* flag, None if
                 it has none
    offset:      from the start of the boot settings
    fmt:         its struct format: "B", "H", "I" or "Q"
    hexadecimal: print it in hex
    describe:    a function returning text that explains a value
    """

    def __init__(self, name, bit, offset, fmt, hexadecimal=False,
                 describe=None):
        self.name = name
        self.bit = bit
        self.offset = offset
        self.struct = struct.Struct("<" + fmt)
        self.hexadecimal = hexadecimal
        self.describe = describe

    @property
    def end(self) -> int:
        return self.offset + self.struct.size

    def format(self, value: int) -> str:
        if self.hexadecimal:
            text = f"0x{value:x}"
        else:
            text = str(value)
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

        layout = read_defines(LAYOUT_HEADER)
        self.table_offset = need(layout, "RCPU_BOOT_SETTINGS_OFFSET",
                                 LAYOUT_HEADER)

        defines = read_defines(SETTINGS_HEADER)
        self.magic = need(defines, "BOOT_SETTINGS_MAGIC", SETTINGS_HEADER)
        self.version = need(defines, "BOOT_SETTINGS_VERSION", SETTINGS_HEADER)
        self.table_max = need(defines, "BOOT_SETTINGS_RESERVED_SIZE",
                              SETTINGS_HEADER)
        option_defines = read_defines(OPTIONS_HEADER)
        # The PLATFORM_* of boot_options.h: value -> name.
        self.platforms = read_names(option_defines, "PLATFORM_")
        self.options = read_options(option_defines)

        # Keep in step with struct boot_settings in boot_settings.h. A member
        # is only ever added at the end.
        self.fields = [
            Field("platform", override_bit(defines, "platform"), 0x0c, "B",
                  describe=self._describe_platform),
            Field("options", None, 0x0e, "H", hexadecimal=True,
                  describe=self._describe_options),
            Field("baud", override_bit(defines, "baud"), 0x10, "I"),
            Field("frequency", override_bit(defines, "frequency"), 0x14, "I",
                  describe=describe_hz),
            Field("cpl_cluster_fuse", override_bit(defines, "cpl_cluster_fuse"),
                  0x18, "Q", hexadecimal=True, describe=describe_fuse),
            Field("cpl_reset_vector", override_bit(defines, "cpl_reset_vector"),
                  0x20, "Q", hexadecimal=True),
        ]

        # sizeof(struct boot_settings), which ends with the last member. HILT
        # ignores smaller boot settings and boots with its defaults.
        self.min_size = self.fields[-1].end

        self.header = self._simg_header(self.data)
        if self.header is None:
            self.kind = "bin"
            self.hilt = self.data
        else:
            self.kind = "simg"
            payload_type = self.header["payload_type"]
            if payload_type != SIMG_PAYLOAD_HILT_BOOT:
                raise ValueError(f"SIMG payload type {payload_type} is not "
                                 f"HILT")
            self.hilt = self.data[:self.header["signature_offset"]]

        self._check_table()

    def _describe_platform(self, value: int) -> str:
        return self.platforms.get(value, "invalid")

    def _describe_options(self, value: int) -> str:
        return describe_options(value, self.options)

    @staticmethod
    def _simg_header(blob):
        """The header of a SIMG that `blob` starts with,
        None if there is none. hilt.bin starts with the SIMG magic too, but
        its header is the placeholder of src/arch/riscv/header.S."""
        if len(blob) < SIMG_HEADER_V1_SIZE:
            return None
        header = parse_simg(bytes(blob))
        if header["magic"] != SIMG_MAGIC:
            return None

        # The placeholder is all zeroes between the magic and the app name.
        offset, size = FIELD_OFFSETS["magic"]
        end, _ = FIELD_OFFSETS["app_name"]
        if not any(blob[offset + size:end]):
            return None

        if not header["crc_valid"]:
            raise ValueError(f"the SIMG header has a bad CRC: "
                             f"0x{header['header_crc']:08x}, expected "
                             f"0x{header['computed_crc']:08x}")
        if len(blob) < header["total_size"]:
            raise ValueError(f"the SIMG is cut short: {len(blob)} bytes, but "
                             f"its header says {header['total_size']}")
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

        if size < HEADER.size or size > self.table_max:
            raise ValueError(f"boot settings have a bad size, {size} bytes")
        if len(self.hilt) < self.table_offset + size:
            raise ValueError(f"too short to hold {size} bytes of boot "
                             f"settings")

        self.table_size = size
        self.table_version = version

    def has(self, field: Field) -> bool:
        """Is `field` in this image's boot settings?"""
        return field.end <= self.table_size

    @property
    def flags(self) -> int:
        _, _, _, flags = HEADER.unpack_from(self.hilt, self.table_offset)
        return flags

    def get(self, field: Field) -> int:
        offset = self.table_offset + field.offset
        (value,) = field.struct.unpack_from(self.hilt, offset)
        return value


KIND_NAMES = {
    "bin": "raw HILT binary",
    "simg": "SIMG",
}


def cmd_show(args) -> int:
    image = ImageFile(args.image)
    print(f"{args.image}: {KIND_NAMES[image.kind]}, boot settings at offset "
          f"0x{image.table_offset:x}, version {image.table_version}, "
          f"{image.table_size} bytes")

    width = 0
    for field in image.fields:
        width = max(width, len(field.name))

    known = 0
    for field in image.fields:
        if not image.has(field):
            print(f"  {field.name:<{width}}  not in this image")
            continue

        text = field.format(image.get(field))
        if field.bit is not None:
            known |= 1 << field.bit
            if image.flags & (1 << field.bit):
                text += "  [user]"
            else:
                text += "  [default]"
        print(f"  {field.name:<{width}}  {text}")

    unknown = image.flags & ~known
    if unknown:
        print(f"  unknown flags: 0x{unknown:x}")

    if image.table_size < image.min_size:
        print(f"warning: HILT ignores boot settings smaller than "
              f"{image.min_size} bytes and boots with its defaults")
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="bset.py",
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
        sys.exit(f"bset: {args.image}: {e}")


if __name__ == "__main__":
    sys.exit(main())
