# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
#
# Read the #defines of a C header for python scripts to understand

import re

# A #define of an integer, with an optional comment after it:
#     #define NAME 0x10u  /* comment */
#     #define NAME BIT(4) // comment
_DEFINE_RE = re.compile(r"""
    ^\s*\#\s*define\s+(?P<name>\w+)\s+
    (?:
        (?P<number>0[xX][0-9a-fA-F]+|\d+)[uUlL]*
      | BIT\(\s*(?P<bit>\d+)\s*\)
    )
    \s*(?:/\*.*|//.*)?$
""", re.VERBOSE)


def read_defines(path: str) -> dict:
    """name -> value for every '#define NAME <integer literal>' and
    '#define NAME BIT(<bit>)' in a C header. Raises OSError if the header
    cannot be read: the caller reports it under its own name."""
    defines = {}
    with open(path) as f:
        for line in f:
            match = _DEFINE_RE.match(line)
            if not match:
                continue
            if match["number"] is not None:
                value = int(match["number"], 0)
            else:
                value = 1 << int(match["bit"])
            defines[match["name"]] = value
    return defines


def read_names(defines: dict, prefix: str) -> dict:
    """value -> name, for the defines that start with `prefix`. The name is
    the rest of the define in lower case with dashes: PLATFORM_HAPS_BOOT is
    haps-boot."""
    names = {}
    for define, value in defines.items():
        if not define.startswith(prefix):
            continue
        name = define[len(prefix):]
        names[value] = name.lower().replace("_", "-")
    return names
