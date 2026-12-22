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
#     tools/bset.py set build/hilt.simg baud=115200 platform=slt
#     tools/bset.py set build/hilt.simg options=no-watchdog -o new.simg

import argparse
import errno
import hashlib
import os
import shutil
import struct
import sys
import tempfile
import zlib

from cdefines import read_defines, read_names
from mksimg import (
    FIELD_OFFSETS,
    SIMG_HEADER_V1_SIZE,
    SIMG_MAGIC,
    SIMG_PAYLOAD_HILT_BOOT,
    fix_header_crc,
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
    names:       value -> name, for the names `set` accepts
    bits:        bit -> name, for a bitmask: `set` accepts a comma separated
                 list of the names
    known_only:  `set` only accepts the values in `names`, by name or number
    """

    def __init__(self, name, bit, offset, fmt, hexadecimal=False,
                 describe=None, names=None, bits=None, known_only=False):
        self.name = name
        self.bit = bit
        self.offset = offset
        self.struct = struct.Struct("<" + fmt)
        self.hexadecimal = hexadecimal
        self.describe = describe
        self.names = names or {}
        self.bits = bits or {}
        self.known_only = known_only

    @property
    def end(self) -> int:
        return self.offset + self.struct.size

    def parse(self, text: str) -> int:
        """The value `text` gives this member: a name, a comma separated list
        of bit names, or a number."""
        value = self._parse_name(text)
        if value is not None:
            return value

        value = self._parse_bit_names(text)
        if value is not None:
            return value

        value = self._parse_number(text)
        if self.known_only and value not in self.names:
            choices = []
            for known, name in self.names.items():
                choices.append(f"{name} ({known})")
            raise ValueError(f"{self.name}: {text} is not one of: "
                             f"{', '.join(choices)}")
        return value

    def _parse_name(self, text: str):
        """The value named `text`, None if no value has that name."""
        for value, name in self.names.items():
            if text.lower() == name:
                return value
        return None

    def _parse_bit_names(self, text: str):
        """The bitmask of a comma separated list of bit names, such as
        "sram-boot,no-watchdog". None if one of them is not a bit name."""
        if not self.bits:
            return None

        value = 0
        for chosen in text.lower().split(","):
            chosen = chosen.strip()
            found = False
            for bit, name in self.bits.items():
                if chosen == name:
                    value |= 1 << bit
                    found = True
            if not found:
                return None
        return value

    def _parse_number(self, text: str) -> int:
        """The value of `text` as a number that fits in this member."""
        try:
            value = int(text, 0)
        except ValueError:
            message = f"{self.name}: '{text}' is not a number"
            if self.bits:
                message += (" or a comma separated list of: "
                            + ", ".join(self.bits.values()))
            elif self.names:
                message += " or one of: " + ", ".join(self.names.values())
            raise ValueError(message) from None

        limit = 1 << (8 * self.struct.size)
        if value < 0 or value >= limit:
            raise ValueError(f"{self.name}: {text} does not fit in "
                             f"{self.struct.size} bytes")
        return value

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

        # `set` accepts every platform but PLATFORM_UNKNOWN.
        unknown = option_defines.get("PLATFORM_UNKNOWN")
        settable = {}
        for value, name in self.platforms.items():
            if value != unknown:
                settable[value] = name

        # Keep in step with struct boot_settings in boot_settings.h. A member
        # is only ever added at the end.
        self.fields = [
            Field("platform", override_bit(defines, "platform"), 0x0c, "B",
                  describe=self._describe_platform, names=settable,
                  known_only=True),
            Field("options", None, 0x0e, "H", hexadecimal=True,
                  describe=self._describe_options, bits=self.options),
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

    def set(self, field: Field, value: int) -> None:
        """Set `field`, and its flag to say that the user set it."""
        offset = self.table_offset + field.offset
        field.struct.pack_into(self.hilt, offset, value)

        if field.bit is not None:
            flags = self.flags | (1 << field.bit)
            struct.pack_into("<I", self.hilt,
                             self.table_offset + FLAGS_OFFSET, flags)

    @property
    def signed(self) -> bool:
        if self.header is None:
            return False
        if any(self.header["public_key"]):
            return True
        signature = self.header.get("signature", b"")
        return any(signature)

    def _simg(self) -> bytearray:
        """The SIMG with the HILT image as it is now. The header is changed
        in place, not built again, so that the rest of it is kept."""
        simg = bytearray(self.hilt)
        payload = bytes(simg[SIMG_HEADER_V1_SIZE:])

        offset, size = FIELD_OFFSETS["payload_hash"]
        simg[offset:offset + size] = hashlib.sha256(payload).digest()

        offset, _ = FIELD_OFFSETS["payload_crc"]
        struct.pack_into("<I", simg, offset, zlib.crc32(payload) & 0xffffffff)

        fix_header_crc(simg)
        return simg

    def write(self, path: str) -> None:
        """Write the file, with the changed HILT image put back in it."""
        if self.header is None:
            out = self.hilt
        else:
            if self.signed:
                raise ValueError("the SIMG is signed, and changing it would "
                                 "leave its signature wrong")
            simg = self._simg()
            out = bytearray(self.data)
            out[:len(simg)] = simg

        # The rename below would replace a symlink with a file, and leave
        # what it points to as it was.
        path = os.path.realpath(path)

        # Keep the file mode of the file being replaced, or of the input
        # when writing a new file. The rename would replace a file that
        # cannot be written to, too.
        if os.path.exists(path):
            if not os.access(path, os.W_OK):
                raise PermissionError(errno.EACCES, os.strerror(errno.EACCES),
                                      path)
            mode_from = path
        else:
            mode_from = self.path

        # Write beside the target and rename, so that a failure does not
        # leave half an image.
        directory = os.path.dirname(os.path.abspath(path))
        fd, temporary = tempfile.mkstemp(dir=directory)
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(out)
            shutil.copymode(mode_from, temporary)
            os.replace(temporary, path)
        except BaseException:
            os.unlink(temporary)
            raise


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


def cmd_set(args) -> int:
    image = ImageFile(args.image)
    if image.table_size < image.min_size:
        raise ValueError(f"the boot settings are {image.table_size} bytes; "
                         f"HILT ignores boot settings smaller than "
                         f"{image.min_size} bytes, so a change would have "
                         f"no effect")

    by_name = {}
    for field in image.fields:
        by_name[field.name] = field

    # Parse every NAME=VALUE before changing anything, so that a mistake
    # leaves the image as it was.
    changes = []
    for text in args.members:
        name, sep, value = text.partition("=")
        if not sep:
            raise ValueError(f"'{text}': expected NAME=VALUE")
        if name not in by_name:
            raise ValueError(f"unknown member '{name}'; known: "
                             f"{', '.join(by_name)}")
        field = by_name[name]
        changes.append((field, field.parse(value)))

    for field, value in changes:
        image.set(field, value)

    output = args.output or args.image
    image.write(output)

    for field, value in changes:
        print(f"  {field.name} = {field.format(value)}")
    print(f"{output}: {len(changes)} member(s) changed")
    return 0


MEMBERS = "platform, options, baud, frequency, cpl_cluster_fuse, " \
          "cpl_reset_vector"


def set_epilog() -> str:
    """The values `set` accepts by name, for its help: the options and the
    platforms of boot_options.h."""
    try:
        defines = read_defines(OPTIONS_HEADER)
    except OSError:
        return ""

    lines = ["A VALUE is a number. options also takes a comma separated list "
             "of these names,", "eg. options=no-watchdog,sram-boot:"]
    for bit, name in sorted(read_options(defines).items()):
        lines.append(f"  {name:<18}(bit {bit})")

    lines += ["", "platform also takes one of these names:"]
    unknown = defines.get("PLATFORM_UNKNOWN")
    for value, name in sorted(read_names(defines, "PLATFORM_").items()):
        if value != unknown:
            lines.append(f"  {name:<18}({value})")
    return "\n".join(lines)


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

    setter = commands.add_parser(
        "set", help="change members and mark them as set by the user",
        epilog=set_epilog(),
        formatter_class=argparse.RawDescriptionHelpFormatter)
    setter.add_argument("image", metavar="IMAGE")
    setter.add_argument("members", metavar="NAME=VALUE", nargs="+",
                        help=f"one of: {MEMBERS}")
    setter.add_argument("-o", "--output", metavar="FILE",
                        help="write here instead of changing IMAGE in place")
    setter.set_defaults(func=cmd_set)

    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (OSError, ValueError) as e:
        sys.exit(f"bset: {args.image}: {e}")


if __name__ == "__main__":
    sys.exit(main())
